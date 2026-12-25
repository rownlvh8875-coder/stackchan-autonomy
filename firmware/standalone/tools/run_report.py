"""Follow the robot's fixed status numbers over USB. Sends nothing to the robot."""

import re
import time

LINE = re.compile(rb"K151_RUN_V1 (\d{1,2}) (\d{1,2})\r?\n")
# Released, STOP touched, then EndTrace::Part values, free and lowest internal heap.
END = re.compile(rb"K151_END_V1((?: \d{1,10}){11})\r?\n")
# TurnTrace::Part values of the question that just ended.
TURN = re.compile(rb"K151_TURN_V2((?: \d{1,10}){64})\r?\n")
# K151VoiceStatus in k151_voice_status.hpp, in order. Zero means no status yet.
STATUS = (
    "connecting listening question transcribing generating synthesizing playing returning "
    "trial_finished reboot_ready checking_budget budget_verified synchronizing_time "
    "starting_audio recording no_question awaiting_quiet budget_wait turn_failed follow_up alarm looking"
).split()
QUIET_S = 6  # The robot repeats its status every 2 s except during a request.
MODEL_CHECK = 5  # K151ConversationOwner::Phase


def parse(line: bytes) -> str | None:
    if end := END.search(line):
        return "ended" + end[1].decode()
    if turn := TURN.search(line):
        return "turn" + turn[1].decode()
    match = LINE.search(line)
    if not match:
        return None
    phase, status = int(match[1]), int(match[2])
    if phase == MODEL_CHECK:
        return "model_check"
    return STATUS[status - 1] if 0 < status <= len(STATUS) else "starting"


def follow(
    open_port, seconds, on_change, *, give_up=lambda: False, clock=time.monotonic, sleep=time.sleep
):
    """Report each change until time runs out or on_change returns True.

    The USB port disappears whenever the robot restarts, so it is reopened.
    """
    deadline, port, last, buffer = clock() + seconds, None, None, b""
    turn, heard = None, 0.0
    try:
        while clock() < deadline and not give_up():
            try:
                if port is None:
                    port = open_port()
                    if port is None:
                        sleep(0.5)
                        continue
                    heard = clock()
                data = port.read(64)
                if data:
                    heard = clock()
                elif clock() - heard > QUIET_S:
                    raise OSError  # Windows can keep a dead handle after USB returns.
                buffer = (buffer + data)[-1024:]
            except OSError:
                if port is not None:
                    port.close()
                port, buffer = None, b""
                sleep(0.5)
                continue
            while b"\n" in buffer.lstrip(b"\r\n"):
                line, _, buffer = buffer.lstrip(b"\r\n").partition(b"\n")
                state = parse(line + b"\n")
                if state and state.startswith("turn "):
                    if state == turn:
                        continue
                    turn = state
                    if on_change(state):
                        return state
                elif state and state != last:
                    last = state
                    if on_change(state):
                        return state
        return last
    finally:
        if port is not None:
            port.close()


def windows_port(name):
    """Open without asserting DTR or RTS, which could reset the robot."""
    import serial

    def open_port():
        try:
            port = serial.Serial(port=None, baudrate=115200, timeout=0.2)
            port.dtr = port.rts = False
            port.port = name
            port.open()
            return port
        except (OSError, serial.SerialException):
            return None

    return open_port
