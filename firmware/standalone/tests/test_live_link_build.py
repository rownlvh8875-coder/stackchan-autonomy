"""Speech-to-speech decoder and transport against synthetic SDK I/O."""

import json
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


@pytest.mark.parametrize("tickets", [False, True])
def test_live_link_and_decoder(tmp_path, tickets):
    compiler, header = shutil.which("g++"), Path("/usr/include/cjson/cJSON.h")
    if compiler is None or not header.is_file():
        pytest.skip("g++ and system libcjson-dev required")
    (tmp_path / "freertos").mkdir()
    (tmp_path / "freertos/queue.h").write_text("#pragma once\nusing QueueHandle_t = void*;\n")
    (tmp_path / "esp_event.h").write_text(
        "#pragma once\nusing esp_event_base_t = const char*;\n"
        "using esp_event_handler_instance_t = void*;\n"
    )
    (tmp_path / "esp_netif.h").write_text("#pragma once\nstruct esp_netif_t;\n")
    folders = [tmp_path, header.parent, ROOT / "core", ROOT / "esp_app/main"] + [
        ROOT / "tests" / name
        for name in ("realtime_transport_doubles", "http_transport_doubles", "codec_io_doubles")
    ]
    binary = tmp_path / "live_link"
    built = subprocess.run(
        [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        + ["-Wno-missing-field-initializers"]
        + ["-DCONFIG_ESP_TLS_CLIENT_SESSION_TICKETS=1"] * tickets
        + [part for folder in folders for part in ("-I", str(folder))]
        + [
            str(ROOT / "esp_app/main" / name)
            for name in ("k151_live_link.cpp", "k151_voice_decode.cpp")
        ]
        + [str(ROOT / "tests/live_link_test.cpp"), "-lcjson", "-o", str(binary)],
        capture_output=True,
        text=True,
        timeout=180,
    )
    assert built.returncode == 0, built.stderr
    run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
    assert run.returncode == 0, run.stderr
    assert json.loads(run.stdout)["setup"]["generationConfig"]["responseModalities"] == ["AUDIO"]
