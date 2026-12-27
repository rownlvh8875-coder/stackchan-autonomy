"""One paired K151 speaker interruption test. No laptop audio devices or recordings."""

import argparse
import re
import struct
import time
from array import array

import lan_voice as voice

STORY = "옛날이야기 하나 해 줘."
MOON = "달은 왜 모양이 바뀌는지 자세히 설명해 줘."
CASES = (
    (MOON, "", ""),
    (STORY, "아니 그거 말고, 대한민국의 수도는 어디야?", r"서울"),
    (MOON, "아니 그거 말고, 이 더하기 삼은 얼마야?", r"다섯|오예요|오입니다|(?<!\d)5(?!\d)"),
    (STORY, "잠깐만, 그만해.", r"알겠|그만|멈|중단|네[,.!]|그럴게"),
    (MOON, "아니 그거 말고, 사흘은 몇 시간이야?", r"(?<!\d)72(?!\d)|일흔두|칠십이"),
    (STORY, "아니 그거 말고, 지구의 자연 위성은 뭐야?", r"달(?:이|입|예|[.,!?]|$)"),
)
INTENT = (
    "",
    r"(?:대한민국|한국|우리나라).*수도",
    r"(?:2|이)(?:더하기|플러스|\+)(?:3|삼)",
    r"잠깐|그만|멈",
    r"사흘|삼일|3일",
    r"지구",
)
KEYS = (
    "case natural stopped first_ms left_ms fired blocks evidence needed overlap "
    "stop_ms tail_ms answered reply_ms self_stop error used"
).split()
REPORT = struct.Struct("!c17IHH")


def decode(data, number, *, original_ms=0):
    if len(data) < REPORT.size:
        raise ValueError("불완전한 시험 결과입니다.")
    tag, *values, heard, said = REPORT.unpack_from(data)
    expected = b"K" if original_ms else b"J"
    if tag != expected or values[0] != number or len(data) != REPORT.size + heard + said:
        raise ValueError("시험 번호 또는 결과 길이가 다릅니다.")
    row = dict(zip(KEYS, values, strict=True))
    sent = row["tail_ms"]
    if original_ms:
        if (
            sent not in (0, original_ms)
            or (sent and not row["stopped"])
            or (row["answered"] and not sent)
        ):
            raise ValueError("합성 질문 원본과 후속 입력의 길이가 다릅니다.")
        row["whole_ms"] = row.pop("tail_ms")
        row["full_input"] = int(sent == original_ms and not row["error"])
    body = data[REPORT.size :]
    question = body[:heard].decode("utf8")
    reply = body[heard:].decode("utf8")
    # The preamble can be clipped even if enough remains for a correct
    # answer. Report its recognition independently from intent and score.
    compact = re.sub(r"[\s,.!?]+", "", question)
    row["onset"] = int(number > 0 and compact.startswith("잠깐" if number == 3 else "아니"))
    row["intent"] = int(number > 0 and bool(re.search(INTENT[number], compact)))
    row["correct"] = int(
        number > 0
        and row["stopped"] == row["answered"] == 1
        and row["fired"] > 0
        and row["overlap"] >= 2
        and row["left_ms"] >= 100
        and sent >= 100
        and row["reply_ms"] >= 100
        and not row["self_stop"]
        and not row["error"]
        and row["intent"]
        and not (number == 2 and re.search(r"곱하|곱셈|빼기|나누기|[×÷]", reply))
        and bool(re.search(CASES[number][2], re.sub(r"\s+", "", reply)))
    )
    return row, question, reply


def half_level(pcm):
    """Attenuate only the test talker, preserving sample count and timing."""
    return array("h", (int(sample / 2) for sample in memoryview(pcm).cast("h"))).tobytes()


def run(number, *, soft=False, whole_synthetic=False):
    if whole_synthetic and not number:
        raise ValueError("대조 시험에는 후속 질문이 없습니다.")
    if number not in range(len(CASES)) or not voice.playable(time.time(), 120):
        raise ValueError("시험 번호 또는 한국시간 09~21시 재생 범위를 확인하세요.")
    prompt, change, _ = CASES[number]
    first = voice.synthesize(prompt)
    cut = voice.synthesize(change) if change else b""
    if soft and cut:
        cut = half_level(cut)
    pair = voice.keys()
    with voice.connect(voice.diag.wifi()) as sock:
        channel = voice.Channel(sock, pair)
        mode = b"F" if whole_synthetic else b"I"
        channel.send(struct.pack("!cII", mode, int(time.time()), number))
        if channel.receive(time.monotonic() + 6) != b"R":
            raise ValueError("시험 준비 확인 실패")
        channel.send(struct.pack("!II", len(first) // 2, len(cut) // 2))
        pcm = first + cut
        for at in range(0, len(pcm), voice.MAX_FRAME):
            channel.send(pcm[at : at + voice.MAX_FRAME])
            time.sleep(0.006)
        deadline = time.monotonic() + 126
        played = 0
        while True:
            data = channel.receive(deadline)
            if data[:1] in (b"J", b"K"):
                row, question, reply = decode(
                    data, number, original_ms=len(cut) // 48 if whole_synthetic else 0
                )
                row["soft"] = int(bool(cut) and soft)
                if not played or (row["answered"] and played != 2):
                    raise ValueError("재생 확인 횟수가 다릅니다.")
                return row, question, reply
            if (
                data != bytes((ord("V"), played + 1))
                or played >= (2 if number else 1)
                or not voice.playable(time.time(), 30)
            ):
                raise ValueError("재생 순서 또는 시간 확인 실패")
            played += 1
            channel.send(bytes((ord("Y"), played)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", type=int, choices=range(len(CASES)))
    parser.add_argument("--robot-speaker", action="store_true", required=True)
    parser.add_argument(
        "--soft", action="store_true", help="끼어드는 합성 음성만 진폭을 절반으로 낮춤"
    )
    parser.add_argument(
        "--whole-synthetic",
        action="store_true",
        help="실제 중단 및 앰프 대기 확인 뒤 노트북 합성 질문 전체를 Gemini로 한 번 전송",
    )
    args = parser.parse_args()
    try:
        row, _, _ = run(args.case, soft=args.soft, whole_synthetic=args.whole_synthetic)
    except (OSError, ValueError, voice.InvalidTag, EOFError, voice.subprocess.SubprocessError):
        parser.exit(2, "시험이 완료되지 않았습니다. 자동 재시도하지 않습니다.\n")
    print(row)
    if not (row["correct"] if args.case else row["natural"] and not row["fired"]):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
