"""How often does the robot hear its name from the laptop speaker?

No microphone, no paid request: after each call the laptop stays silent.
usage: wake_trial.py PORT [result file]
"""

import array
import json
import sys
import time
import wave
import winsound
from pathlib import Path

HERE = Path(__file__).parent
sys.path[:0] = [str(HERE), str(HERE / "src/firmware/standalone/tools")]
import speech_check  # noqa: E402
from run_report import follow  # noqa: E402
from run_report import windows_port as _windows_port  # noqa: E402


class Tee:  # Keeps the robot's number lines, with the clip that was playing.
    raw = open(HERE / "wake" / "raw.txt", "wb")

    def __init__(self, port):
        self.port = port

    def read(self, size):
        data = self.port.read(size)
        Tee.raw.write(data)
        Tee.raw.flush()
        return data

    def __getattr__(self, name):
        return getattr(self.port, name)


def windows_port(name):
    opener = _windows_port(name)

    def open_port():
        port = opener()
        return port and Tee(port)

    return open_port


VOICES = (
    ("ko", "ko-KR", "자비스"),
    ("ko-call", "ko-KR", "자비스!"),
    ("ko-hey", "ko-KR", "헤이, 자비스"),
    ("ko-ya", "ko-KR", "자비스야"),
    ("en", "en-US", "Jarvis"),
    ("no-1", "ko-KR", "오늘 저녁에 뭐 먹을까?"),
    ("no-2", "ko-KR", "자, 비슷한 걸로 하나 더 주세요."),
    ("no-3", "ko-KR", "이번 주말에 서비스 센터에 가야 해."),
)
LEVELS = (100, 40, 15)  # Percent of the recorded loudness.
ROUNDS = 3
folder = HERE / "wake"
folder.mkdir(exist_ok=True)
speech_check.LINES = tuple((f"{n}.wav", lang, text) for n, lang, text in VOICES)
if not speech_check.make_lines(folder):
    sys.exit("no voices")
for name, _, _ in VOICES:
    with wave.open(str(folder / f"{name}.wav")) as w:
        shape, data = w.getparams(), array.array("h", w.readframes(w.getnframes()))
    for level in LEVELS:
        with wave.open(str(folder / f"{name}-{level}.wav"), "w") as w:
            w.setparams(shape)
            w.writeframes(array.array("h", (int(s * level / 100) for s in data)).tobytes())
calls = [
    (n, level)
    for _ in range(ROUNDS)
    for level in LEVELS
    for n, _, _ in VOICES
    if not n.startswith("no") or level == 100
]
out = HERE / (sys.argv[2] if len(sys.argv) > 2 else "wake/result.json")
log, results, start = [], {}, time.monotonic()
at, state, since, playing = 0, None, time.monotonic(), None


def save(done=False):
    out.write_text(json.dumps({"done": done, "results": results, "log": log}, indent=1), "utf-8")


def note(what):
    log.append([round(time.monotonic() - start, 1), what])
    save()


def finish(heard):
    global playing
    key = f"{playing[0]}-{playing[1]}"
    results.setdefault(key, []).append(int(heard))
    Tee.raw.write(f"\n== {key} {int(heard)}\n".encode())
    playing = None


def on_change(new):
    global state, since
    if new.startswith("turn "):
        return False
    note(new)
    state, since = new, time.monotonic()
    if new == "awaiting_quiet" and playing:
        finish(True)
    return False


def tick():
    global at, playing, since
    now = time.monotonic()
    if playing and now - since > 4.5:
        finish(False)
        since = now
        save()
    if not playing and state == "listening" and now - since > 1.2:
        if at == len(calls):
            return True
        playing, at, since = calls[at], at + 1, now
        winsound.PlaySound(
            str(folder / f"{playing[0]}-{playing[1]}.wav"),
            winsound.SND_FILENAME | winsound.SND_ASYNC,
        )
    return False


note("started")
follow(windows_port(sys.argv[1]), 1200, on_change, give_up=tick)
save(True)
