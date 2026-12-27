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


def frame(over, question="대한민국 수도는?", reply="서울이에요.", **changes):
    heard, said = question.encode(), reply.encode()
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


@pytest.mark.parametrize(
    "case, question, reply, correct",
    [
        (2, "하기 3은?", "5 곱하기 3은 15예요.", 0),
        (2, "2 더하기 3은?", "15예요.", 0),
        (2, "2 더하기 3은?", "5 곱하기 3은 15예요.", 0),
        (2, "이 더하기 삼은?", "5예요.", 1),
        (4, "몇 시간이야?", "72시간이에요.", 0),
        (4, "사흘은?", "72시간이에요.", 1),
        (5, "위성은 뭐야?", "달처럼 자연적으로 생겨요.", 0),
        (5, "지구의 위성은?", "달이에요.", 1),
    ],
)
def test_truncated_or_unrelated_answers(over, case, question, reply, correct):
    assert over.decode(frame(over, question, reply, case=case), case)[0]["correct"] == correct


def test_quiet_talker_preserves_timing(over):
    import struct

    pcm = struct.pack("<7h", -32768, -131, -1, 0, 1, 131, 32767)
    assert over.half_level(pcm) == struct.pack("<7h", -16384, -65, 0, 0, 0, 65, 16383)


def test_first_syllables_are_measured_separately(over):
    full = over.decode(frame(over, question="아니, 그거 말고 대한민국 수도는?"), 1)[0]
    assert full["onset"] and full["intent"] and full["correct"]
    partial = over.decode(frame(over), 1)[0]
    assert not partial["onset"] and partial["intent"] and partial["correct"]
    lost = over.decode(frame(over, question="어디야?"), 1)[0]
    assert not lost["onset"] and not lost["intent"] and not lost["correct"]
    ambiguous = over.decode(frame(over, question="수도는 어디야?"), 1)[0]
    assert not ambiguous["intent"] and not ambiguous["correct"]


def test_hours_before_synthesis(over, monkeypatch):
    monkeypatch.setattr(over.voice, "playable", lambda *a: False)
    monkeypatch.setattr(over.voice, "synthesize", lambda text: pytest.fail("synthesized"))
    with pytest.raises(ValueError):
        over.run(1)


def test_whole_question_needs_opt_in_and_exact_length(over):
    original = frame(over, question="아니, 그거 말고 대한민국 수도는?")
    raw = b"K" + original[1:]
    with pytest.raises(ValueError):
        over.decode(raw, 1)
    with pytest.raises(ValueError):
        over.decode(original, 1, original_ms=1700)
    with pytest.raises(ValueError):
        over.decode(raw, 1, original_ms=1750)
    with pytest.raises(ValueError):
        over.decode(b"K" + frame(over, stopped=0)[1:], 1, original_ms=1700)
    with pytest.raises(ValueError):
        over.run(0, whole_synthetic=True)
    result, _, _ = over.decode(raw, 1, original_ms=1700)
    assert "tail_ms" not in result and result["whole_ms"] == 1700
    assert result["full_input"] == result["onset"] == result["correct"] == 1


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
            assert sent[0][:1] == b"I"
            assert sent[-2:] == [b"Y\x01", b"Y\x02"]
        else:
            with pytest.raises(ValueError):
                over.run(1)
            if mode == "late":
                assert sent[-1] == b"Y\x01"
    sent.clear()
    hours = iter([True, True, True])
    incoming = iter([b"R", b"V\x01", b"V\x02", b"K" + frame(over, tail_ms=100)[1:]])
    assert over.run(1, soft=True, whole_synthetic=True)[0]["full_input"]
    assert sent[0][:1] == b"F" and sent[-2:] == [b"Y\x01", b"Y\x02"]
