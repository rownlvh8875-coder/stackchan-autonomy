"""Bind a K151 conversation image and its local trial restore review."""

import argparse
import json
import os
import subprocess
from pathlib import Path

from check_board_probe import validate_slot
from check_idf_build import validate, verify_realtime_transport
from check_resource_bench import inspect_model_image
from check_trial_budget_snapshot import (
    SETUP_STARTUP_MARKER,
    SETUP_STARTUP_SCOPE,
    inspect_pinned_snapshot,
)
from esp_app_image import SLOT_OFFSET, bind_source_head, validate_source_head
from offline_factory_recovery import Rejected, verify_trial_restore
from paid_trial_sequence import REBOOT_TRIAL_BUDGET_KEYS, REBOOT_TRIAL_PAID_TURNS
from prepare_phrase_model import PIN as PHRASE_PIN
from prepare_phrase_model import PREFIX as PHRASE_PREFIX
from scps_models import require_speech_model

PUBLIC_MARKER = b"K151_CONVERSATION_REVIEW_NO_RELEASE"
PRIVATE_MARKER = b"K151_CONVERSATION_LOCAL_RELEASE"
ONE_TURN_MARKER = PRIVATE_MARKER + b"_ONE_PAID_TURN\0"
DEVICE_OBSERVED_MARKER = PRIVATE_MARKER + b"_ONE_PAID_TURN_DEVICE_OBSERVED\0"
CONTINUOUS_MARKER = PRIVATE_MARKER + b"_CONTINUOUS"
CONTINUOUS_UNLOCK_MARKER = CONTINUOUS_MARKER + b"_LOCAL_UNLOCK\0"
CONTINUOUS_KIND = "LOCAL_CONTINUOUS_OWNER_REVIEW"
REBOOT_TRIAL_MARKER = PRIVATE_MARKER + b"_REBOOT_TRIAL\0"
POLICY_B_BASIS = "functional_evidence_accepted_by_owner"
POLICY_B_MARKER = POLICY_B_BASIS.encode("ascii") + b"\0"


def _screen_text(text: str) -> bytes:
    return text.encode() + b"\0"


def verify_reboot_trial_marker(app: bytes) -> None:
    if REBOOT_TRIAL_MARKER not in app or any(
        marker in app
        for marker in (PUBLIC_MARKER, ONE_TURN_MARKER, DEVICE_OBSERVED_MARKER, CONTINUOUS_MARKER)
    ):
        raise ValueError("mixed or incompatible reboot trial image")


def verify_sdkconfig(text: str) -> None:
    expected = {
        "CONFIG_SPIRAM": "y",
        "CONFIG_SPIRAM_MODE_QUAD": "y",
        "CONFIG_SPIRAM_SPEED_80M": "y",
        "CONFIG_SPIRAM_USE_MALLOC": "y",
        "CONFIG_FREERTOS_HZ": "1000",
        "CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0": "y",
        "CONFIG_ESP_MAIN_TASK_STACK_SIZE": "12288",
        "CONFIG_ESP_CONSOLE_UART_DEFAULT": "y",
        "CONFIG_ESP_CONSOLE_SECONDARY_NONE": "y",
        "CONFIG_ESP_COREDUMP_ENABLE_TO_NONE": "y",
        "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY": "y",
    }
    values = dict(line.split("=", 1) for line in text.splitlines() if line.startswith("CONFIG_"))
    for key, value in expected.items():
        if values.get(key) != value:
            raise ValueError(f"conversation build requires {key}")


def verify_continuous_marker(app: bytes) -> None:
    if (
        CONTINUOUS_UNLOCK_MARKER not in app
        or POLICY_B_MARKER not in app
        or any(
            marker in app
            for marker in (
                PUBLIC_MARKER,
                ONE_TURN_MARKER,
                DEVICE_OBSERVED_MARKER,
                REBOOT_TRIAL_MARKER,
                SETUP_STARTUP_MARKER,
            )
        )
    ):
        raise ValueError("incompatible continuous owner image")


def inspect_image(
    app: bytes,
    elf_sha256: str,
    partition_csv: str,
    *,
    local_one_turn: bool = False,
    local_reboot_trial: bool = False,
    local_continuous: bool = False,
    speech_model: str | None = None,
) -> dict:
    if sum((local_one_turn, local_reboot_trial, local_continuous)) > 1:
        raise ValueError("choose one local review mode")
    local = local_one_turn or local_reboot_trial or local_continuous
    if local:
        speech_model = require_speech_model(speech_model)
    elif speech_model is not None:
        raise ValueError("a speech model is only supported for a private trial review")
    policy_b = POLICY_B_MARKER in app
    if policy_b and not (local_reboot_trial or local_continuous):
        raise ValueError("Policy B requires a local reboot trial review")
    setup_startup = SETUP_STARTUP_MARKER in app
    if setup_startup and not local_reboot_trial:
        raise ValueError("setup startup evidence requires a local reboot trial review")
    pack = PHRASE_PIN["pack"]
    envelope = inspect_model_image(
        app,
        elf_sha256,
        b"k151_conversation_review",
        (PHRASE_PREFIX, pack["bytes"], pack["sha256"]),
    )
    if local_continuous:
        verify_continuous_marker(app)
    elif local_reboot_trial:
        verify_reboot_trial_marker(app)
    elif local_one_turn:
        measured = ONE_TURN_MARKER in app
        device_observed = DEVICE_OBSERVED_MARKER in app
        if (
            PUBLIC_MARKER in app
            or CONTINUOUS_MARKER in app
            or REBOOT_TRIAL_MARKER in app
            or measured == device_observed
        ):
            raise ValueError("mixed or incompatible conversation image")
    elif PRIVATE_MARKER in app:
        raise ValueError("private release marker in public conversation image")
    elif PUBLIC_MARKER not in app:
        # ESP_LOGW wraps this marker in its format string, including a newline.
        raise ValueError("missing public conversation marker")
    markers = (_screen_text("“자비스” 하고 불러 주세요"),)
    if local_reboot_trial:
        markers += (
            _screen_text("전원을 껐다가 다시 켜 주세요"),
            _screen_text("이전 기록을 확인했어요"),
        )
    if not local_continuous and (not local_reboot_trial or policy_b):
        markers += (_screen_text("시험이 끝났어요"),)
    for marker in markers:
        if marker not in app:
            raise ValueError(f"missing expected conversation marker {marker.decode()!r}")
    verify_realtime_transport(app, require_owner_model=policy_b)
    kind = "CONVERSATION_REVIEW_NO_RELEASE"
    if local_reboot_trial:
        kind = "LOCAL_REBOOT_PAID_TRIAL_REVIEW"
    elif local_continuous:
        kind = CONTINUOUS_KIND
    elif local_one_turn:
        kind = "LOCAL_ONE_PAID_TURN_REVIEW"
    result = {
        **envelope,
        **validate_slot(
            partition_csv, SLOT_OFFSET, envelope["erase_span_bytes"], require_nvs=local
        ),
        "kind": kind,
        "private_board_policy_embedded": local,
        "cloud_enabled_at_boot": False,
        "paid_api_called": False,
        "physical_output_or_stop_proven": False,
    }
    if local:
        result["speech_model"] = speech_model
    if local_reboot_trial:
        result.update(
            reboot_trial_paid_turns=dict(REBOOT_TRIAL_PAID_TURNS),
            runtime_budget_write_scope=list(REBOOT_TRIAL_BUDGET_KEYS),
            runtime_owner_setup_write_scope="sc_owner/owner_cfg_v2",
        )
    if local_continuous:
        result.update(
            runtime_budget_write_scope="sc_gpt/budget",
            runtime_agent_notes_write_scope="sc_gpt/agent_notes",
            runtime_agent_volume_write_scope="sc_gpt/agent_volume",
            runtime_owner_setup_write_scope="sc_owner/owner_cfg_v2",
            setup_first_frame_wait_seconds=60,
            automatic_factory_restore=False,
        )
    if policy_b:
        result.update(output_basis=POLICY_B_BASIS, electrical_safety_proven=False)
    if setup_startup:
        result["runtime_setup_diagnostic_write_scope"] = SETUP_STARTUP_SCOPE
    if local_one_turn:
        result["one_turn_output_basis"] = (
            "device_diagnostics" if device_observed else "electrical_measurement"
        )
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("elf", "bin", "partition-csv", "sdkconfig", "out"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--idf-head", required=True)
    parser.add_argument("--source-head", required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--local-one-turn", action="store_true")
    mode.add_argument("--local-reboot-trial", action="store_true")
    mode.add_argument("--local-continuous", action="store_true")
    parser.add_argument(
        "--offline-nvs-rehearsal",
        action="store_true",
        help="Review an archived NVS snapshot and disable the paid-trial launcher",
    )
    parser.add_argument(
        "--idf-dir", type=Path, help="Pinned IDF checkout for the reboot budget review"
    )
    for name in ("factory-a", "factory-b", "factory-ota1", "pretrial-nvs"):
        parser.add_argument(f"--{name}", type=Path)
    parser.add_argument("--factory-sha256")
    parser.add_argument("--speech-model", help="Explicit speech model choice for the private trial")
    args = parser.parse_args(argv)
    restore = (
        args.factory_a,
        args.factory_b,
        args.factory_sha256,
        args.factory_ota1,
        args.pretrial_nvs,
    )
    local = args.local_one_turn or args.local_reboot_trial or args.local_continuous
    if local and ("CI" in os.environ or not all(restore)):
        parser.error("a private trial review requires local execution and all restore inputs")
    if not local and any(restore):
        parser.error("restore inputs are only supported for a private trial review")
    review_budget = args.local_reboot_trial or args.local_continuous
    if review_budget != (args.idf_dir is not None):
        parser.error("--idf-dir is required only for reboot-trial and continuous reviews")
    if args.offline_nvs_rehearsal and not review_budget:
        parser.error("--offline-nvs-rehearsal requires a reboot-trial or continuous review")
    local_kind = (
        "LOCAL_REBOOT_PAID_TRIAL_REVIEW"
        if args.local_reboot_trial
        else CONTINUOUS_KIND
        if args.local_continuous
        else "LOCAL_ONE_PAID_TURN_REVIEW"
    )

    try:
        validate_source_head(args.source_head)
        verify_sdkconfig(args.sdkconfig.read_text(encoding="utf-8"))
        base = validate(args.elf, args.bin, args.idf_head)
        result = inspect_image(
            args.bin.read_bytes(),
            base["elf"]["sha256"],
            args.partition_csv.read_text(encoding="utf-8"),
            local_one_turn=args.local_one_turn,
            local_reboot_trial=args.local_reboot_trial,
            local_continuous=args.local_continuous,
            speech_model=args.speech_model,
        )
        result.update(
            idf_commit=base["idf_commit"],
            elf=base["elf"],
            source_head=bind_source_head(result["app_version"], args.source_head),
            psram_console_and_task_config_verified=True,
        )
        if local:
            result["recovery"] = verify_trial_restore(*restore)
        if args.local_one_turn:
            result["runtime_budget_write_scope"] = "sc_gpt/budget"
        if review_budget:
            baseline = inspect_pinned_snapshot(
                args.pretrial_nvs, args.idf_dir, require_fresh_reboot_trial=True
            )
            if (
                baseline["pretrial_nvs_sha256"]
                != result["recovery"]["restore_in_order"][1]["sha256"]
            ):
                raise ValueError("pretrial NVS changed during review")
            verified = (
                "fresh_reboot_state_verified"
                if args.local_reboot_trial
                else "fresh_continuous_state_verified"
            )
            result[verified] = not args.offline_nvs_rehearsal
            if args.offline_nvs_rehearsal:
                result["offline_rehearsal_only"] = True
            result["budget_baseline"] = {
                field: baseline[field]
                for field in (
                    "pretrial_nvs_sha256",
                    "trial_budget_must_be_missing",
                    "trial_budget_sha256",
                )
            }
        with args.out.open("x", encoding="utf-8") as output:
            output.write(json.dumps(result, indent=2) + "\n")
    except (OSError, ValueError, Rejected, KeyError, TypeError, subprocess.SubprocessError):
        if not local:
            raise
        print(f"{local_kind}_REJECTED")
        return 2
    if local:
        print(f"{local_kind}_WRITTEN_NO_AUTHORIZATION")
    else:
        print(json.dumps(result, separators=(",", ":")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
