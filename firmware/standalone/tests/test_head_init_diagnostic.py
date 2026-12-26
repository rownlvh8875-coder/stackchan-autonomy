"""Review generation-bound head-init records using a synthetic NVS partition."""

import struct
import sys
from pathlib import Path
from types import SimpleNamespace
from zlib import crc32

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from head_init_diagnostic import inspect_snapshot, inspect_terminal  # noqa: E402
from scps_usb_wire import Frame, Op, encode  # noqa: E402
from test_trial_budget_snapshot import entry  # noqa: E402

IMAGE = bytes([7]) + bytes(31)


def terminal(code, fields):
    prefix = encode(Frame(Op.LOCAL_SETUP_FAULT, bytes([code]))) + b"KHT1" + bytes(fields)
    return prefix + struct.pack("<I", crc32(prefix))


@pytest.mark.parametrize(
    ("code", "fields"),
    [
        (5, [10, 1, 0, 0, 0, 1, 3, 5, 5]),  # observed reset state through settling
        (5, [10, 1, 0, 0, 0, 1, 1, 7, 0]),  # pads already configured
        (13, [8, 2, 1, 1, 9, 1, 0, 0, 0]),  # no initial read
        (13, [8, 2, 1, 2, 8, 1, 0, 0, 0]),  # config rejected before control
        (13, [8, 2, 3, 1, 2, 1, 1, 5, 0]),  # pad write failed
        (13, [8, 2, 5, 2, 9, 1, 3, 5, 3]),  # SLEEP changed
        (13, [8, 2, 6, 2, 2, 1, 3, 5, 7]),  # pad readback failed
    ],
)
def test_terminal_head_control_reads(code, fields):
    observed = inspect_terminal(terminal(code, fields))
    assert observed["fault_code"] == code
    for bit, key in enumerate(("initial", "settled")):
        value = f"0x{fields[7 + bit]:02x}" if fields[6] & (1 << bit) else None
        assert observed[f"control_0x09_{key}"] == value


@pytest.mark.parametrize(
    ("code", "fields"),
    [
        (13, [10, 1, 0, 0, 0, 1, 3, 5, 5]),
        (5, [10, 1, 0, 0, 0, 0, 3, 5, 5]),
        (5, [10, 1, 0, 0, 0, 1, 0, 0, 0]),
        (5, [10, 1, 0, 0, 0, 1, 1, 5, 5]),
        (5, [10, 1, 0, 0, 0, 1, 3, 5, 3]),
        (13, [8, 2, 1, 2, 9, 1, 1, 5, 0]),
        (13, [8, 2, 5, 1, 9, 1, 3, 5, 5]),
        (13, [8, 2, 6, 2, 2, 1, 1, 5, 0]),
    ],
)
def test_inconsistent_terminal_even_with_valid_crc(code, fields):
    with pytest.raises(ValueError):
        inspect_terminal(terminal(code, fields))


def wire(stage, outcome, phase=0, issue=0, reg=0, released=1, *, generation=2, image=IMAGE):
    prefix = (
        b"KHD1"
        + image
        + struct.pack("<IBBBBBB", generation, stage, outcome, phase, issue, reg, released)
    )
    return prefix + struct.pack("<I", crc32(prefix))


def snapshot(record, *, after_generation=None):
    entries = [
        entry(0, "uint8_t", "sc_diag", {"value": 7}),
        entry(0, "uint8_t", "sc_owner", {"value": 8}),
        entry(8, "blob_index", "head_init", {"size": 1}),
    ]
    if record is not None:
        entries.append(
            entry(
                7,
                "blob",
                "head_init",
                {"size": len(record)},
                children=[SimpleNamespace(state="Written", raw=record)],
                data_crc=crc32(record, 0xFFFFFFFF),
            )
        )
    page = SimpleNamespace(
        header={
            "status": "Active",
            "version": 2,
            "page_index": 0,
            "crc": {"original": 1, "computed": 1},
        },
        entries=entries,
        start_address=0,
    )
    return inspect_snapshot(
        b"\xff" * 0x4000, lambda *_: SimpleNamespace(pages=[page]), IMAGE.hex(), after_generation
    )


@pytest.mark.parametrize(
    ("phase", "issue", "reg", "name", "problem"),
    [
        (1, 1, 0x08, "initial_mode", "io"),
        (1, 2, 0x09, "initial_mode", "mismatch"),
        (2, 1, 0x0E, "pad_snapshot", "io"),
        (3, 1, 0x03, "pad_write", "io"),
        (4, 2, 0x02, "immediate_readback", "mismatch"),
        (5, 1, 0x08, "settled_mode", "io"),
        (6, 2, 0x0C, "settled_readback", "mismatch"),
    ],
)
def test_failure_reports_only_the_allowed_phase_and_register(phase, issue, reg, name, problem):
    assert snapshot(wire(8, 2, phase, issue, reg, released=0)) == {
        "status": "observed",
        "generation": 2,
        "setup_stage": "head",
        "outcome": "config_failed",
        "config_phase": name,
        "issue": problem,
        "register": f"0x{reg:02x}",
        "cleanup_released": False,
    }


@pytest.mark.parametrize(
    ("stage", "outcome", "name"),
    [
        (6, 0, "not_reached"),
        (10, 1, "ready"),
        (8, 3, "bus_failed"),
        (9, 4, "clock_failed"),
        (10, 5, "saved_setup"),
    ],
)
def test_other_boot_outcomes_never_report_sensor_registers(stage, outcome, name):
    observed = snapshot(wire(stage, outcome))
    assert observed["status"] == "observed" and observed["outcome"] == name
    assert observed["register"] is None


def test_missing_other_image_and_old_generation_are_distinct():
    assert snapshot(None) == {"status": "missing"}
    assert snapshot(wire(10, 1, image=bytes([8]) * 32)) == {
        "status": "different_image",
        "generation": 2,
    }
    assert snapshot(wire(10, 1), after_generation=2) == {
        "status": "no_new_observation",
        "generation": 2,
    }
    assert snapshot(wire(10, 1), after_generation=1)["status"] == "observed"


@pytest.mark.parametrize(
    "invalid",
    [
        wire(10, 1)[:-1],
        wire(10, 1)[:-1] + b"\xff",
        wire(7, 2, 1, 1, 0x08),
        wire(8, 2, 1, 1, 0x10),
        wire(8, 2, 3, 2, 0x0A),
        wire(10, 1, 1, 1, 0x08),
        wire(10, 1, generation=0),
        wire(10, 1, image=bytes(32)),
    ],
)
def test_damaged_or_impossible_receipts_are_rejected(invalid):
    assert snapshot(invalid) == {"status": "invalid"}


def wire_v2(stage, outcome, phase, issue, reg, control_reads):
    prefix = b"KHD2" + wire(stage, outcome, phase, issue, reg)[4:-4] + bytes(control_reads)
    return prefix + struct.pack("<I", crc32(prefix))


@pytest.mark.parametrize("actual", [0x00, 0x03, 0x05, 0x0F])
def test_v2_initial_mismatch_preserves_exact_byte(actual):
    observed = snapshot(wire_v2(8, 2, 1, 2, 0x09, (1, actual, 0)))
    assert observed["status"] == "observed"
    assert observed["control_0x09_initial"] == f"0x{actual:02x}"
    assert observed["control_0x09_settled"] is None


@pytest.mark.parametrize(
    ("phase", "issue", "samples", "expected"),
    [
        (1, 1, (0, 0, 0), (None, None)),
        (5, 1, (1, 7, 0), ("0x07", None)),
        (5, 2, (3, 7, 3), ("0x07", "0x03")),
        (5, 2, (3, 5, 3), ("0x05", "0x03")),
    ],
)
def test_v2_distinguishes_missing_reads_and_settled_mismatches(phase, issue, samples, expected):
    observed = snapshot(wire_v2(8, 2, phase, issue, 0x09, samples))
    assert observed["status"] == "observed"
    assert (observed["control_0x09_initial"], observed["control_0x09_settled"]) == expected


def test_v2_records_both_allowed_control_values_without_normalizing_them():
    observed = snapshot(wire_v2(10, 1, 0, 0, 0, (3, 5, 7)))
    assert observed["status"] == "observed"
    assert observed["outcome"] == "ready"
    assert observed["control_0x09_initial"] == "0x05"
    assert observed["control_0x09_settled"] == "0x07"


@pytest.mark.parametrize("samples", [(5, 15, 0), (0, 15, 0), (1, 15, 3), (2, 0, 7)])
def test_v2_rejects_inconsistent_sample_flags(samples):
    assert snapshot(wire_v2(8, 2, 1, 2, 0x09, samples)) == {"status": "invalid"}
