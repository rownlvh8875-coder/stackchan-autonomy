"""A keep-installed operation never reaches factory recovery by itself."""

import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import continuous_operator  # noqa: E402
from continuous_operator import (  # noqa: E402
    _install,
    _restore,
    _setup,  # noqa: E402
)
from paid_trial_sequence import TrialStep  # noqa: E402


@pytest.mark.parametrize(
    "failed", [None, TrialStep.PREFLIGHT, TrialStep.WRITE_APP, TrialStep.VERIFY_APP]
)
def test_install_only_never_writes_factory_ranges(failed):
    steps = []

    def perform(step):
        steps.append(step)
        return step is not failed

    assert _install(perform, lambda: steps.append(TrialStep.CLAIM_ONCE)) is (failed is None)
    expected = [
        TrialStep.PREFLIGHT,
        TrialStep.CLAIM_ONCE,
        TrialStep.WRITE_APP,
        TrialStep.VERIFY_APP,
    ]
    assert steps == (expected if failed is None else expected[: expected.index(failed) + 1])


def test_requested_restore_verifies_each_range_before_reboot():
    steps = []

    def perform(step):
        steps.append(step)
        return True

    assert _restore(perform)
    assert steps == [
        TrialStep.REBIND_FOR_RESTORE,
        TrialStep.WRITE_ORIGINAL_OTA1,
        TrialStep.VERIFY_ORIGINAL_OTA1,
        TrialStep.WRITE_PRETRIAL_NVS,
        TrialStep.VERIFY_PRETRIAL_NVS,
        TrialStep.VERIFY_FACTORY_METADATA,
        TrialStep.REQUEST_FACTORY_BOOT,
    ]


def test_setup_retry_reboots_the_installed_image_and_reopens_setup(tmp_path, monkeypatch):
    calls = []
    results = iter([1, 0])

    def launch(command, **kwargs):
        assert "--continuous" in command and "--write" not in command
        calls.append("pair")
        return SimpleNamespace(returncode=next(results))

    def reboot():
        calls.append("reboot")
        return True

    monkeypatch.setattr("continuous_operator.subprocess.run", launch)
    monkeypatch.setattr("builtins.input", lambda _: "r")
    args = SimpleNamespace(
        review_dir=tmp_path, port="mock", reuse_openai_env=None, reuse_connected_wifi=False
    )
    assert _setup(args, SimpleNamespace(speech_model="gpt-realtime-2.1-mini"), lambda: True, reboot)
    assert calls == ["pair", "reboot", "pair"]


SECRET, KEY = "synthetic pass", "synthetic-test-key-0001"
CONSENT = {
    "store_settings_unencrypted": True,
    "turns_per_minute": 6,
    "follow_up_listening": True,
    "continuous_paid_voice": True,
}
FILES = SimpleNamespace(
    board_reference=b"K151 board reference\nMAC: 02:00:00:00:00:01\n",
    speech_model="gpt-realtime-2.1-mini",
)


def _args(tmp_path, wifi=lambda: ("집".encode(), SECRET)):
    env = tmp_path / ".env"
    env.write_text(f"OPENAI_API_KEY={KEY}\n", encoding="utf-8")
    return SimpleNamespace(reuse_openai_env=env, wifi=wifi, live_model=None)


def test_installed_settings_need_their_own_approval(tmp_path):
    pytest.importorskip("dotenv")
    sector = continuous_operator._settings(_args(tmp_path), FILES, CONSENT)
    assert len(sector) == 4096 and sector[5] == 3 and sector[7] == 6 and SECRET.encode() in sector
    assert (
        continuous_operator._settings(
            _args(tmp_path), FILES, CONSENT | {"continuous_paid_voice": False}
        )[5]
        == 2
    )
    for change in (
        {"store_settings_unencrypted": False},
        {"store_settings_unencrypted": 1},
        {"turns_per_minute": None},
        {"turns_per_minute": 7},
        {"follow_up_listening": None},
    ):
        with pytest.raises(ValueError) as caught:
            continuous_operator._settings(_args(tmp_path), FILES, CONSENT | change)
        assert SECRET not in str(caught.value) and KEY not in str(caught.value)
    with pytest.raises(ValueError):
        continuous_operator._settings(_args(tmp_path, wifi=lambda: None), FILES, CONSENT)


def test_free_google_service_uses_its_own_key_and_approval(tmp_path):
    pytest.importorskip("dotenv")
    args = _args(tmp_path)
    args.live_model = "gemini-4-live"
    google = "synthetic-google-key-01"
    agreed = CONSENT | {"google_free_tier_data_use": True}
    with pytest.raises(ValueError):  # No Google key yet. The other key is never used instead.
        continuous_operator._settings(args, FILES, agreed)
    with args.reuse_openai_env.open("a", encoding="utf-8") as env:
        env.write(f"GEMINI_API_KEY={google}\n")
    sector = continuous_operator._settings(args, FILES, agreed)
    assert sector[6] == 2 and google.encode() in sector and KEY.encode() not in sector
    for refused in (CONSENT, CONSENT | {"google_free_tier_data_use": "yes"}):
        with pytest.raises(ValueError):
            continuous_operator._settings(args, FILES, refused)


def test_settings_write_touches_only_the_last_slot_sector(capsys):
    calls = []
    adapter = SimpleNamespace(
        chip=object(),
        _write=lambda at, data: (print(data), calls.append(("write", at, data))),
        _verify=lambda at, data: calls.append(("verify", at, data)),
    )
    sector = b"\x01" * 4096
    continuous_operator.write_settings(adapter, sector)
    assert calls == [("write", 0x9FF000, sector), ("verify", 0x9FF000, sector)]
    assert capsys.readouterr().out == ""
    for bad in (SimpleNamespace(chip=None), adapter):
        with pytest.raises(ValueError):
            continuous_operator.write_settings(bad, sector if bad.chip is None else b"\x01")
    assert len(calls) == 2


def test_installed_settings_flag_needs_a_key_source(tmp_path):
    common = ["--review-dir", str(tmp_path), "--port", "COM9", "--installed-settings"]
    for argv in (["--install", *common], ["--restore", *common, "--reuse-openai-env", "x"]):
        with pytest.raises(SystemExit):
            continuous_operator.main(argv)
