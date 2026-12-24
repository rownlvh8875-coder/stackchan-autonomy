"""K151 phase 1: read-only board backup, pinned ESP-IDF install, public review build.

Never writes to the robot. Backups may hold Wi-Fi settings, so their contents
are never printed. status.json has only results, hashes and step names.
"""

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent  # <repository>\.local\agent
LOCAL = HERE.parent
SRC, IDF, TOOLS, OPS = HERE / "src", LOCAL / "idf61", LOCAL / "idf-tools", HERE / "ops"
BACKUP, BUILD = HERE / "backup", HERE / "b"
IDF_SHA = "fff9895c82d744c7237be8847347bdd1b07c6643"
SOURCE_HEAD = (HERE / "source-head.txt").read_text().strip()
PORT = "COM3"
REGIONS = {
    "partition-table.bin": (0x8000, 0x1000),
    "otadata.bin": (0xD000, 0x2000),
    "nvs-a.bin": (0x9000, 0x4000),
    "nvs-b.bin": (0x9000, 0x4000),
    "ota1-before.bin": (0x510000, 5_177_344),
}
STATUS, LOG = HERE / "status.json", HERE / "phase1.log"
state = json.loads(STATUS.read_text(encoding="utf-8")) if STATUS.exists() else {}


def save(step, result, **extra):
    state[step] = {"result": result, "at": time.strftime("%H:%M:%S"), **extra}
    STATUS.write_text(json.dumps(state, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"[{step}] {result}", flush=True)


def run(args, *, env=None, cwd=None, quiet=False):
    with LOG.open("ab") as log:
        log.write(f"\n$ {' '.join(map(str, args))}\n".encode())
        process = subprocess.Popen(
            list(map(str, args)), env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
        )
        out = bytearray()
        for line in process.stdout:
            log.write(line)
            log.flush()
            out += line
            if not quiet:
                print(line.decode("utf-8", "replace").rstrip()[:110], flush=True)
    if process.wait():
        raise RuntimeError(f"{Path(str(args[0])).name} exited {process.returncode}")
    return bytes(out).decode("utf-8", "replace")


def clean_env():
    env = dict(os.environ)
    for name in ("PYTHONHOME", "PYTHONPATH", "VIRTUAL_ENV", "MSYSTEM", "IDF_PYTHON_ENV_PATH"):
        env.pop(name, None)
    env.update(PYTHONUTF8="1", IDF_PATH=str(IDF), IDF_TOOLS_PATH=str(TOOLS))
    env["PATH"] = str(Path(sys._base_executable).parent) + os.pathsep + env["PATH"]
    return env


def ops_python():
    python = OPS / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    if not python.exists():
        run([sys._base_executable, "-m", "venv", OPS])
    run(
        [
            python,
            "-m",
            "pip",
            "install",
            "-q",
            "--disable-pip-version-check",
            "esptool==5.6.0",
            "pyserial==3.5",
            "cryptography",
        ]
    )
    return python


def read_board():
    """Runs inside the ops venv. ROM reads only: no stub, write or erase."""
    from esptool import cmds, detect_chip

    BACKUP.mkdir(exist_ok=True)
    chip = detect_chip(PORT, connect_mode="default-reset", connect_attempts=2)
    try:
        facts = {
            "chip": chip.CHIP_NAME,
            "revision": chip.get_chip_revision(),
            "secure_boot": bool(chip.get_secure_boot_enabled()),
            "flash_encryption": bool(chip.get_flash_encryption_enabled()),
        }
        mac = ":".join(f"{b:02x}" for b in chip.read_mac())
        cmds.attach_flash(chip)
        facts["flash"] = cmds.detect_flash_size(chip)
        if facts != {
            "chip": "ESP32-S3",
            "revision": 2,
            "secure_boot": False,
            "flash_encryption": False,
            "flash": "16MB",
        }:
            raise RuntimeError(f"unexpected board: {facts}")
        (BACKUP / "board-reference.log").write_text(f"K151 board reference\nMAC: {mac}\n")
        hashes = {}
        for name, (offset, size) in REGIONS.items():
            print(f"읽는 중: {name} ({size:,} bytes)", flush=True)
            data = cmds.read_flash(chip, offset, size)
            if len(data) != size or hashlib.md5(data).hexdigest() != chip.flash_md5sum(
                offset, size
            ):
                raise RuntimeError(f"{name}: read-back digest differs")
            (BACKUP / name).write_bytes(data)
            hashes[name] = hashlib.sha256(data).hexdigest()
            facts.setdefault("md5", {})[name] = hashlib.md5(data).hexdigest()
        if hashes["nvs-a.bin"] != hashes["nvs-b.bin"]:
            raise RuntimeError("two NVS reads differ")
        cmds.reset_chip(chip, "hard-reset")
    finally:
        chip._port.close()
    factory = (LOCAL / "device-backup/k151-original-20261118-01/factory-a.bin").read_bytes()
    same = {}
    for name, (offset, size) in REGIONS.items():
        same[name] = (BACKUP / name).read_bytes() == factory[offset : offset + size]
    (BACKUP / "result.json").write_text(
        json.dumps({**facts, "sha256": hashes, "same_as_factory": same}, indent=2)
    )


def install_idf():
    git = shutil.which("git")
    if not git:
        raise RuntimeError("git not found")
    if not (IDF / "tools/idf.py").exists():
        run(
            [
                git,
                "-c",
                "core.longpaths=true",
                "clone",
                "--progress",
                "--branch",
                "v6.1",
                "--depth",
                "1",
                "--recurse-submodules",
                "--shallow-submodules",
                "-j",
                "4",
                "https://github.com/espressif/esp-idf.git",
                IDF,
            ]
        )
    run([git, "-C", IDF, "config", "core.longpaths", "true"], quiet=True)
    head = run([git, "-C", IDF, "rev-parse", "HEAD"], quiet=True).strip()
    if head != IDF_SHA:
        raise RuntimeError(f"unexpected ESP-IDF commit {head}")
    run([git, "-C", IDF, "submodule", "update", "--init", "--recursive", "--depth", "1"])
    tool = IDF / "tools/idf_tools.py"
    run([sys._base_executable, tool, "install", "--targets=esp32s3"], env=clean_env())
    run([sys._base_executable, tool, "install-python-env"], env=clean_env())
    return head


def idf_env():
    env = clean_env()
    text = run(
        [sys._base_executable, IDF / "tools/idf_tools.py", "export", "--format", "key-value"],
        env=env,
        quiet=True,
    )
    for line in text.splitlines():
        name, eq, value = line.partition("=")
        if eq and re.fullmatch(r"[A-Z_][A-Z0-9_]*", name):
            env[name] = value.replace("%PATH%", env["PATH"]).replace("$PATH", env["PATH"])
    pythons = sorted((TOOLS / "python_env").glob("*/Scripts/python.exe"))
    if not pythons:
        raise RuntimeError("ESP-IDF python environment missing")
    env.setdefault("IDF_PYTHON_ENV_PATH", str(pythons[-1].parents[1]))
    env.setdefault("ESP_IDF_VERSION", "6.1")
    env["PATH"] = str(pythons[-1].parent) + os.pathsep + env["PATH"]
    return env, pythons[-1]


def build(name, *defines):
    env, python = idf_env()
    # A kept sdkconfig would hide changed defaults.
    (BUILD / name / "sdkconfig").unlink(missing_ok=True)
    app, out = SRC / "firmware/standalone/esp_app", BUILD / name
    idf = [python, IDF / "tools/idf.py", "-C", app]
    if not (app / "managed_components/espressif__esp-sr").exists():
        run(
            [
                *idf,
                "-B",
                BUILD / "deps",
                f"-DSDKCONFIG={BUILD / 'deps/sdkconfig'}",
                "-DIDF_TARGET=esp32s3",
                "reconfigure",
            ],
            env=env,
        )
    pack = SRC / "firmware/standalone/resource_bench/main/srmodels.bin"
    if not pack.exists():
        run(
            [
                python,
                SRC / "firmware/standalone/tools/prepare_wakenet_assets.py",
                "--source",
                app
                / "managed_components/espressif__esp-sr/model/wakenet_model/wn9l_histackchan_tts3",
                "--out",
                pack,
            ],
            env=env,
        )
    run(
        [
            *idf,
            "-B",
            out,
            "-DK151_CONVERSATION_REVIEW=ON",
            *defines,
            f"-DSDKCONFIG={out / 'sdkconfig'}",
            "-DIDF_TARGET=esp32s3",
            f"-DPROJECT_VER={SOURCE_HEAD[:12]}",
            "build",
        ],
        env=env,
    )
    csv = out / "partitions.csv"
    run(
        [
            python,
            IDF / "components/partition_table/gen_esp32part.py",
            out / "partition_table/partition-table.bin",
            csv,
        ],
        env=env,
        quiet=True,
    )
    return env, python, out, csv


def public_build():
    env, python, out, csv = build("public", "-DK151_CONVERSATION_PRIVATE_POLICY=")
    manifest = out / "validation-manifest.json"
    manifest.unlink(missing_ok=True)
    run(
        [
            python,
            SRC / "firmware/standalone/tools/check_conversation_image.py",
            "--elf",
            out / "k151_conversation_review.elf",
            "--bin",
            out / "k151_conversation_review.bin",
            "--idf-head",
            IDF_SHA,
            "--source-head",
            SOURCE_HEAD,
            "--partition-csv",
            csv,
            "--sdkconfig",
            out / "sdkconfig",
            "--out",
            manifest,
        ],
        env=env,
    )
    return json.loads(manifest.read_text())["image_sha256"]


def nvs_summary():
    sys.path.insert(0, str(SRC / "firmware/standalone/tools"))
    from check_trial_budget_snapshot import _namespace_entries, _pinned_parser

    entries, spaces = _namespace_entries((BACKUP / "nvs-a.bin").read_bytes(), _pinned_parser(IDF))
    keys = {(spaces.get(e.metadata["namespace"]), e.key) for e in entries}
    return {
        "owner_setup": ("sc_owner", "owner_cfg_v2") in keys,
        "budget": ("sc_gpt", "budget") in keys,
        "agent_notes": ("sc_gpt", "agent_notes") in keys,
    }


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "read-board":
        return read_board()
    print(
        "StackChan 준비 작업입니다. 로봇에는 아무것도 쓰지 않습니다.\n창을 닫지 말고 USB를 그대로 두세요.\n"
    )
    failed = False
    steps = (
        (
            "board",
            lambda: (
                run([ops_python(), __file__, "read-board"]),
                {"facts": json.loads((BACKUP / "result.json").read_text())},
            )[1],
        ),
        ("idf", lambda: {"commit": install_idf()}),
        ("nvs", nvs_summary),
        ("public_build", lambda: {"image_sha256": public_build()}),
    )
    for name, step in steps:
        if state.get(name, {}).get("result") == "ok":
            print(f"[{name}] 이미 완료")
            continue
        save(name, "running")
        try:
            save(name, "ok", **step())
        except Exception as error:  # Later independent steps still run.
            failed = True
            with LOG.open("a", encoding="utf-8") as log:
                traceback.print_exc(file=log)
            save(name, "failed", error=f"{type(error).__name__}: {error}")
    save("phase1", "failed" if failed else "ok")
    print("\n끝났습니다. Claude에게 '끝났어'라고 알려 주세요.")


if __name__ == "__main__":
    main()
