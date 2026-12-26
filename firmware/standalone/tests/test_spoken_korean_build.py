"""Host check of the small spoken Korean rules."""

import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_spoken_korean(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    binary = tmp_path / "spoken_korean"
    subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        + ["-I", str(ROOT / "core"), str(ROOT / "tests/spoken_korean_test.cpp"), "-o", str(binary)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(binary)], check=True, timeout=30)
