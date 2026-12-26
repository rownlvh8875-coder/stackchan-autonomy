"""Offline tests of the paired read-only diagnostic path. No network or real device key."""

import importlib
import os
import shutil
import socket
import struct
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_lan_gate(tmp_path):
    if not shutil.which("g++"):
        pytest.skip("g++ unavailable")
    exe = tmp_path / "lan_gate"
    subprocess.run(
        [
            "g++",
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-I",
            str(ROOT / "core"),
            str(ROOT / "tests/lan_diag_test.cpp"),
            "-o",
            str(exe),
        ],
        check=True,
        timeout=90,
    )
    subprocess.run([str(exe)], check=True, timeout=10)


@pytest.fixture
def client(monkeypatch, tmp_path):
    pytest.importorskip("cryptography")
    monkeypatch.syspath_prepend(str(ROOT / "tools/laptop_kit"))
    module = importlib.import_module("lan_diag")
    agent = tmp_path / ".local/agent"
    agent.mkdir(parents=True)
    monkeypatch.setattr(module, "HERE", agent)
    monkeypatch.setattr(module, "KEY", agent / "private/k151-lan.key")
    module.prepare()
    return module


def test_pair_does_not_replace_existing_material(client):
    saved = client.KEY.read_bytes()
    assert len(saved) == 64 and saved[:32] != saved[32:]
    client.prepare()
    assert client.KEY.read_bytes() == saved
    client.KEY.write_bytes(b"incomplete")
    with pytest.raises(ValueError):
        client.prepare()


def test_private_wifi_only(client):
    lan = client.interface("192.168.1.5/24")
    assert client.peer(lan, "192.168.1.2") == "192.168.1.2"
    for invalid in ("192.168.1.255", "192.168.1.5", "192.168.2.1", "127.0.0.1", "8.8.8.8"):
        with pytest.raises(ValueError):
            client.peer(lan, invalid)
    with pytest.raises(ValueError):
        client.interface("8.8.8.8/24")


def test_authenticated_roundtrip_and_rejection(client):
    read, write = client.keys()
    origin = ("192.168.1.5", 52311)
    req = client.query(read, origin)
    assert len(req) == 42 and req[:4] == b"JDQ1"
    decoded = read.decrypt(req[4:16], req[16:], req[:4])
    assert struct.unpack("!I4sH", decoded)[1:] == (socket.inet_aton(origin[0]), origin[1])

    def response(log):
        text = b"J1 abcdef123456 1 3210 2 -65 100 1 0 2 2 0 2 30 0 0 0 0 0\n" + log
        nonce = os.urandom(12)
        return b"JDR1" + nonce + write.encrypt(nonce, text, req)

    packet = response(b"K151_LOG_V1 1 0 1 65 0 16 2110 0 343 1100 0\n")
    row = client.decode(write, packet, req)
    assert (row["rssi"], row["state"], row["turns"]) == (-65, 2, 2)
    for key, frame, request in (
        (read, packet, req),
        (write, packet[:-1], req),
        (write, packet, client.query(read, origin)),
    ):
        with pytest.raises(client.InvalidTag):
            client.decode(key, frame, request)
    with pytest.raises(ValueError):
        client.decode(write, response(b"K151_LOG_V1 12 0 1\n"), req)
    assert client.summary([], 5)["missed"] == 5
    data = [dict(rtt_ms=t, rssi=-65, boot=b) for t, b in [(5, 1), (10, 1), (60, 2)]]
    assert client.summary(data, 4) == dict(
        samples=4,
        received=3,
        missed=1,
        median_ms=10,
        p95_ms=60,
        min_rssi=-65,
        max_rssi=-65,
        reboots=1,
    )
