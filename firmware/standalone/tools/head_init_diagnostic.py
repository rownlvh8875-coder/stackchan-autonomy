"""Review the head-init probe or decode a saved NVS image. No serial or flash I/O."""

import argparse
import hashlib
import json
import struct
from pathlib import Path
from subprocess import SubprocessError
from zlib import crc32

from check_board_probe import validate_slot
from check_conversation_image import verify_sdkconfig
from check_idf_build import validate
from check_trial_budget_snapshot import _budget_blob, _namespace_entries, _pinned_parser
from esp_app_image import NVS_BYTES, SLOT_OFFSET, bind_source_head, inspect_envelope

PROJECT = b"k151_head_init_probe"
MARKER = b"K151_HEAD_INIT_NVS_V1\0"
KIND = "LOCAL_HEAD_INIT_DIAGNOSTIC_REVIEW"
NAMESPACE = "sc_diag"
KEY = "head_init"
RECORD_BYTES = 50
SETUP_STAGES = (
    "idle",
    "preconditions",
    "owner_task",
    "board_bus",
    "lvgl",
    "panel",
    "view",
    "presence_frame",
    "head",
    "clock",
    "ready",
)
OUTCOMES = ("not_reached", "ready", "config_failed", "bus_failed", "clock_failed", "saved_setup")
PHASES = (
    "none",
    "initial_mode",
    "pad_snapshot",
    "pad_write",
    "immediate_readback",
    "settled_mode",
    "settled_readback",
)
ISSUES = ("none", "io", "mismatch")


def _image_envelope(image, elf_sha256):
    if MARKER not in image or any(
        route in image for route in (b"/v1/realtime", b"/v1/responses", b"/v1/audio/transcriptions")
    ):
        raise ValueError("image is not the setup-only head init probe")
    envelope, _ = inspect_envelope(image, elf_sha256, PROJECT)
    return envelope


def review_image(app, elf, partition_csv, sdkconfig, source_head, idf_head):
    base = validate(elf, app, idf_head)
    envelope = _image_envelope(app.read_bytes(), base["elf"]["sha256"])
    verify_sdkconfig(sdkconfig.read_text(encoding="utf-8"))
    return {
        **envelope,
        **validate_slot(
            partition_csv.read_text(encoding="utf-8"),
            SLOT_OFFSET,
            envelope["erase_span_bytes"],
            require_nvs=True,
        ),
        "kind": KIND,
        "source_head": bind_source_head(envelope["app_version"], source_head),
        "idf_commit": base["idf_commit"],
        "elf": base["elf"],
        "runtime_nvs_write_scope": f"{NAMESPACE}/{KEY}",
        "logical_nvs_record_bytes": RECORD_BYTES,
        "max_record_writes_per_boot": 1,
        "hardware_accessed": False,
        "paid_api_called": False,
        "wifi_or_pairing_started": False,
    }


def _valid_state(stage, outcome, phase, issue, reg, released):
    if released not in (0, 1):
        return False
    if outcome != 2 and (phase or issue or reg):
        return False
    if outcome == 0:
        return stage < 8
    if outcome in (1, 5):
        return stage == 10
    if outcome in (3, 4):
        return stage == 8 or (outcome == 4 and stage == 9)
    if outcome != 2 or stage != 8 or issue not in (1, 2):
        return False
    if phase in (1, 5):
        return reg in (0x08, 0x09)
    return (
        phase in (2, 3, 4, 6)
        and (issue == 1 or phase in (4, 6))
        and reg in (0x02, 0x03, 0x0A, 0x0C, 0x0E)
    )


def inspect_snapshot(snapshot, parse, elf_sha256, after_generation=None):
    if after_generation is not None and not 0 <= after_generation <= 0xFFFFFFFF:
        raise ValueError("generation outside record range")
    entries, namespaces = _namespace_entries(snapshot, parse)
    selected = [
        item
        for item in entries
        if item.key == KEY and namespaces.get(item.metadata["namespace"]) == NAMESPACE
    ]
    if not selected:
        return {"status": "missing"}
    try:
        data = _budget_blob(selected, limit=RECORD_BYTES)
        if (
            len(data) != RECORD_BYTES
            or data[:4] != b"KHD1"
            or not any(data[4:36])
            or crc32(data[:46]) != struct.unpack_from("<I", data, 46)[0]
        ):
            raise ValueError("invalid head init record envelope")
        generation, stage, outcome, phase, issue, reg, released = struct.unpack_from(
            "<IBBBBBB", data, 36
        )
        if generation == 0 or not _valid_state(stage, outcome, phase, issue, reg, released):
            raise ValueError("invalid head init record state")
    except ValueError:
        return {"status": "invalid"}
    if data[4:36].hex() != elf_sha256:
        return {"status": "different_image", "generation": generation}
    if after_generation is not None and generation <= after_generation:
        return {"status": "no_new_observation", "generation": generation}
    return {
        "status": "observed",
        "generation": generation,
        "setup_stage": SETUP_STAGES[stage],
        "outcome": OUTCOMES[outcome],
        "config_phase": PHASES[phase],
        "issue": ISSUES[issue],
        "register": f"0x{reg:02x}" if reg else None,
        "cleanup_released": bool(released),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    review = modes.add_parser("review")
    for key in ("bin", "elf", "partition-csv", "sdkconfig", "out"):
        review.add_argument(f"--{key}", required=True, type=Path)
    review.add_argument("--source-head", required=True)
    review.add_argument("--idf-head", required=True)
    read = modes.add_parser("read")
    for key in ("nvs", "idf-dir", "bin", "review"):
        read.add_argument(f"--{key}", required=True, type=Path)
    read.add_argument("--after-generation", type=int)
    args = parser.parse_args(argv)
    try:
        if args.mode == "review":
            report = review_image(
                args.bin,
                args.elf,
                args.partition_csv,
                args.sdkconfig,
                args.source_head,
                args.idf_head,
            )
            with args.out.open("x", encoding="utf-8") as destination:
                json.dump(report, destination, indent=2)
                destination.write("\n")
        else:
            bound = json.loads(args.review.read_bytes())
            image = args.bin.read_bytes()
            digest = bound["elf_sha256_bound_to_image"]
            if bound.get("kind") != KIND or hashlib.sha256(image).hexdigest() != bound.get(
                "image_sha256"
            ):
                raise ValueError("image differs from the offline review")
            _image_envelope(image, digest)
            with args.nvs.open("rb") as source:
                snapshot = source.read(NVS_BYTES + 1)
            report = inspect_snapshot(
                snapshot, _pinned_parser(args.idf_dir), digest, args.after_generation
            )
    except (OSError, ValueError, KeyError, SubprocessError):
        print(json.dumps({"status": "review_or_snapshot_rejected"}))
        return 2
    print(json.dumps(report, separators=(",", ":")))
    return 2 if report.get("status") == "invalid" else 0


if __name__ == "__main__":
    raise SystemExit(main())
