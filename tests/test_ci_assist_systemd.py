"""Exercise target-stop observation without starting any real systemd unit."""

import importlib.util
from pathlib import Path
from types import SimpleNamespace

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "ci_assist_systemd.py"
SPEC = importlib.util.spec_from_file_location("ci_assist_systemd", SCRIPT)
smoke = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(smoke)

TARGET = "assist-test.target"
WORKERS = ("assist-test@voice.service", "assist-test@conversation.service")


def worker_state(active="inactive", sub="dead", main=0, control=0, load="loaded"):
    return (
        f"MainPID={main}\nControlPID={control}\nLoadState={load}\n"
        f"ActiveState={active}\nSubState={sub}"
    )


def fake_clock(monkeypatch):
    elapsed = 0.0

    def sleep(seconds):
        nonlocal elapsed
        elapsed += seconds

    monkeypatch.setattr(smoke, "time", SimpleNamespace(monotonic=lambda: elapsed, sleep=sleep))
    return lambda: elapsed


def test_target_job_can_finish_before_worker_stop_jobs(monkeypatch):
    elapsed = fake_clock(monkeypatch)
    calls = []

    def systemctl(*args, check=True):
        calls.append(args)
        assert check
        if args == ("stop", TARGET):
            return ""
        assert args[0] == "show" and args[-1] in WORKERS
        if args[-1] == WORKERS[0] and elapsed() == 0:
            return worker_state("deactivating", "stop-sigterm", main=421)
        return worker_state()

    monkeypatch.setattr(smoke, "systemctl", systemctl)
    smoke.stop_target_and_wait_for_workers(TARGET, WORKERS)

    assert elapsed() == pytest.approx(0.2)
    assert [call for call in calls if call[0] == "stop"] == [("stop", TARGET)]
    assert {call[-1] for call in calls if call[0] == "show"} == set(WORKERS)


@pytest.mark.parametrize(
    "output",
    [
        worker_state("active", "running", main=421),
        worker_state(main=421),
        worker_state(control=422),
        worker_state("failed", "failed"),
        worker_state(load="not-found"),
        "ActiveState=inactive",
    ],
)
def test_stop_rejects_incomplete_or_unsafe_worker_state(monkeypatch, output):
    elapsed = fake_clock(monkeypatch)

    def systemctl(*args, check=True):
        assert check
        if args == ("stop", TARGET):
            return ""
        assert args[0] == "show"
        return worker_state() if args[-1] == WORKERS[0] else output

    monkeypatch.setattr(smoke, "systemctl", systemctl)
    with pytest.raises(AssertionError, match="both Assist workers"):
        smoke.stop_target_and_wait_for_workers(TARGET, WORKERS)
    assert elapsed() <= 25.2
