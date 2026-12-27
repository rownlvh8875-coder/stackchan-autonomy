"""Read the installed Gemini firmware's numeric snapshot over an explicit USB port."""

import argparse
import time

OUTCOMES = (
    "실패",
    "재생 완료",
    "끼어들기",
    "재생 미완료",
    "무응답",
    "송신 지연",
    "응답 지연",
    "연결 끊김",
)
STORAGE = ("저장됨", "저장 대기", "RAM만 사용")
PREFIX = b"K151_LOG_V1 "


def describe(line: bytes) -> list[str]:
    if not line.startswith(PREFIX) or not line.endswith(b"\n") or len(line) > 768:
        raise ValueError
    fields = line[len(PREFIX) :].split()
    if len(fields) < 2 or any(not v.isdigit() or len(v) > 5 for v in fields):
        raise ValueError
    count, state, *values = map(int, fields)
    if count > 12 or state >= len(STORAGE) or len(values) != 9 * count:
        raise ValueError
    lines = [f"최근 {count}건 ({STORAGE[state]}), 오래된 순서, 시간 단위 ms"]
    for i in range(0, len(values), 9):
        end, signal, retry, rate, question, upload, reply, played, gaps = values[i : i + 9]
        if end >= len(OUTCOMES) or signal > 127 or retry > 3 or rate not in (8, 16):
            raise ValueError
        if max(question, upload, reply, played, gaps) > 65535:
            raise ValueError
        wifi = f"-{signal}dBm" if signal else "미측정"
        lines.append(
            f"{i // 9 + 1:2} {OUTCOMES[end]}  {wifi} {rate}kHz  질문 {question} "
            f"송신대기 {upload} 응답준비 {reply} 재생 {played} 공백 {gaps} 재시도코드 {retry}"
        )
    return lines


def read(port, clock=time.monotonic):
    deadline = clock() + 8
    next_try = 0
    while clock() < deadline:
        if clock() >= next_try:
            port.write(b"K151_LOG_V1?\n")
            next_try = clock() + 1.5
        line = port.read_until(b"\n", 768)
        if line.startswith(PREFIX):
            try:
                return describe(line)
            except ValueError:
                continue  # A clipped snapshot must never be presented as complete.
    raise TimeoutError


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="소유자의 로봇이 연결된 USB 포트")
    args = parser.parse_args()
    try:
        with serial.Serial(port=None, baudrate=115200, timeout=0.2, write_timeout=1) as port:
            port.dtr = port.rts = False
            port.port = args.port
            port.open()
            for line in read(port):
                print(line)
    except (TimeoutError, serial.SerialException):
        parser.exit(1, "응답이 없습니다. 대화가 끝난 뒤 포트와 펌웨어 버전을 확인하세요.\n")


if __name__ == "__main__":
    main()
