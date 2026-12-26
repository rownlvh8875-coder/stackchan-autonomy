"""Speech-to-speech conversation core with a scripted service, offline."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
CASES = (
    "wire weak_link dead_connection limits plain_answer question_before_connection functions gaps_and_long_answers failures "
    "turn_taking faces long_talk looking interrupted only_noise speaking_first"
).split()


@pytest.fixture(scope="module")
def binary(tmp_path_factory):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    out = tmp_path_factory.mktemp("live") / "live_voice"
    subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread"]
        + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] * (os.name != "nt")
        + ["-I", str(ROOT / "core"), str(ROOT / "tests/live_voice_test.cpp"), "-o", str(out)],
        check=True,
        timeout=180,
    )
    return out


@pytest.mark.parametrize("case", CASES)
def test_live_voice(binary, case):
    run = subprocess.run([str(binary), case], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0, run.stderr
