"""No speakers, sockets or Gemini. Script the admission and playback confirmations."""

import importlib
from contextlib import nullcontext
from pathlib import Path

import pytest


@pytest.fixture
def over(monkeypatch):
    pytest.importorskip("cryptography")
    monkeypatch.syspath_prepend(str(Path(__file__).resolve().parents[1] / "tools/laptop_kit"))
    return importlib.import_module("lan_over")


def frame(over, **changes):
    heard, said = "수도는?".encode(), "서울이에요.".encode()
    values = dict.fromkeys(over.KEYS, 0)
    values.update(
        case=1,
        fired=200,
        overlap=10,
        stopped=1,
        left_ms=300,
        tail_ms=1700,
        answered=1,
        reply_ms=2200,
    )
    values.update(changes)
    return over.REPORT.pack(b"J", *values.values(), len(heard), len(said)) + heard + said


def test_strict_scoring(over):
    report = frame(over)
    assert over.decode(report, 1)[0]["correct"] == 1
    for bad in (
        {"overlap": 1},
        {"left_ms": 0},
        {"stopped": 0},
        {"self_stop": 1},
        {"fired": 0},
        {"error": 4},
        {"answered": 0},
        {"reply_ms": 99},
        {"tail_ms": 0},
    ):
        assert not over.decode(frame(over, **bad), 1)[0]["correct"]
    assert not over.decode(frame(over, case=2), 2)[0]["correct"]
    for broken in (report[:-1], report[:4], b"K" + report[1:], frame(over, case=2)):
        with pytest.raises(ValueError):
            over.decode(broken, 1)


def test_hours_before_synthesis(over, monkeypatch):
    monkeypatch.setattr(over.voice, "playable", lambda *a: False)
    monkeypatch.setattr(over.voice, "synthesize", lambda text: pytest.fail("synthesized"))
    with pytest.raises(ValueError):
        over.run(1)


def test_authenticated_playback_order(over, monkeypatch):
    v = over.voice
    sent = []
    monkeypatch.setattr(v, "synthesize", lambda text: bytes(4800))
    monkeypatch.setattr(v, "keys", lambda: None)
    monkeypatch.setattr(v.diag, "wifi", lambda: None)
    monkeypatch.setattr(v, "connect", lambda lan: nullcontext(None))

    class Channel:
        def __init__(self, *args):
            pass

        def send(self, msg):
            sent.append(msg)

        def receive(self, deadline):
            return next(incoming)

    monkeypatch.setattr(v, "Channel", Channel)
    for mode in ("complete", "late", "wrong", "extra", "missing"):
        sent.clear()
        hours = iter([True, True, mode != "late"])
        monkeypatch.setattr(v, "playable", lambda *a: next(hours))
        pattern = {
            "complete": [1, 2],
            "late": [1, 2],
            "wrong": [2],
            "extra": [1, 2, 3],
            "missing": [1],
        }[mode]
        incoming = iter([b"R", *(bytes([86, i]) for i in pattern), frame(over)])
        if mode == "complete":
            assert over.run(1)[0]["correct"]
            assert sent[-2:] == [b"Y\x01", b"Y\x02"]
        else:
            with pytest.raises(ValueError):
                over.run(1)
            if mode == "late":
                assert sent[-1] == b"Y\x01"
