"""No USB; simulated serial input exercises the one-START protocol."""

import json
import sys
from collections import deque
from pathlib import Path
from types import SimpleNamespace

import pytest


@pytest.fixture
def receiver(monkeypatch):
    monkeypatch.syspath_prepend(str(Path(__file__).resolve().parents[1] / "tools"))
    import collect_mic_wake_trial

    return collect_mic_wake_trial


def test_speaker_prepare_cue_precedes_any_port_open(receiver, monkeypatch, tmp_path, capsys):
    monkeypatch.setattr(sys, "argv", ["collector", "--review-dir", str(tmp_path), "--speaker"])
    monkeypatch.setattr(receiver, "verified_port", lambda *args, **kwargs: ("COM3", "a" * 64))

    def open_simulated(*args):
        assert capsys.readouterr().out.splitlines() == ["SPEAKER_PREPARE"]
        raise OSError("synthetic failure before any device communication")

    monkeypatch.setattr(receiver, "open_port", open_simulated)
    assert receiver.main() == 1
    assert not (tmp_path / "mic-receive-intent.json").exists()


@pytest.mark.parametrize(
    ("outcome", "expected_exit"), [("dma_and_mute_observed", 0), ("cleanup_failed", 1)]
)
def test_speaker_exit_requires_successful_playback_and_mute(
    receiver, monkeypatch, tmp_path, outcome, expected_exit
):
    monkeypatch.setattr(sys, "argv", ["collector", "--review-dir", str(tmp_path), "--speaker"])
    monkeypatch.setattr(receiver, "verified_port", lambda *args, **kwargs: ("COM3", "a" * 64))
    monkeypatch.setattr(receiver, "open_port", lambda *args: SimpleNamespace(close=lambda: None))
    report = {
        "speaker_probe": receiver.SPEAKER_PROTOCOL,
        "result": outcome,
        "operating_admission": False,
    }
    monkeypatch.setattr(receiver, "receive_once", lambda *args, **kwargs: report)
    assert receiver.main() == expected_exit
    assert json.loads((tmp_path / "speaker-result.json").read_bytes()) == report


WAIT = {"mic_trial": "WAIT_LOCAL_START", "nonce": "1234ABCD", "wait_ms": 60000}
LISTEN = {"mic_trial": "LISTEN_NOW", "operating_admission": False}
HOLD = {"mic_trial": "HOLD_UNTIL_RESET", "operating_admission": False}
REPORT = {
    "mic_wake_trial": "MIC_WAKE_TRIAL_V1",
    "result": "detected",
    "operating_admission": False,
    "frames_read": 10,
    "all_zero_frames": 2,
    "full_scale_samples": 0,
}


QUESTION_WAIT = {**WAIT, "mic_trial": "WAIT_QUESTION_LOCAL_START"}
QUESTION_CUE = {"mic_trial": "QUESTION_NOW", "operating_admission": False}
WAKE_V2 = {
    **REPORT,
    "mic_wake_trial": "MIC_WAKE_TRIAL_V2",
    "stage": "complete",
    "codec_cleanup_unverified": False,
}
QUESTION = {
    "mic_question_trial": "MIC_QUESTION_TRIAL_V1",
    "result": "endpoint",
    "codec_cleanup_unverified": False,
    "operating_admission": False,
}


class FakeSerial:
    def __init__(self, records):
        self.input = deque(
            item if isinstance(item, bytes) else json.dumps(item).encode("ascii") + b"\n"
            for item in records
        )
        self.writes = []

    def read_until(self, expected, size):
        assert expected == b"\n" and size == 512
        return self.input.popleft()

    def write(self, value):
        self.writes.append(value)
        return len(value)


def test_single_start_and_only_allowlisted_report(receiver):
    port = FakeSerial([{"token": "discarded"}, WAIT, LISTEN, REPORT, HOLD])
    prompts = []
    assert receiver.receive_once(port, lambda: prompts.append(True)) == REPORT
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    assert prompts == [True]


def test_pre_listen_fault_with_stage_survives_collection(receiver):
    fault = {
        "mic_wake_trial": "MIC_WAKE_TRIAL_V2",
        "result": "fault",
        "operating_admission": False,
        "stage": "board_power",
        "codec_cleanup_unverified": False,
    }
    port = FakeSerial([WAIT, fault, HOLD])
    assert receiver.receive_once(port, lambda: pytest.fail("Unexpected listen prompt")) == fault


def test_lost_challenge_request_and_duplicate_reply_still_send_one_start(receiver):
    port = FakeSerial([WAIT, WAIT, LISTEN, REPORT, HOLD])
    port.input.appendleft(b"")
    now = 0.0
    original = port.read_until

    def read_until(expected, size):
        nonlocal now
        now += 0.6
        return original(expected, size)

    port.read_until = read_until
    assert receiver.receive_once(port, lambda: None, clock=lambda: now) == REPORT
    assert port.writes == [b"HELLO\n", b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize(
    "records,start_sent",
    [
        ([REPORT], False),
        ([{**WAIT, "nonce": "00000000"}], False),
        ([WAIT, WAIT], True),
        ([WAIT, REPORT], True),
        ([WAIT, LISTEN, {**REPORT, "raw_pcm": "discarded"}], True),
        ([WAIT, LISTEN, HOLD], True),
    ],
)
def test_protocol_error_cannot_repeat_start_or_return_audio(receiver, records, start_sent):
    port = FakeSerial(records)
    with pytest.raises(ValueError):
        receiver.receive_once(port, lambda: None)
    assert port.writes == [b"HELLO\n"] + ([b"START 1234ABCD\n", b"STOP\n"] if start_sent else [])


def test_collect_question_without_audio(receiver):
    port = FakeSerial([QUESTION_WAIT, LISTEN, QUESTION_CUE, WAKE_V2, QUESTION, HOLD])
    prompts = []
    report = receiver.receive_once(
        port, lambda: prompts.append("wake"), announce_question=lambda: prompts.append("question")
    )
    assert report == {"wake": WAKE_V2, "question": QUESTION}
    assert prompts == ["wake", "question"]
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize(
    ("result", "cleanup"), [("quiet_timeout", False), ("read_failed", False), ("read_failed", True)]
)
def test_collect_question_outcome_without_prompt(receiver, result, cleanup):
    outcome = {**QUESTION, "result": result, "codec_cleanup_unverified": cleanup}
    port = FakeSerial([QUESTION_WAIT, LISTEN, WAKE_V2, outcome, HOLD])
    report = receiver.receive_once(
        port, lambda: None, announce_question=lambda: pytest.fail("Question cue before quiet")
    )
    assert report == {"wake": WAKE_V2, "question": outcome}
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize(
    "records",
    [
        [LISTEN, WAKE_V2, QUESTION],
        [LISTEN, QUESTION_CUE, WAKE_V2, {**QUESTION, "result": "quiet_timeout"}],
        [
            LISTEN,
            WAKE_V2,
            {**QUESTION, "result": "quiet_timeout", "codec_cleanup_unverified": True},
        ],
        [LISTEN, QUESTION_CUE, WAKE_V2, {**QUESTION, "pcm": [42]}],
        [LISTEN, QUESTION_CUE, WAKE_V2, {**QUESTION, "codec_cleanup_unverified": True}],
        [LISTEN, QUESTION_CUE, WAKE_V2, {**QUESTION, "result": "not_run"}],
        [LISTEN, QUESTION_CUE, WAKE_V2, HOLD],
        [LISTEN, QUESTION_CUE, WAKE_V2, QUESTION, QUESTION],
        [LISTEN, QUESTION_CUE, QUESTION_CUE],
        [QUESTION_CUE],
    ],
)
def test_question_protocol_fails_closed(receiver, records):
    port = FakeSerial([QUESTION_WAIT, *records, HOLD])
    with pytest.raises(ValueError):
        receiver.receive_once(port, lambda: None, announce_question=lambda: None)
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n", b"STOP\n"]


@pytest.mark.parametrize("question", [False, True])
def test_other_trial_cannot_receive_start(receiver, question):
    port = FakeSerial([WAIT if question else QUESTION_WAIT])
    cue = (lambda: None) if question else None
    with pytest.raises(ValueError):
        receiver.receive_once(port, lambda: None, announce_question=cue)
    assert port.writes == [b"HELLO\n"]


CONTROL_WAIT = {**WAIT, "mic_trial": "WAIT_WAKE_ONLY_CONTROL"}
CONTROL_CUE = {**QUESTION_CUE, "mic_trial": "QUIET_OBSERVATION_NOW"}


@pytest.mark.parametrize("outcome", ["no_endpoint", "stopped", "endpoint"])
def test_collect_wake_only_control_result(receiver, outcome):
    result = {**QUESTION, "result": outcome}
    port = FakeSerial([CONTROL_WAIT, LISTEN, CONTROL_CUE, WAKE_V2, result, HOLD])
    prompts = []
    collected = receiver.receive_once(
        port,
        lambda: prompts.append("wake"),
        announce_question=lambda: prompts.append("wait"),
        wake_only_control=True,
    )
    assert collected == {"wake": WAKE_V2, "question": result}
    assert prompts == ["wake", "wait"]
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize("wake_only,marker", [(True, QUESTION_WAIT), (False, CONTROL_WAIT)])
def test_question_and_control_challenges_are_not_interchangeable(receiver, wake_only, marker):
    port = FakeSerial([marker])
    with pytest.raises(ValueError):
        receiver.receive_once(
            port, lambda: None, announce_question=lambda: None, wake_only_control=wake_only
        )
    assert port.writes == [b"HELLO\n"]


@pytest.mark.parametrize("wake_only", [False, True])
@pytest.mark.parametrize("version", [3, 4])
def test_collects_wake_deadline_before_question_phase(receiver, wake_only, version):
    fault = {
        "mic_wake_trial": "MIC_WAKE_TRIAL_V3",
        "result": "fault",
        "stage": "capture_clock",
        "clock_reason": "capture_window_exceeded",
        "codec_cleanup_unverified": False,
        "operating_admission": False,
    }
    if version == 4:
        fault.update(
            mic_wake_trial="MIC_WAKE_TRIAL_V4",
            deadline_progress={
                "frames_read": 486,
                "model_calls": 151,
                "last_model_result": "none",
                "last_poll_step": "mic_read",
            },
        )
    question = {**QUESTION, "result": "not_run"}
    wait = CONTROL_WAIT if wake_only else QUESTION_WAIT
    port = FakeSerial([wait, LISTEN, fault, question, HOLD])
    assert receiver.receive_once(
        port,
        lambda: None,
        announce_question=lambda: pytest.fail("Unexpected question-phase prompt"),
        wake_only_control=wake_only,
    ) == {"wake": fault, "question": question}
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


def test_control_rejects_positive_question_cue(receiver):
    port = FakeSerial([CONTROL_WAIT, LISTEN, QUESTION_CUE])
    with pytest.raises(ValueError):
        receiver.receive_once(
            port,
            lambda: None,
            announce_question=lambda: pytest.fail("Unexpected question prompt"),
            wake_only_control=True,
        )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n", b"STOP\n"]


def test_question_requires_its_own_verified_approval(receiver, tmp_path):
    digest = "a" * 64
    manifest = {"image_sha256": digest, "port": "COM3"}
    approval = {"approved": True, "image_sha256": digest, "scope": receiver.SCOPE}
    installed = {
        **manifest,
        "independent_verify_passed": True,
        "offset": 0x510000,
    }

    def write(name, record):
        (tmp_path / name).write_text(json.dumps(record), encoding="utf-8")

    write("review-manifest.json", manifest)
    write("approval.json", approval)
    write("install-verified.json", installed)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, question=True)

    manifest.update(
        kind="REVIEW_ONLY_MIC_QUESTION_TRIAL_V1",
        expected_protocol="MIC_QUESTION_TRIAL_V1",
        scope="ONE_MIC_QUESTION_TRIAL_AND_OTA1_RESTORE",
    )
    write("review-manifest.json", manifest)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, question=True)
    write("approval.json", {**approval, "scope": manifest["scope"]})
    assert receiver.verified_port(tmp_path, question=True) == ("COM3", digest)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, wake_only_control=True)

    manifest.update(
        kind="REVIEW_ONLY_WAKE_ONLY_CONTROL_V1",
        scope=receiver.WAKE_ONLY_CONTROL_SCOPE,
    )
    write("review-manifest.json", manifest)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, wake_only_control=True)
    write("approval.json", {**approval, "scope": receiver.WAKE_ONLY_CONTROL_SCOPE})
    assert receiver.verified_port(tmp_path, wake_only_control=True) == ("COM3", digest)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, question=True)


def test_open_waits_for_port_to_return_without_toggling_control_lines(receiver):
    class SerialModule:
        SerialException = OSError
        opened = 0

        class Serial:
            def __init__(self, **kwargs):
                assert kwargs["port"] is None

            def open(self):
                assert self.port == "COM3" and not self.dtr and not self.rts
                SerialModule.opened += 1
                if SerialModule.opened == 1:
                    raise OSError

            def close(self):
                assert SerialModule.opened == 1

    waits = []
    port = receiver.open_port(SerialModule, "COM3", clock=lambda: 0, wait=waits.append)
    assert port.port == "COM3" and SerialModule.opened == 2 and len(waits) == 1


ONLY_WAIT = {**WAIT, "mic_trial": "WAIT_QUESTION_ONLY_START"}
ONLY_CUE = {**QUESTION_CUE, "mic_trial": "QUESTION_ONLY_NOW"}
ONLY_REPORT = {**QUESTION, "mic_question_trial": "MIC_QUESTION_ONLY_TRIAL_V1"}


@pytest.mark.parametrize("outcome", ["endpoint", "no_endpoint", "stopped"])
def test_question_only_collects_no_wake_record(receiver, outcome):
    report = {**ONLY_REPORT, "result": outcome}
    port = FakeSerial([ONLY_WAIT, ONLY_CUE, report, HOLD])
    cues = []
    assert (
        receiver.receive_once(
            port,
            lambda: pytest.fail("Question-only trial has no wake cue"),
            announce_question=lambda: cues.append("question"),
            question_only=True,
        )
        == report
    )
    assert cues == ["question"]
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize(
    "tail",
    [
        [QUESTION_CUE, ONLY_REPORT],
        [ONLY_CUE, WAKE_V2, ONLY_REPORT],
        [ONLY_REPORT],
        [ONLY_CUE, {**ONLY_REPORT, "raw_pcm": [0]}],
        [ONLY_CUE, QUESTION],
        [ONLY_CUE, {**ONLY_REPORT, "result": "not_run"}],
    ],
)
def test_question_only_rejects_cross_mode_or_invalid_data(receiver, tail):
    port = FakeSerial([ONLY_WAIT, *tail, HOLD])
    with pytest.raises(ValueError):
        receiver.receive_once(
            port, lambda: None, announce_question=lambda: None, question_only=True
        )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n", b"STOP\n"]


def test_question_only_scope_is_separate(receiver, tmp_path):
    sha = "a" * 64
    manifest = {
        "port": "COM3",
        "image_sha256": sha,
        "kind": "REVIEW_ONLY_QUESTION_ONLY_TRIAL_V1",
        "scope": "ONE_QUESTION_ONLY_TRIAL_AND_OTA1_RESTORE",
        "expected_protocol": "MIC_QUESTION_ONLY_TRIAL_V1",
    }
    (tmp_path / "review-manifest.json").write_text(json.dumps(manifest))
    (tmp_path / "install-verified.json").write_text(
        json.dumps(
            {
                "port": "COM3",
                "offset": 0x510000,
                "independent_verify_passed": True,
                "image_sha256": sha,
            }
        )
    )
    approval = tmp_path / "approval.json"
    approval.write_text(
        json.dumps(
            {
                "approved": True,
                "image_sha256": sha,
                "scope": receiver.QUESTION_SCOPE,
            }
        )
    )
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, question_only=True)
    approval.write_text(
        json.dumps(
            {
                "approved": True,
                "image_sha256": sha,
                "scope": manifest["scope"],
            }
        )
    )
    assert receiver.verified_port(tmp_path, question_only=True) == ("COM3", sha)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, question=True)


SILENT_TX_WAIT = {**WAIT, "mic_trial": "WAIT_SILENT_TX_LOCAL_START"}
SPEAKER_WAIT = {**WAIT, "mic_trial": "WAIT_SPEAKER_LOCAL_START"}
SPEAKER_REPORT = {
    "speaker_probe": "K151_SPEAKER_V1",
    "result": "dma_and_mute_observed",
    "operating_admission": False,
}
SILENT_TX_REPORT = {
    "tx_dma_probe": "K151_SILENT_TX_V1",
    "result": "two_descriptors_observed",
    "operating_admission": False,
}


@pytest.mark.parametrize(
    "outcome", ["dma_and_mute_observed", "stopped", "mute_confirmation_failed"]
)
def test_speaker_report_and_hold_without_voice_cue(receiver, outcome):
    report = SPEAKER_REPORT | {"result": outcome}
    port = FakeSerial([SPEAKER_WAIT, report, HOLD])
    assert receiver.receive_once(port, lambda: pytest.fail("Voice cue"), speaker=True) == report
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize("bad", [LISTEN, SILENT_TX_REPORT, SPEAKER_REPORT | {"raw_pcm": [0]}])
def test_speaker_rejects_foreign_report_or_pcm(receiver, bad):
    port = FakeSerial([SPEAKER_WAIT, bad, HOLD])
    with pytest.raises(ValueError):
        receiver.receive_once(port, lambda: None, speaker=True)
    assert port.writes[-1] == b"STOP\n"


def test_speaker_startup_report_requires_its_own_challenge_and_fixed_stage(receiver):
    protocol = receiver.SPEAKER_STARTUP_PROTOCOL
    wait = SPEAKER_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": "amplifier_start_failed",
        "startup_stage": "wait_clock",
    }
    port = FakeSerial([wait, report, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == report
    )
    for outcome in ("cleanup_failed", "dma_and_mute_observed"):
        stage = "wait_clock" if outcome == "cleanup_failed" else "none"
        terminal = report | {"result": outcome, "startup_stage": stage}
        assert (
            receiver.validate_output_report(terminal, speaker=True, speaker_protocol=protocol)
            == terminal
        )
    wrong = FakeSerial([SPEAKER_WAIT, report, HOLD])
    with pytest.raises((ValueError, TimeoutError)):
        receiver.receive_once(wrong, lambda: None, speaker=True, speaker_protocol=protocol)
    assert all(not write.startswith(b"START ") for write in wrong.writes)
    for invalid in (
        report | {"startup_stage": "none"},
        report | {"startup_stage": "unknown"},
        report | {"startup_stage": [1]},
        report | {"result": "dma_and_mute_observed"},
        report | {"raw_pcm": [0]},
        {key: value for key, value in report.items() if key != "startup_stage"},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(invalid, speaker=True, speaker_protocol=protocol)


def test_speaker_clock_report_preserves_exit_and_last_accepted_sample(receiver):
    protocol = receiver.SPEAKER_CLOCK_PROTOCOL
    wait = SPEAKER_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": "amplifier_start_failed",
        "startup_stage": "wait_clock",
        "clock_wait_exit": "startup_deadline",
        "clock_wait_last": "reference_missing",
    }
    port = FakeSerial([wait, report, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == report
    )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    cleanup_fault = report | {"result": "cleanup_failed"}
    assert (
        receiver.validate_output_report(cleanup_fault, speaker=True, speaker_protocol=protocol)
        == cleanup_fault
    )
    for invalid in (
        report | {"clock_wait_exit": "none"},
        report | {"clock_wait_last": "none"},
        report | {"clock_wait_last": "0x1234"},
        report | {"clock_wait_exit": ["startup_deadline"]},
        report | {"startup_stage": "codec_open"},
        {key: value for key, value in report.items() if key != "clock_wait_last"},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(invalid, speaker=True, speaker_protocol=protocol)


def test_speaker_protection_report_preserves_only_named_flags_from_a_single_start(receiver):
    protocol = "K151_SPEAKER_V4"
    wait = SPEAKER_WAIT | {"mic_trial": "WAIT_SPEAKER_PROTECTION_LOCAL_START"}
    flags = {
        "ovp2": False,
        "undervoltage": True,
        "boost_overcurrent": False,
        "ovp": False,
        "amplifier_overcurrent": True,
        "overtemperature": False,
    }
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": "amplifier_start_failed",
        "startup_stage": "wait_clock",
        "clock_wait_exit": "protection_active",
        "clock_wait_last": "stable",
        "protection": flags,
    }
    port = FakeSerial([wait, report, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == report
    )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]

    clock_clear = dict.fromkeys(flags, False)
    for valid in (
        report | {"result": "cleanup_failed"},
        report
        | {"startup_stage": "wait_switching", "clock_wait_exit": "none", "clock_wait_last": "none"},
        report | {"clock_wait_exit": "startup_deadline", "protection": clock_clear},
    ):
        assert (
            receiver.validate_output_report(valid, speaker=True, speaker_protocol=protocol) == valid
        )

    for invalid in (
        report | {"protection": clock_clear},
        report | {"protection": flags | {"raw_sysst": 0x4019}},
        report | {"protection": flags | {"undervoltage": 1}},
        report | {"protection": None},
        report | {"clock_wait_exit": "status_read_failed"},
        report | {"clock_wait_last": "unobserved"},
        report
        | {"startup_stage": "codec_open", "clock_wait_exit": "none", "clock_wait_last": "none"},
        {key: value for key, value in report.items() if key != "protection"},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(invalid, speaker=True, speaker_protocol=protocol)

    for expected, challenge in (
        (receiver.SPEAKER_CLOCK_PROTOCOL, wait),
        (protocol, SPEAKER_WAIT | {"mic_trial": "WAIT_SPEAKER_CLOCK_LOCAL_START"}),
    ):
        port = FakeSerial([challenge])
        with pytest.raises(ValueError):
            receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=expected)
        assert port.writes == [b"HELLO\n"]


@pytest.mark.parametrize(
    "protocol,standby_uvls,reset_uvls",
    [
        ("K151_SPEAKER_V5", None, None),
        ("K151_SPEAKER_V6", False, None),
        ("K151_SPEAKER_V6", True, None),
        ("K151_SPEAKER_V7", False, [True, False, False]),
        ("K151_SPEAKER_V7", True, [False, True, True]),
        ("K151_SPEAKER_V7", True, [None, False, True]),
    ],
)
def test_speaker_vdd_requires_accepted_uvls_and_rejects_raw_data(
    receiver, protocol, standby_uvls, reset_uvls
):
    wait = SPEAKER_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    protection = {
        "ovp2": False,
        "undervoltage": True,
        "boost_overcurrent": False,
        "ovp": False,
        "amplifier_overcurrent": False,
        "overtemperature": False,
    }
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": "amplifier_start_failed",
        "startup_stage": "wait_clock",
        "clock_wait_exit": "protection_active",
        "clock_wait_last": "stable",
        "protection": protection,
        "uvls_after_clock_us": 1200,
        "vdd_after_uvls_us": 700,
        "startup_vdd": "sampled",
        "startup_vdd_mv": 2497,
    }
    if standby_uvls is not None:
        report["standby_uvls"] = standby_uvls
    if reset_uvls is not None:
        report["reset_uvls"] = reset_uvls
    wire = json.dumps(report, separators=(",", ":")).encode("ascii") + b"\n"
    assert len(wire) <= receiver.WIRE_LIMIT
    port = FakeSerial([wait, wire, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == report
    )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    for invalid in (
        report | {"uvls_after_clock_us": 100_000},
        report | {"uvls_after_clock_us": True},
        report | {"uvls_after_clock_us": -1},
        report | {"vdd_after_uvls_us": -1},
        report | {"vdd_after_uvls_us": 99_000},
        report | {"startup_vdd_mv": 0},
        report | {"startup_vdd": "read_failed"},
        report | {"protection": protection | {"amplifier_overcurrent": True}},
        report | {"raw_vdd": 0x01A8},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(invalid, speaker=True, speaker_protocol=protocol)
    skipped = report | {
        "protection": protection | {"amplifier_overcurrent": True},
        "startup_vdd": "skipped",
        "vdd_after_uvls_us": -1,
        "startup_vdd_mv": 0,
    }
    assert (
        receiver.validate_output_report(skipped, speaker=True, speaker_protocol=protocol) == skipped
    )
    if standby_uvls is not None:
        for invalid_baseline in (None, 0, "false"):
            with pytest.raises(ValueError):
                receiver.validate_output_report(
                    report | {"standby_uvls": invalid_baseline},
                    speaker=True,
                    speaker_protocol=protocol,
                )
        failed_readback = {
            **report,
            "startup_stage": "i2s_enable",
            "clock_wait_exit": "none",
            "clock_wait_last": "none",
            "protection": protection | {"undervoltage": False},
            "uvls_after_clock_us": -1,
            "vdd_after_uvls_us": -1,
            "startup_vdd": "not_requested",
            "startup_vdd_mv": 0,
            "standby_uvls": None,
        }
        if reset_uvls is not None:
            failed_readback["reset_uvls"] = [None, None, None]
        assert (
            receiver.validate_output_report(
                failed_readback, speaker=True, speaker_protocol=protocol
            )
            == failed_readback
        )
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                failed_readback | {"standby_uvls": False}, speaker=True, speaker_protocol=protocol
            )
        if reset_uvls is not None:
            for invalid_reset in (None, [False, False], [0, True, True], [False, None, False]):
                with pytest.raises(ValueError):
                    receiver.validate_output_report(
                        report | {"reset_uvls": invalid_reset},
                        speaker=True,
                        speaker_protocol=protocol,
                    )
            with pytest.raises(ValueError):
                receiver.validate_output_report(
                    failed_readback | {"reset_uvls": reset_uvls},
                    speaker=True,
                    speaker_protocol=protocol,
                )


@pytest.mark.parametrize("followup", [(True, 570), (False, 570), (None, -1)])
def test_speaker_vdd_followup_preserves_the_first_protection(receiver, followup):
    protocol = "K151_SPEAKER_V8"
    wait = SPEAKER_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    protection = dict.fromkeys(receiver.SPEAKER_PROTECTION_FLAGS, False)
    protection["undervoltage"] = True
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": "amplifier_start_failed",
        "startup_stage": "wait_clock",
        "clock_wait_exit": "protection_active",
        "clock_wait_last": "internal_unstable",
        "protection": protection,
        "standby_uvls": True,
        "reset_uvls": [True, True, True],
        "vdd": [60_000, 10_000, "sampled", 4370, *followup],
    }
    wire = json.dumps(report, separators=(",", ":")).encode("ascii") + b"\n"
    assert len(wire) < receiver.WIRE_LIMIT
    port = FakeSerial([wait, wire, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == report
    )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    for invalid in (
        [60_000, 10_000, "sampled", 4370],
        [60_000, 10_000, "sampled", 4370, None, 0],
        [60_000, 10_000, "sampled", 4370, 0, 570],
        [60_000, 10_000, "sampled", 4370, False, True],
        [60_000, 10_000, "sampled", 4370, False, 30_000],
        [60_000, 10_000, "read_failed", 0, False, 570],
        [60_000, -1, "skipped", 0, True, 570],
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"vdd": invalid}, speaker=True, speaker_protocol=protocol
            )
    no_fault = report | {
        "result": "dma_and_mute_observed",
        "startup_stage": "none",
        "clock_wait_exit": "none",
        "clock_wait_last": "none",
        "protection": protection | {"undervoltage": False},
        "standby_uvls": None,
        "reset_uvls": [None, None, None],
        "vdd": [-1, -1, "not_requested", 0, None, -1],
    }
    assert (
        receiver.validate_output_report(no_fault, speaker=True, speaker_protocol=protocol)
        == no_fault
    )


@pytest.mark.parametrize(
    "stage, settling",
    [
        ("none", [-1, -1]),
        ("none", [570, 2570]),
        ("wait_clock", [570, -1]),
        ("pre_amplifier_status", [570, -1]),
        ("pre_amplifier_status", [-1, -1]),
        ("wait_switching", [570, 2570]),
    ],
)
def test_speaker_settling_records_power_readiness_separately_from_protection(
    receiver, stage, settling
):
    protocol = "K151_SPEAKER_V9"
    wait = SPEAKER_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    active = stage != "none"
    wait_fault = stage == "wait_clock"
    protection = dict.fromkeys(receiver.SPEAKER_PROTECTION_FLAGS, False)
    protection["undervoltage"] = active
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": "amplifier_start_failed" if active else "dma_and_mute_observed",
        "startup_stage": stage,
        "clock_wait_exit": "protection_active" if wait_fault else "none",
        "clock_wait_last": "stable" if wait_fault else "none",
        "protection": protection,
        "standby_uvls": True if wait_fault else None,
        "reset_uvls": [True, True, True] if wait_fault else [None, None, None],
        "vdd": [2570, 579, "sampled", 4482, False, 560]
        if wait_fault
        else [-1, -1, "not_requested", 0, None, -1],
        "settling_uvls": settling,
    }
    wire = json.dumps(report, separators=(",", ":")).encode("ascii") + b"\n"
    assert len(wire) < receiver.WIRE_LIMIT
    port = FakeSerial([wait, wire, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == report
    )
    for invalid in ([2000, 2570], [570, 1999], [-1, 2570], [True, -1], [570]):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"settling_uvls": invalid}, speaker=True, speaker_protocol=protocol
            )
    if wait_fault or stage == "pre_amplifier_status":
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"settling_uvls": [570, 2570]}, speaker=True, speaker_protocol=protocol
            )
    if wait_fault:
        for early_vdd in (
            [300, -1, "skipped", 0, None, -1],
            [1200, 579, "sampled", 4482, False, 560],
        ):
            with pytest.raises(ValueError):
                receiver.validate_output_report(
                    report | {"vdd": early_vdd}, speaker=True, speaker_protocol=protocol
                )
        mixed_fault = report | {
            "protection": protection | {"amplifier_overcurrent": True},
            "vdd": [1200, -1, "skipped", 0, None, -1],
        }
        assert (
            receiver.validate_output_report(mixed_fault, speaker=True, speaker_protocol=protocol)
            == mixed_fault
        )


@pytest.mark.parametrize(
    ("version", "outcome", "end"),
    [
        (10, "cleanup_failed", [2, 9]),
        (10, "mute_confirmation_failed", [1, 3]),
        (10, "transfer_failed", [0, 0]),
        (10, "dma_and_mute_observed", [2, 0]),
        (11, "cleanup_failed", [1, 19]),
        (11, "mute_confirmation_failed", [1, 20]),
        (12, "cleanup_failed", [1, 21]),
        (12, "mute_confirmation_failed", [1, 22]),
        (12, "cleanup_failed", [1, 24]),
        (12, "stopped", [1, 21]),
        (13, "mute_confirmation_failed", [1, 25]),
        (13, "stopped", [1, 21]),
    ],
)
def test_speaker_cleanup_preserves_playback_progress(receiver, version, outcome, end):
    protocol = f"K151_SPEAKER_V{version}"
    report = SPEAKER_REPORT | {
        "speaker_probe": protocol,
        "result": outcome,
        "startup_stage": "none",
        "clock_wait_exit": "none",
        "clock_wait_last": "none",
        "protection": dict.fromkeys(receiver.SPEAKER_PROTECTION_FLAGS, False),
        "standby_uvls": None,
        "reset_uvls": [None, None, None],
        "vdd": [-1, -1, "not_requested", 0, None, -1],
        "settling_uvls": [-1, -1] if outcome == "stopped" else [558, 7847],
        "end": end,
    }
    wire = json.dumps(report, separators=(",", ":")).encode("ascii") + b"\n"
    assert len(wire) < receiver.WIRE_LIMIT
    challenge = {
        10: "WAIT_SPEAKER_CLEANUP_LOCAL_START",
        11: "WAIT_SPEAKER_STANDBY_CHECK_LOCAL_START",
        12: "WAIT_SPEAKER_MUTE_SETTLE_LOCAL_START",
        13: "WAIT_SPEAKER_AMP_OFF_LOCAL_START",
    }[version]
    wait = SPEAKER_WAIT | {"mic_trial": challenge}
    assert (
        receiver.receive_once(
            FakeSerial([wait, wire, HOLD]), lambda: None, speaker=True, speaker_protocol=protocol
        )
        == report
    )
    foreign = [2, 20] if version == 10 else [1, 25] if version == 12 else [1, 3]
    for invalid in ([3, 0], [True, 0], [2, 99], [0], foreign):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"end": invalid}, speaker=True, speaker_protocol=protocol
            )


def test_stopped_speaker_wire_report_requires_an_armed_window_and_strict_timing(receiver):
    protocol = "K151_SPEAKER_STOP_V1"
    window = {"mic_trial": "SPEAKER_STOP_ARMED", "operating_admission": False}
    challenge = SPEAKER_WAIT | {"mic_trial": "WAIT_SPEAKER_SCREEN_STOP_START"}
    report = {
        "speaker_probe": protocol,
        "result": "screen_stop_and_standby_observed",
        "sample_to_standby_us": 42350,
        "operating_admission": False,
    }
    wire = json.dumps(report, separators=(",", ":")).encode("ascii") + b"\n"
    cues = []
    port = FakeSerial([challenge, window, wire, HOLD])
    assert (
        receiver.receive_once(
            port, lambda: cues.append(True), speaker=True, speaker_protocol=protocol
        )
        == report
    )
    assert cues == [True]
    for invalid in (True, -1, None, 10_000_001):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"sample_to_standby_us": invalid}, speaker=True, speaker_protocol=protocol
            )
    with pytest.raises(ValueError, match="armed"):
        receiver.receive_once(
            FakeSerial([challenge, wire, HOLD]),
            lambda: None,
            speaker=True,
            speaker_protocol=protocol,
        )


def test_speaker_stop_progress_waits_for_first_pcm_before_prompting(receiver):
    protocol = "K151_SPEAKER_STOP_V2"
    start = SPEAKER_WAIT | {"mic_trial": "WAIT_SPEAKER_SCREEN_STOP_PROGRESS_START"}
    armed = {"mic_trial": "SPEAKER_STOP_ARMED", "operating_admission": False}
    playing = armed | {"mic_trial": "SPEAKER_STOP_PLAYING"}
    report = {
        "speaker_probe": protocol,
        "result": "completed_no_stop",
        "pcm_blocks": 250,
        "dma_complete": True,
        "standby_confirmed": True,
        "sample_to_standby_us": None,
        "operating_admission": False,
    }
    cues = []
    for records, expected in (
        ([start, armed, playing, report, HOLD], [True]),
        ([start, armed, report, playing, HOLD], []),
    ):
        cues.clear()
        assert (
            receiver.receive_once(
                FakeSerial(records),
                lambda: cues.append(True),
                speaker=True,
                speaker_protocol=protocol,
            )
            == report
        )
        assert cues == expected
    for invalid in (
        report | {"pcm_blocks": 249},
        report | {"dma_complete": False},
        report | {"standby_confirmed": False},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(invalid, speaker=True, speaker_protocol=protocol)


def test_stop_fallback_evidence_preserves_the_cleanup_failure(receiver):
    protocol = "K151_SPEAKER_STOP_V3"
    details = {
        "screen_stop_sampled": True,
        "pcm_write_rejected": False,
        "cleanup_stage": 20,
        "reset_latch_verified": True,
        "tx_idle_observed": True,
        "sample_to_reset_idle_us": 5_000,
    }
    report = {
        "speaker_probe": protocol,
        "result": "cleanup_failed",
        "pcm_blocks": 132,
        "dma_complete": False,
        "standby_confirmed": False,
        "sample_to_standby_us": None,
        "operating_admission": False,
        "stop_diagnostic": details,
    }
    assert (
        receiver.validate_output_report(report, speaker=True, speaker_protocol=protocol) == report
    )
    for invalid in (
        {"screen_stop_sampled": False},
        {"pcm_write_rejected": True},
        {"cleanup_stage": 0},
        {"reset_latch_verified": False},
        {"tx_idle_observed": False},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"stop_diagnostic": details | invalid},
                speaker=True,
                speaker_protocol=protocol,
            )


AUTO_STOP_WAIT = WAIT | {"mic_trial": "WAIT_SPEAKER_SCREEN_STOP_SHUTDOWN_START"}
AUTO_STOP_ARMED = HOLD | {"mic_trial": "SPEAKER_STOP_ARMED"}
AUTO_STOP_PLAYING = HOLD | {"mic_trial": "SPEAKER_STOP_PLAYING"}
AUTO_STOP_REPORT = {
    "speaker_probe": "K151_SPEAKER_STOP_V3",
    "result": "host_stopped",
    "pcm_blocks": 3,
    "dma_complete": False,
    "standby_confirmed": True,
    "sample_to_standby_us": None,
    "operating_admission": False,
    "stop_diagnostic": {
        "screen_stop_sampled": False,
        "pcm_write_rejected": False,
        "cleanup_stage": 0,
        "reset_latch_verified": False,
        "tx_idle_observed": True,
        "sample_to_reset_idle_us": None,
    },
}


@pytest.mark.parametrize(
    ("result", "stage", "armed"),
    [
        ("preparation_failed", "panel_start", False),
        ("preparation_failed", "i2s_duplex_clock", False),
        ("preparation_failed", "es7210_create", False),
        ("reference_setup_failed", "es7210_slot_readback", True),
        ("reference_setup_failed", "es7210_gain_readback", True),
        ("reference_setup_failed", "es7210_adc_1x_precheck", True),
        ("reference_setup_failed", "es7210_adc_1x_write", True),
        ("reference_setup_failed", "es7210_adc_1x_readback", True),
        ("cleanup_failed", "i2s_rx_callback", False),
    ],
)
def test_aec_preparation_failure_reports_the_stage_without_a_playback_cue(
    receiver, result, stage, armed
):
    protocol = receiver.AEC_STOP_PROTOCOL
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    report = {
        "aec_stop_trial": protocol,
        "result": result,
        "sample_rate_hz": 24_000,
        "pcm_blocks": 0,
        "standby_confirmed": False,
        "operating_admission": False,
        "reference_timing": None,
        "failure_stage": stage,
    }
    records = [challenge, *([AUTO_STOP_ARMED] if armed else []), report, HOLD]
    assert (
        receiver.receive_once(
            FakeSerial(records), lambda: None, speaker=True, speaker_protocol=protocol
        )
        == report
    )
    for corrupt in ({"failure_stage": "untrusted_register_dump"}, {"pcm_blocks": 1}):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | corrupt, speaker=True, speaker_protocol=protocol
            )
    if result == "preparation_failed":
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"failure_stage": None}, speaker=True, speaker_protocol=protocol
            )
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"failure_stage": "es7210_slot_readback"},
                speaker=True,
                speaker_protocol=protocol,
            )
    # Old reports remain readable with the same wire protocol.
    del report["failure_stage"]
    assert (
        receiver.validate_output_report(report, speaker=True, speaker_protocol=protocol) == report
    )


@pytest.mark.parametrize(
    ("reason", "sampled"),
    [
        ("tx_write", True),
        ("rx_timeline", False),
        ("reference_tone_missing", True),
        ("stop_not_sampled", False),
        ("reference_quiet_unverified", True),
    ],
)
def test_aec_reports_reference_failure_at_the_correct_stage(receiver, reason, sampled):
    protocol = receiver.AEC_STOP_PROTOCOL
    record = {
        "aec_stop_trial": protocol,
        "result": "reference_unverified",
        "sample_rate_hz": 24_000,
        "pcm_blocks": 67,
        "standby_confirmed": True,
        "operating_admission": False,
        "failure_stage": None,
        "reference_timing": None,
        "screen_stop_sampled": sampled,
        "reference_failure": reason,
    }
    assert (
        receiver.validate_output_report(record, speaker=True, speaker_protocol=protocol) == record
    )
    for corrupt in (
        {"reference_failure": None},
        {"reference_failure": "raw_dump"},
        {"screen_stop_sampled": 1},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                record | corrupt, speaker=True, speaker_protocol=protocol
            )
    with pytest.raises(ValueError):
        receiver.validate_output_report(
            record | {"result": "ended_without_screen_stop"},
            speaker=True,
            speaker_protocol=protocol,
        )
    if reason == "reference_tone_missing":
        with pytest.raises(ValueError, match="requires a STOP sample"):
            receiver.validate_output_report(
                record | {"screen_stop_sampled": False}, speaker=True, speaker_protocol=protocol
            )
    del record["reference_failure"]
    with pytest.raises(ValueError, match="Incomplete AEC reference diagnostics"):
        receiver.validate_output_report(record, speaker=True, speaker_protocol=protocol)
    del record["screen_stop_sampled"]
    assert (
        receiver.validate_output_report(record, speaker=True, speaker_protocol=protocol) == record
    )


@pytest.fixture
def aec_levels_report(receiver):
    return {
        "aec_stop_trial": receiver.AEC_STOP_PROTOCOL,
        "result": "ended_without_screen_stop",
        "sample_rate_hz": 24_000,
        "pcm_blocks": 250,
        "standby_confirmed": True,
        "operating_admission": False,
        "failure_stage": None,
        "reference_timing": None,
        "screen_stop_sampled": False,
        "reference_failure": None,
        "reference_levels": {
            "playback_windows": 2490,
            "baseline_energy_max": 216,
            "playback_energy_max": 8000,
            "tone_energy_max": 7500,
            "energy_windows": 0,
            "coherent_windows": 2250,
            "longest_tone_run": 0,
        },
    }


def test_aec_levels_report_keeps_counts_without_accepting_pcm(receiver, aec_levels_report):
    report = aec_levels_report
    options = {"speaker": True, "speaker_protocol": receiver.AEC_STOP_PROTOCOL}
    assert receiver.validate_output_report(report, **options) == report
    assert receiver._aec_levels_passed(report)
    for invalid in (
        {"raw_pcm": [1, 2]},
        {"coherent_windows": 2491},
        {"longest_tone_run": 1},
        {"tone_energy_max": 8001},
        {"playback_energy_max": 13824},
        {"baseline_energy_max": False},
    ):
        with pytest.raises(ValueError):
            receiver.validate_output_report(
                report | {"reference_levels": report["reference_levels"] | invalid}, **options
            )
    assert not receiver._aec_levels_passed(report | {"screen_stop_sampled": True})
    assert not receiver._aec_levels_passed(report | {"reference_levels": None})
    largest = report | {
        "result": "reference_unverified",
        "screen_stop_sampled": True,
        "reference_failure": "post_stop_window_incomplete",
        "reference_levels": {
            "playback_windows": 2970,
            "baseline_energy_max": 24 * 32768**2,
            "playback_energy_max": 24 * 32768**2,
            "tone_energy_max": 24 * 32768**2,
            "energy_windows": 0,
            "coherent_windows": 2970,
            "longest_tone_run": 0,
        },
    }
    assert receiver.validate_output_report(largest, **options) == largest
    line = json.dumps(largest, separators=(",", ":")).encode("ascii") + b"\n"
    assert len(line) <= receiver.WIRE_LIMIT


@pytest.mark.parametrize(
    "mode",
    [
        "legacy",
        "new_evidence",
        "missing_evidence",
        "spectrum_evidence",
        "missing_spectrum",
        "residual_evidence",
        "missing_residual",
        "gain_readback",
        "missing_gain",
        "adc_clock_1x",
        "stale_adc_clock",
    ],
)
def test_aec_levels_requires_distinct_approval_and_never_prompts_for_touch(
    receiver, aec_levels_report, monkeypatch, tmp_path, capsys, mode
):
    protocol = receiver.AEC_STOP_PROTOCOL
    selection = {"speaker": True, "speaker_protocol": protocol}
    scope = {
        "review_id": tmp_path.name,
        "image_sha256": "a" * 64,
        "scope": receiver.AEC_LEVELS_SCOPE,
        "operator_mode": receiver.AEC_LEVELS_MODE,
    }
    manifest = scope | {
        "kind": receiver.AEC_LEVELS_KIND,
        "expected_protocol": protocol,
        "port": "COM3",
    }
    installed = scope | {"offset": 0x510000, "port": "COM3", "independent_verify_passed": True}
    for name, data in (
        ("review-manifest", manifest),
        ("approval", scope | {"approved": True}),
        ("install-verified", installed),
    ):
        (tmp_path / f"{name}.json").write_text(json.dumps(data))
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, **selection)
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, **selection, aec_levels=True, auto_stop=True)

    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    records = [challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING]
    expected = aec_levels_report
    if mode not in {"legacy", "missing_evidence"}:
        evidence = {
            "adc_clock": [0x81, 0x20] if mode == "adc_clock_1x" else [0xC1, 0x20],
            "spectrum": None,
            "stop_source": None,
            "coherence_failures": None,
        }
        if mode == "gain_readback":
            evidence["reference_gain_reg45"] = 0x18
        records.append({"aec_observations": protocol} | evidence)
        if mode in {"spectrum_evidence", "residual_evidence", "missing_residual"}:
            records.append({"aec_failure_spectrum": protocol, "failure_spectrum": None})
            evidence["failure_spectrum"] = None
        if mode == "residual_evidence":
            records.append({"aec_residual_spectrum": protocol, "residual_spectrum": None})
            evidence["residual_spectrum"] = None
        expected = expected | {"reference_observations": evidence}
    port = FakeSerial([*records, aec_levels_report, HOLD])
    port.close = lambda: None
    monkeypatch.setattr(receiver, "open_port", lambda *args: port)
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "collector",
            "--review-dir",
            str(tmp_path),
            "--speaker",
            "--speaker-protocol",
            protocol,
            "--aec-levels",
            *([] if mode == "legacy" else ["--require-coherence-failures"]),
            *(
                ["--require-failure-spectrum"]
                if mode in {"spectrum_evidence", "missing_spectrum"}
                else []
            ),
            *(
                ["--require-residual-spectrum"]
                if mode in {"residual_evidence", "missing_residual"}
                else []
            ),
            *(
                ["--require-reference-gain-24db"]
                if mode in {"gain_readback", "missing_gain"}
                else []
            ),
            *(["--require-adc-clock-1x"] if mode in {"adc_clock_1x", "stale_adc_clock"} else []),
        ],
    )
    assert receiver.main() == (
        1
        if mode
        in {
            "missing_evidence",
            "missing_spectrum",
            "missing_residual",
            "missing_gain",
            "stale_adc_clock",
        }
        else 0
    )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    assert json.loads(capsys.readouterr().out) == expected
    assert json.loads((tmp_path / "speaker-result.json").read_bytes()) == expected


@pytest.mark.parametrize(
    "case",
    [
        "valid",
        "duplicate",
        "late",
        "samples",
        "bad_peak",
        "no_stop",
        "wrong_gain",
        "amp_format_valid",
        "amp_format_wrong",
        "amp_format_missing",
        "amp_format_bool",
    ],
)
def test_aec_observation_record_is_bounded_and_bound_to_result(receiver, aec_levels_report, case):
    report = aec_levels_report | {
        "result": "reference_unverified",
        "screen_stop_sampled": True,
        "reference_failure": "reference_tone_missing",
    }
    protocol = receiver.AEC_STOP_PROTOCOL
    evidence = {
        "aec_observations": protocol,
        "adc_clock": [193, 32],
        "spectrum": {"windows_2ms": 1245, "max_energy": 16000, "peak_energy": [123, 15500, 456]},
        "stop_source": {
            "gpio_low": True,
            "sample_age_us": 4800,
            "contacts": 0,
            "masks": [255, 251],
            "inputs": [0, 4],
        },
    }
    if case == "samples":
        evidence["stop_source"]["pcm"] = [0]
    if case == "bad_peak":
        evidence["spectrum"]["peak_energy"][0] = 16001
    if case == "no_stop":
        report = aec_levels_report
    if case == "wrong_gain":
        evidence["reference_gain_reg45"] = 0x10
    records = [evidence]
    if case.startswith("amp_format_"):
        i2sctrl = {
            "amp_format_valid": 0x3C25,
            "amp_format_wrong": 0x3C28,
            "amp_format_missing": None,
            "amp_format_bool": True,
        }[case]
        records.append({"aec_amp_format": protocol, "aw88298_i2sctrl": i2sctrl})
    tail = [report, evidence] if case == "late" else [*records, report]
    if case == "duplicate":
        tail.insert(0, evidence)
    assert len(json.dumps(evidence).encode("ascii")) < receiver.WIRE_LIMIT
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    port = FakeSerial([challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING, *tail, HOLD])
    options = {"speaker": True, "speaker_protocol": protocol}
    if case in ("valid", "amp_format_valid"):
        diagnostics = {key: value for key, value in evidence.items() if key != "aec_observations"}
        if case == "amp_format_valid":
            diagnostics["aw88298_i2sctrl"] = 0x3C25
        assert receiver.receive_once(port, lambda: None, **options) == (
            report | {"reference_observations": diagnostics}
        )
        assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    else:
        with pytest.raises(ValueError):
            receiver.receive_once(port, lambda: None, **options)
        assert port.writes[-1] == b"STOP\n"


@pytest.mark.parametrize("case", ["valid", "duplicate", "invalid_ratio", "wrong_count", "bool"])
def test_aec_phase_continuity_record(receiver, aec_levels_report, case):
    protocol = receiver.AEC_STOP_PROTOCOL
    blocks = aec_levels_report["reference_levels"]["playback_windows"] // 10
    phase = {"blocks": blocks, "vector_sum_sq": 900, "window_sum_sq": 100}
    if case == "invalid_ratio":
        phase["vector_sum_sq"] = 1001
    elif case == "wrong_count":
        phase["blocks"] -= 1
    elif case == "bool":
        phase["window_sum_sq"] = True
    evidence = {
        "aec_observations": protocol,
        "adc_clock": [193, 32],
        "spectrum": None,
        "stop_source": None,
    }
    sample = {"aec_phase_continuity": protocol, "phase_continuity": phase}
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    records = [evidence, sample]
    if case == "duplicate":
        records.append(sample)
    port = FakeSerial(
        [challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING, *records, aec_levels_report, HOLD]
    )
    assert len(json.dumps(sample).encode("ascii")) < receiver.WIRE_LIMIT
    if case == "valid":
        report = receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol)
        assert report["reference_observations"]["phase_continuity"] == phase
        assert receiver._aec_levels_passed(report, require_phase_continuity=True)
        assert not receiver._aec_levels_passed(aec_levels_report, require_phase_continuity=True)
    else:
        with pytest.raises(ValueError):
            receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol)
        assert port.writes[-1] == b"STOP\n"


@pytest.mark.parametrize("case", ["valid", "false_raw", "bad_run", "tone_in_quiet", "bad_origin"])
def test_aec_centered_post_stop_record(receiver, aec_levels_report, case):
    protocol = receiver.AEC_STOP_PROTOCOL
    terminal = aec_levels_report | {
        "result": "reference_unverified",
        "reference_failure": "reference_quiet_unverified",
        "screen_stop_sampled": True,
        "reference_levels": aec_levels_report["reference_levels"]
        | {"baseline_energy_max": 0, "energy_windows": 2490},
    }
    centered = {
        "first_frame": 1200,
        "quiet_windows": 106,
        "longest_quiet_run": 10,
        "trailing_quiet_run": 10,
        "last_tone_end_ms": 2,
    }
    post = {
        "windows": 120,
        "quiet_limit": 4,
        "quiet_windows": 0,
        "longest_quiet_run": 0,
        "last_tone_end_ms": 2,
        "total_energy": 534000,
        "dc_energy": 510696,
        "tone_energy": 15770,
        "centered": centered,
    }
    if case == "false_raw":
        post.update(quiet_windows=107, longest_quiet_run=10)
    elif case == "bad_run":
        centered["trailing_quiet_run"] = 11
    elif case == "tone_in_quiet":
        centered["last_tone_end_ms"] = 112
    elif case == "bad_origin":
        centered["first_frame"] = 1201
    evidence = {
        "aec_observations": protocol,
        "adc_clock": [129, 32],
        "spectrum": None,
        "stop_source": None,
    }
    marker = {"aec_post_stop_levels": protocol, "post_stop_levels": post}
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    terminal_wire = json.dumps(terminal, separators=(",", ":")).encode("ascii") + b"\n"
    assert len(json.dumps(marker).encode("ascii")) < receiver.WIRE_LIMIT
    port = FakeSerial(
        [challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING, evidence, marker, terminal_wire, HOLD]
    )
    options = {"speaker": True, "speaker_protocol": protocol}
    if case == "valid":
        report = receiver.receive_once(port, lambda: None, **options)
        assert report["reference_observations"]["post_stop_levels"]["centered"] == centered
        assert report["reference_timing"] is None
        assert report["result"] == "reference_unverified" and report["operating_admission"] is False
    else:
        with pytest.raises(ValueError, match="centered"):
            receiver.receive_once(port, lambda: None, **options)
        assert port.writes[-1] == b"STOP\n"


@pytest.mark.parametrize(
    "case",
    [
        "dc",
        "tone",
        "duplicate",
        "energy_overflow",
        "impossible_run",
        "wrong_limit",
        "no_stop",
        "bool",
        "early",
        "embedded",
    ],
)
def test_aec_post_stop_levels_record(receiver, aec_levels_report, case):
    protocol = receiver.AEC_STOP_PROTOCOL
    terminal = aec_levels_report | {
        "result": "reference_unverified",
        "pcm_blocks": 64,
        "screen_stop_sampled": True,
        "reference_failure": "reference_quiet_unverified",
        "reference_levels": {
            "playback_windows": 640,
            "baseline_energy_max": 0,
            "playback_energy_max": 41929,
            "tone_energy_max": 8234,
            "energy_windows": 627,
            "coherent_windows": 565,
            "longest_tone_run": 565,
        },
    }
    post = {
        "windows": 60,
        "quiet_limit": 4,
        "quiet_windows": 0,
        "longest_quiet_run": 0,
        "last_tone_end_ms": 0,
        "total_energy": 1440,
        "dc_energy": 1440,
        "tone_energy": 0,
    }
    if case == "tone":
        post.update(last_tone_end_ms=60, total_energy=921600000, dc_energy=0, tone_energy=740000000)
    elif case == "energy_overflow":
        post["tone_energy"] = 1
    elif case == "impossible_run":
        post["longest_quiet_run"] = 1
    elif case == "wrong_limit":
        post["quiet_limit"] = 8
    elif case == "no_stop":
        terminal = aec_levels_report
    elif case == "bool":
        post["total_energy"] = True
    evidence = {
        "aec_observations": protocol,
        "adc_clock": [129, 32],
        "spectrum": None,
        "stop_source": None,
    }
    marker = {"aec_post_stop_levels": protocol, "post_stop_levels": post}
    records = [evidence, marker]
    if case == "duplicate":
        records.append(marker)
    elif case == "embedded":
        records = [evidence | {"post_stop_levels": post}]
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    terminal_wire = json.dumps(terminal, separators=(",", ":")).encode("ascii") + b"\n"
    cues = [AUTO_STOP_ARMED] if case == "early" else [AUTO_STOP_ARMED, AUTO_STOP_PLAYING]
    port = FakeSerial([challenge, *cues, *records, terminal_wire, HOLD])
    assert len(json.dumps(marker).encode("ascii")) < receiver.WIRE_LIMIT
    options = {"speaker": True, "speaker_protocol": protocol}
    if case in {"dc", "tone"}:
        report = receiver.receive_once(port, lambda: None, **options)
        assert report["reference_observations"]["post_stop_levels"] == post
        assert report["reference_timing"] is None
        assert report["operating_admission"] is False
    else:
        with pytest.raises(ValueError):
            receiver.receive_once(port, lambda: None, **options)
        assert port.writes[-1] == b"STOP\n"


@pytest.mark.parametrize(
    "case",
    [
        "valid",
        "missing_counts",
        "low_count",
        "high_count",
        "centered_count",
        "valid_concentration",
        "too_many_dominant_samples",
        "boolean_dominant_samples",
        "dc_only_dominant_samples",
        "overlapping_energy",
        "below_floor",
        "above_peak",
        "pcm",
    ],
)
def test_aec_coherence_failures_bind_energy_to_the_same_windows(receiver, aec_levels_report, case):
    protocol = receiver.AEC_STOP_PROTOCOL
    levels = aec_levels_report["reference_levels"] | {
        "baseline_energy_max": 0,
        "playback_energy_max": 69651,
        "tone_energy_max": 42051,
        "energy_windows": 2467,
        "coherent_windows": 522,
        "longest_tone_run": 6,
    }
    report = aec_levels_report | {"reference_levels": levels}
    summary = {
        "windows": 1945,
        "centered_pass_windows": 700,
        "total_energy": 90_000_000,
        "dc_energy": 40_000_000,
        "residual_energy": 30_000_000,
    }
    mutations = {
        "low_count": {"windows": 1944},
        "high_count": {"windows": 1969},
        "centered_count": {"centered_pass_windows": 1946},
        "valid_concentration": {"dominant_sample_windows": 1200},
        "too_many_dominant_samples": {"dominant_sample_windows": 1946},
        "boolean_dominant_samples": {"dominant_sample_windows": True},
        "dc_only_dominant_samples": {
            "dc_energy": 90_000_000,
            "residual_energy": 0,
            "dominant_sample_windows": 1,
        },
        "overlapping_energy": {"dc_energy": 65_000_000},
        "below_floor": {"total_energy": 64 * 1945 - 1, "dc_energy": 0, "residual_energy": 0},
        "above_peak": {"total_energy": 69651 * 1945 + 1},
        "pcm": {"samples": [0, 1]},
    }
    summary = None if case == "missing_counts" else summary | mutations.get(case, {})
    evidence = {
        "adc_clock": [193, 32],
        "spectrum": None,
        "stop_source": None,
        "coherence_failures": summary,
    }
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    wire = {"aec_observations": protocol} | evidence
    port = FakeSerial([challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING, wire, report, HOLD])
    options = {"speaker": True, "speaker_protocol": protocol}
    if case in {"valid", "valid_concentration"}:
        assert receiver.receive_once(port, lambda: None, **options) == (
            report | {"reference_observations": evidence}
        )
    else:
        with pytest.raises(ValueError, match="AEC coherence"):
            receiver.receive_once(port, lambda: None, **options)
        assert port.writes[-1] == b"STOP\n"


def test_largest_aec_observation_record_stays_within_the_serial_limit(receiver, aec_levels_report):
    peak = 24 * 32768**2
    total = 2970 * peak
    report = aec_levels_report | {
        "result": "reference_unverified",
        "screen_stop_sampled": True,
        "reference_failure": "post_stop_window_incomplete",
        "reference_levels": aec_levels_report["reference_levels"]
        | {
            "playback_windows": 2970,
            "baseline_energy_max": 0,
            "playback_energy_max": peak,
            "tone_energy_max": peak,
            "energy_windows": 2970,
            "coherent_windows": 0,
        },
    }
    evidence = {
        "adc_clock": [255, 255],
        "spectrum": {"windows_2ms": 1250, "max_energy": 2 * peak, "peak_energy": [2 * peak] * 3},
        "stop_source": {
            "gpio_low": False,
            "sample_age_us": 12_000_000,
            "contacts": 2,
            "masks": [255, 255],
            "inputs": [255, 255],
        },
        "coherence_failures": {
            "windows": 2970,
            "centered_pass_windows": 2970,
            "dominant_sample_windows": 2970,
            "total_energy": total,
            "dc_energy": total // 4,
            "residual_energy": total // 4,
        },
    }
    evidence["reference_gain_reg45"] = 0x18
    line = (
        json.dumps(
            {"aec_observations": receiver.AEC_STOP_PROTOCOL} | evidence, separators=(",", ":")
        ).encode("ascii")
        + b"\n"
    )
    assert len(line) <= receiver.WIRE_LIMIT
    pair_energy = 1250 * 2 * peak
    failure_spectrum = {
        "windows_2ms": 1250,
        "failed_windows_1ms": 2500,
        "ac_energy": pair_energy,
        "band_energy": [pair_energy // 3] * 3,
    }
    spectrum_line = (
        json.dumps(
            {
                "aec_failure_spectrum": receiver.AEC_STOP_PROTOCOL,
                "failure_spectrum": failure_spectrum,
            },
            separators=(",", ":"),
        ).encode("ascii")
        + b"\n"
    )
    assert len(spectrum_line) <= receiver.WIRE_LIMIT
    amp_format = {"aec_amp_format": receiver.AEC_STOP_PROTOCOL, "aw88298_i2sctrl": 0xFC25}
    assert (
        len(json.dumps(amp_format, separators=(",", ":")).encode("ascii")) + 1
        <= receiver.WIRE_LIMIT
    )
    full = report | {
        "reference_observations": evidence
        | {"failure_spectrum": failure_spectrum, "aw88298_i2sctrl": 0xFC25}
    }
    assert (
        receiver.validate_output_report(
            full, speaker=True, speaker_protocol=receiver.AEC_STOP_PROTOCOL
        )
        == full
    )


@pytest.mark.parametrize(
    "case",
    [
        "valid",
        "duplicate",
        "late",
        "missing_parent",
        "inline",
        "other_protocol",
        "pcm",
        "uncovered_failure",
        "too_many_failures",
        "too_many_pairs",
        "too_much_energy",
        "too_much_band_energy",
        "inconsistent_peak",
        "null",
        "residual",
        "residual_duplicate",
        "residual_out_of_order",
        "residual_excess",
        "residual_wrong_length",
        "residual_inline",
    ],
)
def test_aec_failure_spectrum_is_bound_to_observed_pairs(receiver, aec_levels_report, case):
    protocol = receiver.AEC_STOP_PROTOCOL
    levels = aec_levels_report["reference_levels"] | {
        "baseline_energy_max": 0,
        "playback_energy_max": 100,
        "tone_energy_max": 64,
        "energy_windows": 2490,
        "coherent_windows": 2487,
        "longest_tone_run": 2000,
    }
    report = aec_levels_report | {"reference_levels": levels}
    evidence = {
        "adc_clock": [193, 32],
        "spectrum": {"windows_2ms": 1245, "max_energy": 200, "peak_energy": [99, 99, 99]},
        "stop_source": None,
        "coherence_failures": {
            "windows": 3,
            "centered_pass_windows": 0,
            "total_energy": 270,
            "dc_energy": 0,
            "residual_energy": 210,
        },
    }
    summary = {
        "windows_2ms": 2,
        "failed_windows_1ms": 3,
        "ac_energy": 350,
        "band_energy": [20, 100, 197],
    }
    mutations = {
        "pcm": {"pcm": [0, 0]},
        "uncovered_failure": {"failed_windows_1ms": 2},
        "too_many_failures": {"failed_windows_1ms": 5},
        "too_many_pairs": {"windows_2ms": 4},
        "too_much_energy": {"ac_energy": 401},
        "too_much_band_energy": {"band_energy": [80, 100, 197]},
        "inconsistent_peak": {"band_energy": [20, 100, 199]},
    }
    summary = None if case == "null" else summary | mutations.get(case, {})
    wire = {
        "aec_failure_spectrum": "K151_SPEAKER_STOP_V3" if case == "other_protocol" else protocol,
        "failure_spectrum": summary,
    }
    parent = {"aec_observations": protocol} | evidence
    residual = [0] * 21
    residual[2] = 34 if case == "residual_excess" else 33
    if case == "residual_wrong_length":
        residual.pop()
    more = {"aec_residual_spectrum": protocol, "residual_spectrum": residual}
    largest = more | {"residual_spectrum": [1500 * 48 * 32768**2] * 21}
    assert (
        len(json.dumps(largest, separators=(",", ":")).encode("ascii")) + 1 <= receiver.WIRE_LIMIT
    )
    tail = {
        "duplicate": [parent, wire, wire, report],
        "late": [parent, report, wire],
        "missing_parent": [wire, report],
        "inline": [parent | {"failure_spectrum": summary}, report],
        "residual": [parent, wire, more, report],
        "residual_duplicate": [parent, wire, more, more, report],
        "residual_out_of_order": [parent, more, wire, report],
        "residual_excess": [parent, wire, more, report],
        "residual_wrong_length": [parent, wire, more, report],
        "residual_inline": [parent | {"residual_spectrum": residual}, wire, report],
    }.get(case, [parent, wire, report])
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    port = FakeSerial([challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING, *tail, HOLD])
    assert len(json.dumps(wire).encode("ascii")) < receiver.WIRE_LIMIT
    options = {"speaker": True, "speaker_protocol": protocol}
    if case in {"valid", "residual"}:
        expected = evidence | {"failure_spectrum": summary}
        if case == "residual":
            expected["residual_spectrum"] = residual
        assert receiver.receive_once(port, lambda: None, **options) == (
            report | {"reference_observations": expected}
        )
        assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]
    else:
        with pytest.raises(ValueError):
            receiver.receive_once(port, lambda: None, **options)
        assert port.writes[-1] == b"STOP\n"


@pytest.mark.parametrize(
    ("stop_start", "cutoff", "valid"),
    [
        (960, [936, 984], True),  # First descriptor after baseline and stable tone.
        (59_520, [59_496, 60_504], True),  # Last STOP and last stable quiet window.
        (720, [696, 744], False),  # No room for a full tone run before STOP.
        (59_760, [59_736, 60_504], False),  # STOP too close to natural end.
        (59_520, [59_496, 60_528], False),  # Quiet run extends past natural end.
        (2_400, [2_352, 2_472], False),  # Missing the tone window just before STOP.
        (2_400, [2_424, 2_448], False),  # Tone and first quiet window would overlap.
    ],
)
def test_aec_cutoff_requires_the_firmware_playback_window(receiver, stop_start, cutoff, valid):
    protocol = receiver.AEC_STOP_PROTOCOL
    record = {
        "aec_stop_trial": protocol,
        "result": receiver.AEC_STOP_OK,
        "sample_rate_hz": 24_000,
        "pcm_blocks": max(1, (stop_start - 720) // 240),
        "standby_confirmed": True,
        "operating_admission": False,
        "screen_stop_sampled": True,
        "reference_failure": None,
        "reference_timing": {
            "gpio_sample_us": 25_000,
            "rx_eof_us": [20_000, 30_000],
            "stop_frames": [stop_start, stop_start + 240],
            "cutoff_frames": cutoff,
        },
    }
    if valid:
        assert receiver.validate_aec_report(record) == record
    else:
        with pytest.raises(ValueError, match="AEC timing evidence"):
            receiver.validate_aec_report(record)


def test_aec_cutoff_requires_a_live_cue_and_a_consistent_reference_interval(receiver):
    protocol = receiver.AEC_STOP_PROTOCOL
    challenge = AUTO_STOP_WAIT | {"mic_trial": receiver.SPEAKER_CHALLENGES[protocol]}
    result = {
        "aec_stop_trial": protocol,
        "result": receiver.AEC_STOP_OK,
        "sample_rate_hz": 24_000,
        "pcm_blocks": 25,
        "standby_confirmed": True,
        "operating_admission": False,
        "failure_stage": None,
        "screen_stop_sampled": True,
        "reference_failure": None,
        "reference_timing": {
            "gpio_sample_us": 25_000,
            "rx_eof_us": [20_000, 30_000],
            "stop_frames": [2_400, 2_640],
            "cutoff_frames": [2_616, 2_688],
        },
    }
    port = FakeSerial([challenge, AUTO_STOP_ARMED, AUTO_STOP_PLAYING, result, HOLD])
    assert (
        receiver.receive_once(port, lambda: None, speaker=True, speaker_protocol=protocol) == result
    )
    assert b"STOP\n" not in port.writes
    with pytest.raises(ValueError, match="armed window"):
        receiver.receive_once(
            FakeSerial([challenge, AUTO_STOP_ARMED, result, HOLD]),
            lambda: None,
            speaker=True,
            speaker_protocol=protocol,
        )
    for corrupt in (
        {"gpio_sample_us": 30_000},
        {"rx_eof_us": [10_000, 30_000]},
        {"stop_frames": [2_401, 2_641]},
        {"cutoff_frames": [2_352, 2_376]},
        {"raw_pcm": [0]},
    ):
        record = result | {"reference_timing": result["reference_timing"] | corrupt}
        with pytest.raises(ValueError):
            receiver.validate_output_report(record, speaker=True, speaker_protocol=protocol)
    with pytest.raises(ValueError):
        receiver.validate_output_report(
            result | {"standby_confirmed": False}, speaker=True, speaker_protocol=protocol
        )


@pytest.mark.parametrize("conclusion", ["standby", "reset"])
@pytest.mark.parametrize("cue", ["manual", "missing", "late", "automatic"])
def test_screen_stop_timing_requires_an_observed_manual_playback_window(receiver, conclusion, cue):
    detail = AUTO_STOP_REPORT["stop_diagnostic"] | {"screen_stop_sampled": True}
    report = AUTO_STOP_REPORT | {"stop_diagnostic": detail}
    if conclusion == "standby":
        report |= {
            "result": "screen_stop_and_standby_observed",
            "sample_to_standby_us": 5_000,
        }
    else:
        detail |= {
            "cleanup_stage": 20,
            "reset_latch_verified": True,
            "sample_to_reset_idle_us": 5_000,
        }
        report |= {"result": "cleanup_failed", "standby_confirmed": False}
    records = [AUTO_STOP_WAIT, AUTO_STOP_ARMED]
    if cue in {"manual", "automatic"}:
        records.append(AUTO_STOP_PLAYING)
    records.append(report)
    if cue == "late":
        records.append(AUTO_STOP_PLAYING)
    records.append(HOLD)
    port = FakeSerial(records)

    def receive():
        return receiver.receive_once(
            port,
            lambda: None,
            speaker=True,
            speaker_protocol=report["speaker_probe"],
            auto_stop=cue == "automatic",
        )

    if cue == "manual":
        assert receive() == report
        assert b"STOP\n" not in port.writes
    else:
        with pytest.raises(ValueError, match="Speaker STOP"):
            receive()
    if cue == "automatic":
        assert port.writes.count(b"STOP\n") == 1


def test_standby_timing_rejects_a_contradictory_cleanup_failure(receiver):
    report = AUTO_STOP_REPORT | {
        "result": "screen_stop_and_standby_observed",
        "sample_to_standby_us": 5_000,
        "stop_diagnostic": AUTO_STOP_REPORT["stop_diagnostic"]
        | {"screen_stop_sampled": True, "cleanup_stage": 20},
    }
    with pytest.raises(ValueError, match="shutdown evidence"):
        receiver.validate_output_report(
            report, speaker=True, speaker_protocol=report["speaker_probe"]
        )


@pytest.mark.parametrize("finish", ["hold", "bad_report", "bad_hold", "no_playback"])
def test_manual_speaker_closes_the_touch_window_once(receiver, finish):
    cues = []
    records = [AUTO_STOP_WAIT, AUTO_STOP_ARMED]
    if finish != "no_playback":
        records.append(AUTO_STOP_PLAYING)
    report = AUTO_STOP_REPORT | {"result": "preparation_failed"}
    records.extend([report if finish != "bad_report" else {}, HOLD])
    if finish == "bad_report":
        records[-2] = {"speaker_probe": "invalid"}
    if finish == "bad_hold":
        records[-1] = HOLD | {"operating_admission": True}
    port = FakeSerial(records)

    def receive():
        return receiver.receive_once(
            port,
            lambda: cues.append("playing"),
            announce_speaker_end=lambda: cues.append("closed"),
            speaker=True,
            speaker_protocol="K151_SPEAKER_STOP_V3",
        )

    if finish in {"bad_report", "bad_hold"}:
        with pytest.raises(ValueError):
            receive()
        assert port.writes.count(b"STOP\n") == 1
    else:
        assert receive() == report
        assert b"STOP\n" not in port.writes
    assert cues == ([] if finish == "no_playback" else ["playing", "closed"])


@pytest.mark.parametrize(
    ("changes", "late_cue", "passed"),
    [
        ({}, False, True),
        ({"result": "cleanup_failed", "standby_confirmed": False}, False, False),
        ({"result": "completed_no_stop", "pcm_blocks": 250, "dma_complete": True}, True, False),
        ({"pcm_blocks": 250}, False, False),
        (
            {"stop_diagnostic": AUTO_STOP_REPORT["stop_diagnostic"] | {"tx_idle_observed": False}},
            False,
            False,
        ),
    ],
)
def test_auto_stop_collects_first_pcm_cutoff_and_reports_outcome(
    receiver, monkeypatch, tmp_path, capsys, changes, late_cue, passed
):
    protocol = AUTO_STOP_REPORT["speaker_probe"]
    report = AUTO_STOP_REPORT | changes
    middle = [report, AUTO_STOP_PLAYING] if late_cue else [AUTO_STOP_PLAYING, report]
    port = FakeSerial([AUTO_STOP_WAIT, AUTO_STOP_ARMED, *middle, HOLD])
    port.close = lambda: None
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "collector",
            "--review-dir",
            str(tmp_path),
            "--speaker",
            "--speaker-protocol",
            protocol,
            "--auto-stop",
        ],
    )
    monkeypatch.setattr(receiver, "verified_port", lambda *args, **kwargs: ("COM3", "a" * 64))
    monkeypatch.setattr(receiver, "open_port", lambda *args: port)
    assert receiver.main() == (0 if passed else 1)
    expected = [b"HELLO\n", b"START 1234ABCD\n"]
    if not late_cue:
        expected.append(b"STOP\n")
    assert port.writes == expected
    assert "SPEAKER_STOP_PLAYING" not in capsys.readouterr().out
    assert json.loads((tmp_path / "speaker-auto-stop-result.json").read_bytes()) == (
        report | {"automatic_stop_sent": not late_cue}
    )


def test_auto_stop_does_not_retry_a_partial_stop(receiver):
    class PartialStop(FakeSerial):
        def write(self, value):
            size = super().write(value)
            return size - 1 if value == b"STOP\n" else size

    port = PartialStop([AUTO_STOP_WAIT, AUTO_STOP_ARMED, AUTO_STOP_PLAYING])
    with pytest.raises(ValueError, match="Incomplete automatic STOP"):
        receiver.receive_once(
            port,
            lambda: pytest.fail("Automatic trial has no touch prompt"),
            speaker=True,
            speaker_protocol=AUTO_STOP_REPORT["speaker_probe"],
            auto_stop=True,
        )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n", b"STOP\n"]


def test_auto_stop_requires_distinct_approval_for_the_same_image(receiver, tmp_path):
    protocol = AUTO_STOP_REPORT["speaker_probe"]
    selection = {"speaker": True, "speaker_protocol": protocol}
    shared = {"review_id": tmp_path.name, "image_sha256": "a" * 64}
    installed = shared | {"offset": 0x510000, "port": "COM3", "independent_verify_passed": True}
    (tmp_path / "install-verified.json").write_text(json.dumps(installed))
    for automatic, scope, mode, kind in (
        (
            False,
            "ONE_SYNTHETIC_SPEAKER_SCREEN_STOP_AND_OTA1_RESTORE",
            "SYNTHETIC_SPEAKER_SCREEN_STOP",
            "REVIEW_ONLY_SPEAKER_STOP_V3",
        ),
        (
            True,
            "ONE_SYNTHETIC_SPEAKER_AUTOMATIC_STOP_AND_OTA1_RESTORE",
            "SYNTHETIC_SPEAKER_AUTOMATIC_STOP",
            "REVIEW_ONLY_SPEAKER_AUTO_STOP_V3",
        ),
    ):
        scoped = shared | {"scope": scope, "operator_mode": mode}
        manifest = scoped | {"kind": kind, "expected_protocol": protocol, "port": "COM3"}
        (tmp_path / "review-manifest.json").write_text(json.dumps(manifest))
        (tmp_path / "approval.json").write_text(json.dumps(scoped | {"approved": True}))
        assert receiver.verified_port(tmp_path, **selection, auto_stop=automatic) == (
            "COM3",
            "a" * 64,
        )
        with pytest.raises(ValueError):
            receiver.verified_port(tmp_path, **selection, auto_stop=not automatic)


@pytest.mark.parametrize(
    "outcome", ["two_descriptors_observed", "stopped", "timeout", "cleanup_failed"]
)
def test_silent_tx_is_single_start_and_collects_hold(receiver, outcome):
    report = SILENT_TX_REPORT | {"result": outcome}
    port = FakeSerial([SILENT_TX_WAIT, report, HOLD])
    assert (
        receiver.receive_once(
            port, lambda: pytest.fail("Silent TX has no audio cue"), silent_tx=True
        )
        == report
    )
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n"]


@pytest.mark.parametrize(
    "tail",
    [
        [LISTEN, SILENT_TX_REPORT, HOLD],
        [ONLY_CUE, HOLD],
        [ONLY_REPORT, HOLD],
        [WAKE_V2, HOLD],
        [HOLD],
        [SILENT_TX_REPORT, SILENT_TX_REPORT, HOLD],
        [SILENT_TX_REPORT | {"raw_pcm": [0]}, HOLD],
        [SILENT_TX_REPORT | {"result": "invalid"}, HOLD],
        [SILENT_TX_REPORT | {"operating_admission": 0}, HOLD],
        [SILENT_TX_REPORT | {"tx_dma_probe": "K151_SILENT_TX_V2"}, HOLD],
    ],
)
def test_silent_tx_rejects_voice_modes_or_invalid_reports(receiver, tail):
    port = FakeSerial([SILENT_TX_WAIT, *tail])
    with pytest.raises(ValueError):
        receiver.receive_once(port, lambda: None, silent_tx=True)
    assert port.writes == [b"HELLO\n", b"START 1234ABCD\n", b"STOP\n"]


@pytest.mark.parametrize("challenge, silent_tx", [(SILENT_TX_WAIT, False), (ONLY_WAIT, True)])
def test_silent_tx_challenge_cannot_start_the_wrong_image(receiver, challenge, silent_tx):
    port = FakeSerial([challenge])
    with pytest.raises(ValueError):
        receiver.receive_once(port, lambda: None, silent_tx=silent_tx)
    assert port.writes == [b"HELLO\n"]


@pytest.mark.parametrize(
    "speaker_protocol",
    [
        None,
        "K151_SPEAKER_V1",
        "K151_SPEAKER_V2",
        "K151_SPEAKER_V3",
        "K151_SPEAKER_V4",
        "K151_SPEAKER_V5",
        "K151_SPEAKER_V6",
        "K151_SPEAKER_V7",
        "K151_SPEAKER_V8",
        "K151_SPEAKER_V9",
    ],
)
def test_output_trial_binds_approval_and_install_to_exact_review(
    receiver, tmp_path, speaker_protocol
):
    speaker = speaker_protocol is not None
    digest = "a" * 64
    scope = receiver.SPEAKER_SCOPE if speaker else receiver.SILENT_TX_SCOPE
    selection = {"speaker": speaker, "silent_tx": not speaker}
    if speaker:
        selection["speaker_protocol"] = speaker_protocol
    receipt = {"approved": True, "scope": scope, "image_sha256": digest, "review_id": tmp_path.name}
    installed = {
        "port": "COM3",
        "offset": 0x510000,
        "independent_verify_passed": True,
        "image_sha256": digest,
        "review_id": tmp_path.name,
    }
    manifest = {
        "kind": (
            receiver.SPEAKER_REVIEW_KINDS[speaker_protocol]
            if speaker
            else "REVIEW_ONLY_SILENT_TX_PROBE_V1"
        ),
        "expected_protocol": speaker_protocol if speaker else receiver.SILENT_TX_PROTOCOL,
        "scope": scope,
        "port": "COM3",
        "image_sha256": digest,
        "review_id": tmp_path.name,
    }
    if speaker:
        manifest["operator_mode"] = receipt["operator_mode"] = "SYNTHETIC_SPEAKER_ONLY"
    for name, record in (
        ("review-manifest", manifest),
        ("approval", receipt),
        ("install-verified", installed),
    ):
        (tmp_path / f"{name}.json").write_text(json.dumps(record))
    assert receiver.verified_port(tmp_path, **selection) == ("COM3", digest)
    for name, record in (("approval", receipt), ("install-verified", installed)):
        file = tmp_path / f"{name}.json"
        file.write_text(json.dumps(record | {"review_id": "previous-review"}))
        with pytest.raises(ValueError):
            receiver.verified_port(tmp_path, **selection)
        file.write_text(json.dumps(record))
    with pytest.raises(ValueError):
        receiver.verified_port(tmp_path, question_only=True)
    if speaker:
        wrong_protocol = (
            receiver.SPEAKER_PROTOCOL
            if speaker_protocol == receiver.SPEAKER_STARTUP_PROTOCOL
            else receiver.SPEAKER_STARTUP_PROTOCOL
        )
        with pytest.raises(ValueError):
            receiver.verified_port(tmp_path, speaker=True, speaker_protocol=wrong_protocol)
        (tmp_path / "approval.json").write_text(
            json.dumps(receipt | {"operator_mode": "SILENT_TX_NO_AUDIO"})
        )
        with pytest.raises(ValueError):
            receiver.verified_port(tmp_path, **selection)
