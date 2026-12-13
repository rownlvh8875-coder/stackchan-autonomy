"""Inspect the allowlisted trial budget records in an in-memory NVS snapshot."""

import argparse
import hashlib
import json
import os
import struct
import subprocess
from collections.abc import Callable
from pathlib import Path
from typing import Any
from zlib import crc32

from check_idf_build import EXPECTED_IDF_SHA
from esp_app_image import NVS_BYTES

PAGE_BYTES = 0x1000
VENDOR_PARSER = "components/nvs_flash/nvs_partition_tool/nvs_parser.py"
SETUP_STARTUP_KEY = "setup_startup"
SETUP_STARTUP_SCOPE = f"sc_gpt/{SETUP_STARTUP_KEY}"
SETUP_STARTUP_MARKER = b"K151_SETUP_STARTUP_NVS_V1\x00"


def _written_entries(snapshot: bytes, partition: Any) -> list:
    entries = []
    page_indices = set()
    for page in partition.pages:
        header = page.header
        if header["status"] == "Empty":
            start = page.start_address
            if snapshot[start : start + PAGE_BYTES] != b"\xff" * PAGE_BYTES:
                raise ValueError("unresolved empty NVS page")
            continue
        sequence = header["page_index"]
        if (
            header["status"] not in {"Active", "Full"}
            or header["version"] not in {1, 2}
            or header["crc"]["original"] != header["crc"]["computed"]
            or sequence in page_indices
        ):
            raise ValueError("unresolved NVS page")
        page_indices.add(sequence)
        for item in page.entries:
            if item.state not in {"Written", "Erased", "Empty"}:
                raise ValueError("unresolved NVS entry state")
            if item.state != "Written":
                continue
            crc = item.metadata["crc"]
            if (
                crc["original"] != crc["computed"]
                or item.metadata["span"] != 1 + len(item.children)
                or any(child.state != "Written" for child in item.children)
            ):
                raise ValueError("unresolved NVS entry")
            entries.append(item)
    return entries


def _chunk_payload(chunk: Any, limit: int) -> bytes:
    size = chunk.data["size"]
    crc = chunk.metadata["crc"]
    payload = b"".join(child.raw for child in chunk.children)[:size]
    if (
        not 0 < size <= limit
        or len(payload) != size
        or crc["data_original"] != crc["data_computed"]
        or crc32(payload, 0xFFFFFFFF) != crc["data_original"]
    ):
        raise ValueError("unresolved budget blob data")
    return payload


def _budget_blob(items: list, limit: int = 818) -> bytes:
    if len(items) == 1 and items[0].metadata["type"] == "blob":
        return _chunk_payload(items[0], limit)
    by_type = {kind: [] for kind in ("blob_index", "blob_data")}
    for item in items:
        kind = item.metadata["type"]
        if kind not in by_type:
            raise ValueError("unexpected budget item type")
        by_type[kind].append(item)
    if len(by_type["blob_index"]) != 1:
        raise ValueError("missing or duplicate budget blob index")
    index = by_type["blob_index"][0].data
    chunks = sorted(by_type["blob_data"], key=lambda item: item.metadata["chunk_index"])
    start = index["chunk_start"]
    expected = list(range(start, start + index["chunk_count"]))
    if start not in (0, 128) or [c.metadata["chunk_index"] for c in chunks] != expected:
        raise ValueError("missing, duplicate or unexpected budget chunk")
    if not 0 < index["size"] <= limit:
        raise ValueError("budget blob size out of bounds")
    payload = b"".join(_chunk_payload(chunk, limit) for chunk in chunks)
    if len(payload) != index["size"]:
        raise ValueError("budget blob size mismatch")
    return payload


def _ledger_sha256(payload: bytes) -> str:
    # Match BudgetLedger::restore in standalone_core.hpp.
    if not 18 <= len(payload) <= 818 or payload[:5] != b"BUD1\x01":
        raise ValueError("invalid budget ledger header")
    count = payload[5]
    if len(payload) != 18 + count * 8 or crc32(payload[:-4]) != int.from_bytes(
        payload[-4:], "little"
    ):
        raise ValueError("invalid budget ledger size or checksum")
    last, *events = struct.unpack_from(f"<{count + 1}Q", payload, 6)
    if (not events and last != 0) or (
        events and (events[0] == 0 or events[-1] > last or events != sorted(events))
    ):
        raise ValueError("invalid budget ledger chronology")
    return hashlib.sha256(payload).hexdigest()


def _partition_entries(snapshot: bytes, parse: Callable[[str, bytearray], Any]) -> tuple:
    if len(snapshot) != NVS_BYTES:
        raise ValueError("NVS snapshot size rejected")
    partition = parse("trial", bytearray(snapshot))
    entries = _written_entries(snapshot, partition)
    namespaces = {}
    names = set()
    for item in entries:
        if item.metadata["namespace"] != 0:
            continue
        namespace = item.data["value"]
        if (
            item.metadata["type"] != "uint8_t"
            or not 1 <= namespace <= 254
            or item.key in names
            or namespace in namespaces
        ):
            raise ValueError("unresolved NVS namespace")
        names.add(item.key)
        namespaces[namespace] = item.key
    return partition, entries, namespaces


def _namespace_entries(snapshot: bytes, parse: Callable[[str, bytearray], Any]) -> tuple:
    _, entries, namespaces = _partition_entries(snapshot, parse)
    return entries, namespaces


def _only_setup_appends(before: bytes, after: bytes, partition, spaces: dict) -> bool:
    """Replay only additions to unused slots. Reject erasure, moved or edited records."""
    expected = bytearray(before)
    for page in partition.pages:
        base = page.start_address
        if page.header["status"] == "Empty":
            continue
        added = False
        for item in page.entries:
            if item.state != "Written":
                continue
            ns = item.metadata["namespace"]
            if not (
                (ns == 0 and item.key in {"sc_gpt", "sc_owner"})
                or (spaces.get(ns) == "sc_gpt" and item.key == "budget")
            ):
                continue
            for part in [item, *item.children]:
                offset = base + 64 + 32 * part.index
                bitmap = base + 32 + part.index // 4
                shift = 2 * (part.index % 4)
                if (before[bitmap] >> shift) & 3 != 3:
                    continue  # All previously occupied slots must remain byte-identical.
                if before[offset : offset + 32] != b"\xff" * 32:
                    return False
                expected[bitmap] &= ~(1 << shift)
                expected[offset : offset + 32] = part.raw
                added = True
        if added and before[base : base + PAGE_BYTES] == b"\xff" * PAGE_BYTES:
            # A newly allocated IDF page already passed the header CRC and sequence checks.
            expected[base : base + 32] = after[base : base + 32]
        elif (
            added
            and before[base : base + 4] == b"\xfe\xff\xff\xff"
            and page.header["status"] == "Full"
        ):
            expected[base] = 0xFC
    return expected == after


def continuous_setup_action(before: bytes, current: bytes, parse, allow_first_budget: bool) -> str:
    """Decide USB pairing eligibility only. The device still checks consent and durable state."""
    _, prior, old_spaces = _partition_entries(before, parse)
    partition, entries, spaces = _partition_entries(current, parse)

    def select(rows, names, namespace, key):
        return [
            item
            for item in rows
            if names.get(item.metadata["namespace"]) == namespace and item.key == key
        ]

    owners = select(entries, spaces, "sc_owner", "owner_cfg_v2")
    budgets = select(entries, spaces, "sc_gpt", "budget")
    budget = _budget_blob(budgets) if budgets else None
    if budget is not None:
        _ledger_sha256(budget)
    if owners:
        # KCP2 + 16-byte salt + KCR1 + nonce + sealed settings + tag.
        # Only the robot can authenticate and decrypt the record. Never re-pair here.
        owner = _budget_blob(owners, 371)
        if budget is None or len(owner) != 371 or owner[:4] != b"KCP2" or owner[20:24] != b"KCR1":
            raise ValueError("unverified owner record")
        return "unlock"
    if current == before:
        return "pair"
    if (
        allow_first_budget is not True
        or budget is None
        or len(budget) != 18
        or select(prior, old_spaces, "sc_gpt", "budget")
        or select(prior, old_spaces, "sc_owner", "owner_cfg_v2")
        or not _only_setup_appends(before, current, partition, spaces)
    ):
        raise ValueError("unverified change to setup state")
    return "resume_budget"


def inspect_snapshot(
    snapshot: bytes,
    parse: Callable[[str, bytearray], Any],
    *,
    require_fresh_reboot_trial: bool = False,
) -> dict:
    entries, namespaces = _namespace_entries(snapshot, parse)
    if require_fresh_reboot_trial and any(
        (namespaces.get(item.metadata["namespace"]), item.key)
        in (("sc_gpt", "trial_ckpt"), ("sc_gpt", SETUP_STARTUP_KEY), ("sc_owner", "owner_cfg_v2"))
        for item in entries
    ):
        raise ValueError("preexisting trial state in NVS")
    selected = [
        item
        for item in entries
        if item.key == "budget" and namespaces.get(item.metadata["namespace"]) == "sc_gpt"
    ]
    return {
        "kind": "LOCAL_NVS_BUDGET_BASELINE",
        "pretrial_nvs_sha256": hashlib.sha256(snapshot).hexdigest(),
        "trial_budget_must_be_missing": not selected,
        "trial_budget_sha256": _ledger_sha256(_budget_blob(selected)) if selected else None,
        "current_device_verified": False,
        "provisioning_authorized": False,
    }


def inspect_trial_evidence(
    snapshot: bytes, parse: Callable[[str, bytearray], Any], reviewed_app: bytes
) -> dict:
    entries, namespaces = _namespace_entries(snapshot, parse)
    fields = {"budget": [], "trial_ckpt": [], SETUP_STARTUP_KEY: []}
    for item in entries:
        if namespaces.get(item.metadata["namespace"]) == "sc_gpt" and item.key in fields:
            fields[item.key].append(item)
    if SETUP_STARTUP_MARKER not in reviewed_app:
        return _trial_budget_evidence(fields, reviewed_app)
    startup = _setup_startup_evidence(fields[SETUP_STARTUP_KEY], reviewed_app)
    try:
        budget = _trial_budget_evidence(fields, reviewed_app)
    except ValueError:
        budget = {"budget_status": "invalid"}
    return {**budget, "setup_startup": startup}


def _setup_startup_evidence(items: list, reviewed_app: bytes) -> dict:
    if not items:
        return {"status": "missing"}
    stages = (
        "not_shown",
        "checking_head_sensor",
        "keep_head_clear",
        "ready_for_touch",
        "touch_seen_holding",
        "hold_accepted_lift",
        "hello_queued",
    )
    queues = ("not_attempted", "uncertain", "rejected", "queued")
    try:
        record = _budget_blob(items, limit=43)
        if (
            len(record) != 43
            or record[:4] != b"KSD1"
            or crc32(record[:-4]) != int.from_bytes(record[-4:], "little")
        ):
            raise ValueError("invalid setup receipt envelope")
        trial_id = record[4:36]
        lcd, usb, flags = record[36:39]
        if (
            not any(trial_id)
            or trial_id not in reviewed_app
            or flags not in (0, 1)
            or (lcd == 6 and usb != 3)
        ):
            raise ValueError("invalid setup receipt state or identity")
        return {
            "status": "observed",
            "last_lcd": stages[lcd],
            "hello_queue": queues[usb],
            "lcd_complete": bool(flags),
        }
    except (ValueError, IndexError):
        return {"status": "invalid"}


def _trial_budget_evidence(fields: dict, reviewed_app: bytes) -> dict:
    if not fields["budget"]:
        if fields["trial_ckpt"]:
            raise ValueError("trial checkpoint without a budget")
        return {"budget_phase": "missing", "reserved_turns": None, "checkpoint": "missing"}

    # Match PersistentGuard's BTR1 wrapper and the already-bound trial image.
    wire = _budget_blob(fields["budget"], limit=860)
    if not wire.startswith(b"BTR1"):
        _ledger_sha256(wire)
        if fields["trial_ckpt"]:
            raise ValueError("trial checkpoint without a trial budget")
        return {"budget_phase": "plain_budget", "reserved_turns": None, "checkpoint": "missing"}
    if len(wire) < 60 or crc32(wire[:-4]) != int.from_bytes(wire[-4:], "little"):
        raise ValueError("invalid reboot trial budget")
    phase, used = wire[4:6]
    trial_id = wire[6:38]
    if not any(trial_id) or trial_id not in reviewed_app:
        raise ValueError("trial budget does not match the reviewed image")
    allowed = {
        1: ("before_reboot", (0, 1)),
        2: ("reboot_ready", (1,)),
        3: ("after_reboot", (1, 2, 3)),
    }
    if phase not in allowed or used not in allowed[phase][1]:
        raise ValueError("invalid trial budget phase or reservation count")
    budget = wire[38:-4]
    _ledger_sha256(budget)
    checkpoint = "missing"
    if fields["trial_ckpt"]:
        checkpoint_wire = _budget_blob(fields["trial_ckpt"], limit=850)
        if checkpoint_wire[:32] != trial_id:
            raise ValueError("trial checkpoint identity differs")
        _ledger_sha256(checkpoint_wire[32:])
        checkpoint = "matches_budget" if checkpoint_wire[32:] == budget else "previous_budget"
    return {"budget_phase": allowed[phase][0], "reserved_turns": used, "checkpoint": checkpoint}


def inspect_pinned_trial_evidence(snapshot: bytes, idf_dir: Path, reviewed_app: bytes) -> dict:
    return inspect_trial_evidence(snapshot, _pinned_parser(idf_dir), reviewed_app)


def _pinned_parser(idf_dir: Path) -> Callable[[str, bytearray], Any]:
    # Load the pinned Git object directly, never a mutable working-tree copy.
    source = subprocess.run(
        ["git", "-C", str(idf_dir), "show", f"{EXPECTED_IDF_SHA}:{VENDOR_PARSER}"],
        capture_output=True,
        check=True,
        timeout=10,
    ).stdout
    namespace: dict[str, Any] = {"__name__": "pinned_idf_nvs_parser"}
    exec(compile(source, VENDOR_PARSER, "exec"), namespace)
    return namespace["NVS_Partition"]


def inspect_pinned_snapshot(
    path: Path, idf_dir: Path, *, require_fresh_reboot_trial: bool = False
) -> dict:
    with path.open("rb") as snapshot:
        return inspect_snapshot(
            snapshot.read(NVS_BYTES + 1),
            _pinned_parser(idf_dir),
            require_fresh_reboot_trial=require_fresh_reboot_trial,
        )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("idf-dir", "snapshot", "out"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    args = parser.parse_args()
    if "CI" in os.environ:
        parser.error("the NVS budget baseline requires local execution")
    try:
        report = inspect_pinned_snapshot(args.snapshot, args.idf_dir)
        with args.out.open("x", encoding="utf-8") as output:
            output.write(json.dumps(report, indent=2) + "\n")
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        print("LOCAL_NVS_BUDGET_BASELINE_REJECTED")
        return 2
    print("LOCAL_NVS_BUDGET_BASELINE_WRITTEN_NO_AUTHORIZATION")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
