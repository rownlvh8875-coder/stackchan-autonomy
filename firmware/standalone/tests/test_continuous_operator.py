"""A keep-installed operation never reaches factory recovery by itself."""

import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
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
