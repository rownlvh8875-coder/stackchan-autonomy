"""Local wire tests with an in-memory mock K151. No service or device credentials."""

import importlib
import secrets
import shutil
import struct
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_voice_gate(tmp_path):
    if not shutil.which("g++"):
        pytest.skip("g++ unavailable")
    exe = tmp_path / "voice_gate"
    subprocess.run(
        [
            "g++",
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-I",
            str(ROOT / "core"),
            str(ROOT / "tests/lan_voice_test.cpp"),
            "-o",
            str(exe),
        ],
        check=True,
        timeout=100,
    )
    subprocess.run([str(exe)], check=True, timeout=10)


@pytest.fixture
def client(monkeypatch):
    pytest.importorskip("cryptography")
    monkeypatch.syspath_prepend(str(ROOT / "tools/laptop_kit"))
    return importlib.import_module("lan_voice")


class Device:
    def __init__(self, client, mode, turns=2):
        self.turns = turns
        self.pair = tuple(client.AESGCM(secrets.token_bytes(32)) for _ in range(2))
        self.challenge = secrets.token_bytes(16)
        self.data = self.challenge
        self.mode = mode
        self.received = bytearray()
        self.tx = self.rx = 0
        self.binding = bytes(12)

    def settimeout(self, seconds):
        assert seconds > 0

    def recv(self, count):
        n = min(count, 77)
        result, self.data = self.data[:n], self.data[n:]
        return result

    def send(self, plain):
        iv = secrets.token_bytes(12)
        binding = self.binding if self.mode != "wrong_session" else bytes(12)
        aad = b"JVA1" + self.challenge + binding + struct.pack("!I", self.tx)
        self.data += struct.pack("!H", len(plain)) + iv + self.pair[1].encrypt(iv, plain, aad)
        self.tx += 1

    def sendall(self, data):
        aad = b"JVQ1" + self.challenge + self.binding + struct.pack("!I", self.rx)
        plain = self.pair[0].decrypt(data[2:14], data[14:], aad)
        assert len(plain) == int.from_bytes(data[:2], "big")
        self.rx += 1
        if self.rx == 1:
            self.binding = data[2:14]
            kind, _, self.count = struct.unpack("!cII", plain)
            if self.mode in ("S", "B"):
                assert kind == self.mode.encode()
                assert self.count == (0 if self.mode == "S" else self.turns)
                self.left = self.count or 1
                self.count = 0
            else:
                assert kind == (b"E" if self.mode == "echo" else b"Q")
            self.send(b"X\x02" if self.mode == "limit" else b"R")
            return
        if self.mode in ("S", "B") and not self.count:
            self.count = struct.unpack("!I", plain)[0]
            assert self.count == 7200
            return
        if self.mode == "refused":
            if not self.received:
                self.send(b"X\x03")
            self.received += plain
            return
        if self.mode == "last" and len(self.received) + len(plain) == 2 * self.count:
            raise TimeoutError
        self.received += plain
        if len(self.received) < self.count * 2:
            return
        question, answer = ("인식".encode(), "대답".encode()) if self.mode != "echo" else (b"", b"")
        for i in range(0, len(self.received), 3000):
            self.send(b"P" + self.received[i : i + 3000])
        if self.mode != "cut":
            self.send(
                struct.pack(
                    "!cIIIHH",
                    b"F",
                    self.count + (self.mode == "bad_length"),
                    0,
                    5,
                    len(question),
                    len(answer),
                )
                + question
                + answer
            )

        if self.mode in ("S", "B"):
            self.left -= 1
            if self.left:
                self.count = 0
                self.received.clear()
                self.send(b"R")


@pytest.mark.parametrize("mode", ["ok", "echo", "limit", "cut", "wrong_session", "bad_length"])
def test_round_trip(client, mode):
    dev = Device(client, mode)
    pcm = b"\x03\x02" * 7200

    def send():
        return client.exchange(dev, dev.pair, pcm, mode == "echo")

    error = {
        "limit": ValueError,
        "cut": ConnectionError,
        "wrong_session": client.InvalidTag,
        "bad_length": ValueError,
    }.get(mode)
    if error:
        with pytest.raises(error):
            send()
        if mode in ("wrong_session", "limit"):
            assert not dev.received
    else:
        result = send()
        assert result.pcm == pcm and result.used == 5
        assert result.said == ("" if mode == "echo" else "대답")
        assert result.heard == ("" if mode == "echo" else "인식")


def test_night_and_display(client):
    assert client.playable(0, 5)
    assert not client.playable(12 * 3600, 3)
    assert not client.playable(12 * 3600 - 7, 6)
    assert client.show("\033[31m 테스트\n") == "[31m 테스트"
    assert client.show("") == "(전사문 없음)"


@pytest.mark.parametrize("mode", ["refused", "cut", "last", "limit", "wrong_session", "again"])
def test_retry_before_charge_only(client, monkeypatch, mode):
    trials = []
    monkeypatch.setattr(client, "keys", lambda: None)
    monkeypatch.setattr(client.diag, "wifi", lambda: None)
    monkeypatch.setattr(client.time, "sleep", lambda _: None)

    def attempt(pcm, echo, pair, lan, *, spacing):
        trials.append(spacing)
        dev = Device(client, "refused" if mode == "again" else mode if len(trials) == 1 else "ok")
        return client.exchange(dev, dev.pair, pcm, echo)

    monkeypatch.setattr(client, "attempt", attempt)
    pcm = b"\x03\x02" * 7200
    if mode == "refused":
        assert client.ask(pcm).reconnected and len(trials) == 2
    else:
        with pytest.raises((client.InvalidTag, ValueError, OSError)):
            client.ask(pcm)
        assert len(trials) == (2 if mode == "again" else 1)


def test_voice_discovery_just_after_status(client, monkeypatch, tmp_path):
    from types import SimpleNamespace

    # A status query has just occupied the robot's 250 ms diagnostic
    # slot. A lost first probe must not add a second to speech startup.
    peer = tmp_path / "paired"
    peer.write_text("127.0.0.1", encoding="ascii")
    monkeypatch.setattr(client.diag, "PEER", peer)
    monkeypatch.setattr(client.diag, "peer", lambda lan, host: host)
    monkeypatch.setattr(client.diag, "keys", lambda: None)
    elapsed = 0.0
    attempts = []

    def advance(seconds):
        nonlocal elapsed
        elapsed += seconds

    def probe(sock, pair, lan, target, timeout):
        attempts.append((target, elapsed))
        if elapsed < 0.25:
            advance(timeout)
            raise TimeoutError
        return target, {"state": 7}

    monkeypatch.setattr(client.time, "sleep", advance)
    monkeypatch.setattr(client.time, "monotonic", lambda: elapsed)
    monkeypatch.setattr(client.diag, "read_once", probe)
    with pytest.raises(ValueError, match="사용 중"):
        with client.connect(SimpleNamespace(ip="127.0.0.1")):
            pytest.fail("busy robot was admitted")
    assert len(attempts) == 2
    assert 0.25 <= attempts[1][1] < 0.6
    assert attempts[1][0] == "127.0.0.1"


@pytest.mark.parametrize("helper", [True, False])
def test_speech_engine_input_and_pcm(client, monkeypatch, tmp_path, helper):
    import base64
    from types import SimpleNamespace

    tool = tmp_path / "local_tts.exe"
    if helper:
        tool.touch()
    monkeypatch.setattr(client, "LOCAL_TTS", tool)
    text = "그럼 사흘은 몇 시간이야?"
    pcm = b"ab" * 7200

    def run(command, *, input, **kwargs):
        assert command[0] == (str(tool) if helper else "powershell.exe")
        assert all(text not in arg for arg in command)
        assert base64.b64decode(input).decode("utf8") == "그럼, 사흘은 몇 시간이야?"
        return SimpleNamespace(returncode=0, stdout=base64.b64encode(pcm))

    monkeypatch.setattr(client.subprocess, "run", run)
    assert client.synthesize(text) == pcm


def test_spoken_day_boundary_only(client):
    assert client.speech_text("그러면 사흘 동안은?") == "그러면, 사흘 동안은?"
    for text in ["그럼 4일은?", "사흘 전", "그럼, 사흘은?", "그럼 나흘은?", "그럼 사 일은?"]:
        assert client.speech_text(text) == text


def test_synthesis_after_authenticated_ready(client, monkeypatch):
    dev = Device(client, "S")
    pcm = b"ab" * 7200
    chunks = []

    def synthesize(text):
        assert text == "질문" and dev.tx == 1 and dev.rx == 1
        return pcm

    monkeypatch.setattr(client, "synthesize", synthesize)
    result = client.exchange(dev, dev.pair, client.Spoken("질문", chunks.append), False)
    assert b"".join(chunks) == result.pcm == pcm and dev.left == 0


def test_bounded_series(client, monkeypatch):
    from contextlib import nullcontext

    dev = Device(client, "B")
    monkeypatch.setattr(client, "keys", lambda: dev.pair)
    monkeypatch.setattr(client.diag, "wifi", lambda: None)
    monkeypatch.setattr(client, "connect", lambda _: nullcontext(dev))
    import threading

    calls = []
    owner = threading.get_ident()

    def local_tts(text):
        calls.append((text, threading.get_ident() == owner))
        return text.encode("ascii") * 7200

    monkeypatch.setattr(client, "synthesize", local_tts)
    assert [r.pcm for r in client.ask_series(["ab", "cd"])] == [b"ab" * 7200, b"cd" * 7200]
    assert dev.left == 0 and not dev.data
    assert calls == [("ab", False), ("cd", False)]
    dev = Device(client, "B", 20)
    assert len(list(client.ask_series(["ab"] * 20))) == 20
    assert dev.left == 0 and not dev.data
    for bad in [[], ["one"], ["x"] * 21]:
        with pytest.raises(ValueError):
            list(client.ask_series(bad))


def test_playback_stream(client):
    import ctypes as ct

    import lan_play

    class Driver:
        def __init__(self):
            self.calls = []

        def __getattr__(self, name):
            def invoke(*args):
                self.calls.append(name)
                if name == "waveOutWrite":
                    ct.cast(args[1], ct.POINTER(lan_play.Header)).contents.flags = 1
                return 0

            return invoke

    d = Driver()
    with lan_play.Playback(24000, d) as speaker:
        speaker.push(bytes(2400))
        assert not speaker.started
        speaker.push(bytes(3600))
        assert speaker.started
        speaker.push(bytes(2400))
    assert d.calls.count("waveOutWrite") == 2 and d.calls.count("waveOutUnprepareHeader") == 2
    assert d.calls[-1] == "waveOutClose"
