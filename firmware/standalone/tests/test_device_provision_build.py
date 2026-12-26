"""The Python installer record and the robot's reader must agree."""

import importlib.util
import shutil
import subprocess
from pathlib import Path

import pytest

BASE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("device_settings", BASE / "tools/device_settings.py")
settings = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(settings)

VALUES = {
    "mac": bytes.fromhex("020000000001"),
    "ssid": "우리집 2.4G".encode(),
    "password": "synthetic pass",
    "api_key": "synthetic-test-key-0001",
    "speech_model": "gpt-realtime-2.1-mini",
    "paid_voice": True,
    "follow_up": True,
    "turns_per_minute": 6,
}


def test_robot_reads_installer_record(tmp_path):
    compiler = shutil.which("g++")
    if not compiler:
        pytest.skip("C++20 compiler required")
    record = tmp_path / "sector.bin"
    record.write_bytes(settings.build_sector(**VALUES))
    binary = tmp_path / "provision"
    flags = [
        "-std=c++20",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-pedantic",
        "-fsanitize=address,undefined",
    ]
    subprocess.run(
        [
            compiler,
            *flags,
            "-I",
            str(BASE / "core"),
            str(BASE / "tests/device_provision_test.cpp"),
            "-o",
            str(binary),
        ],
        check=True,
        timeout=120,
    )
    subprocess.run([str(binary), str(record)], check=True, timeout=30)
    record.write_bytes(settings.build_sector(**VALUES | {"speech_model": "gemini-4-live"}))
    subprocess.run([str(binary), str(record), "live"], check=True, timeout=30)


def test_record_is_the_last_sector_of_the_slot():
    assert settings.ADDRESS % settings.SECTOR == 0
    assert settings.ADDRESS + settings.SECTOR == settings.SLOT_OFFSET + settings.SLOT_BYTES


@pytest.mark.parametrize(
    "change",
    [
        {"mac": bytes(6)},
        {"ssid": b""},
        {"ssid": b"n" * 33},
        {"ssid": b"a\nb"},
        {"password": "short"},
        {"password": "g" * 64},
        {"password": "비밀번호비밀번호"},
        {"api_key": "synthetic key with space"},
        {"api_key": "k" * 221},
        {"turns_per_minute": 1},
        {"turns_per_minute": 7},
    ],
)
def test_refusals_do_not_repeat_the_value(change):
    with pytest.raises(ValueError) as caught:
        settings.build_sector(**VALUES | change)
    for value in change.values():
        assert not value or str(value) not in str(caught.value) or isinstance(value, int)
