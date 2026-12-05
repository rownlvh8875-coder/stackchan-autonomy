"""Run a locally approved K151 voice trial and recovery in a Windows console."""

import argparse
import getpass
import json
import re
import signal
import subprocess
import sys
import time
from collections.abc import Callable
from dataclasses import asdict
from importlib import import_module
from pathlib import Path

from paid_trial_binding import PaidTrialPaths
from paid_trial_rom import run_rom_paid_trial
from paid_trial_sequence import PcPreflightFailure, TrialResult


def _interactive_console() -> bool:
    return bool(
        sys.platform == "win32"
        and sys.stdin
        and sys.stdout
        and sys.stdin.isatty()
        and sys.stdout.isatty()
    )


def _windows_secure_console_available() -> bool:
    if (
        not _interactive_console()
        or sys.stdin is not sys.__stdin__
        or getpass.getpass is not getpass.win_getpass
    ):
        return False
    from ctypes import POINTER, WinDLL, byref, wintypes
    from msvcrt import get_osfhandle

    try:
        get_mode = WinDLL("kernel32", winmode=0x800).GetConsoleMode
        get_mode.argtypes = (wintypes.HANDLE, POINTER(wintypes.DWORD))
        get_mode.restype = wintypes.BOOL
        mode = wintypes.DWORD()
        # Check the inherited console handles without reading or changing the terminal.
        return all(
            get_mode(get_osfhandle(stream.fileno()), byref(mode))
            for stream in (sys.stdin, sys.__stdout__)
        )
    except (AttributeError, OSError, ValueError):
        return False


def _check_pc_setup(
    reuse_openai_env: Path | None, reuse_connected_wifi: bool
) -> PcPreflightFailure | None:
    if not _windows_secure_console_available():
        return "secure_console_unavailable"
    try:
        credentials = import_module("scps_reference")
        saved_setup = import_module("scps_saved_setup")
    except (ImportError, OSError):
        return "setup_dependencies_unavailable"

    if reuse_openai_env is not None:
        try:
            api_key = saved_setup.load_openai_key(reuse_openai_env)
            if api_key is None:
                return "saved_api_key_invalid"
            credentials.validate_api_key(api_key)
        except (OSError, ValueError):
            return "saved_api_key_invalid"
    if reuse_connected_wifi:
        try:
            wifi = saved_setup.load_connected_wifi()
            if wifi is None:
                return "saved_wifi_invalid"
            credentials.validate_wifi_credentials(*wifi)
        except (OSError, ValueError):
            return "saved_wifi_invalid"
    return None


def _windows_port_available(port: str) -> bool:
    from serial import win32

    # Take an exclusive handle to test ownership without configuring DTR/RTS.
    handle = win32.CreateFile(
        "\\\\.\\" + port,
        win32.GENERIC_READ | win32.GENERIC_WRITE,
        0,
        None,
        win32.OPEN_EXISTING,
        win32.FILE_ATTRIBUTE_NORMAL,
        None,
    )
    return handle != win32.INVALID_HANDLE_VALUE and bool(win32.CloseHandle(handle))


def _wait_for(predicate, seconds, now, sleep) -> bool:
    deadline = now() + seconds
    while now() < deadline:
        if predicate():
            return True
        sleep(0.25)
    return False


def exercise_one_turn(
    pair: Callable[[], bool],
    present: Callable[[], bool],
    read_key: Callable[[], str | None],
    say: Callable[[str], None],
    now: Callable[[], float],
    sleep: Callable[[float], None],
    *,
    restore_present: Callable[[], bool] | None = None,
) -> bool:
    def observe_turn():
        deadline = now() + 120
        # Input buffered during setup or disconnect is not an observation.
        while now() < deadline and not present():
            if read_key() is None:
                break
        else:
            return False
        say(
            "로봇 화면의 한 턴 범위를 확인한 뒤 화면을 1초 눌렀다 떼세요. "
            "Say Hi StackChan이 나오면 호출어를 한 번 말하고, "
            "Say your question이 나오면 짧은 질문 한 문장을 말하세요."
        )
        say(
            "USB를 분리한 동안 로봇 답변과 Standby verified. Trial ended.를 확인하면 Y, 실패하면 N을 누르세요."
        )
        while now() < deadline and not present():
            key = read_key()
            if key in ("y", "Y"):
                return not present()
            if key in ("n", "N", "\x1b"):
                break
            sleep(0.25)
        return False

    return _run_usb_detached_trial(pair, present, observe_turn, say, now, sleep, restore_present)


def exercise_reboot_trial(
    pair: Callable[[], bool],
    present: Callable[[], bool],
    read_key: Callable[[], str | None],
    say: Callable[[str], None],
    now: Callable[[], float],
    sleep: Callable[[float], None],
    *,
    restore_present: Callable[[], bool] | None = None,
    on_incomplete: Callable[[dict[str, str | None]], None] | None = None,
) -> bool:
    phase = "setup_or_detach"
    screens = {
        "v": "voice_review",
        "w": "wifi",
        "h": "wake",
        "q": "question",
        "a": "api",
        "p": "playback",
    }

    def incomplete(reason: str, screen: str | None = None) -> bool:
        if on_incomplete is not None:
            on_incomplete({"phase": phase, "reason": reason, "observed_screen": screen})
        return False

    def confirm(stage: str, message: str, seconds: int, key_to_confirm: str) -> bool:
        nonlocal phase
        phase = stage
        deadline = now() + seconds
        # Discard buffered input and use a distinct key for each observation.
        while now() < deadline:
            if present():
                return incomplete("usb_reconnected")
            if read_key() is None:
                break
        else:
            return incomplete("deadline")
        say(f"{message} 확인했으면 {key_to_confirm}, 실패하면 N을 누르세요.")
        if on_incomplete is not None:
            say(
                "실패한 화면을 기록하려면 V 동의, W 연결, H 호출어, Q 질문, A API, P 재생 중 하나를 누르세요."
            )
        while now() < deadline:
            if present():
                return incomplete("usb_reconnected")
            key = read_key()
            if key == key_to_confirm:
                return not present() or incomplete("usb_reconnected")
            if key in ("n", "N", "\x1b"):
                return incomplete("operator_stopped")
            observed = screens.get(key.lower()) if key else None
            if on_incomplete is not None and observed is not None:
                return incomplete("operator_stopped", observed)
            sleep(0.25)
        return incomplete("deadline")

    def observe_reboot():
        nonlocal phase
        if not confirm(
            "before_reboot",
            "TRIAL: ONE PAID TURN에서 앞면을 1초 눌렀다 떼세요. "
            "화면 안내에 맞춰 Hi StackChan과 짧은 질문을 한 번씩 말하세요. "
            "답변을 들은 뒤 Reboot ready. Power off and on. 표시를 확인하세요.",
            120,
            "1",
        ):
            return False
        phase = "reboot_wait"
        next_allowed = now() + 60
        say(
            "USB를 분리한 상태로 로봇 전원을 한 번 껐다 켜세요. "
            "기존 분당 제한에 맞춰 60초 뒤 잠금 해제를 안내합니다. 중단하려면 N을 누르세요."
        )
        while now() < next_allowed:
            if present():
                return incomplete("usb_reconnected")
            if read_key() in ("n", "N", "\x1b"):
                return incomplete("operator_stopped")
            sleep(0.25)
        if not confirm(
            "resume_budget",
            "Enter your unlock code가 보이면 로봇 화면에서 저장한 코드를 입력하세요. "
            "TRIAL: TWO PAID TURNS가 나오면 앞면을 1초 눌렀다 떼고 "
            "Previous budget verified(이전 예산 확인)와 "
            "이후 Say Hi StackChan 대기 화면을 확인하세요.",
            180,
            "2",
        ):
            return False
        if not confirm(
            "after_reboot_first",
            "재부팅 뒤 첫 Hi StackChan과 질문을 한 번씩 말하세요. "
            "답변을 끝까지 듣고 Say Hi StackChan 대기로 돌아오는지 확인하세요.",
            120,
            "3",
        ):
            return False
        return confirm(
            "after_reboot_second",
            "다시 Hi StackChan과 질문을 한 번씩 말하세요. "
            "답변을 끝까지 듣고 Standby verified. Trial ended. 표시를 확인하세요.",
            120,
            "4",
        )

    return _run_usb_detached_trial(
        pair, present, observe_reboot, say, now, sleep, restore_present, on_interrupt=incomplete
    )


def _run_usb_detached_trial(
    pair, present, observe, say, now, sleep, restore_present, *, on_interrupt=None
):
    confirmed = False
    try:
        say("암호화 설정 도구를 여는 중입니다. 로봇에 표시된 잠금 코드는 로봇에서만 사용하세요.")
        if pair() is True:
            say("지금 로봇의 USB 케이블을 분리하세요.")
            if _wait_for(lambda: not present(), 20, now, sleep):
                confirmed = observe()
    except (OSError, ValueError, subprocess.TimeoutExpired, KeyboardInterrupt) as exc:
        if on_interrupt is not None:
            on_interrupt(
                "operator_interrupt"
                if isinstance(exc, KeyboardInterrupt)
                else "pc_observation_error"
            )
        say("시험이 중단됐습니다.")
    finally:
        say("출고 펌웨어 복구를 위해 로봇을 같은 USB 포트에 다시 연결하세요.")
        reconnected = _wait_for(
            restore_present if restore_present is not None else present, 60, now, sleep
        )
    return confirmed and reconnected


def run_operator_paid_trial(
    paths: PaidTrialPaths,
    port: str,
    port_available: Callable[[str], bool],
    *,
    recover_only: bool = False,
    reboot_trial: bool = False,
    reuse_openai_env: Path | None = None,
    reuse_connected_wifi: bool = False,
) -> TrialResult:
    """Connect the existing ROM and SCPS tools. The caller checks port occupancy."""
    # The ROM adapter suppresses its output while invoking the port check.
    interactive_console = _interactive_console()
    serial_number = None

    def k151_ports():
        from serial.tools.list_ports import comports

        return [item for item in comports() if (item.vid, item.pid) == (0x303A, 0x1001)]

    def available(selected):
        nonlocal serial_number
        if not interactive_console:
            return False
        matches = [item for item in k151_ports() if item.device.casefold() == selected.casefold()]
        if len(matches) != 1 or not matches[0].serial_number:
            return False
        observed = matches[0].serial_number.casefold()
        if serial_number is not None and serial_number != observed:
            return False
        if port_available(selected) is not True:
            return False
        serial_number = observed
        return True

    def present(selected=None):
        return any(
            item.serial_number
            and item.serial_number.casefold() == serial_number
            and (selected is None or item.device.casefold() == selected.casefold())
            for item in k151_ports()
        )

    def pair(speech_model: str):
        if not _wait_for(lambda: present(port), 15, time.monotonic, time.sleep):
            return False
        command = [
            sys.executable,
            str(Path(__file__).with_name("scps_usb_cli.py")),
            "--port",
            port,
            "--interactive",
            "--speech-model",
            speech_model,
            "--failure-receipt",
            str(paths.review_dir / "setup-failure.json"),
        ]
        if reuse_openai_env is not None:
            command.extend(["--reuse-openai-env", str(reuse_openai_env)])
        if reuse_connected_wifi:
            command.append("--reuse-connected-wifi")
        return subprocess.run(command, timeout=145, check=False).returncode == 0

    def read_key():
        import msvcrt

        return msvcrt.getwch() if msvcrt.kbhit() else None

    def record_incomplete(record: dict[str, str | None]) -> None:
        try:
            with (paths.review_dir / "trial-screen-observation.json").open(
                "x", encoding="utf-8"
            ) as output:
                json.dump(record, output)
                output.write("\n")
        except OSError:
            pass  # Recording a screen must not delay the approved restoration.

    exercise = exercise_reboot_trial if reboot_trial else exercise_one_turn
    return run_rom_paid_trial(
        paths,
        port,
        available,
        None
        if recover_only
        else lambda speech_model: exercise(
            lambda: pair(speech_model),
            present,
            read_key,
            lambda message: print(message, flush=True),
            time.monotonic,
            time.sleep,
            restore_present=lambda: present(port),
            **({"on_incomplete": record_incomplete} if reboot_trial else {}),
        ),
        recover_only=recover_only,
        reboot_trial=reboot_trial,
        pc_preflight=None
        if recover_only
        else lambda: _check_pc_setup(reuse_openai_env, reuse_connected_wifi),
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--execute", action="store_true", help="Run the approved trial")
    mode.add_argument("--recover", action="store_true", help="Resume only the approved restoration")
    parser.add_argument(
        "--reboot-trial", action="store_true", help="Use the separate 1+2-turn reboot trial review"
    )
    parser.add_argument("--port", required=True, help="Exact Windows COM port")
    parser.add_argument("--review-dir", type=Path, required=True)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--factory-ota1", type=Path, required=True)
    parser.add_argument("--pretrial-nvs", type=Path, required=True)
    parser.add_argument("--board-reference", type=Path, required=True)
    parser.add_argument(
        "--reuse-openai-env", type=Path, help="Read the API key from this local .env"
    )
    parser.add_argument(
        "--reuse-connected-wifi",
        action="store_true",
        help="Use the connected Windows Wi-Fi profile",
    )
    args = parser.parse_args(argv)
    if args.recover and (args.reuse_openai_env is not None or args.reuse_connected_wifi):
        parser.error("saved setup options apply only to --execute")
    if re.fullmatch(r"COM[1-9][0-9]*", args.port, re.IGNORECASE) is None:
        parser.error("the port must be a Windows COM name")
    paths = PaidTrialPaths(
        args.review_dir, args.app, args.factory_ota1, args.pretrial_nvs, args.board_reference
    )
    break_signal = getattr(signal, "SIGBREAK", None)
    if break_signal is not None:
        previous_handler = signal.signal(break_signal, signal.default_int_handler)
    try:
        result = run_operator_paid_trial(
            paths,
            args.port.upper(),
            _windows_port_available,
            recover_only=args.recover,
            reboot_trial=args.reboot_trial,
            reuse_openai_env=args.reuse_openai_env,
            reuse_connected_wifi=args.reuse_connected_wifi,
        )
    finally:
        if break_signal is not None:
            signal.signal(break_signal, previous_handler)
    print(
        json.dumps(
            {
                **asdict(result),
                "recovery_only": args.recover,
                **({"trial_scope": "reboot_trial"} if args.reboot_trial else {}),
                "factory_boot_requested": result.factory_boot_requested,
            }
        ),
        flush=True,
    )
    if result.recovery_failure is not None:
        return 3
    if not result.install_attempted:
        return 2
    return int(result.trial_failure is not None)


if __name__ == "__main__":
    raise SystemExit(main())
