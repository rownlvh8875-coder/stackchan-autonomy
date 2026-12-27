"""Export a 30-second diagnostic log as a local, self-contained phone view."""

import argparse
import json
import re
from collections.abc import Iterable
from pathlib import Path

PERIOD = 30


def number(value, low, high, types=(int,)):
    if type(value) in types and low <= value <= high:
        return value
    return None


def read_rows(lines: Iterable[str]) -> dict:
    """Keep only validated dashboard fields. A partial last write can be skipped."""
    rows = []
    skipped = 0
    last_uptime = None
    for line in lines:
        if not line.strip():
            continue
        try:
            record = json.loads(line)
        except (ValueError, RecursionError):
            record = None
        if not isinstance(record, dict):
            skipped += 1
            continue
        ts = number(record.get("ts"), 1, 4102444799)
        ok = number(record.get("ok"), 0, 1)
        if ts is None or ok is None or (rows and rows[-1]["ts"] >= ts):
            skipped += 1
            continue
        row = {"ts": ts, "ok": ok}
        missed = max(0, round((ts - rows[-1]["ts"]) / PERIOD) - 1) if rows else 0
        if ok or missed:
            row["gap"] = missed
        if ok:
            uptime = number(record.get("uptime_ms"), 0, 2**53 - 1)
            reset = uptime is not None and last_uptime is not None and uptime < last_uptime
            changed = number(record.get("boot_changed"), 0, 1)
            version = record.get("version")
            row.update(
                restart=1 if reset else changed,
                version=version
                if isinstance(version, str) and re.fullmatch("[a-f0-9]{12}", version)
                else None,
                rssi=number(record.get("rssi"), -127, -1),
                rtt_ms=number(record.get("rtt_ms"), 0, 60000, (float, int)),
                heap=number(record.get("heap"), 0, 2**32 - 1),
                uptime_ms=uptime,
            )
            if uptime is not None:
                last_uptime = uptime
        rows.append(row)
    if not rows:
        raise ValueError("읽을 수 있는 관찰 기록이 없습니다.")
    return {"rows": rows, "skipped": skipped}


def export(source: Path, target: Path) -> None:
    if target.suffix.lower() != ".html":
        raise ValueError("출력 파일은 .html로 지정해 주세요.")
    with source.open(encoding="utf-8-sig", errors="replace") as stream:
        data = read_rows(stream)
    template = Path(__file__).with_suffix(".html").read_text(encoding="utf-8")
    marker = "/*OBSERVATIONS*/null"
    if template.count(marker) != 1:
        raise ValueError("관찰 화면 서식을 확인해 주세요.")
    payload = json.dumps(data, allow_nan=False, separators=(",", ":")).replace("<", r"\u003c")
    with target.open("x", encoding="utf-8") as out:
        out.write(template.replace(marker, payload))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path, help="30초 간격 JSONL 기록")
    parser.add_argument("--output", required=True, type=Path, help="새 HTML 파일")
    args = parser.parse_args()
    try:
        export(args.input, args.output)
    except (OSError, ValueError) as error:
        parser.error(str(error))
