"""Validate local setup sources with synthetic secret values."""

import sys
from pathlib import Path

import pytest

pytest.importorskip("cryptography")
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

from scps_saved_setup import load_openai_key, parse_wlan_key  # noqa: E402


def test_only_selected_file_supplies_api_key(tmp_path, monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "synthetic-environment-key")
    path = tmp_path / ".env"
    assert load_openai_key(path) is None
    path.write_text('OPENAI_API_KEY="synthetic-configured-key"\nANOTHER_KEY=unused\n')
    assert load_openai_key(path) == "synthetic-configured-key"
    path.write_text('OPENAI_API_KEY=""\n')
    assert load_openai_key(path) is None


@pytest.mark.parametrize(
    ("authentication", "protected", "key", "expected"),
    [
        ("WPA2PSK", "false", "synthetic-password", (b"test", "synthetic-password")),
        ("WPA2PSK", "true", "synthetic-encrypted", None),
        ("WPA2PSK", "", "synthetic-password", None),
        ("WPA2PSK", "false", "short", None),
        ("WPA2", "false", "synthetic-password", None),
    ],
)
def test_only_usable_personal_profile_supplies_wifi(authentication, protected, key, expected):
    profile = (
        '<WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1">'
        "<MSM><security><authEncryption>"
        f"<authentication>{authentication}</authentication><useOneX>false</useOneX>"
        "</authEncryption><sharedKey>"
        f"<protected>{protected}</protected><keyMaterial>{key}</keyMaterial>"
        "</sharedKey></security></MSM></WLANProfile>"
    )
    assert parse_wlan_key(b"test", profile) == expected


def test_nearby_network_choice_uses_only_24ghz():
    import ctypes

    import scps_saved_setup

    assert ctypes.sizeof(scps_saved_setup._Bss) == 360  # WLAN_BSS_ENTRY on x64
    assert scps_saved_setup._Bss.frequency_khz.offset == 92
    found = [
        (b"home", 5_745_000, -30),
        (b"home", 2_437_000, -70),
        (b"near", 2_412_000, -40),
        (b"near", 2_462_000, -60),
        (b"five", 5_180_000, -20),
        (b"", 2_412_000, -10),
    ]
    assert scps_saved_setup.rank_24ghz(found, b"home") == [b"home", b"near"]
    assert scps_saved_setup.rank_24ghz(found, b"five") == [b"near", b"home"]
    assert scps_saved_setup.rank_24ghz([], None) == []
