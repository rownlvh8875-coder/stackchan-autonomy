"""The laptop kit clears only images it installed and never ships the owner's policy."""

import hashlib
import importlib
import re
import shutil
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1] / "tools"
KIT = TOOLS / "laptop_kit"
START, SIZE = 0x510000, 5_177_344


@pytest.fixture
def kit(tmp_path, monkeypatch):
    pytest.importorskip("serial")
    home = tmp_path / "repo/.local/agent"
    home.mkdir(parents=True)
    for name in ("phase1.py", "phase2.py", "phase3.py"):
        shutil.copy(KIT / name, home)
    (home / "source-head.txt").write_text("a" * 40 + "\n")
    monkeypatch.syspath_prepend(str(TOOLS))
    monkeypatch.syspath_prepend(str(home))
    for name in ("phase1", "phase2", "phase3"):
        monkeypatch.delitem(sys.modules, name, raising=False)
    phase3 = importlib.import_module("phase3")
    monkeypatch.setattr(phase3, "tools", lambda: None)
    yield phase3
    for name in ("phase1", "phase2", "phase3"):
        sys.modules.pop(name, None)


@pytest.mark.parametrize("current", ["factory", "backup", "ours", "unknown"])
def test_only_known_images_are_replaced(kit, monkeypatch, current):
    import paid_trial_operator
    import paid_trial_rom

    stock, ours, other = b"\xe9stock" * 9, b"\xe9ours" * 9, b"\xe9other" * 9
    flash = bytearray(b"\xff" * 0x1000000)
    flash[START : START + len(stock)] = stock
    kit.p2.FACTORY.mkdir(parents=True)
    (kit.p2.FACTORY / "factory-a.bin").write_bytes(flash)
    kit.BACKUP.mkdir()
    (kit.BACKUP / "board-reference.log").write_text("MAC: 02:00:00:00:00:01\n")
    backup = bytearray(flash)
    backup[START : START + len(other)] = other
    (kit.BACKUP / "ota1-before.bin").write_bytes(backup[START : START + SIZE])
    (kit.HERE / "review").mkdir()
    (kit.HERE / "review/k151_conversation_review.bin").write_bytes(ours)
    kit.REVIEW.mkdir()
    image = {"factory": stock, "backup": other, "ours": ours, "unknown": b"\xe9unknown"}[current]
    if current != "factory":
        flash[START : START + SIZE] = b"\xff" * SIZE
        flash[START : START + len(image)] = image
    if current == "ours":
        flash[START + SIZE - 4096 : START + SIZE] = b"s" * 4096  # Installed settings
    writes = []

    class Adapter:
        def __init__(self, *_):
            self.chip = self

        def _open_bound(self, _):
            pass

        def read_setup_nvs(self):
            return b"n" * 0x4000

        def flash_md5sum(self, at, size):
            return hashlib.md5(flash[at : at + size]).hexdigest()

        def _write(self, at, data):
            writes.append((at, len(data)))
            flash[at : at + len(data)] = data

        def _verify(self, at, data):
            assert flash[at : at + len(data)] == data

        def close(self):
            pass

    monkeypatch.setattr(paid_trial_rom, "_RomPaidTrial", Adapter)
    monkeypatch.setattr(paid_trial_operator, "_windows_port_available", lambda _: True)
    if current == "unknown":
        with pytest.raises(RuntimeError):
            kit.child_restore()
        assert not writes and not (kit.REVIEW / "nvs-now.bin").exists()
        return
    kit.child_restore()
    assert writes == ([] if current == "factory" else [(START, SIZE)])
    assert (
        bytes(flash[START : START + SIZE])
        == (kit.p2.FACTORY / "factory-a.bin").read_bytes()[START : START + SIZE]
    )
    assert (kit.REVIEW / "nvs-now.bin").stat().st_size == 0x4000


def test_owner_values_stay_out_of_the_repository():
    text = "".join(p.read_text(encoding="utf-8") for p in KIT.iterdir() if p.is_file())
    assert "K151ConversationPolicy{" not in text
    assert not re.search(
        r"(?i)(?:[0-9a-f]{2}:){5}[0-9a-f]{2}|[a-z]:\\\\?users|sk-[a-z0-9]{8}", text
    )
    assert not (KIT / "owner_policy.py").exists()
