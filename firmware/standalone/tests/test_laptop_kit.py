"""The laptop kit clears only images it installed and never ships the owner's policy."""

import hashlib
import importlib
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import wave
from array import array
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1] / "tools"
KIT = TOOLS / "laptop_kit"
START, SIZE = 0x510000, 5_177_344


@pytest.fixture
def kit(tmp_path, monkeypatch):
    pytest.importorskip("serial")
    home = tmp_path / "repo/.local/agent"
    home.mkdir(parents=True)
    for name in ("phase1.py", "phase2.py", "phase3.py"):
        shutil.copy(KIT / name, home)
    (home / "source-head.txt").write_text("a" * 40 + "\n")
    monkeypatch.syspath_prepend(str(TOOLS))
    monkeypatch.syspath_prepend(str(home))
    for name in ("phase1", "phase2", "phase3"):
        monkeypatch.delitem(sys.modules, name, raising=False)
    phase3 = importlib.import_module("phase3")
    monkeypatch.setattr(phase3, "tools", lambda: None)
    yield phase3
    for name in ("phase1", "phase2", "phase3"):
        sys.modules.pop(name, None)


@pytest.mark.parametrize("current", ["factory", "backup", "ours", "unknown"])
def test_only_known_images_are_replaced(kit, monkeypatch, current):
    import paid_trial_operator
    import paid_trial_rom

    stock, ours, other = b"\xe9stock" * 9, b"\xe9ours" * 9, b"\xe9other" * 9
    flash = bytearray(b"\xff" * 0x1000000)
    flash[START : START + len(stock)] = stock
    kit.p2.FACTORY.mkdir(parents=True)
    (kit.p2.FACTORY / "factory-a.bin").write_bytes(flash)
    kit.BACKUP.mkdir()
    (kit.BACKUP / "board-reference.log").write_text("MAC: 02:00:00:00:00:01\n")
    backup = bytearray(flash)
    backup[START : START + len(other)] = other
    (kit.BACKUP / "ota1-before.bin").write_bytes(backup[START : START + SIZE])
    (kit.HERE / "review").mkdir()
    (kit.HERE / "review/k151_conversation_review.bin").write_bytes(ours)
    kit.REVIEW.mkdir()
    image = {"factory": stock, "backup": other, "ours": ours, "unknown": b"\xe9unknown"}[current]
    if current != "factory":
        flash[START : START + SIZE] = b"\xff" * SIZE
        flash[START : START + len(image)] = image
    if current == "ours":
        flash[START + SIZE - 4096 : START + SIZE] = b"s" * 4096  # Installed settings
    writes = []

    class Adapter:
        def __init__(self, *_):
            self.chip = self

        def _open_bound(self, _):
            pass

        def read_setup_nvs(self):
            return b"n" * 0x4000

        def flash_md5sum(self, at, size):
            return hashlib.md5(flash[at : at + size]).hexdigest()

        def _write(self, at, data):
            writes.append((at, len(data)))
            flash[at : at + len(data)] = data

        def _verify(self, at, data):
            assert flash[at : at + len(data)] == data

        def close(self):
            pass

    monkeypatch.setattr(paid_trial_rom, "_RomPaidTrial", Adapter)
    monkeypatch.setattr(paid_trial_operator, "_windows_port_available", lambda _: True)
    if current == "unknown":
        with pytest.raises(RuntimeError):
            kit.child_restore()
        assert not writes and not (kit.REVIEW / "nvs-now.bin").exists()
        return
    kit.child_restore()
    assert writes == ([] if current == "factory" else [(START, SIZE)])
    assert (
        bytes(flash[START : START + SIZE])
        == (kit.p2.FACTORY / "factory-a.bin").read_bytes()[START : START + SIZE]
    )
    assert (kit.REVIEW / "nvs-now.bin").stat().st_size == 0x4000


def test_owner_values_stay_out_of_the_repository():
    text = "".join(p.read_text(encoding="utf-8") for p in KIT.iterdir() if p.is_file())
    assert "K151ConversationPolicy{" not in text
    assert not re.search(
        r"(?i)(?:[0-9a-f]{2}:){5}[0-9a-f]{2}|[a-z]:\\\\?users|sk-[a-z0-9]{8}", text
    )
    assert not (KIT / "owner_policy.py").exists()


def _speech():
    sys.path.insert(0, str(KIT))
    try:
        return importlib.import_module("speech_check")
    finally:
        sys.path.remove(str(KIT))


@pytest.mark.parametrize(
    ("after", "expected"),
    [
        (("recording", "returning", "follow_up"), "answered_twice"),
        (("returning", "listening"), "answered"),  # The second question went unheard.
        (("recording", "turn_failed"), "answered"),
    ],
)
def test_speech_check_follows_the_robot(after, expected):
    speech = _speech()
    now, played = [0.0], []
    check = speech.SpeechCheck(played.append, clock=lambda: now[0])
    check.on_state("listening")
    now[0] = speech.LISTEN_FIRST_S - 1
    check.tick()
    assert not played  # The robot that went dark after 0.2 s would never be called.
    now[0] += 1
    check.tick()
    check.tick()
    assert played == ["wake.wav"]
    now[0] += speech.REPLY_WAIT_S
    check.tick()
    assert played == ["wake.wav"] * 2
    for state in ("awaiting_quiet", "question"):
        check.on_state(state)
        check.tick()
    assert played[-1] == "question.wav" and check.result is None
    for state in ("recording", "returning"):
        check.on_state(state)
    assert check.result is None and played.count("question.wav") == 1
    check.on_state("follow_up")
    assert played.count("question.wav") == 2
    for state in after:
        check.on_state(state)
        check.tick()
    assert check.result == expected and played.count("question.wav") == 2


@pytest.mark.parametrize(
    ("states", "expected"), [((), "no_wake"), (("question", "turn_failed"), "no_answer")]
)
def test_speech_check_reports_what_failed(states, expected):
    speech = _speech()
    now, played = [0.0], []
    check = speech.SpeechCheck(played.append, clock=lambda: now[0])
    check.on_state("listening")
    for step in range(200):
        now[0] += 1
        check.tick()
        if step == 25:
            for state in (*states, "listening") if states else ():
                check.on_state(state)
    assert check.result == expected and played.count("wake.wav") == speech.MAX_CALLS


def test_speech_lines_need_both_voices(tmp_path):
    from types import SimpleNamespace

    speech = _speech()
    assert not speech.make_lines(tmp_path, run=lambda *a, **k: SimpleNamespace(returncode=3))
    commands = []

    def run(command, **_):
        commands.append(command)
        for name, *_rest in speech.LINES:
            with wave.open(str(tmp_path / name), "wb") as f:
                f.setnchannels(1)
                f.setsampwidth(2)
                f.setframerate(22050)
                f.writeframes(b"\0\0" * 4410 + b"\x00\x08\x00\xf8" * 11025)
        return SimpleNamespace(returncode=0)

    assert speech.make_lines(tmp_path, run=run)
    with wave.open(str(tmp_path / "question.wav")) as f:
        spoken = array("h", f.readframes(f.getnframes()))
    assert len(spoken) == 26460 and not any(spoken[:4410]) and 8000 < max(spoken) <= 31000
    script = __import__("base64").b64decode(commands[0][-1]).decode("utf-16-le")
    assert "{{" not in script and "GetInstalledVoices" in script


@pytest.mark.parametrize(
    ("script", "expected"),
    [
        # The first installed robot: listening, then dark after 0.2 s.
        ([(0, "1 0"), (0, "4 2"), (0.2, "END")], "stopped"),
        (
            [(0, "4 2"), (0.6, "4 17"), (0.1, "4 3"), (0.2, "4 15"), (0.2, "4 8"), (0.1, "4 2")],
            "answered",
        ),
        ([(0, "4 13")], "not_ready"),
    ],
)
def test_watch_judges_the_real_robot(kit, monkeypatch, script, expected):
    import json
    import types

    shutil.copy(KIT / "speech_check.py", kit.HERE)
    import run_report

    speech = importlib.import_module("speech_check")
    monkeypatch.setattr(speech, "LISTEN_FIRST_S", 0.3)
    monkeypatch.setattr(speech, "make_lines", lambda _: True)
    monkeypatch.setattr(kit, "TALK_S", 0.2)
    played = []
    sound = types.SimpleNamespace(
        PlaySound=lambda path, _: played.append(Path(path).name), SND_FILENAME=1, SND_ASYNC=2
    )
    monkeypatch.setitem(sys.modules, "winsound", sound)
    clock, real_sleep, lines = kit.time.monotonic, kit.time.sleep, list(script)
    limit = 120 if expected == "not_ready" else 0

    class Port:
        due = None

        def read(self, _):  # Returns often, like the real port's short timeout.
            real_sleep(0.02)
            if self.due is None and lines:
                self.due = clock() + lines[0][0]
            if self.due is None or clock() < self.due:
                return b""
            self.due, (_, line) = None, lines.pop(0)
            if line == "END":
                return b"\nK151_END_V1 1 0 88 41 0 0 0 201 0 150000 120000\n"
            return f"\nK151_RUN_V1 {line}\n".encode()

        def close(self):
            pass

    monkeypatch.setattr(run_report, "windows_port", lambda _: Port)
    if limit:  # Move only the installer's own clock past its start limit.
        begin = clock()
        fake = types.SimpleNamespace(monotonic=lambda: begin + (clock() - begin) * 400)
        monkeypatch.setattr(kit, "time", types.SimpleNamespace(**vars(fake), sleep=kit.time.sleep))
    kit.REVIEW.mkdir()
    with pytest.raises(SystemExit) as done:
        kit.child_watch()
    result = json.loads((kit.REVIEW / "watch.json").read_text())
    assert result["result"] == expected
    assert (done.value.code == 0) == (expected == "answered")
    assert played == (["wake.wav", "question.wav"] if expected == "answered" else [])
    if expected == "stopped":
        assert any(state.startswith("ended 1 0 88 41") for _, state in result["seen"])


def test_talk_tools_are_readable_and_print_a_result(tmp_path):
    for tool in sorted(KIT.glob("*.py")):
        compile(tool.read_text(encoding="utf-8"), tool.name, "exec")
    turn = " ".join(str(n) for n in range(64))
    log = [
        [1.0, "state", "4 15"],
        [2.0, "turn", turn],
        [2.0, "K151_OVER_V1 " + " ".join(["120"] * 19)],
        [2.0, "K151_OPEN_V1 " + " ".join(["5000"] * 27)],
        [3.0, "answered", True],
    ]
    saved = tmp_path / "talk.json"
    saved.write_text(json.dumps(log), encoding="utf-8")
    done = subprocess.run(
        [sys.executable, str(KIT / "show_talk.py"), str(saved)],
        capture_output=True,
        check=True,
        encoding="utf-8",
        env={**os.environ, "PYTHONUTF8": "1"},
    )
    lines = done.stdout.splitlines()
    assert len(lines) == 5 and "turn 18 stage 0" in lines[1] and "wait 53 gaps 54" in lines[1]


def test_check_never_answers_for_the_owner():
    text = (KIT / "check.py").read_text(encoding="utf-8")
    assert "phase3.input" not in text and "APPROVED_BY" not in text


def test_read_numeric_live_log(monkeypatch):
    monkeypatch.syspath_prepend(str(KIT))
    reader = importlib.import_module("read_live_log")
    ok = b"K151_LOG_V1 1 0 2 73 1 8 1200 220 400 310 30\n"
    for bad in (
        ok[:-1],
        ok + b"1\n",
        ok.replace(b"2 73", b"9 73"),
        b"secret\n",
        b"K151_LOG_V1 12 1\n",
    ):
        with pytest.raises(ValueError):
            reader.describe(bad)

    class Port:
        data = iter((b"private\n", ok[:-3], ok))

        def write(self, buf):
            assert buf == b"K151_LOG_V1?\n"

        def read_until(self, stop, size):
            return next(self.data)

    summary = reader.read(Port())
    assert len(summary) == 2 and "끼어들기" in summary[1] and "-73dBm" in summary[1]


@pytest.mark.parametrize("fired, expected", [(0, False), (51, True)])
def test_bench_needs_a_new_playback_and_a_real_stop(tmp_path, monkeypatch, fired, expected):
    from types import SimpleNamespace

    script = tmp_path / "robot_talk.py"
    shutil.copy(KIT / script.name, script)
    events = []
    lines = []
    clock = iter(range(10000))
    port = SimpleNamespace(read=lambda _: lines.pop(0) if lines else b"", close=lambda: None)
    monkeypatch.setitem(
        sys.modules, "run_report", SimpleNamespace(windows_port=lambda _: lambda: port)
    )
    monkeypatch.setitem(sys.modules, "winsound", SimpleNamespace())
    monkeypatch.setitem(sys.modules, "speech_check", SimpleNamespace(make_lines=lambda _: True))
    monkeypatch.setitem(
        sys.modules, "time", SimpleNamespace(monotonic=lambda: next(clock), sleep=lambda _: None)
    )
    monkeypatch.setattr(sys, "argv", [str(script), "unused", "none"])
    ask = runpy.run_path(str(script))["ask"]
    bench = ask.__globals__

    def reply(turn, stage):
        fields = [0] * 64
        fields[0], fields[18] = stage, turn
        return (
            "K151_TURN_V2 " + " ".join(map(str, fields)) + "\nK151_RUN_V1 4 8\nK151_RUN_V1 4 20\n"
        ).encode()

    def play(name):
        if name == "cut":
            over = [1, 1, 51, fired] + [0] * 15
            lines.append(("K151_OVER_V1 " + " ".join(map(str, over)) + "\n").encode())
            lines.extend([reply(1, 4), reply(2, 4)])
        if name == "silent":
            lines.append(reply(3, 0))
        if name == "stale":
            lines.append(b"K151_RUN_V1 4 8\nK151_RUN_V1 4 20\n")

    bench.update(say=play, seconds=lambda _: 1, note=lambda *args: events.append(args))
    ask("story", "cut", after=1)
    assert ("answered the interruption", expected, "stage", "4") in events
    assert sum(e[0] == "stopped after" and e[1] is not None for e in events) == int(expected)
    ask("stale")
    ask("silent")
    assert [e for e in events if e[0] == "answered"] == [("answered", False)] * 2
    monkeypatch.setitem(sys.modules, "lan_diag", SimpleNamespace(playback_cue=lambda *_: False))
    events.clear()
    bench["say"] = lambda name: events.append(("SAY", name))
    assert not ask("story", "cut", monitor=lambda: None)
    assert events == [("SAY", "story"), ("interruption skipped",)]
