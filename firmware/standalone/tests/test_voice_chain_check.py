"""The PC check must send exactly what the firmware sends, for all three stages."""

import json
import shutil
import subprocess
import sys
import wave
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import voice_chain_check as tool  # noqa: E402


@pytest.mark.parametrize(
    ("kind", "fixture"),
    [("transcription", tool.STT_FIXTURE), ("speech", tool.SPEECH_FIXTURE)],
)
def test_requests_match_the_firmware(tmp_path, kind, fixture):
    compiler, header = shutil.which("g++"), Path("/usr/include/cjson/cJSON.h")
    if compiler is None or not header.is_file():
        pytest.skip("g++ and system libcjson-dev required")
    binary = tmp_path / "fixture"
    subprocess.run(
        [compiler, "-std=c++20", "-I", str(ROOT / "core"), "-I", str(ROOT / "esp_app/main")]
        + ["-I", str(header.parent), str(ROOT / "tests/voice_request_fixture.cpp")]
        + [str(ROOT / "esp_app/main/k151_voice_decode.cpp"), "-lcjson", "-o", str(binary)],
        check=True,
        timeout=120,
    )
    built = subprocess.run([str(binary), kind], check=True, capture_output=True, timeout=30).stdout
    assert json.loads(built) == json.loads(fixture.read_text(encoding="utf-8"))


def test_transcription_uses_the_language_list_this_model_takes(tmp_path):
    path = tmp_path / "question.wav"
    with wave.open(str(path), "wb") as f:
        f.setnchannels(1)
        f.setsampwidth(2)
        f.setframerate(22050)
        f.writeframes(b"\x64\x00" * 4410)
    body = tool.transcription_request(tool.pcm24k(path))
    assert b'name="languages[]"\r\n\r\nko\r\n' in body and b'name="language"' not in body
    sent = body[body.index(b"RIFF") :]
    assert int.from_bytes(sent[24:28], "little") == tool.RATE
    assert int.from_bytes(sent[40:44], "little") == 2 * 4799
    assert body.endswith(f"--{tool.BOUNDARY}--\r\n".encode())
    text = json.loads(tool.speech_request("이는 답입니다."))
    assert text["response"]["input"][0]["content"][0]["text"] == "이는 답입니다."
