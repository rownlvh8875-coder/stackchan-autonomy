"""Exercise the K151 setup owner task using only host port doubles."""

import shutil
import subprocess
from pathlib import Path

import pytest

BASE = Path(__file__).resolve().parents[1]
APP = BASE / "esp_app/main"


@pytest.fixture(scope="module")
def owner_binary(tmp_path_factory):
    compiler = shutil.which("g++")
    if not compiler:
        pytest.skip("C++20 compiler required")
    folder = tmp_path_factory.mktemp("k151-owner")
    (folder / "freertos").mkdir()
    (folder / "freertos/task.h").write_text(
        "#pragma once\nusing TaskHandle_t = void*;\n"
        "TaskHandle_t xTaskGetCurrentTaskHandle();\nint xPortGetCoreID();\n"
    )
    (folder / "sdkconfig.h").write_text("#define CONFIG_ESP_CONSOLE_UART_DEFAULT 1\n")
    (folder / "psa").mkdir()
    (folder / "psa/crypto.h").write_text("#pragma once\nusing psa_key_id_t = unsigned;\n")
    binary = folder / "owner"
    args = [compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    for directory in (
        folder,
        BASE / "tests/lcd_io_doubles",
        BASE / "tests/codec_io_doubles",
        BASE / "core",
        APP,
    ):
        args += ["-I", str(directory)]
    ran = subprocess.run(
        args
        + [
            str(BASE / "tests/k151_owner_session_test.cpp"),
            str(APP / "k151_owner_session.cpp"),
            "-o",
            str(binary),
        ],
        capture_output=True,
        text=True,
        timeout=90,
    )
    assert ran.returncode == 0, ran.stderr
    return binary


@pytest.mark.parametrize(
    "case",
    [
        "handoff",
        "save_first_pairing",
        "unlock_restored",
        "unlock_direct",
        "unlock_direct_wrong",
        "unlock_enroll",
        "unlock_enroll_continuous",
        "unlock_enroll_continuous_key_failure",
        "unlock_wrong",
        "unlock_cancel",
        "unlock_stop",
        "unlock_timeout",
        "installed_ok",
        "installed_existing_budget",
        "installed_damaged",
        "installed_unpaid",
        "installed_stop",
        "installed_frame_failed",
        "hold",
        "wrong_board",
        "unverified_lcd",
        "existing_lvgl",
        "existing_bus",
        "bus_failed",
        "board_setup_failed",
        "panel_failed",
        "view_failed",
        "presence_frame_failed",
        "head_failed",
        "head_bus_failed",
        "head_clock_failed",
        "head_status_frame_failed",
        "early_long_touch",
        "no_head_touch",
        "head_release_pending",
        "head_release_chatter",
        "hello_queued_without_pc",
        "hello_queue_display_failed",
        "startup_record_too_slow",
        "head_read_error",
        "clock_backward",
        "clock_gap",
        "wrong_task",
        "wrong_core",
        "usb_failed",
        "usb_stop",
        "review_failed",
        "ready_frame_failed",
        "ack_failed",
        "stop_while_draining",
        "stop_after_handoff",
        "existing_ledger_scope",
        "voice_frame_failed",
        "voice_read_failed",
        "voice_review_timeout",
        "stop_during_voice_review",
        "cleanup_retry",
        "ambiguous_bus_release",
    ],
)
def test_owner_session(owner_binary, case):
    ran = subprocess.run([str(owner_binary), case], capture_output=True, text=True, timeout=10)
    assert ran.returncode == 0, ran.stderr
