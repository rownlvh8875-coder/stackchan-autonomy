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
                "Setup saved on robot과 Say Hi StackChan이 보이면 USB를 뽑으세요. "
                "호출 후 Wait for quiet 동안 조용히 기다리고 Say your question이 뜨면 질문하세요."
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
        if args.install:
            try:
                if not _install(perform, claim):
                    return False
            finally:
                if not state.exists():
                    adapter.release_preflight()
            _write_claim(installed, header)
            if not perform(TrialStep.REQUEST_FACTORY_BOOT):
                return False
            print("상시 운영판을 설치하고 검증했습니다.", flush=True)
        elif reboot_installed() == "unlock":
            return True
        return _setup(args, files, present, reboot_installed)
    finally:
        adapter.close()


def main(argv=None):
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
    args = parser.parse_args(argv)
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
