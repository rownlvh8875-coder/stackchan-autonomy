"""Run one whole robot turn from the PC: speech to text, GPT answer, answer to speech.

Every request is byte-for-byte what the robot sends. One run makes four small
paid requests, the last with the compact speech used on a weak link. The key is read like agent_request_check.py and is never printed.
Raw server replies are saved so that the robot's own decoders can read them back.
"""

import argparse
import asyncio
import json
import struct
import sys
import time
import urllib.error
import urllib.request
import wave
from array import array
from pathlib import Path

from agent_request_check import URL, build_request, check_reply, read_key

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"
STT_FIXTURE = FIXTURES / "transcription_request.json"
SPEECH_FIXTURE = FIXTURES / "speech_request.json"
STT_URL = "https://api.openai.com/v1/audio/transcriptions"
BOUNDARY = "K151SpeechBoundary20261119"
RATE = 24000


def pcm24k(path: Path) -> bytes:
    """Mono PCM16 at the robot's rate, linearly resampled when needed."""
    with wave.open(str(path)) as f:
        if f.getnchannels() != 1 or f.getsampwidth() != 2:
            raise ValueError("the question must be a mono 16-bit wav")
        rate, samples = f.getframerate(), array("h", f.readframes(f.getnframes()))
    out = array("h")
    for i in range(int(len(samples) * RATE / rate) - 1):
        at = i * rate / RATE
        low = min(int(at), len(samples) - 2)
        out.append(round(samples[low] + (samples[low + 1] - samples[low]) * (at - low)))
    if not 0 < len(out) <= 8 * RATE:
        raise ValueError("the question must be at most 8 seconds")
    return out.tobytes()


STEPS = [
    7,
    8,
    9,
    10,
    11,
    12,
    13,
    14,
    16,
    17,
    19,
    21,
    23,
    25,
    28,
    31,
    34,
    37,
    41,
    45,
    50,
    55,
    60,
    66,
    73,
    80,
    88,
    97,
    107,
    118,
    130,
    143,
    157,
    173,
    190,
    209,
    230,
    253,
    279,
    307,
    337,
    371,
    408,
    449,
    494,
    544,
    598,
    658,
    724,
    796,
    876,
    963,
    1060,
    1166,
    1282,
    1411,
    1552,
    1707,
    1878,
    2066,
    2272,
    2499,
    2749,
    3024,
    3327,
    3660,
    4026,
    4428,
    4871,
    5358,
    5894,
    6484,
    7132,
    7845,
    8630,
    9493,
    10442,
    11487,
    12635,
    13899,
    15289,
    16818,
    18500,
    20350,
    22385,
    24623,
    27086,
    29794,
    32767,
]
STEP_CHANGE = (-1, -1, -1, -1, 2, 4, 6, 8)
BLOCK, PER_BLOCK, WAV_RATE = 256, 505, 16000


def speech_wav(pcm: bytes) -> bytes:
    """Mirror of core/speech_wav.hpp: 16 kHz IMA ADPCM."""
    x = array("h", pcm)
    last = len(x) - 1
    # C++ division rounds toward zero.
    y = [int((x[max(i - 1, 0)] + 2 * x[i] + x[min(i + 1, last)]) / 4) for i in range(len(x))]
    y.append(y[-1])
    peak = max(1, max(map(abs, x)))
    gain = max(256, min(16 * 256, 20000 * 256 // peak))
    count = len(x) * 2 // 3
    low = [
        int((y[n * 3 // 2] + y[n * 3 // 2 + 1]) / 2) if n % 2 else y[n * 3 // 2]
        for n in range(count)
    ]
    low = [max(-32768, min(32767, int(v * gain / 256))) for v in low]
    blocks = -(-count // PER_BLOCK)
    low += [0] * (blocks * PER_BLOCK - count)
    out, index = bytearray(), 0
    for first in range(0, len(low), PER_BLOCK):
        predicted, codes = low[first], []
        out += struct.pack("<hH", predicted, index)
        for value in low[first + 1 : first + PER_BLOCK]:
            step, difference, code = STEPS[index], value - predicted, 0
            if difference < 0:
                code, difference = 8, -difference
            change = step >> 3
            for bit, size in ((4, step), (2, step >> 1), (1, step >> 2)):
                if difference >= size:
                    code |= bit
                    difference -= size
                    change += size
            predicted = max(-32768, min(32767, predicted + (-change if code & 8 else change)))
            index = max(0, min(88, index + STEP_CHANGE[code & 7]))
            codes.append(code)
        out += bytes(codes[i] | codes[i + 1] << 4 for i in range(0, len(codes), 2))
    head = b"RIFF" + struct.pack("<I", len(out) + 52) + b"WAVEfmt "
    head += struct.pack(
        "<IHHIIHHHH", 20, 0x11, 1, WAV_RATE, WAV_RATE * BLOCK // PER_BLOCK, BLOCK, 4, 2, PER_BLOCK
    )
    head += (
        b"fact" + struct.pack("<II", 4, blocks * PER_BLOCK) + b"data" + struct.pack("<I", len(out))
    )
    return head + bytes(out)


def transcription_request(pcm: bytes, fixture: Path = STT_FIXTURE) -> bytes:
    parts = json.loads(fixture.read_text(encoding="utf-8"))
    return parts["prefix"].encode() + speech_wav(pcm) + parts["suffix"].encode()


def speech_request(text: str, compact: bool = False) -> str:
    body = json.loads(SPEECH_FIXTURE.read_text(encoding="utf-8"))
    body["response"]["input"][0]["content"][0]["text"] = text
    if compact:  # What the robot asks for on a weak link.
        body["response"]["audio"]["output"]["format"] = {"type": "audio/pcmu"}
    return json.dumps(body, ensure_ascii=False)


def post(url: str, body: bytes, content_type: str, key: str) -> bytes:
    request = urllib.request.Request(
        url, data=body, headers={"Authorization": f"Bearer {key}", "Content-Type": content_type}
    )
    with urllib.request.urlopen(request, timeout=30) as response:
        return response.read(256 * 1024 + 1)


async def speak(text: str, key: str, events: Path, compact: bool = False) -> dict:
    import websockets

    url = "wss://api.openai.com/v1/realtime?model=gpt-realtime-2.1-mini"
    headers = {"Authorization": f"Bearer {key}"}
    audio = 0
    with events.open("w", encoding="utf-8") as log:
        async with websockets.connect(url, additional_headers=headers, max_size=None) as socket:
            sent = False
            while True:
                message = await asyncio.wait_for(socket.recv(), 30)
                log.write(message + "\n")
                event = json.loads(message)
                if event["type"] == "session.created" and not sent:
                    await socket.send(speech_request(text, compact))
                    sent = True
                elif event["type"] == "response.output_audio.delta":
                    audio += len(event["delta"]) * 3 // 4
                elif event["type"] == "error":
                    raise ValueError(f"speech refused: {event['error'].get('code')}")
                elif event["type"] == "response.done":
                    status = event["response"]["status"]
                    if status != "completed" or not audio:
                        raise ValueError(f"speech ended as {status}")
                    return {"audio_seconds": round(audio / (8000 if compact else 2 * RATE), 1)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wav", type=Path)
    parser.add_argument("--env-file", type=Path)
    parser.add_argument("--save", type=Path, required=True)
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    args.save.mkdir(parents=True, exist_ok=True)
    result, stage = {}, "transcribe"
    try:
        key = read_key(args.env_file)
        started = time.monotonic()
        raw = post(
            STT_URL,
            transcription_request(pcm24k(args.wav)),
            f"multipart/form-data; boundary={BOUNDARY}",
            key,
        )
        (args.save / "transcribe.json").write_bytes(raw)
        heard = json.loads(raw)["text"]
        result["heard"], result["transcribe_s"] = heard, round(time.monotonic() - started, 1)
        stage, started = "respond", time.monotonic()
        raw = post(URL, build_request(heard), "application/json", key)
        (args.save / "respond.json").write_bytes(raw)
        answer = check_reply(raw)["speech"]
        result["answer"], result["respond_s"] = answer, round(time.monotonic() - started, 1)
        stage, started = "synthesize", time.monotonic()
        result |= asyncio.run(speak(answer, key, args.save / "synthesize.jsonl"))
        result["synthesize_s"] = round(time.monotonic() - started, 1)
        stage, compact = "synthesize_compact", args.save / "synthesize_compact.jsonl"
        result["compact_seconds"] = asyncio.run(speak(answer, key, compact, True))["audio_seconds"]
    except urllib.error.HTTPError as error:
        detail = json.loads(error.read(65536) or b"{}").get("error") or {}
        result |= {"failed": stage, "http": error.code}
        result |= {name: detail.get(name) for name in ("code", "param", "message")}
    except Exception as error:  # noqa: BLE001 - one line per failed stage, never the key
        result |= {"failed": stage, "error": type(error).__name__}
        if isinstance(error, ValueError):
            result["detail"] = str(error)[:200]
    print(json.dumps(result, ensure_ascii=False, indent=2))
    print("VOICE_CHAIN_FAILED" if "failed" in result else "VOICE_CHAIN_OK")
    return 2 if "failed" in result else 0


if __name__ == "__main__":
    raise SystemExit(main())
