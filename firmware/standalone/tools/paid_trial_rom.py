"""Connect an already-scoped K151 trial to esptool in a dedicated process.

There is no executable entry point. The caller supplies the reviewed port
check and the bounded owner-led conversation after the USB port is closed.
"""

import hashlib
import io
import json
import re
from collections.abc import Callable
from contextlib import redirect_stderr, redirect_stdout, suppress
from pathlib import Path

from check_trial_budget_snapshot import SETUP_STARTUP_MARKER, inspect_pinned_trial_evidence
from esp_app_image import (
    NVS_BYTES,
    NVS_OFFSET,
    OTADATA_BYTES,
    OTADATA_OFFSET,
    PARTITION_TABLE_BYTES,
    PARTITION_TABLE_OFFSET,
    SLOT_OFFSET,
)
from paid_trial_binding import BoundPaidTrial, PaidTrialPaths, run_bound_paid_trial
from paid_trial_sequence import PcPreflightFailure, PreflightFactoryBoot, TrialResult, TrialStep

_KEEP = {"flash_mode": "keep", "flash_freq": "keep", "flash_size": "keep"}


def _load_esptool():
    import esptool
    from esp_pylib.logger import EspLog
    from esptool import cmds
    from esptool.targets import ESP32S3ROM

    if esptool.__version__ != "5.6.0":
        raise ValueError("unreviewed esptool version")
    # A pre-existing Rich console can retain its original output streams.
    EspLog().set_console_options(quiet=True)
    return esptool.detect_chip, ESP32S3ROM, cmds


class _RomPaidTrial:
    def __init__(self, port, port_available, exercise_trial, review_dir):
        self.port = port
        self.review_dir = review_dir
        self.port_available = port_available
        self.exercise_trial = exercise_trial
        self.esptool = None
        self.chip = None
        self.preflight_factory_verified = False

    def close(self):
        self.preflight_factory_verified = False
        chip, self.chip = self.chip, None
        if chip is not None:
            chip._port.close()

    def _open_bound(self, files):
        identities = re.findall(
            r"^[ \t]*MAC:[ \t]*((?:[0-9a-f]{2}:){5}[0-9a-f]{2})[ \t]*\r?$",
            files.board_reference.decode("utf-8-sig"),
            flags=re.IGNORECASE | re.MULTILINE,
        )
        if len(identities) != 1:
            raise ValueError("missing or ambiguous reviewed board identity")
        expected_mac = tuple(bytes.fromhex(identities[0].replace(":", "")))

        self.close()
        if self.port_available(self.port) is not True:
            raise ValueError("reviewed port unavailable")
        if self.esptool is None:
            self.esptool = _load_esptool()
        detect_chip, rom_type, self.cmds = self.esptool
        self.chip = chip = detect_chip(self.port, connect_mode="default-reset", connect_attempts=1)
        if (
            type(chip) is not rom_type
            or chip.IS_STUB
            or chip.secure_download_mode
            or chip.get_chip_revision() != 2
            or chip.read_mac() != expected_mac
            or chip.get_secure_boot_enabled()
            or chip.get_flash_encryption_enabled()
        ):
            raise ValueError("current ROM identity or security differs")
        self.cmds.attach_flash(chip)
        if self.cmds.detect_flash_size(chip) != "16MB":
            raise ValueError("physical flash capacity differs")
        self._check_factory_metadata(files)

    def _check_factory_metadata(self, files):
        for offset, size, digest in (
            (PARTITION_TABLE_OFFSET, PARTITION_TABLE_BYTES, files.factory_table_sha256),
            (OTADATA_OFFSET, OTADATA_BYTES, files.factory_otadata_sha256),
        ):
            data = self.cmds.read_flash(self.chip, offset, size, no_progress=True)
            if (
                not isinstance(data, bytes)
                or len(data) != size
                or hashlib.sha256(data).hexdigest() != digest
            ):
                raise ValueError("current partition table or OTA metadata differs")

    def _verify(self, offset, data):
        self.cmds.verify_flash(self.chip, [(offset, data)], **_KEEP, diff=False)

    def _write(self, offset, data):
        self.cmds.write_flash(
            self.chip,
            [(offset, data)],
            **_KEEP,
            erase_all=False,
            encrypt=False,
            force=False,
        )

    def read_setup_nvs(self) -> bytes:
        """Read in memory on the same verified handle. Never export NVS or ROM output."""
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            data = self.cmds.read_flash(self.chip, NVS_OFFSET, NVS_BYTES, no_progress=True)
        if not isinstance(data, bytes) or len(data) != NVS_BYTES:
            raise ValueError("unexpected setup snapshot size")
        return data

    def _observe_trial_before_restore(self, files):
        receipt = self.review_dir / "trial-device-evidence.json"
        if receipt.exists():
            return
        try:
            snapshot = self.cmds.read_flash(self.chip, NVS_OFFSET, NVS_BYTES, no_progress=True)
            if not isinstance(snapshot, bytes) or len(snapshot) != NVS_BYTES:
                raise ValueError("unexpected trial NVS read length")
            if snapshot == files.nvs:
                # A resumed recovery may already have restored NVS.
                record = {"status": "matches_pretrial"}
                if SETUP_STARTUP_MARKER in files.app:
                    record["setup_startup"] = {"status": "missing"}
            else:
                idf = Path(__file__).resolve().parents[3] / ".local/idf61"
                record = {
                    "status": "observed",
                    **inspect_pinned_trial_evidence(snapshot, idf, files.app),
                }
        except (Exception, KeyboardInterrupt, SystemExit):
            record = {"status": "unavailable"}
            if SETUP_STARTUP_MARKER in files.app:
                record["setup_startup"] = {"status": "unavailable"}
        with receipt.open("x", encoding="utf-8") as output:
            json.dump(record, output)
            output.write("\n")

    def _reset_and_release(self):
        try:
            self.cmds.reset_chip(self.chip, "hard-reset")
        finally:
            self.close()

    def release_preflight(self) -> PreflightFactoryBoot | None:
        if not self.preflight_factory_verified:
            return None
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            try:
                self._reset_and_release()
            except (Exception, KeyboardInterrupt, SystemExit):
                return "unconfirmed"
        return "requested"

    def __call__(self, step: TrialStep, files: BoundPaidTrial) -> bool:
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            match step:
                case TrialStep.PREFLIGHT:
                    self._open_bound(files)
                    self._verify(SLOT_OFFSET, files.ota1)
                    # The verified factory app and boot metadata on this handle
                    # allow a normal boot request even if the NVS baseline differs.
                    self.preflight_factory_verified = True
                    self._verify(NVS_OFFSET, files.nvs)
                case TrialStep.WRITE_APP:
                    self.preflight_factory_verified = False
                    self._write(SLOT_OFFSET, files.app)
                case TrialStep.VERIFY_APP:
                    self._verify(SLOT_OFFSET, files.app)
                case (
                    TrialStep.BOOT_AND_RUN_ONE_TURN
                    | TrialStep.BOOT_AND_RUN_REBOOT_TRIAL
                    | TrialStep.REQUEST_FACTORY_BOOT
                ):
                    self._reset_and_release()
                case TrialStep.REBIND_FOR_RESTORE:
                    self._open_bound(files)
                case TrialStep.OBSERVE_TRIAL_BEFORE_RESTORE:
                    self._observe_trial_before_restore(files)
                case TrialStep.WRITE_ORIGINAL_OTA1:
                    self._write(SLOT_OFFSET, files.ota1)
                case TrialStep.VERIFY_ORIGINAL_OTA1:
                    self._verify(SLOT_OFFSET, files.ota1)
                case TrialStep.WRITE_PRETRIAL_NVS:
                    self._write(NVS_OFFSET, files.nvs)
                case TrialStep.VERIFY_PRETRIAL_NVS:
                    self._verify(NVS_OFFSET, files.nvs)
                case TrialStep.VERIFY_FACTORY_METADATA:
                    self._check_factory_metadata(files)
                case _:
                    return False
        if step in (TrialStep.BOOT_AND_RUN_ONE_TURN, TrialStep.BOOT_AND_RUN_REBOOT_TRIAL):
            return (
                self.exercise_trial is not None
                and files.speech_model is not None
                and self.exercise_trial(files.speech_model) is True
            )
        return True


def run_rom_paid_trial(
    paths: PaidTrialPaths,
    port: str,
    port_available: Callable[[str], bool],
    exercise_trial: Callable[[str], bool] | None,
    *,
    recover_only: bool = False,
    reboot_trial: bool = False,
    pc_preflight: Callable[[], PcPreflightFailure | None] | None = None,
) -> TrialResult:
    adapter = _RomPaidTrial(port, port_available, exercise_trial, paths.review_dir)
    try:
        return run_bound_paid_trial(
            paths,
            adapter,
            port=port,
            recover_only=recover_only,
            reboot_trial=reboot_trial,
            release_preflight=adapter.release_preflight,
            pc_preflight=pc_preflight,
        )
    finally:
        with suppress(OSError):
            adapter.close()
