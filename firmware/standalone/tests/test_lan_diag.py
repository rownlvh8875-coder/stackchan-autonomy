"""Offline tests of the paired read-only diagnostic path. No network or real device key."""

import importlib
import os
import shutil
import socket
import struct
import subprocess
from pathlib import Path
from unittest.mock import MagicMock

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


def test_wifi_filters_and_fallback(client, monkeypatch):
    monkeypatch.setattr(client, "os", type("Windows", (), {"name": "nt"}))
    monkeypatch.setattr(client, "_windows_wifi", lambda: ["192.168.1.5/24"])
    assert client.wifi() == client.interface("192.168.1.5/24")
    for rows in [[], ["192.168.1.5/24", "192.168.1.6/24"], ["8.8.8.8/24"]]:
        monkeypatch.setattr(client, "_windows_wifi", lambda values=rows: values)
        with pytest.raises(ValueError):
            client.wifi()

    def unavailable():
        raise OSError

    monkeypatch.setattr(client, "_windows_wifi", unavailable)
    monkeypatch.setattr(client, "_powershell_wifi", lambda: ["192.168.1.7/24"])
    assert client.wifi() == client.interface("192.168.1.7/24")


def test_private_wifi_only(client):
    lan = client.interface("192.168.1.5/24")
    assert client.peer(lan, "192.168.1.2") == "192.168.1.2"
    for invalid in ("192.168.1.255", "192.168.1.5", "192.168.2.1", "127.0.0.1", "8.8.8.8"):
        with pytest.raises(ValueError):
            client.peer(lan, invalid)
    with pytest.raises(ValueError):
        client.interface("8.8.8.8/24")


def test_playback_cue_requires_continuous_playback(client):
    events = []
    states = iter([15, 5, 7, 8, 7, None, 7, 7, 7, 7, 7])
    now = [0.0]

    def step(delay, terminal):
        assert terminal == "4 (8|19|2)"
        now[0] += delay
        return False

    def read():
        state = next(states)
        if state is None:
            raise TimeoutError
        return {"state": state, "turns": 7, "rssi": -65}

    assert client.playback_cue(step, lambda *e: events.append(e), read, lambda: now[0])
    assert len([e for e in events if e[0] == "playback detected"]) == 3
    assert events[-1][0] == "over cue" and events[-1][1] >= 0.93


@pytest.mark.parametrize("ended", [True, False])
def test_no_cue_after_usb_end_or_missing_status(client, ended):
    now = [0.0]

    def step(delay, _):
        now[0] += delay
        return ended

    def read():
        assert not ended
        raise TimeoutError

    assert not client.playback_cue(step, lambda *_: None, read, lambda: now[0])
    assert now[0] < (1 if ended else 23)


@pytest.mark.parametrize("change", [{"boot": 2}, {"version": "f" * 12}])
def test_monitor_stops_on_device_change(client, change, monkeypatch):
    target = "192.168.1.2"
    saved = client.HERE / "peer"
    saved.write_text(target, encoding="ascii")
    sock = MagicMock()
    monkeypatch.setattr(client, "PEER", saved)
    monkeypatch.setattr(client, "wifi", lambda: client.interface("192.168.1.5/24"))
    monkeypatch.setattr(client.socket, "socket", lambda *args: sock)
    start = dict(state=2, boot=1, version="a" * 12)
    samples = iter([start, dict(start, state=7), dict(start, **change)])

    def read(probe, pair, lan, host, timeout):
        assert host == target
        return host, next(samples)

    monkeypatch.setattr(client, "read_once", read)
    with pytest.raises(RuntimeError), client.playback_monitor() as status:
        assert status()["state"] == 7
        status()
    sock.__exit__.assert_called_once()


def test_authenticated_roundtrip_and_rejection(client):
    read, write = client.keys()
    origin = ("192.168.1.5", 52311)
    req = client.query(read, origin)
    assert len(req) == 42 and req[:4] == b"JDQ1"
    decoded = read.decrypt(req[4:16], req[16:], req[:4])
    assert struct.unpack("!I4sH", decoded)[1:] == (socket.inet_aton(origin[0]), origin[1])

    def response(log, extension=None):
        text = b"J1 abcdef123456 1 3210 2 -65 100 1 0 2 2 0 2 30 0 0 0 0 0\n" + log
        if extension is not None:
            text = text.replace(b"J1", b"J2", 1).replace(b"\n", extension + b"\n", 1)
        nonce = os.urandom(12)
        return b"JDR1" + nonce + write.encrypt(nonce, text, req)

    packet = response(b"K151_LOG_V1 1 0 1 65 0 16 2110 0 343 1100 0\n")
    row = client.decode(write, packet, req)
    assert (row["rssi"], row["state"], row["turns"]) == (-65, 2, 2)
    assert "lead_ms" not in row
    log = row["log"].encode("ascii")
    lead = client.decode(write, response(log, b" 3 1200"), req)
    assert (lead["lead_count"], lead["lead_ms"]) == (3, 1200)
    for invalid in (b"", b" 1", b" -1 20", b" 1 1201", b" 2 1210", b" 3 35", b" 0 0 0"):
        with pytest.raises(ValueError):
            client.decode(write, response(log, invalid), req)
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
