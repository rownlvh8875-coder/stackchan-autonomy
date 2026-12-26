import re
import sys
from pathlib import Path

BASE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(BASE / "tools"))
import run_report  # noqa: E402


def test_status_names_match_the_firmware():
    header = (BASE / "esp_app/main/k151_voice_status.hpp").read_text()
    assert run_report.STATUS == re.findall(r"\w+", re.search(r"uint8_t \{(.*?)\}", header, re.S)[1])
    owner = (BASE / "esp_app/main/k151_conversation_owner.hpp").read_text()
    phases = re.findall(r"\w+", re.search(r"enum class Phase[^{]*\{(.*?)\}", owner, re.S)[1])
    assert phases[run_report.MODEL_CHECK] == "model_check"


class Port:
    def __init__(self, *chunks):
        self.chunks, self.closed = list(chunks), False

    def read(self, _):
        if not self.chunks:
            raise OSError("robot restarted")
        return self.chunks.pop(0)

    def close(self):
        self.closed = True


def test_follow_survives_split_lines_noise_and_a_restart():
    first = Port(
        b"ESP-ROM\r\n\nK151_RUN", b"_V1 4 1\n\nK151_RUN_V1 4 1\n", b"\nK151_RUN_V1 99999 1\n"
    )
    second = Port(b"\nK151_RUN_V1 1 0\n", b"\nK151_RUN_V1 4 2\nK151_RUN_V1 4 3\n")
    ports, seen, now = iter([first, None, second]), [], [0.0]

    def sleep(seconds):
        now[0] += seconds

    def on_change(state):
        seen.append(state)
        return state == "listening"

    result = run_report.follow(
        lambda: next(ports), 30, on_change, clock=lambda: now[0], sleep=sleep
    )
    assert result == "listening" and seen == ["connecting", "starting", "listening"]
    assert first.closed and second.closed
    assert run_report.parse(b"K151_RUN_V1 5 0\n") == "model_check"
    line = b"K151_END_V1 1 0 88 41 0 0 0 201 0 150000 120000\n"
    assert run_report.parse(line) == "ended 1 0 88 41 0 0 0 201 0 150000 120000"
    assert run_report.parse(line.replace(b" 0 ", b" x ", 1)) is None
    turn = "1 0 83 173 77 1460 32774 0 0 0 12 6001 0 150000 61440 71 3 0 7 900 40 38 6 20 9 210 0 0 0 1700 1 32 4400 4050 5010 80 0 2048 1651 0 0 700 25 350 191 28 131 16 0 0 0 0 9 8 7 6 72 90 12 2 460 655 300 72"
    assert run_report.parse(f"K151_TURN_V2 {turn}\n".encode()) == f"turn {turn}"
    assert run_report.parse(b"K151_TURN_V2 1 400\n") is None
    assert run_report.follow(lambda: None, 3, on_change, clock=lambda: now[0], sleep=sleep) is None


def test_a_finished_question_is_reported_once_between_statuses():
    port = Port(
        b"\nK151_RUN_V1 4 15\n",
        b"\nK151_TURN_V2" + b" 1" * 64 + b"\n\nK151_RUN_V1 4 19\n",
        b"\nK151_TURN_V2" + b" 1" * 64 + b"\n",
        b"\nK151_RUN_V1 4 19\n",
    )
    seen = []
    run_report.follow(
        lambda: port, 1, seen.append, give_up=lambda: not port.chunks, clock=lambda: 0.0
    )
    assert seen == ["recording", "turn" + " 1" * 64, "turn_failed"]


def test_turn_report_has_one_number_per_trace_part():
    trace = (BASE / "core/turn_trace.hpp").read_text()
    parts = re.findall(r"\w+", re.search(r"enum class Part[^{]*\{(.*?)\}", trace, re.S)[1])
    assert f"kParts = {len(parts)};" in trace
    assert run_report.parse(b"K151_TURN_V2" + b" 4294967295" * len(parts) + b"\n")
    assert "K151_TURN_V2" in (BASE / "esp_app/main/k151_conversation_main.cpp").read_text()


def test_a_silent_handle_is_opened_again():
    class Dead(Port):
        def read(self, _):
            now[0] += 1
            return b""

    dead, now, seen = Dead(), [0.0], []
    ports = iter([dead, Port(b"\nK151_RUN_V1 4 2\n")])

    def on_change(state):
        seen.append(state)
        return True

    def sleep(seconds):
        now[0] += seconds

    run_report.follow(lambda: next(ports), 30, on_change, clock=lambda: now[0], sleep=sleep)
    assert dead.closed and seen == ["listening"]
