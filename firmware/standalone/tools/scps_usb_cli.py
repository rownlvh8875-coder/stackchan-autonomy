"""Explicit opt-in serial SCPS provisioning client (NOT a device flasher).

This command cannot work until a separately approved K151 firmware activates
the SCPS port, trusted LCD, sensor, and physical STOP. It is never run by CI
against hardware. An operator can explicitly reuse existing local credentials
after matching the device code. Secret values stay out of command arguments.
"""

from __future__ import annotations

import argparse
import getpass
import json
import warnings
from collections.abc import Callable, Iterator
from contextlib import contextmanager
from functools import partial
from pathlib import Path
from typing import Protocol

from scps_models import SPEECH_MODELS
from scps_reference import (
    PcSession,
    validate_api_key,
    validate_wifi_credentials,
)
from scps_saved_setup import load_connected_wifi, load_openai_key
from scps_usb_wire import Frame, Op, ScpsWireError, SerialLike, expect, write_one


class OperatorInputs(Protocol):
    def __call__(self, prompt: str) -> str: ...


class _LocalInputError(ScpsWireError):
    def __init__(self, message: str, diagnostic: str):
        self.diagnostic = diagnostic
        super().__init__(message)


@contextmanager
def _local_inputs() -> Iterator[None]:
    with warnings.catch_warnings():
        # getpass warns before falling back to an input mode that echoes secrets.
        warnings.simplefilter("error", getpass.GetPassWarning)
        try:
            yield
        except getpass.GetPassWarning:
            raise _LocalInputError(
                "secure console input unavailable", "secure_input_unavailable"
            ) from None
        except EOFError:
            raise _LocalInputError("local setup input closed", "input_closed") from None
        except KeyboardInterrupt:
            raise _LocalInputError("local setup input canceled", "input_canceled") from None
        except OSError:
            raise _LocalInputError("local setup input unavailable", "input_io") from None


def run_pairing(
    port: SerialLike,
    *,
    text_input: OperatorInputs = input,
    hidden_input: OperatorInputs = getpass.getpass,
    say: Callable[[str], None] = print,
    on_phase: Callable[[str], None] = lambda _phase: None,
    load_wifi: Callable[[], tuple[bytes, str] | None] | None = None,
    load_api_key: Callable[[], str | None] | None = None,
    speech_model: str | None = None,
    continuous: bool = False,
) -> bool:
    """One single attempt, no auto-retry, no recording of submitted secrets."""
    try:
        on_phase("device_hello")
        hello = expect(port, Op.DEVICE_HELLO, 60 if continuous else 20)
        on_phase("pc_hello")
        pc = PcSession(hello.payload)
        write_one(port, Frame(Op.PC_HELLO, pc.pc_hello))
        on_phase("display_ready")
        expect(port, Op.DISPLAY_READY, 20, repeated_hello=hello if continuous else None)

        with _local_inputs():
            on_phase("pairing_code")
            say("PC pairing code: " + pc.sas)
            say("Compare all eight digits with the K151's trusted physical LCD.")
            observed = text_input("Type the 8 digits shown on the K151 LCD: ").strip()
            if len(observed) != 8 or not observed.isdecimal() or observed != pc.sas:
                raise _LocalInputError("pairing codes do not match; canceled", "code_mismatch")

            on_phase("speech_model")
            if speech_model is None:
                choices = ", ".join(SPEECH_MODELS)
                speech_model = text_input(f"Type the full speech model ID ({choices}): ").strip()
            if not speech_model:
                raise _LocalInputError(
                    "an explicitly selected supported speech model is required", "model_required"
                )
            if speech_model not in SPEECH_MODELS:
                raise _LocalInputError("unsupported speech model", "model_unsupported")
            say(f"Selected speech model: {speech_model}")

            on_phase("wifi_credentials")
            saved_wifi = load_wifi() if load_wifi is not None else None
            try:
                if saved_wifi is None:
                    if load_wifi is not None:
                        say("Saved Windows Wi-Fi is unavailable. Enter Wi-Fi details locally.")
                    ssid = text_input("Wi-Fi SSID (visible): ").encode("utf-8")
                    password = hidden_input("Wi-Fi password (hidden): ")
                else:
                    ssid, password = saved_wifi
                validate_wifi_credentials(ssid, password)
            except ValueError:
                raise _LocalInputError("invalid Wi-Fi credentials", "wifi_invalid") from None

            on_phase("api_key")
            api_key = load_api_key() if load_api_key is not None else None
            if api_key is None:
                if load_api_key is not None:
                    say("The selected file has no usable API key. Enter it locally.")
                api_key = hidden_input("OpenAI API key (hidden): ")
            try:
                validate_api_key(api_key)
            except ValueError:
                raise _LocalInputError("invalid OpenAI API key format", "api_key_invalid") from None

        # The device requires its own on-screen comparison and final head hold.
        on_phase("seal_credentials")
        sealed = pc.seal(
            ssid, password, api_key, observed, reviewed_locally=True, speech_model=speech_model
        )
        on_phase("send_credentials")
        write_one(port, Frame(Op.SEALED, sealed))
        on_phase("pending_touch")
        expect(port, Op.PENDING_TOUCH, 20)

        on_phase("owner_confirmation")
        say("If all 8 digits match, hold the K151 screen for 1 second and release.")
        say("At FINAL APPROVAL, lightly touch the top of the head for 3 seconds, then lift.")
        expect(port, Op.COMPLETED, 120)
        say("Device reports one-time RAM setup complete. No credential file was saved.")
        return True
    except Exception:
        # Explicit best-effort abort only. It is not proof of delivery.
        try:
            write_one(port, Frame(Op.STOP))
        except (OSError, ValueError, ScpsWireError):
            pass
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="K151 SCPS encrypted USB setup (requires approved device UI)"
    )
    parser.add_argument("--port", required=True, help="Exact COM/tty port; never auto-discovered")
    parser.add_argument(
        "--speech-model",
        choices=SPEECH_MODELS,
        help="Choose the speech model locally for this setup",
    )
    parser.add_argument(
        "--interactive",
        action="store_true",
        help="Explicitly acknowledge this opens the selected serial device",
    )
    parser.add_argument(
        "--reuse-openai-env", type=Path, help="Read the API key from this local .env"
    )
    parser.add_argument(
        "--reuse-connected-wifi",
        action="store_true",
        help="Use the connected Windows Wi-Fi profile",
    )
    parser.add_argument(
        "--failure-receipt", type=Path, help="Save only the fixed failure stage and reason locally"
    )
    parser.add_argument(
        "--continuous", action="store_true", help="Use the reviewed 60-second setup window"
    )
    args = parser.parse_args(argv)
    if not args.interactive:
        parser.error("--interactive is required; no automatic serial connection")
    # Import only when actually invoked. Existing project pins pyserial.
    try:
        import serial
    except ImportError as exc:
        parser.error("pyserial is required")
        raise AssertionError("unreachable") from exc

    phase = "serial_open"

    def set_phase(current: str) -> None:
        nonlocal phase
        phase = current

    try:
        port = serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=2)
        port.port = args.port
        port.dtr = port.rts = False
        with port:
            print(
                "로봇에 SETUP PRESENCE가 보이면 머리 윗면의 손을 먼저 떼세요. "
                "Ready for touch 또는 Touch top 안내가 나오면 손가락을 가볍게 3초 댔다가 완전히 떼세요. "
                "Hold accepted를 표시하는 화면에서는 그 문구가 나올 때까지 유지하세요.",
                flush=True,
            )
            run_pairing(
                port,
                on_phase=set_phase,
                speech_model=args.speech_model,
                continuous=args.continuous,
                load_wifi=load_connected_wifi if args.reuse_connected_wifi else None,
                load_api_key=(
                    partial(load_openai_key, args.reuse_openai_env)
                    if args.reuse_openai_env
                    else None
                ),
            )
    except (ScpsWireError, ValueError, OSError, EOFError, serial.SerialException) as exc:
        # Do not print sensitive exception parameters or serial payloads.
        reason = "setup_rejected"
        if isinstance(exc, ScpsWireError):
            reason = exc.diagnostic
        elif isinstance(exc, (OSError, serial.SerialException)):
            reason = "serial_io"
        if args.failure_receipt is not None:
            try:
                with args.failure_receipt.open("x", encoding="utf-8") as receipt:
                    json.dump({"stage": phase, "reason": reason}, receipt)
            except OSError:
                print("Setup failure receipt could not be saved.")
        print(f"Pairing failed at {phase} ({reason}).")
        if phase == "device_hello":
            print("If visible, note the status line under SETUP PRESENCE or USB SETUP.")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
