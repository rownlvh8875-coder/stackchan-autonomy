"""Offline first-setup recovery with synthetic IDF page and entry metadata."""

import struct
import sys
from pathlib import Path
from types import SimpleNamespace as NS
from zlib import crc32

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import continuous_operator as operator  # noqa: E402
from paid_trial_sequence import TrialStep  # noqa: E402


def budget(events=()):
    raw = b"BUD1\x01" + bytes([len(events)]) + struct.pack("<Q", max(events, default=0))
    raw += b"".join(struct.pack("<Q", t) for t in events)
    return raw + struct.pack("<I", crc32(raw))


def page(records):
    """Build a small valid v2 NVS page, keeping actual byte offsets for delta checks."""
    raw = bytearray(b"\xff" * 16384)
    raw[0:9] = struct.pack("<IIB", 0xFFFFFFFE, 0, 254)
    raw[28:32] = struct.pack("<I", crc32(raw[4:28], 0xFFFFFFFF))
    items = []
    index = 0

    def append(ns, key, kind, value, data, payload=b""):
        nonlocal index
        num = {"uint8_t": 1, "blob_data": 0x42, "blob_index": 0x48}[kind]
        chunk = 0 if kind == "blob_data" else 255
        span = 1 + (len(payload) + 31) // 32
        start = 64 + index * 32
        header = bytes((ns, num, span, chunk))
        body = key.encode().ljust(16, b"\0") + value.ljust(8, b"\xff")
        checksum = crc32(header + body, 0xFFFFFFFF)
        raw[start : start + 32] = header + struct.pack("<I", checksum) + body
        raw[start + 32 : start + 32 + len(payload)] = payload
        children = []
        for slot in range(index, index + span):
            raw[32 + slot // 4] &= ~(1 << ((slot % 4) * 2))
            if slot != index:
                addr = 64 + 32 * slot
                children.append(NS(raw=raw[addr : addr + 32], state="Written", index=slot))
        crc = crc32(payload, 0xFFFFFFFF)
        items.append(
            NS(
                state="Written",
                key=key,
                index=index,
                raw=raw[start : start + 32],
                data=data,
                children=children,
                metadata=dict(
                    namespace=ns,
                    type=kind,
                    chunk_index=chunk,
                    span=span,
                    crc=dict(
                        original=checksum, computed=checksum, data_original=crc, data_computed=crc
                    ),
                ),
            )
        )
        index += span

    for ns, key, value in records:
        if ns == 0:
            append(ns, key, "uint8_t", bytes([value]), {"value": value})
        else:
            append(
                ns,
                key,
                "blob_data",
                struct.pack("<HHI", len(value), 65535, crc32(value, 0xFFFFFFFF)),
                {"size": len(value)},
                value,
            )
            append(
                ns,
                key,
                "blob_index",
                struct.pack("<IBB", len(value), 1, 0),
                dict(size=len(value), chunk_count=1, chunk_start=0),
            )
    return bytes(raw), NS(
        pages=[
            NS(
                start_address=0,
                entries=items,
                header=dict(
                    status="Active", page_index=0, version=2, crc=dict(original=1, computed=1)
                ),
            )
        ]
    )


BASE = [(0, "other", 1), (1, "untouched", b"demo")]
FRESH = [(0, "sc_gpt", 2), (2, "budget", budget())]


def resume(monkeypatch, before, after, approved=True, *, mutate=None):
    a, pa = page(before)
    b, pb = page(after)
    if mutate:
        b = mutate(b)

    def parse(name, raw):
        return pa if bytes(raw) == a else pb

    actions = []

    class Device:
        def _open_bound(self, files):
            actions.append("open")

        def read_setup_nvs(self):
            actions.append("read")
            return b

        def __call__(self, step, files):
            actions.append(step)
            return True

        def release_preflight(self):
            if self.preflight_factory_verified:
                actions.append("released")

    monkeypatch.setattr(operator, "_pinned_parser", lambda path: parse, raising=False)
    try:
        return operator.resume_installed_setup(Device(), NS(nvs=a), Path("idf"), approved)
    finally:
        if hasattr(operator, "resume_installed_setup"):
            assert actions[:3] == ["open", TrialStep.VERIFY_APP, "read"]
            assert actions[3:] in (["released"], [TrialStep.REQUEST_FACTORY_BOOT])


@pytest.mark.parametrize("existing_ns", [False, True])
def test_resume_after_first_budget_before_owner_save(monkeypatch, existing_ns):
    before = BASE + FRESH[: int(existing_ns)]
    assert resume(monkeypatch, before, BASE + FRESH) == "resume_budget"


def test_normal_first_setup_still_works(monkeypatch):
    assert resume(monkeypatch, BASE, BASE) == "pair"


@pytest.mark.parametrize(
    "change",
    [
        "wrong_crc",
        "charged",
        "unapproved",
        "changed_other",
        "unexpected",
        "missing_again",
        "raw_delta",
        "bad_owner",
    ],
)
def test_unexpected_nvs_changes_block_pairing(monkeypatch, change):
    before, after = BASE, BASE + FRESH
    mutate = None
    if change == "wrong_crc":
        after[-1] = (2, "budget", budget()[:-1] + b"\x00")
    if change == "charged":
        after[-1] = (2, "budget", budget([1700000000]))
    if change == "changed_other":
        after[1] = (1, "untouched", b"oops")
    if change == "unexpected":
        after.append((2, "mystery", b"extra"))
    if change == "missing_again":
        before, after = after, before
    if change == "raw_delta":

        def mutate(raw):
            return raw[:-1] + b"\x00"

    if change == "bad_owner":
        after.extend([(0, "sc_owner", 3), (3, "owner_cfg_v2", b"bad")])
    with pytest.raises(ValueError):
        resume(monkeypatch, before, after, change != "unapproved", mutate=mutate)


def test_existing_owner_goes_to_local_unlock_only(monkeypatch):
    envelope = b"KCP2" + bytes(16) + b"KCR1" + bytes(347)
    after = BASE + FRESH + [(0, "sc_owner", 3), (3, "owner_cfg_v2", envelope)]
    assert resume(monkeypatch, BASE, after) == "unlock"


def test_retry_finding_saved_setup_ends_without_another_pairing(tmp_path, monkeypatch):
    launches = []

    def failed_attempt(*args, **kwargs):
        launches.append(1)
        assert len(launches) == 1
        return NS(returncode=1)

    monkeypatch.setattr(operator.subprocess, "run", failed_attempt)
    monkeypatch.setattr("builtins.input", lambda prompt: "r")
    args = NS(review_dir=tmp_path, port="mock", reuse_openai_env=None, reuse_connected_wifi=False)
    assert operator._setup(
        args, NS(speech_model="gpt-realtime-2.1-mini"), lambda: True, lambda: "unlock"
    )
    assert len(launches) == 1


def test_setup_read_is_bounded_and_quiet(capsys):
    def read(chip, offset, size, no_progress):
        assert offset == 0x9000 and size == 16384 and no_progress
        print("synthetic ROM output")
        return bytes(size - 1)

    adapter = NS(cmds=NS(read_flash=read), chip=object())
    with pytest.raises(ValueError):
        operator._RomPaidTrial.read_setup_nvs(adapter)
    assert capsys.readouterr().out == ""
