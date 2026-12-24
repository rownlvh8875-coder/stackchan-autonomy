import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).parents[1]


def test_factory_board_settings(tmp_path):
    compiler = shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        pytest.skip("C++ compiler required")
    binary = tmp_path / "board-setup"
    command = [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    command += ["-I", str(ROOT / "core"), str(ROOT / "tests/board_setup_test.cpp")]
    subprocess.run([*command, "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
