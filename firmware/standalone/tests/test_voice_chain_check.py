"""The PC check must send exactly what the firmware sends, for all three stages."""

import json
import math
import random
import shutil
import struct
import subprocess
import sys
import wave
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import voice_chain_check as tool  # noqa: E402


@pytest.fixture(scope="module")
def firmware(tmp_path_factory):
    compiler, header = shutil.which("g++"), Path("/usr/include/cjson/cJSON.h")
    if compiler is None or not header.is_file():
        pytest.skip("g++ and system libcjson-dev required")
    binary = tmp_path_factory.mktemp("voice-request") / "fixture"
    subprocess.run(
        [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined"]
        + ["-fno-sanitize-recover=all", "-I", str(ROOT / "core"), "-I", str(ROOT / "esp_app/main")]
        + ["-I", str(header.parent), str(ROOT / "tests/voice_request_fixture.cpp")]
        + [str(ROOT / "esp_app/main/k151_voice_decode.cpp"), "-lcjson", "-o", str(binary)],
        check=True,
        timeout=120,
    )

    def run(kind, data=b""):
        return subprocess.run(
            [str(binary), kind], input=data, check=True, capture_output=True, timeout=30
        ).stdout

    return run


@pytest.mark.parametrize(
    ("kind", "fixture"),
    [("transcription", tool.STT_FIXTURE), ("speech", tool.SPEECH_FIXTURE)],
)
def test_requests_match_the_firmware(firmware, kind, fixture):
    assert json.loads(firmware(kind)) == json.loads(fixture.read_text(encoding="utf-8"))


def test_compact_speech_request_matches_the_firmware(firmware):
    assert json.loads(firmware("compact")) == json.loads(tool.speech_request("질문", compact=True))


def _decode(wav):
    """Independent IMA ADPCM decoder for the upload layout."""
    assert wav[:4] == b"RIFF" and wav[8:16] == b"WAVEfmt "
    kind, channels, rate, _, block, bits, _, per = struct.unpack("<HHIIHHHH", wav[20:40])
    assert (kind, channels, rate, block, bits, per) == (0x11, 1, 16000, 256, 4, 505)
    assert struct.unpack("<I", wav[4:8])[0] == len(wav) - 8
    size, data = struct.unpack("<I", wav[56:60])[0], wav[60:]
    assert wav[40:44] == b"fact" and wav[52:56] == b"data" and size == len(data)
    out = []
    for at in range(0, len(data), block):
        value, index = struct.unpack("<hBx", data[at : at + 4])
        out.append(value)
        for byte in data[at + 4 : at + block]:
            for code in (byte & 15, byte >> 4):
                step = tool.STEPS[index]
                change = step >> 3
                change += (step if code & 4 else 0) + (step >> 1 if code & 2 else 0)
                change += step >> 2 if code & 1 else 0
                value = max(-32768, min(32767, value + (-change if code & 8 else change)))
                index = max(0, min(88, index + tool.STEP_CHANGE[code & 7]))
                out.append(value)
    return out


def test_question_is_packed_the_same_way_and_stays_clear(firmware):
    rate = tool.RATE
    voice = [round(9000 * math.sin(2 * math.pi * 440 * i / rate)) for i in range(35040)]
    noise = [random.Random(3).randrange(-32768, 32768) for _ in range(1000)]
    edges = [32767, -32768] * 700
    for samples in (voice, noise, edges, [5, 6], [-1] * 758, [v // 60 for v in voice]):
        pcm = struct.pack(f"<{len(samples)}h", *samples)
        assert firmware("wav", pcm) == tool.speech_wav(pcm)
    packed = tool.speech_wav(struct.pack(f"<{len(voice)}h", *voice))
    assert len(packed) < len(voice) * 2 / 5.5
    heard = _decode(packed)[: len(voice) * 2 // 3]
    ideal = [20000 * math.sin(2 * math.pi * 440 * i / 16000) for i in range(len(heard))]
    error = sum((a - b) ** 2 for a, b in zip(heard, ideal, strict=True))
    assert error < 0.01 * sum(b * b for b in ideal)


def test_transcription_uses_the_language_list_this_model_takes(tmp_path):
    path = tmp_path / "question.wav"
    with wave.open(str(path), "wb") as f:
        f.setnchannels(1)
        f.setsampwidth(2)
        f.setframerate(22050)
        f.writeframes(b"\x64\x00" * 4410)
    body = tool.transcription_request(tool.pcm24k(path))
    assert b'name="languages[]"\r\n\r\nko\r\n' in body and b'name="language"' not in body
    assert body.endswith(f"--{tool.BOUNDARY}--\r\n".encode())
    text = json.loads(tool.speech_request("이는 답입니다."))
    assert text["response"]["input"][0]["content"][0]["text"] == "이는 답입니다."
