"""The face pictures, the screen texts and the loudness steps, all offline."""

import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

BASE = Path(__file__).resolve().parents[1]
APP = BASE / "esp_app/main"
SDK = BASE / "tests/sdk_esp_codec_dev_1_6_2"

sys.path.insert(0, str(BASE / "tools"))
import make_ui_font as fonts  # noqa: E402


def _run(tmp_path, *sources, flags=()):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    binary = tmp_path / "check"
    command = [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    command += [*flags, "-I", str(BASE / "core"), *map(str, sources), "-o", str(binary), "-lm"]
    built = subprocess.run(command, capture_output=True, text=True, timeout=120)
    assert built.returncode == 0, built.stderr
    subprocess.run([str(binary)], check=True, timeout=60)


def test_face_pictures_host(tmp_path):
    _run(tmp_path, BASE / "tests/face_scene_test.cpp")


@pytest.mark.parametrize("name", ["head_motion", "head_driver", "touch_again"])
def test_movement_and_touch_host(tmp_path, name):
    _run(tmp_path, BASE / f"tests/{name}_test.cpp")


def test_loudness_steps_with_the_pinned_driver_host(tmp_path):
    vol = tmp_path / "vol.o"
    compiler = shutil.which("gcc")
    if compiler is None:
        pytest.skip("C compiler required")
    folders = ["-isystem", str(SDK), "-I", str(BASE / "tests/codec_io_doubles")]
    source = str(SDK / "esp_codec_dev_vol.c")
    subprocess.run([compiler, *folders, "-c", source, "-o", str(vol)], check=True, timeout=60)
    _run(tmp_path, BASE / "tests/speaker_level_test.cpp", vol, flags=folders)


@pytest.mark.parametrize("size", fonts.SIZES)
def test_every_screen_character_has_a_glyph(size):
    font = (APP / f"fonts/k151_ui_font_{size}.c").read_text(encoding="utf-8")
    drawn = {int(code, 16) for code in re.findall(r"/\* U\+([0-9A-F]+) ", font)}
    wanted = fonts.screen_characters()
    assert len(wanted) > 50 and "켜" in wanted
    assert {*map(ord, wanted), *range(0x20, 0x7F)} <= drawn
    assert "SIL Open Font License 1.1" in font.splitlines()[0]
    assert "Version 1.1" in (APP / "fonts/OFL.txt").read_text(encoding="utf-8")
