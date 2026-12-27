"""Only synthetic radio measurements. No device, browser, or network required."""

import importlib
import json
from pathlib import Path

import pytest


@pytest.fixture
def status(monkeypatch):
    monkeypatch.syspath_prepend(str(Path(__file__).parents[1] / "tools" / "laptop_kit"))
    return importlib.import_module("jarvis_status")


def probe(ts=1798374032, **fields):
    return json.dumps(
        dict(
            ts=ts,
            ok=1,
            rssi=-42,
            rtt_ms=15.5,
            uptime_ms=74000,
            boot_changed=0,
            heap=132700,
            version="abcdef123456",
        )
        | fields
    )


def test_minimal_export(status, tmp_path):
    secret = "</script><script>private_text()</script>"
    source = tmp_path / "observations.jsonl"
    source.write_text(
        "\n".join(
            [
                probe(note=secret, version=secret, wakes=88),
                probe(1798374062, ok=0, error=secret),
                probe(1798374092),
            ]
        ),
        encoding="utf8",
    )
    target = tmp_path / "report.html"
    status.export(source, target)
    html = target.read_text(encoding="utf8")
    assert "private_text" not in html and "wakes" not in html
    assert "abcdef123456" in html and "connect-src 'none'" in html
    assert "https://" not in html and "fetch(" not in html and "/*OBSERVATIONS*/" not in html
    assert html.count("</script>") == 1
    with pytest.raises(FileExistsError):
        status.export(source, target)


def test_failures_gaps_and_bad_tail(status):
    start = 1798374032
    data = status.read_rows(
        [
            probe(),
            probe(start + 30, ok=0),
            probe(start + 120, uptime_ms=10),
            probe(start + 150, boot_changed=1),
            '{"ts":',
            "[]",
            probe(start - 1),
        ]
    )
    assert data["skipped"] == 3
    a, b, c, d = data["rows"]
    assert a["rssi"] == -42 and a["rtt_ms"] == 15.5
    assert b == {"ts": start + 30, "ok": 0}
    assert c["gap"] == 2 and c["restart"] == 1
    assert d["gap"] == 0 and d["restart"] == 1


@pytest.mark.parametrize("bad", [True, "bad", 999, None, float("nan"), float("inf")])
def test_invalid_signal_is_unknown_not_zero(status, bad):
    row = status.read_rows([probe(rssi=bad)])["rows"][0]
    assert row["rssi"] is None and row["ok"] == 1


def test_failure_only_and_invalid_data(status):
    assert status.read_rows(['{"ts":1798374032,"ok":0}'])["rows"] == [{"ts": 1798374032, "ok": 0}]
    with pytest.raises(ValueError):
        status.read_rows(["invalid", "{}", probe(ok="1"), probe(-1)])
