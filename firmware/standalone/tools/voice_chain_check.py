"""Run one whole robot turn from the PC: speech to text, GPT answer, answer to speech.

Every request is byte-for-byte what the robot sends. One run makes three small
paid requests. The key is read like agent_request_check.py and is never printed.
Raw server replies are saved so that the robot's own decoders can read them back.
"""

import argparse
import asyncio
import json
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


def transcription_request(pcm: bytes, fixture: Path = STT_FIXTURE) -> bytes:
    size = len(pcm)
    head = b"RIFF" + (size + 36).to_bytes(4, "little") + b"WAVEfmt "
    head += b"".join(
        value.to_bytes(width, "little")
        for value, width in ((16, 4), (1, 2), (1, 2), (RATE, 4), (2 * RATE, 4), (2, 2), (16, 2))
    )
    parts = json.loads(fixture.read_text(encoding="utf-8"))
    head += b"data" + size.to_bytes(4, "little")
    return parts["prefix"].encode() + head + pcm + parts["suffix"].encode()


def speech_request(text: str) -> str:
    body = json.loads(SPEECH_FIXTURE.read_text(encoding="utf-8"))
    body["response"]["input"][0]["content"][0]["text"] = text
    return json.dumps(body, ensure_ascii=False)


def post(url: str, body: bytes, content_type: str, key: str) -> bytes:
    request = urllib.request.Request(
        url, data=body, headers={"Authorization": f"Bearer {key}", "Content-Type": content_type}
    )
    with urllib.request.urlopen(request, timeout=30) as response:
        return response.read(256 * 1024 + 1)


async def speak(text: str, key: str, events: Path) -> dict:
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
                    await socket.send(speech_request(text))
                    sent = True
                elif event["type"] == "response.output_audio.delta":
                    audio += len(event["delta"]) * 3 // 4
                elif event["type"] == "error":
                    raise ValueError(f"speech refused: {event['error'].get('code')}")
                elif event["type"] == "response.done":
                    status = event["response"]["status"]
                    if status != "completed" or not audio:
                        raise ValueError(f"speech ended as {status}")
                    return {"audio_seconds": round(audio / 2 / RATE, 1)}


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
