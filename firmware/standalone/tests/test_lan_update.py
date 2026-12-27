"""Offline update tests with throwaway keys. No Wi-Fi, COM port or real flash."""

import hashlib
import importlib
import json
import shutil
import subprocess
from contextlib import contextmanager
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_update_bounds(tmp_path):
    if not shutil.which("g++"):
        pytest.skip("g++ unavailable")
    exe = tmp_path / "lan_update_test"
    subprocess.run(
        [
            "g++",
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-I",
            ROOT / "core",
            ROOT / "tests/lan_update_test.cpp",
            "-o",
            exe,
        ],
        check=True,
        timeout=90,
    )
    subprocess.run([exe], check=True, timeout=10)


@pytest.fixture
def client(monkeypatch, tmp_path):
    pytest.importorskip("cryptography")
    monkeypatch.syspath_prepend(str(ROOT / "tools/laptop_kit"))
    u = importlib.import_module("lan_update")
    home = tmp_path / ".local/agent"
    home.mkdir(parents=True)
    monkeypatch.setattr(u, "HERE", home)
    monkeypatch.setattr(u, "SIGNER", home / "private/signer")
    monkeypatch.setattr(u, "DEVICE", home / "private/device")
    monkeypatch.setattr(u.diag, "KEY", home / "private/diag")
    monkeypatch.setattr(u.voice, "KEY", home / "private/voice")
    u.prepare()
    return u


def test_update_identity_and_signed_fields(client):
    u = client
    public = u.DEVICE.read_bytes()
    u.prepare()
    assert len(public) == 129 and public == u.DEVICE.read_bytes()
    _, key = u.keys()
    challenge = bytes(range(16))
    image = b"J" * 4096
    packet = u.header(key, challenge, b"I", "0" * 12, "a" * 12, image)
    assert len(packet) == 133
    assert packet[37:69] == hashlib.sha256(image).digest()
    signature = u.utils.encode_dss_signature(
        int.from_bytes(packet[69:101], "big"), int.from_bytes(packet[101:], "big")
    )
    key.public_key().verify(signature, packet[:69] + challenge, u.ec.ECDSA(u.hashes.SHA256()))
    with pytest.raises(ValueError):
        u.header(key, challenge, b"I", "a" * 12, "a" * 12, image)
    with pytest.raises(ValueError):
        u.header(key, challenge, b"C", "a" * 12, "a" * 12, image)
    u.DEVICE.write_bytes(public[:64] + bytes(65))
    with pytest.raises(ValueError):
        u.prepare()


def test_only_reviewed_build_is_eligible(client):
    u = client
    head = "b" * 40
    for folder in ("b/rehearsal", "b/private"):
        (u.HERE / folder).mkdir(parents=True)
    for name in ("source-head.txt", "b/private-head.txt"):
        (u.HERE / name).write_text(head, encoding="ascii")
    u.voice.KEY.write_bytes(b"v" * 64)
    u.diag.KEY.write_bytes(b"d" * 64)
    image = bytearray(4096)
    image[0] = 0xE9
    image[12] = 9
    image[23] = 1
    image[32:36] = b"\x32\x54\xcd\xab"
    image[48:60] = head[:12].encode()
    image[80 : 80 + len(u.PROJECT)] = u.PROJECT
    image[300:429] = u.DEVICE.read_bytes()
    image[500:564] = u.voice.KEY.read_bytes()
    image[600:664] = u.diag.KEY.read_bytes()
    image[-32:] = hashlib.sha256(image[:-32]).digest()
    for folder in ("b/rehearsal", "b/private"):
        (u.HERE / folder / "k151_conversation_review.bin").write_bytes(image)
    manifest = u.HERE / "b/rehearsal/review-manifest.json"
    manifest.write_text(
        json.dumps(
            dict(
                source_head=head,
                kind="LOCAL_CONTINUOUS_OWNER_REVIEW",
                private_board_policy_embedded=True,
                psram_console_and_task_config_verified=True,
                model_in_readonly_app_segment=True,
                slot_bytes=u.LIMIT + u.SECTOR,
                erase_span_bytes=4096,
                app_version=head[:12],
                image_sha256=hashlib.sha256(image).hexdigest(),
                write_bytes=len(image),
            )
        ),
        encoding="utf8",
    )
    assert u.reviewed_image(head) == image
    with pytest.raises(ValueError):
        u.reviewed_image("c" * 40)
    image[301] ^= 1
    (u.HERE / "b/private/k151_conversation_review.bin").write_bytes(image)
    with pytest.raises(ValueError):
        u.reviewed_image(head)


@pytest.mark.parametrize("fault", ["none", "slot", "interrupted", "digest"])
def test_activation_requires_verified_complete_transfer(client, monkeypatch, fault):
    u = client
    monkeypatch.setattr(u.time, "sleep", lambda _: None)
    image = b"f" * (u.WINDOW * u.SECTOR + 16)
    digest = hashlib.sha256(image).digest()
    events = []
    answers = iter(
        [
            b"R\x01" if fault == "slot" else b"R\x00",
            b"A",
            b"V" + (bytes(32) if fault == "digest" else digest),
            b"K",
        ]
    )

    class Stream:
        def send(self, data):
            if fault == "interrupted" and len(events) == 2:
                raise TimeoutError
            events.append(data)

        def receive(self, deadline):
            return next(answers)

    if fault == "none":
        u.transfer(Stream(), image, 0)
        assert b"".join(events[:-1]) == image and events[-1] == b"B" + digest
    else:
        with pytest.raises((ValueError, TimeoutError)):
            u.transfer(Stream(), image, 0)
        assert b"B" + digest not in events


@pytest.mark.parametrize(
    "fault", ["none", "old_boot", "wrong_slot", "reboot", "not_trial", "not_saved", "bad_echo"]
)
@pytest.mark.parametrize("slot", [0, 1])
def test_commit_only_after_a_stable_verified_trial(client, monkeypatch, fault, slot):
    u = client
    old, new = "a" * 12, "b" * 12
    head = "b" * 40
    monkeypatch.setattr(u.time, "sleep", lambda _: None)
    monkeypatch.setattr(u.diag, "wifi", lambda: None)
    monkeypatch.setattr(u, "reviewed_image", lambda h: b"x" * 4096)
    boots = iter(
        [
            dict(version=old, boot=1),
            dict(version=new, boot=1 if fault == "old_boot" else 2),
            dict(version=new, boot=3 if fault == "reboot" else 2),
        ]
    )
    slots = iter(
        [
            (slot, False),
            (slot if fault == "wrong_slot" else 1 - slot, fault != "not_trial"),
            (1 - slot, fault == "not_saved"),
        ]
    )
    monkeypatch.setattr(u, "ready", lambda *args: next(boots))
    monkeypatch.setattr(u, "status", lambda *args: next(slots))
    operations = []

    @contextmanager
    def open_session(op, current, target, image=None):
        operations.append(op)
        assert target == new
        if op == b"I":
            assert current == old and image
        else:
            assert current == new and not image
        yield None

    def transfer(channel, image, target):
        assert target == 1 - slot

    def echo_check(pcm, *, echo):
        from types import SimpleNamespace

        assert echo and len(pcm) == 4800 and operations == [b"I"]
        return SimpleNamespace(pcm=b"" if fault == "bad_echo" else pcm)

    monkeypatch.setattr(u.voice, "ask", echo_check)
    monkeypatch.setattr(u, "session", open_session)
    monkeypatch.setattr(u, "transfer", transfer)
    monkeypatch.setattr(u, "expect", lambda *args: None)
    if fault == "none":
        u.install(head, old)
    else:
        with pytest.raises(ValueError):
            u.install(head, old)
    assert operations == ([b"I", b"C"] if fault in ("none", "not_saved") else [b"I"])


@pytest.mark.parametrize("previous", ["192.168.1.77", "10.0.0.8", None])
def test_authenticated_address_after_boot(client, monkeypatch, previous):
    from unittest.mock import MagicMock

    u = client
    peer = u.HERE / "saved-address"
    if previous:
        peer.write_text(previous, "ascii")
    monkeypatch.setattr(u.diag, "PEER", peer)
    monkeypatch.setattr(u.diag, "keys", lambda: None)
    monkeypatch.setattr(u.socket, "socket", MagicMock())
    monkeypatch.setattr(u.time, "sleep", lambda _: None)
    targets = []

    def read_once(sock, keys, lan, host, seconds):
        targets.append(host)
        if host:
            raise TimeoutError
        return "192.168.1.55", {"state": 2}

    monkeypatch.setattr(u.diag, "read_once", read_once)
    assert u.ready(u.diag.interface("192.168.1.5/24"), u.time.monotonic() + 1) == {"state": 2}
    assert targets == ([previous, previous, None] if previous == "192.168.1.77" else [None])
    assert peer.read_text("ascii") == "192.168.1.55"


@pytest.mark.parametrize("busy", [False, True])
def test_ready_shares_the_diagnostic_slot_and_honors_deadline(client, monkeypatch, busy):
    from unittest.mock import MagicMock

    u = client
    peer = u.HERE / "saved-address"
    peer.write_text("192.168.1.55", "ascii")
    monkeypatch.setattr(u.diag, "PEER", peer)
    monkeypatch.setattr(u.diag, "keys", lambda: None)
    monkeypatch.setattr(u.socket, "socket", MagicMock())
    clock = [0.0]
    monkeypatch.setattr(u.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(u.time, "sleep", lambda delay: clock.__setitem__(0, clock[0] + delay))
    probes = []

    def read_once(sock, keys, lan, host, timeout):
        probes.append((host, clock[0]))
        if clock[0] < 0.250:
            clock[0] += timeout
            raise TimeoutError
        return host, {"state": 7 if busy else 2}

    monkeypatch.setattr(u.diag, "read_once", read_once)
    lan = u.diag.interface("192.168.1.5/24")
    if busy:
        with pytest.raises(TimeoutError):
            u.ready(lan, 1.0)
    else:
        assert u.ready(lan, 1.0) == {"state": 2}
    assert clock[0] <= 1.0
    assert len(probes) == 2 and probes[1][0] == probes[0][0] == "192.168.1.55"
    assert 0.25 <= probes[1][1] < 0.5
