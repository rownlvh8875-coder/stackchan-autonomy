"""Send one locally synthesized question to the paired K151. No microphone or files."""

import argparse
import base64
import os
import re
import secrets
import socket
import struct
import subprocess
import time
from collections.abc import Callable
from concurrent.futures import Future, ThreadPoolExecutor
from contextlib import contextmanager
from dataclasses import dataclass

import lan_diag as diag
from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

PORT = 45152
KEY = diag.HERE / "private" / "k151-voice.key"
LOCAL_TTS = diag.HERE / "local_tts.exe"
RATE = 24000
MAX_FRAME = 4096
MAX_QUESTION = RATE * 8
MAX_ANSWER = RATE * 19
ERRORS = {
    1: "자비스가 사용 중입니다. 호출 대기 상태에서 다시 시도하세요.",
    2: "사용 한도가 남아 있지 않거나 사용 승인을 확인할 수 없습니다.",
    3: "질문 음성이 잘못됐거나 전송이 완료되지 않았습니다.",
    4: "Gemini Live 연결이 끝났거나 응답 시간이 초과됐습니다.",
    5: "완전한 답변 음성을 받지 못했습니다.",
    6: "자비스의 메모리가 부족하거나 네트워크가 준비되지 않았습니다.",
}
# Plain text arrives via stdin. Do not put user text in a command or on disk.
SPEECH = r"""
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Speech
$text=[Text.Encoding]::UTF8.GetString([Convert]::FromBase64String([Console]::ReadLine()))
$voice=New-Object System.Speech.Synthesis.SpeechSynthesizer
$stream=New-Object IO.MemoryStream
try {
    $found=$voice.GetInstalledVoices() | Where-Object {
        $_.Enabled -and $_.VoiceInfo.Culture.Name -eq 'ko-KR'
    } | Select-Object -First 1
    if (!$found) { exit 3 }
    $voice.SelectVoice($found.VoiceInfo.Name)
    $voice.Rate=-1
    $format=[System.Speech.AudioFormat.SpeechAudioFormatInfo]::new(
        24000,[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,
        [System.Speech.AudioFormat.AudioChannel]::Mono)
    $voice.SetOutputToAudioStream($stream,$format)
    $voice.Speak($text)
    [Console]::Write([Convert]::ToBase64String($stream.ToArray()))
} finally {
    $voice.Dispose()
    $stream.Dispose()
}
"""


def keys():
    raw = KEY.read_bytes()
    if len(raw) != 64 or raw[:32] == raw[32:]:
        raise ValueError("무선 음성 키를 확인하세요.")
    return AESGCM(raw[:32]), AESGCM(raw[32:])


def prepare():
    if diag.HERE.name != "agent" or diag.HERE.parent.name != ".local":
        raise ValueError("개인 설치 폴더에서만 준비할 수 있습니다.")
    if not KEY.exists():
        with os.fdopen(
            os.open(KEY, os.O_CREAT | os.O_WRONLY | os.O_EXCL | getattr(os, "O_BINARY", 0), 0o600),
            "wb",
        ) as f:
            f.write(secrets.token_bytes(64))
    keys()


def validate(text):
    if not 1 <= len(text.strip()) <= 120 or not text.isprintable():
        raise ValueError("짧은 한국어 질문 한 문장을 입력하세요.")


def speech_text(text):
    # The Windows Korean voice can merge the introductory word into the
    # duration. A prosodic boundary preserves the words and the number.
    return re.sub(r"^(그럼|그러면|그렇다면) +(?=사흘)", r"\1, ", text)


def synthesize(text):
    validate(text)
    # Either path uses System.Speech with the same voice, rate and PCM format.
    # Never look for a helper on PATH or in the current working directory.
    command = [
        "powershell.exe",
        "-NoProfile",
        "-NonInteractive",
        "-EncodedCommand",
        base64.b64encode(SPEECH.encode("utf-16le")).decode("ascii"),
    ]
    if LOCAL_TTS.is_file():
        command = [str(LOCAL_TTS)]
    result = subprocess.run(
        command,
        input=base64.b64encode(speech_text(text).encode("utf-8")) + b"\n",
        capture_output=True,
        timeout=25,
    )
    if result.returncode:
        raise ValueError("Windows 한국어 음성 합성을 확인하세요.")
    pcm = base64.b64decode(result.stdout.strip(), validate=True)
    if not 4800 <= len(pcm) <= MAX_QUESTION * 2 or len(pcm) % 2 or not any(pcm):
        raise ValueError("질문은 음성으로 0.1초 이상 8초 이내여야 합니다.")
    # Trim only the synthetic tail. Preserve the onset and 160 ms after the
    # last non-quiet frame, even for weak final consonants.
    pcm += bytes((-len(pcm)) % 480)
    end = len(pcm)
    while end > 4800 and max(map(abs, memoryview(pcm)[end - 480 : end].cast("h"))) < 24:
        end -= 480
    return pcm[: end + 16 * 480]


def exact(sock, count, deadline):
    data = bytearray()
    while len(data) < count:
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError
        sock.settimeout(left)
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise ConnectionError
        data.extend(chunk)
    return bytes(data)


class NotSubmitted(ValueError):
    """No complete question reached the service. One new connection is safe."""


class Channel:
    """One question on one TCP socket. Each direction has its own key and sequence."""

    def __init__(self, sock, pair):
        self.sock = sock
        self.tx, self.rx = pair
        self.challenge = exact(sock, 16, time.monotonic() + 4)
        self.binding = bytes(12)
        self.outgoing = self.incoming = 0

    def send(self, data):
        if not 1 <= len(data) <= MAX_FRAME:
            raise ValueError("잘못된 전송 크기입니다.")
        nonce = secrets.token_bytes(12)
        aad = b"JVQ1" + self.challenge + self.binding + struct.pack("!I", self.outgoing)
        self.sock.settimeout(5)
        self.sock.sendall(struct.pack("!H", len(data)) + nonce + self.tx.encrypt(nonce, data, aad))
        if not self.outgoing:
            self.binding = nonce
        self.outgoing += 1

    def receive(self, deadline):
        n = int.from_bytes(exact(self.sock, 2, deadline), "big")
        if not 1 <= n <= MAX_FRAME:
            raise ValueError("응답 크기 오류")
        frame = exact(self.sock, n + 28, deadline)
        aad = b"JVA1" + self.challenge + self.binding + struct.pack("!I", self.incoming)
        data = self.rx.decrypt(frame[:12], frame[12:], aad)
        self.incoming += 1
        if len(data) == 2 and data[:1] == b"X":
            # X3 is emitted only before charge_live. Never retry after a reply frame.
            if data[1] == 3 and self.incoming == 2:
                raise NotSubmitted(ERRORS[3])
            raise ValueError(ERRORS.get(data[1], "자비스가 요청을 거절했습니다."))
        return data


@dataclass
class Result:
    heard: str
    said: str
    pcm: bytes
    first_ms: int
    used: int
    reconnected: bool = False
    arrival_ms: int = 0
    total_first_ms: int = 0


@dataclass
class Spoken:
    text: str
    on_audio: Callable[[bytes], None] | None = None
    pcm: bytes = b""
    pending: Future | None = None
    started: float | None = None

    def materialize(self):
        if not self.pcm:
            self.pcm = self.pending.result() if self.pending is not None else synthesize(self.text)
        return self.pcm


def exchange(sock, pair, pcm, echo, *, spacing=0.0, channel=None):
    spoken = pcm if isinstance(pcm, Spoken) else None
    if spoken is not None:
        if echo:
            raise ValueError("왕복 검사에는 합성된 음성이 필요합니다.")
        validate(spoken.text)
    elif not 4800 <= len(pcm) <= MAX_QUESTION * 2 or len(pcm) % 480:
        raise ValueError("질문 길이 오류")
    # A timeout before the last frame cannot have submitted a complete question.
    try:
        ch = channel or Channel(sock, pair)
        if channel is None:
            mode = b"S" if spoken else b"E" if echo else b"Q"
            ch.send(struct.pack("!cII", mode, int(time.time()), 0 if spoken else len(pcm) // 2))
        if ch.receive(time.monotonic() + 10) != b"R":
            raise ValueError("인증된 준비 응답이 없습니다.")
        if spoken:
            # R confirms local admission. The robot may still be opening Live.
            # Only the robot forwards the complete question after setupComplete.
            pcm = spoken.materialize()
            ch.send(struct.pack("!I", len(pcm) // 2))
        # Avoid bursting an entire utterance into the ESP32 TCP receive window.
        last = (len(pcm) - 1) // MAX_FRAME * MAX_FRAME
        for start in range(0, last, MAX_FRAME):
            ch.send(pcm[start : start + MAX_FRAME])
            if spacing:
                time.sleep(spacing)
    except OSError as exc:
        raise NotSubmitted("질문을 보내기 전에 무선 연결이 끊어졌습니다.") from exc
    # A failed sendall of the last block is ambiguous. Never replay on that path.
    ch.send(pcm[last:])
    sent = time.perf_counter()
    arrival = None
    total_first = 0
    deadline = time.monotonic() + 48
    audio = bytearray()
    while True:
        frame = ch.receive(deadline)
        if frame[:1] == b"P" and len(frame) > 1 and len(frame) % 2 == 1:
            audio.extend(frame[1:])
            if len(audio) > MAX_ANSWER * 2:
                raise ValueError("답변이 너무 깁니다.")
            if arrival is None:
                received = time.perf_counter()
                arrival = round((received - sent) * 1000)
                if spoken and spoken.started is not None:
                    total_first = round((received - spoken.started) * 1000)
            if spoken and spoken.on_audio:
                spoken.on_audio(frame[1:])
            continue
        if frame[:1] != b"F" or len(frame) < 17:
            raise ValueError("완료 응답을 확인할 수 없습니다.")
        samples, ms, used, a, b = struct.unpack("!IIIHH", frame[1:17])
        if not samples or samples * 2 != len(audio) or a + b + 17 != len(frame) or max(a, b) > 2000:
            raise ValueError("일부 답변 데이터가 도착하지 않았습니다.")
        if echo and (audio != pcm or a or b or ms):
            raise ValueError("왕복 음성이 일치하지 않습니다.")
        if not echo and (not any(audio) or samples < RATE // 10):
            raise ValueError("답변 음성을 확인할 수 없습니다.")
        heard = frame[17 : 17 + a].decode("utf-8")
        said = frame[17 + a :].decode("utf-8")
        return Result(
            heard, said, bytes(audio), ms, used, arrival_ms=arrival or 0, total_first_ms=total_first
        )


def ask_text(text, on_audio=None):
    started = time.perf_counter()
    validate(text)
    with ThreadPoolExecutor(max_workers=1) as pool:
        return ask(Spoken(text, on_audio, pending=pool.submit(synthesize, text), started=started))


def ask(pcm, echo=False):
    pair = keys()
    lan = diag.wifi()
    try:
        return attempt(pcm, echo, pair, lan, spacing=0.006 if isinstance(pcm, Spoken) else 0.012)
    except NotSubmitted:
        time.sleep(0.8)
        result = attempt(pcm, echo, pair, lan, spacing=0.028)
        result.reconnected = True
        return result


def attempt(pcm, echo, pair, lan, *, spacing):
    with connect(lan) as sock:
        return exchange(sock, pair, pcm, echo, spacing=spacing)


def ask_series(texts):
    """One bounded test series. Prepare only the next known prompt, locally."""
    started = time.perf_counter()
    if isinstance(texts, str) or not 2 <= len(texts) <= 20:
        raise ValueError("연속 시험은 2~20문항만 가능합니다.")
    texts = tuple(texts)
    for text in texts:
        validate(text)
    pair = keys()
    with ThreadPoolExecutor(max_workers=1) as pool:
        pending = pool.submit(synthesize, texts[0])
        with connect(diag.wifi()) as sock:
            yield from _series(sock, pair, texts, pool, pending, started)


def _series(sock, pair, texts, pool, pending, started):
    channel = Channel(sock, pair)
    channel.send(struct.pack("!cII", b"B", int(time.time()), len(texts)))

    def prepare_next(_):
        nonlocal pending
        if pending is None and following is not None:
            pending = pool.submit(synthesize, following)

    for i, text in enumerate(texts):
        spoken = Spoken(text, prepare_next, pending=pending, started=started)
        pending = None
        following = texts[i + 1] if i + 1 < len(texts) else None
        yield exchange(sock, pair, spoken, False, spacing=0.006, channel=channel)
        started = time.perf_counter()


@contextmanager
def connect(lan, *, update=False):
    target = None
    if diag.PEER.is_file():
        try:
            target = diag.peer(lan, diag.PEER.read_text("ascii").strip())
        except ValueError:
            pass
    origin = (str(lan.ip), 0)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        udp.bind(origin)
        udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        udp.setsockopt(socket.IPPROTO_IP, socket.IP_TTL, 1)
        for attempt in range(3):
            # An immediately preceding status query can occupy the
            # 250 ms diagnostic slot. Retry the known robot once after
            # that slot, before falling back to network discovery.
            quick = not update and attempt == 0 and target is not None
            started = time.monotonic()
            try:
                host, state = diag.read_once(udp, diag.keys(), lan, target, 0.32 if quick else 1.4)
                break
            except (TimeoutError, ConnectionResetError):
                if quick:
                    time.sleep(max(0, started + 0.32 - time.monotonic()))
                    continue
                target = None
                if attempt == 2:
                    raise
                time.sleep(0.4)
    if state["state"] != 2:
        raise ValueError(ERRORS[1])
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(origin)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_TTL, 1)
        sock.settimeout(4)
        try:
            sock.connect((diag.peer(lan, host), 45153 if update else PORT))
            if not update:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError as exc:
            raise NotSubmitted("로봇에 음성 연결을 열지 못했습니다.") from exc
        yield sock


def playable(now, seconds):
    tm = time.gmtime(now + 9 * 3600)
    sec = tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec
    return 9 * 3600 <= sec and sec + seconds + 2 < 21 * 3600


def show(text):
    return " ".join("".join(c if c.isprintable() else " " for c in text).split()) or "(전사문 없음)"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["ask", "echo", "prepare"])
    parser.add_argument("--play", action="store_true", help="한국시간 09~21시 노트북에서 답변 재생")
    args = parser.parse_args()
    try:
        if args.mode == "prepare":
            prepare()
            return
        if args.mode == "echo":
            text = "무선 연결 확인입니다."
        else:
            text = input("자비스에게 보낼 짧은 질문을 입력하세요. ").strip()
        if args.mode == "echo":
            pcm = synthesize(text)
            result = ask(pcm, True)
        elif args.play and playable(time.time(), 75):
            # Only individually authenticated PCM frames enter the playback queue.
            from lan_play import Playback

            with Playback(RATE) as speaker:
                result = ask_text(text, speaker.push)
        else:
            if args.play:
                print("이 시간에는 화면으로만 답변을 확인합니다.")
            result = ask_text(text)
        if result.reconnected:
            print("질문이 처리되기 전에 연결을 한 번 다시 열었습니다.")
        if args.mode == "echo":
            print(f"무선 왕복 확인 완료. 음성 {len(pcm) // 2}개 샘플 일치. Gemini 요청 없음.")
            return
        print(f"인식한 질문  {show(result.heard)}")
        print(f"자비스 답변  {show(result.said)}")
        print(
            f"답변 음성 {len(result.pcm) / (RATE * 2):.2f}초  첫 음성까지 {result.first_ms}ms  최근 사용량 {result.used}/1000"
        )
        print(f"질문 전송 완료부터 노트북에 첫 음성이 도착할 때까지 {result.arrival_ms}ms")
        print(f"연결 준비와 음성 합성을 포함한 첫 음성 수신까지 {result.total_first_ms}ms")
    except (InvalidTag, UnicodeError):
        parser.exit(2, "응답 인증 또는 형식 검사가 실패했습니다.\n")
    except (OSError, subprocess.SubprocessError, EOFError):
        parser.exit(
            2,
            "전원, 같은 Wi-Fi, 음성용 펌웨어와 키를 확인하세요. 이미 처리됐을 수 있는 질문은 재전송하지 않습니다.\n",
        )
    except ValueError as exc:
        parser.exit(2, f"{exc}\n")


if __name__ == "__main__":
    main()
