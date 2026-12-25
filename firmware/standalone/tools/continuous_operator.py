"""Install the reviewed K151 operating image once, with explicit-only recovery."""

from __future__ import annotations

import argparse
import io
import json
import os
import re
import subprocess
import sys
import time
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

import device_settings
from check_trial_budget_snapshot import _pinned_parser, continuous_setup_action
from paid_trial_binding import PaidTrialPaths, _bind_files, _lock_operator, _read_bounded, _sha256
from paid_trial_operator import (
    _check_pc_setup,
    _interactive_console,
    _wait_for,
    _windows_port_available,
)
from paid_trial_rom import _RomPaidTrial
from paid_trial_sequence import TrialStep
from scps_saved_setup import load_connected_wifi, load_openai_key


def _install(perform, claim):
    if not perform(TrialStep.PREFLIGHT):
        return False
    claim()
    return perform(TrialStep.WRITE_APP) and perform(TrialStep.VERIFY_APP)


def _restore(perform):
    return all(
        perform(step)
        for step in (
            TrialStep.REBIND_FOR_RESTORE,
            TrialStep.WRITE_ORIGINAL_OTA1,
            TrialStep.VERIFY_ORIGINAL_OTA1,
            TrialStep.WRITE_PRETRIAL_NVS,
            TrialStep.VERIFY_PRETRIAL_NVS,
            TrialStep.VERIFY_FACTORY_METADATA,
            TrialStep.REQUEST_FACTORY_BOOT,
        )
    )


def _write_claim(path, header):
    with path.open("x", encoding="utf-8", newline="\n") as output:
        output.write(json.dumps(header, sort_keys=True) + "\n")
        output.flush()
        os.fsync(output.fileno())


def resume_installed_setup(adapter, files, idf_dir: Path, allow_first_budget: bool) -> str:
    """Reboot the verified installed app only. Never write or reset an existing ledger."""
    with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
        adapter._open_bound(files)
    if not adapter(TrialStep.VERIFY_APP, files):
        raise ValueError("installed image verification failed")
    adapter.preflight_factory_verified = True
    try:
        snapshot = adapter.read_setup_nvs()
        action = continuous_setup_action(
            files.nvs, snapshot, _pinned_parser(idf_dir), allow_first_budget
        )
        adapter.preflight_factory_verified = False
        if not adapter(TrialStep.REQUEST_FACTORY_BOOT, files):
            raise ValueError("installed image restart failed")
        return action
    finally:
        adapter.release_preflight()


def write_settings(adapter, sector: bytes) -> None:
    """Write only the last OTA1 sector on an already bound handle, then read it back."""
    if len(sector) != device_settings.SECTOR or adapter.chip is None:
        raise ValueError("settings sector or board handle missing")
    with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
        adapter._write(device_settings.ADDRESS, sector)
        adapter._verify(device_settings.ADDRESS, sector)


def _settings(args, files, consent):
    """Settings go straight from this process to the robot. Never saved or printed."""
    if consent.get("store_settings_unencrypted") is not True:
        raise ValueError("unencrypted robot settings were not approved")
    turns, follow_up = consent.get("turns_per_minute"), consent.get("follow_up_listening")
    if type(turns) is not int or type(follow_up) is not bool:
        raise ValueError("conversation options were not approved")
    live = args.live_model
    if live and consent.get("google_free_tier_data_use") is not True:
        raise ValueError("use of the conversation by the free service was not approved")
    api_key = load_openai_key(args.reuse_openai_env, "GEMINI_API_KEY" if live else "OPENAI_API_KEY")
    wifi = args.wifi() if callable(args.wifi) else None
    if not api_key or not wifi:
        raise ValueError("local settings unavailable")
    mac = re.search(
        r"(?mi)^MAC:\s*((?:[0-9a-f]{2}:){5}[0-9a-f]{2})\s*$",
        files.board_reference.decode("utf-8-sig"),
    )[1]
    return device_settings.build_sector(
        mac=bytes.fromhex(mac.replace(":", "")),
        ssid=wifi[0],
        password=wifi[1],
        api_key=api_key,
        speech_model=live or files.speech_model,
        paid_voice=consent.get("continuous_paid_voice") is True,
        follow_up=follow_up,
        turns_per_minute=turns,
    )


def _setup(args, files, present, reboot_installed):
    attempt = len(list(args.review_dir.glob("setup-attempt-*.json")))
    while True:
        attempt += 1
        if not _wait_for(present, 15, time.monotonic, time.sleep):
            return False
        print("로봇 화면의 Ready for touch를 기다린 뒤 머리를 3초 대고 완전히 떼세요.", flush=True)
        command = [
            sys.executable,
            str(Path(__file__).with_name("scps_usb_cli.py")),
            "--port",
            args.port,
            "--interactive",
            "--continuous",
            "--speech-model",
            files.speech_model,
            "--failure-receipt",
            str(args.review_dir / f"setup-attempt-{attempt:03d}.json"),
        ]
        if args.reuse_openai_env is not None:
            command.extend(["--reuse-openai-env", str(args.reuse_openai_env)])
        if args.reuse_connected_wifi:
            command.append("--reuse-connected-wifi")
        try:
            result = subprocess.run(command, timeout=205, check=False)
        except subprocess.TimeoutExpired:
            result = None
        if result is not None and result.returncode == 0:
            print(
                "USB 설정 전송을 마쳤습니다. 로봇에 표시된 잠금 코드를 따로 적고 Saved를 눌렀다 떼세요. "
                "PAID OPENAI VOICE에서 화면을 1초 누르고 떼면 저장을 진행합니다. "
                "'설정을 로봇에 저장했어요'와 '자비스'이 보이면 USB를 뽑으세요. "
                "호출 후 '네, 잠깐만요' 동안 조용히 기다리고 '말씀하세요'가 뜨면 질문하세요."
            )
            return True
        if (
            input("설정을 다시 할 때만 R을 누르고 Enter를 누르세요. 종료는 Enter입니다. ")
            .strip()
            .lower()
            != "r"
        ):
            return False
        action = reboot_installed()
        if action == "unlock":
            return True
        if not action:
            return False


def _run(args):
    from serial.tools.list_ports import comports

    review = args.review_dir
    manifest = review / "review-manifest.json"
    approval = review / "approval.json"
    state = review / "continuous-install.json"
    installed = review / "continuous-installed.json"
    restored = review / "continuous-restored.json"
    manifest_wire = _read_bounded(manifest, 64 * 1024)
    approval_wire = _read_bounded(approval, 64 * 1024)
    m, consent = json.loads(manifest_wire), json.loads(approval_wire)
    review_sha = _sha256(manifest_wire)
    if (
        consent.get("review_sha256") != review_sha
        or consent.get("install_and_keep_ota1") is not True
    ):
        return False
    paths = PaidTrialPaths(
        review,
        review / "k151_conversation_review.bin",
        review / "factory-ota1-restore.bin",
        review / "pretrial-nvs.bin",
        review / "board-reference.log",
    )
    files = _bind_files(
        paths, m, consent, reboot_trial=False, continuous=True, recover_only=args.restore
    )
    header = {
        "review_sha256": review_sha,
        "approval_sha256": _sha256(approval_wire),
        "port": args.port,
    }
    if restored.exists():
        return False
    if args.restore:
        restore_consent = json.loads(_read_bounded(review / "restore-approval.json", 4096))
        if (
            restore_consent.get("review_sha256") != review_sha
            or restore_consent.get("restore_stock_ota1_and_nvs") is not True
        ):
            return False
    elif consent.get("continuous_paid_voice") is not True:
        return False
    if args.install:
        if state.exists() or installed.exists():
            return False
    elif json.loads(_read_bounded(state, 4096)) != header:
        return False
    if args.setup and json.loads(_read_bounded(installed, 4096)) != header:
        return False
    if (
        not args.restore
        and _check_pc_setup(args.reuse_openai_env, args.reuse_connected_wifi) is not None
    ):
        return False

    match = re.search(
        r"(?mi)^MAC:\s*((?:[0-9a-f]{2}:){5}[0-9a-f]{2})\s*$",
        files.board_reference.decode("utf-8-sig"),
    )
    if not match:
        return False
    identity = match[1].replace(":", "").lower()

    def present():
        return any(
            p.device.casefold() == args.port.casefold()
            and (p.vid, p.pid) == (0x303A, 0x1001)
            and p.serial_number
            and re.sub(r"[^0-9a-f]", "", p.serial_number.lower()) == identity
            for p in comports()
        )

    adapter = _RomPaidTrial(
        args.port, lambda p: present() and _windows_port_available(p), None, review
    )

    def perform(step):
        return adapter(step, files)

    def reboot_installed():
        action = resume_installed_setup(
            adapter, files, args.idf_dir, consent.get("create_initial_budget")
        )
        if action == "unlock":
            print("기존 설정 기록을 감지했습니다. 로봇에서 잠금을 해제하세요.")
        if action == "resume_budget":
            print("이전에 만든 미사용 예산을 유지하고 첫 설정을 이어갑니다.")
        return action

    def claim():
        if manifest.read_bytes() != manifest_wire or approval.read_bytes() != approval_wire:
            raise ValueError("review or approval changed during install preflight")
        _write_claim(state, header)

    try:
        if args.restore:
            if not _restore(perform):
                return False
            _write_claim(restored, header)
            return _wait_for(present, 15, time.monotonic, time.sleep)
        sector = _settings(args, files, consent) if args.installed_settings else None
        if args.install:
            try:
                if not _install(perform, claim):
                    return False
            finally:
                if not state.exists():
                    adapter.release_preflight()
            _write_claim(installed, header)
            if sector is not None:
                write_settings(adapter, sector)
            if not perform(TrialStep.REQUEST_FACTORY_BOOT):
                return False
            print("상시 운영판을 설치하고 검증했습니다.", flush=True)
            if sector is not None:
                return True
        elif sector is not None:
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                adapter._open_bound(files)
            if not perform(TrialStep.VERIFY_APP):
                return False
            write_settings(adapter, sector)
            return perform(TrialStep.REQUEST_FACTORY_BOOT)
        elif reboot_installed() == "unlock":
            return True
        return _setup(args, files, present, reboot_installed)
    finally:
        adapter.close()


def main(argv=None, wifi=load_connected_wifi):
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--install", action="store_true")
    modes.add_argument("--setup", action="store_true")
    modes.add_argument("--restore", action="store_true")
    parser.add_argument("--review-dir", type=Path, required=True)
    parser.add_argument(
        "--idf-dir", type=Path, default=Path(__file__).resolve().parents[3] / ".local" / "idf61"
    )
    parser.add_argument("--port", required=True)
    parser.add_argument("--reuse-openai-env", type=Path)
    parser.add_argument("--reuse-connected-wifi", action="store_true")
    parser.add_argument(
        "--installed-settings",
        action="store_true",
        help="Write approved settings to the robot unencrypted, so it needs no local input",
    )
    parser.add_argument(
        "--live-model",
        choices=["gemini-4-live"],
        help="Use the free Google speech-to-speech service and GEMINI_API_KEY for the settings",
    )
    args = parser.parse_args(argv)
    if args.live_model and not args.installed_settings:
        parser.error("a live model needs --installed-settings")
    if args.installed_settings and (args.restore or args.reuse_openai_env is None):
        parser.error("installed settings need --install or --setup and a local .env")
    args.wifi = wifi
    if not _interactive_console():
        return 2
    try:
        with (args.review_dir / "continuous.lock").open("a+b") as lock:
            _lock_operator(lock)
            return 0 if _run(args) else 2
    except (Exception, KeyboardInterrupt, SystemExit) as error:
        print(
            f"Continuous operator stopped ({type(error).__name__}). Check the local install journal."
        )
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
