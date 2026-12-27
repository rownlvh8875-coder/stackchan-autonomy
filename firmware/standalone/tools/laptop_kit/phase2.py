"""Shared steps: the owner's private image build, its review and the PC precheck.

Nothing here writes to the robot. The owner's policy is not in this repository:
`owner_policy.py` must exist next to this file and define `policy_text`.
"""

import hashlib
import os
import sys

import phase1 as p1
from phase1 import BACKUP, BUILD, HERE, IDF, IDF_SHA, LOCAL, PORT, SOURCE_HEAD, SRC, run

REVIEW, PRIVATE = HERE / "review", HERE / "private"
KIT = SRC / "firmware/standalone/tools"
FACTORY = LOCAL / "device-backup/k151-original-20261118-01"
FACTORY_SHA = "c1241a7c87145ee8b9569cfbcfbb1f8c289641856f9b9b5ddf2ccd565019543e"
SLOT = (0x510000, 5_177_344)
MODEL = "gpt-realtime-2.1-mini"


def board_mac():
    text = (BACKUP / "board-reference.log").read_text()
    return bytes.fromhex(text.split("MAC:")[1].strip().replace(":", ""))


def private_build():
    from owner_policy import policy_text  # Local file. Never commit it.

    PRIVATE.mkdir(exist_ok=True)
    policy = PRIVATE / "k151_private_policy.inc"
    policy.write_text(policy_text(board_mac(), not p1.state["nvs"]["budget"]), encoding="ascii")
    # Only the owner kit can opt in. Never pass the key bytes as command-line values.
    pair = PRIVATE / "k151-lan.key"
    voice = PRIVATE / "k151-voice.key"
    update = PRIVATE / "k151-update.device"
    env, python, out, csv = p1.build(
        "private",
        f"-DK151_CONVERSATION_PRIVATE_POLICY={policy.as_posix()}",
        "-DK151_DIRECT_LEAD_MS="
        + ("1200" if os.environ.get("K151_DIRECT_LEAD_MS") == "1200" else "0"),
        f"-DK151_LAN_KEYFILE={pair.as_posix() if pair.is_file() else ''}",
        f"-DK151_VOICE_KEYFILE={voice.as_posix() if voice.is_file() else ''}",
        f"-DK151_UPDATE_KEYFILE={update.as_posix() if update.is_file() else ''}",
    )
    review(python, BACKUP / "nvs-a.bin", BUILD / "rehearsal", rehearsal=True)
    return hashlib.sha256((out / "k151_conversation_review.bin").read_bytes()).hexdigest()


def review(python, nvs, folder, *, rehearsal=False):
    """Run the repository's image, recovery and NVS checks on one folder."""
    folder.mkdir(parents=True, exist_ok=True)
    out = BUILD / "private"
    app = (out / "k151_conversation_review.bin").read_bytes()
    factory = (FACTORY / "factory-a.bin").read_bytes()
    (folder / "k151_conversation_review.bin").write_bytes(app)
    (folder / "factory-ota1-restore.bin").write_bytes(factory[SLOT[0] : sum(SLOT)])
    (folder / "pretrial-nvs.bin").write_bytes(nvs.read_bytes())
    (folder / "board-reference.log").write_bytes((BACKUP / "board-reference.log").read_bytes())
    manifest = folder / "review-manifest.json"
    manifest.unlink(missing_ok=True)
    env = {k: v for k, v in p1.clean_env().items() if k != "CI"}
    run(
        [
            python,
            KIT / "check_conversation_image.py",
            "--local-continuous",
            "--speech-model",
            MODEL,
            "--elf",
            out / "k151_conversation_review.elf",
            "--bin",
            folder / "k151_conversation_review.bin",
            "--idf-head",
            IDF_SHA,
            "--source-head",
            SOURCE_HEAD,
            "--partition-csv",
            out / "partitions.csv",
            "--sdkconfig",
            out / "sdkconfig",
            "--idf-dir",
            IDF,
            "--factory-a",
            FACTORY / "factory-a.bin",
            "--factory-b",
            FACTORY / "factory-b.bin",
            "--factory-sha256",
            FACTORY_SHA,
            "--factory-ota1",
            folder / "factory-ota1-restore.bin",
            "--pretrial-nvs",
            folder / "pretrial-nvs.bin",
            "--out",
            manifest,
            *(["--offline-nvs-rehearsal"] if rehearsal else []),
        ],
        env=env,
    )
    return manifest


def precheck():
    """Ops venv, same console. Check local inputs before anything is written."""
    sys.path.insert(0, str(KIT))
    from paid_trial_operator import _check_pc_setup, _windows_port_available

    problem = _check_pc_setup(LOCAL.parent / ".env", False)
    if problem is None and not _windows_port_available(PORT):
        problem = "port_busy"
    print(f" 사전 확인: {problem or '정상'}")
    sys.exit(0 if problem is None else 2)


if __name__ == "__main__":
    precheck()
