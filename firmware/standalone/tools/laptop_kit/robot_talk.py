"""Talk to the installed robot with the laptop's voice and write down the robot's own numbers.

usage: robot_talk.py PORT [first] [quiet] [over|over-sync] [fast] [look] [chat] [uptime] [wait]

quiet   eight questions in one conversation; the robot must not interrupt itself
over    five answers that the laptop talks over
over-sync    same five trials, timed from authenticated Wi-Fi playback status
fast    replies that begin 0.1 to 0.9 s after an answer
look    camera requests
first   sound near the robot until it starts to talk by itself
chat    four short questions
uptime  eleven minutes of silence first; wait: not before 09:05
Uses no microphone here. Every question is one paid or counted turn. show_talk.py
prints the result. What the numbers mean is in docs/HANDOFF.ko.md.
"""

import json
import re
import sys
import time
import wave
import winsound
from contextlib import nullcontext
from pathlib import Path

HERE = Path(__file__).parent
sys.path[:0] = [str(HERE), str(HERE / "src/firmware/standalone/tools")]
import speech_check  # noqa: E402
from run_report import windows_port  # noqa: E402

T = HERE / "talk"
T.mkdir(exist_ok=True)
(HERE / "bench").mkdir(exist_ok=True)
speech_check.LINES = (
    ("wake.wav", "ko-KR", "자비스"),
    ("weather.wav", "ko-KR", "오늘 서울 날씨 어때?"),
    ("joke.wav", "ko-KR", "재미있는 이야기 하나 해 줘."),
    ("capital.wav", "ko-KR", "호주의 수도는 어디야?"),
    ("cheer.wav", "ko-KR", "오늘 기분이 좀 우울해. 응원해 줘."),
    ("story.wav", "ko-KR", "옛날이야기 하나 해 줘."),
    ("space.wav", "ko-KR", "달은 왜 모양이 바뀌는지 자세히 설명해 줘."),
    ("stop.wav", "ko-KR", "잠깐만, 그만해."),
    ("change.wav", "ko-KR", "아니 그거 말고, 지금 몇 시야?"),
    # A question mark inserts a long pause before the actual camera request.
    ("see_once.wav", "ko-KR", "이거 뭐야 카메라로 좀 봐 줘."),
    ("see2.wav", "ko-KR", "지금 앞에 뭐가 보이는지 카메라로 봐 줘."),
    ("bye.wav", "ko-KR", "이제 그만 이야기하자. 잘 있어."),
    (
        "near1.wav",
        "ko-KR",
        "오늘 아침에는 밥을 먹고 나서 설거지를 하고 빨래를 돌려야겠다. 날이 추우니까 창문은 조금만 열어 두자.",
    ),
)
speech_check.LINES = tuple(line for line in speech_check.LINES if not (T / line[0]).is_file())
if speech_check.LINES:
    assert speech_check.make_lines(T)
opener, port, buf, state = windows_port(sys.argv[1]), None, b"", ""
out = HERE / "bench/talk.json"
log = []
t0 = time.monotonic()
last_turn = None
stage = "?"
fired = False


def note(*w):
    log.append([round(time.monotonic() - t0, 1), *w])
    out.write_text(json.dumps(log), "utf-8")


def step(seconds, until=None):
    global port, buf, state, last_turn, stage, fired
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            if port is None:
                port = opener()
                time.sleep(0.2)
                continue
            buf += port.read(256)
        except OSError:
            port = None
            note("port lost")
            time.sleep(1)
            continue
        while b"\n" in buf:
            raw, _, buf = buf.partition(b"\n")
            line = raw.decode("utf-8", "replace").strip()
            if line.startswith("K151_RUN_V1 "):
                now = line[12:]
                if now != state:
                    state = now
                    note("state", now)
                if until and re.fullmatch(until, now):
                    return True
            elif line.startswith("K151_TURN_V2"):
                v = line.split()[1:]
                if len(v) != 64 or not all(field.isdigit() for field in v):
                    continue
                if v[18:20] + v[53:55] != last_turn:
                    last_turn = v[18:20] + v[53:55]
                    stage = v[0]
                    note("turn", " ".join(v))
            elif line.startswith("K151_OVER_V1 "):
                fields = line.split()[1:]
                fired = (
                    len(fields) == 19 and all(f.isdigit() for f in fields) and int(fields[3]) > 0
                )
                note(line)
            elif line.startswith("K151_SAID"):
                note(line)
            elif re.match(r"K151_(OPEN|END|LOOK|NAME|FIRST)|rst:", line):
                note(line)
    return False


def say(name):
    note("SAY " + name)
    winsound.PlaySound(str(T / name), winsound.SND_FILENAME | winsound.SND_ASYNC)


def wake():
    for _ in range(5):
        if not step(45, "4 2"):
            continue
        time.sleep(1)
        say("wake.wav")
        if step(7, "4 3"):
            time.sleep(0.6)
            return True
    note("no wake")
    return False


def seconds(name):
    with wave.open(str(T / name)) as w:
        return w.getnframes() / w.getframerate()


def ask(name, over=None, after=9.0, monitor=None):
    """One question. Only the paired monitor can see playback before USB reports its end."""
    global stage, fired
    stage, fired = "?", False
    say(name)
    long = seconds(name)
    if over:
        if step(long if monitor else long + after, "4 (8|19|2)"):
            note("ended too early for the interruption", state)
            return state == "4 8"
        if monitor:
            from lan_diag import playback_cue

            if not playback_cue(step, note, monitor):
                note("interruption skipped")
                return False
        # One attempt per question. A natural end also reports 4 8.
        say(over)
        at = time.monotonic()
        ended = step(40, "4 (8|19|2)") and state == "4 8"
        stopped = ended and fired and stage == "4"
        note("stopped after", round(time.monotonic() - at, 2) if stopped else None)
        stage = "?"
        listening = ended and step(2, "4 20")
        ok = listening and step(40, "4 (8|19|2)") and state == "4 8"
        note("answered the interruption", stopped and ok and stage == "4", "stage", stage)
    else:
        ok = step(long + 45, "4 (8|19|2)") and state == "4 8"
        note("answered", ok and stage == "4")
    return ok and step(4, "4 20")


which = sys.argv[2:] or ["quiet", "over", "look", "chat"]
step(3)
if "wait" in which:  # No sound before nine in the morning.
    note("waiting for 09:05", time.strftime("%d %H:%M:%S"))
    while not (9, 5) <= time.localtime()[3:5] < (20, 0):
        step(20)
    note("morning", time.strftime("%d %H:%M:%S"))
if "uptime" in which:
    note("eleven minutes without a sound")
    step(11 * 60)
if "first" in which:
    note("speaking near the robot")
    step(60, "4 2")
    for _ in range(2):
        say("near1.wav")
        step(9)
    note("spoke first", step(150, "4 (8|20)"))
    step(30, "4 20")
    step(20, "4 2")
if "quiet" in which and wake():  # It must not interrupt itself.
    for q in (
        "story.wav",
        "capital.wav",
        "space.wav",
        "cheer.wav",
        "weather.wav",
        "story.wav",
        "joke.wav",
        "capital.wav",
    ):
        if not ask(q):
            break
        time.sleep(0.6)
    step(15, "4 2")
if "over" in which or "over-sync" in which:
    if "over-sync" in which:
        from lan_diag import playback_monitor

        probe = playback_monitor()
    else:
        probe = nullcontext()
    with probe as monitor:
        for q, o, s in (
            ("story.wav", "change.wav", 2.5),
            ("space.wav", "change.wav", 2.5),
            ("story.wav", "stop.wav", 2.5),
            ("space.wav", "change.wav", 3.0),
            ("story.wav", "change.wav", 3.0),
        ):
            if wake():
                ask(q, o, s, monitor)
                step(20, "4 2")
if "fast" in which and wake():  # A reply right after the answer.
    say("capital.wav")
    step(45, "4 (8|19|2)")
    for q, d in (("cheer.wav", 0.3), ("joke.wav", 0.6), ("capital.wav", 0.1), ("weather.wav", 0.9)):
        if state != "4 8":
            break
        time.sleep(d)
        globals()["stage"] = "?"
        at = seconds(q)
        say(q)
        step(45, "4 (19|2|15)")
        step(45, "4 (8|19|2)")
        note("fast reply after", d, "s of", round(at, 1), "answered", stage == "4")
    step(15, "4 2")
if "look" in which:
    for q in ("see_once.wav", "see2.wav") * 3:
        if wake():
            ask(q)
            step(20, "4 2")
if "chat" in which and wake():
    for q in ("capital.wav", "cheer.wav", "weather.wav", "joke.wav"):
        if not ask(q):
            break
        time.sleep(0.6)
    step(15, "4 2")
note("done")
if port:
    port.close()
