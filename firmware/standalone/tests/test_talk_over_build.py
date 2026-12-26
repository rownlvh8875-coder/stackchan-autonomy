"""Somebody talking over the robot, and the robot alone."""

import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_talk_over(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    binary = tmp_path / "talk_over"
    subprocess.run(
        [compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        + ["-I", str(ROOT / "core"), str(ROOT / "tests/talk_over_test.cpp"), "-o", str(binary)],
        check=True,
        timeout=120,
    )
    run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0, run.stderr
