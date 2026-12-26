"""Exercise the portable GPT agent core offline."""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import agent_request_check as tool  # noqa: E402


def test_gpt_agent_host(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    root = Path(__file__).resolve().parents[1]
    binary = tmp_path / "gpt_agent"
    subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] * (os.name != "nt")
        + ["-I", str(root / "core"), str(root / "tests/gpt_agent_test.cpp"), "-o", str(binary)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(binary)], check=True, timeout=30)


def test_preflight_uses_the_firmware_request(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    root = Path(__file__).resolve().parents[1]
    binary = tmp_path / "gpt_agent_fixture"
    source = root / "tests/gpt_agent_fixture.cpp"
    subprocess.run(
        [compiler, "-std=c++20", "-I", str(root / "core"), str(source), "-o", str(binary)],
        check=True,
        timeout=120,
    )
    built = subprocess.run([str(binary)], check=True, capture_output=True, timeout=30).stdout
    assert json.loads(built) == json.loads(tool.FIXTURE.read_text(encoding="utf-8"))


def _reply(text, *, extra=(), status="completed"):
    message = {
        "type": "message",
        "role": "assistant",
        "content": [{"type": "output_text", "text": text}],
    }
    return json.dumps({"status": status, "output": [*extra, message]}).encode()


GOOD = json.dumps(
    {
        "speech": "맑아요.",
        "face": "happy",
        "memory": {"action": "none", "text": "", "number": 0},
        "timer": {"action": "none", "seconds": 0},
        "volume": 0,
        "end_conversation": False,
    }
)


def test_preflight_question_and_reply_contract():
    body = json.loads(tool.build_request("서울 날씨 알려줘", "2027-01-01 금요일 09:00"))
    assert body["input"] == [{"role": "user", "content": "서울 날씨 알려줘"}]
    assert "2027-01-01 금요일 09:00" in body["instructions"] and body["store"] is False
    result = tool.check_reply(_reply(GOOD, extra=[{"type": "web_search_call"}]))
    assert result["speech"] == "맑아요." and result["web_searches"] == 1
    for bad in (
        _reply(GOOD, status="incomplete"),
        _reply(GOOD, extra=[{"type": "function_call"}]),
        _reply('{"speech": "a"}'),
        _reply(GOOD.replace('"volume": 0', '"volume": 11')),
        _reply(GOOD.replace('"volume": 0', '"volume": true')),
        _reply("plain"),
        b"x" * (tool.MAX_REPLY_BYTES + 1),
    ):
        with pytest.raises((ValueError, KeyError)):
            tool.check_reply(bad)
    for question in ("", "가" * 501, "a\nb"):
        with pytest.raises(ValueError):
            tool.build_request(question)


def test_preflight_key_stays_out_of_errors(tmp_path, monkeypatch):
    monkeypatch.delenv("OPENAI_API_KEY", raising=False)
    env = tmp_path / "key.env"
    env.write_text('OPENAI_API_KEY="mock-only-credential-1"\n', encoding="utf-8")
    assert tool.read_key(env) == "mock-only-credential-1"
    env.write_text("OPENAI_API_KEY=mock only bad credential\n", encoding="utf-8")
    with pytest.raises(ValueError) as caught:
        tool.read_key(env)
    assert "mock" not in str(caught.value)
