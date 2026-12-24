"""One double-click: build if needed, install, start the robot and watch it work.

Nothing is written to the robot until the owner answers once in this console.
After that no code, touch or second answer is needed.
"""

import getpass
import hashlib
import json
import subprocess
import sys
import time
import traceback
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO

import phase1 as p1
import phase2 as p2
from phase1 import BACKUP, BUILD, HERE, IDF, LOCAL, PORT, SOURCE_HEAD, run, save

HEAD = SOURCE_HEAD[:12]
REVIEW = HERE / f"review-{HEAD}"
ENV = LOCAL.parent / ".env"
BUILT = BUILD / "private-head.txt"


def ensure_build():
    if BUILT.exists() and BUILT.read_text().strip() == SOURCE_HEAD:
        return
    print(
        " 로봇 프로그램을 만드는 중입니다. 몇 분에서 20분 정도 걸립니다. 로봇에는 아직 아무것도 쓰지 않습니다.\n"
    )
    BUILT.unlink(missing_ok=True)
    save("phase3_build", "ok", image_sha256=p2.private_build(), head=HEAD)
    BUILT.write_text(SOURCE_HEAD)


def tools():
    sys.path.insert(0, str(p2.KIT))


def child_restore():
    """Ops venv. Return OTA1 to factory, accepting only images this kit wrote."""
    p2.REVIEW = REVIEW
    before = BACKUP / "ota1-before.bin"
    known = {hashlib.md5(before.read_bytes()).hexdigest(): before}
    tools()
    from types import SimpleNamespace

    from paid_trial_operator import _windows_port_available
    from paid_trial_rom import _RomPaidTrial

    factory = (p2.FACTORY / "factory-a.bin").read_bytes()
    stock = factory[p2.SLOT[0] : sum(p2.SLOT)]
    digest = lambda at, size: hashlib.sha256(factory[at : at + size]).hexdigest()  # noqa: E731
    files = SimpleNamespace(
        board_reference=(BACKUP / "board-reference.log").read_bytes(),
        factory_table_sha256=digest(0x8000, 0x1000),
        factory_otadata_sha256=digest(0xD000, 0x2000),
    )
    # Earlier installs by this kit: the image itself, then an unwritten tail.
    images = [p.read_bytes() for p in HERE.glob("review*/k151_conversation_review.bin")]
    adapter = _RomPaidTrial(PORT, _windows_port_available, None, REVIEW)
    with redirect_stdout(StringIO()), redirect_stderr(StringIO()):
        adapter._open_bound(files)
    try:
        first, second = adapter.read_setup_nvs(), adapter.read_setup_nvs()
        if first != second:
            raise RuntimeError("NVS reads differ")
        md5 = adapter.chip.flash_md5sum(*p2.SLOT)
        if md5 != hashlib.md5(stock).hexdigest():
            ours = md5 in known or any(
                adapter.chip.flash_md5sum(p2.SLOT[0], len(image)) == hashlib.md5(image).hexdigest()
                for image in images
            )
            if not ours:
                raise RuntimeError("OTA1 is not an image from this kit; nothing was written")
            with redirect_stdout(StringIO()), redirect_stderr(StringIO()):
                adapter._write(p2.SLOT[0], stock)
                adapter._verify(p2.SLOT[0], stock)
        (REVIEW / "nvs-now.bin").write_bytes(first)
    finally:
        adapter.close()


def ask_wifi():
    print(
        "\n 로봇이 쓸 2.4GHz 와이파이를 직접 입력해 주세요. 비밀번호는 화면에 보이지 않고 저장하지 않습니다."
    )
    name = input(" 와이파이 이름: ").strip().encode()
    return name, getpass.getpass(" 비밀번호: ")


def child_operator(mode, wifi_source):
    """Ops venv. Runs the repository's bound operator with the chosen Wi-Fi."""
    tools()
    import continuous_operator
    from scps_saved_setup import load_24ghz_wifi, load_connected_wifi

    def wifi():
        if wifi_source == "ask":
            return ask_wifi()
        nearby = load_24ghz_wifi()
        if nearby:
            print(
                f" 로봇이 쓸 와이파이: {nearby[0][0].decode('utf-8', 'replace')} (2.4GHz 확인)",
                flush=True,
            )
            return nearby[0]
        saved = load_connected_wifi()
        if saved and nearby is None:
            print(
                " 노트북이 쓰는 와이파이로 시도합니다. 2.4GHz인지는 확인하지 못했습니다.",
                flush=True,
            )
            return saved
        print(" 저장된 와이파이 중 2.4GHz로 잡히는 것이 없습니다.")
        return ask_wifi()

    sys.exit(
        continuous_operator.main(
            [
                f"--{mode}",
                "--review-dir",
                str(REVIEW),
                "--idf-dir",
                str(IDF),
                "--port",
                PORT,
                "--reuse-openai-env",
                str(ENV),
                "--installed-settings",
            ],
            wifi=wifi,
        )
    )


SAY = {
    "starting": "로봇이 켜졌습니다.",
    "connecting": "와이파이에 연결하는 중입니다.",
    "synchronizing_time": "와이파이 연결됨. 시계를 맞추는 중입니다.",
    "starting_audio": "마이크를 준비하는 중입니다.",
    "listening": "듣고 있습니다. '하이 스택챈' 하고 부른 뒤 질문해 보세요.",
    "question": "불렀습니다. 질문하세요.",
    "recording": "질문을 듣는 중입니다.",
    "returning": "대답을 마쳤습니다.",
    "follow_up": "부르지 않고 바로 이어서 말해도 됩니다.",
    "turn_failed": "이번 답은 받지 못했습니다. 다시 불러 보세요.",
    "budget_wait": "1분 사용 한도에 닿아 잠시 기다립니다.",
    "alarm": "타이머가 울렸습니다.",
    "model_check": "OpenAI 키나 모델 사용 권한에 문제가 있습니다.",
}


def child_watch(seconds, until_ready):
    """Ops venv. Record status names and times only."""
    tools()
    from run_report import follow, windows_port

    start, seen = time.monotonic(), []

    def on_change(state):
        seen.append([round(time.monotonic() - start, 1), state])
        if state in SAY:
            print(f"  - {SAY[state]}", flush=True)
        return state == "model_check" or (until_ready and state == "listening")

    last = follow(windows_port(PORT), seconds, on_change)
    name = "watch-start.json" if until_ready else "watch-talk.json"
    (REVIEW / name).write_text(json.dumps({"last": last, "seen": seen}, indent=1))
    sys.exit(0 if last in ("listening", "returning") else 3)


def call(python, *args):
    return subprocess.call([str(python), __file__, *map(str, args)])


def start_and_talk(python):
    """Up to three tries, because a wrong Wi-Fi name is the likeliest problem."""
    for attempt in range(3):
        print("\n 로봇이 켜지는지 확인합니다. 최대 2분 걸립니다.", flush=True)
        if call(python, "watch", 120, "ready") == 0:
            break
        report = REVIEW / "watch-start.json"
        last = json.loads(report.read_text())["last"] if report.exists() else None
        print(f" 로봇이 듣는 상태까지 가지 못했습니다 (마지막 상태: {last or '응답 없음'}).")
        if last not in ("connecting", "starting") or attempt == 2:
            return False
        print(" 와이파이에 연결하지 못한 것으로 보입니다. 다른 2.4GHz 와이파이로 다시 해 봅니다.")
        if call(python, "operator", "setup", "ask") != 0:
            return False
    print(
        "\n 준비가 끝났습니다. 지금 말해 보세요. 5분 동안 상태만 기록합니다 (말한 내용은 기록하지 않습니다).\n"
        " 다 해 보셨으면 이 창은 닫아도 됩니다. 로봇은 노트북 없이 계속 동작합니다.\n",
        flush=True,
    )
    call(python, "watch", 300, "talk")
    return True


def install():
    python = p1.ops_python()
    run([python, "-m", "pip", "install", "-q", "--disable-pip-version-check", "python-dotenv"])
    if (REVIEW / "continuous-installed.json").exists():
        print(" 이 판은 이미 설치돼 있어 와이파이와 키만 다시 넣고 켭니다.")
        return call(python, "operator", "setup", "auto") == 0 and start_and_talk(python)
    if (REVIEW / "continuous-install.json").exists():
        raise RuntimeError("an earlier install did not finish; review it before continuing")
    print(
        f"""
 StackChan GPT 에이전트 설치 ({HEAD})

 이번 판은 코드 입력, 머리 터치, 화면 승인이 없습니다. 켜면 바로 듣습니다.
 아래 내용에 동의하시면 y를 누르고 Enter를 치세요. 그 뒤에는 하실 일이 없습니다.

 1. 와이파이 비밀번호와 OpenAI 키를 로봇 안에 암호 없이 저장합니다.
    로봇을 USB로 읽을 수 있는 사람은 그 값을 볼 수 있습니다.
 2. 설치 전에 유료 요청을 한 번 보내 확인하고, 그 뒤에는 부를 때마다 보냅니다.
    한도는 1분 6번(지금 2번), 1시간 30번, 하루 100번입니다.
 3. 대답한 뒤 8초 동안은 부르지 않아도 주변 말을 듣고 OpenAI로 보냅니다.
 4. 로봇의 앱 영역(OTA1)을 바꿉니다. 순정 백업으로 되돌릴 수 있습니다.
 5. 스피커 전기 안전(전원 파형, 음소거 지연)은 측정되지 않았습니다. 12월 5일에 승인하신 조건입니다.

 화면을 한 번 누르면 언제든 멈춥니다. 전체 작업은 20~30분 정도 걸릴 수 있습니다.
""",
        flush=True,
    )
    if input(" 설치할까요? (y/n): ").strip().lower() not in ("y", "ㅛ"):
        print(" 취소했습니다. 로봇은 그대로입니다.")
        return False
    answered = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    if subprocess.call([str(python), str(HERE / "phase2.py"), "precheck"]) != 0:
        print(" 사전 확인에서 멈췄습니다. 로봇에는 아무것도 쓰지 않았습니다.")
        return False
    print("\n GPT가 로봇의 요청 형식을 받아들이는지 한 번 확인합니다.", flush=True)
    reply = subprocess.run(
        [
            str(python),
            str(p2.KIT / "agent_request_check.py"),
            "안녕, 1분 타이머 맞춰 줘",
            "--env-file",
            str(ENV),
        ],
        capture_output=True,
    )
    (HERE / "request-check.txt").write_bytes(reply.stdout)
    if reply.returncode != 0:
        print(" GPT 요청 확인에서 멈췄습니다. 로봇에는 아무것도 쓰지 않았습니다.")
        return False
    ensure_build()
    REVIEW.mkdir(exist_ok=True)
    print(" 1/3 이전 판을 정리합니다. 몇 분 걸립니다. USB를 뽑지 마세요.", flush=True)
    if call(python, "restore") != 0:
        raise RuntimeError("the previous image could not be cleared")
    print(" 2/3 새 판을 검사합니다.", flush=True)
    _, idf_python = p1.idf_env()
    manifest = p2.review(idf_python, REVIEW / "nvs-now.bin", REVIEW)
    reviewed = json.loads(manifest.read_text())
    (REVIEW / "approval.json").write_text(
        json.dumps(
            {
                "review_sha256": hashlib.sha256(manifest.read_bytes()).hexdigest(),
                "board_reference_sha256": hashlib.sha256(
                    (REVIEW / "board-reference.log").read_bytes()
                ).hexdigest(),
                "install_and_keep_ota1": True,
                "continuous_paid_voice": True,
                "create_initial_budget": reviewed["budget_baseline"][
                    "trial_budget_must_be_missing"
                ],
                "store_settings_unencrypted": True,
                "turns_per_minute": 6,
                "follow_up_listening": True,
                "approved_at": answered,
                "approved_by": "owner answered y in the local console",
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    print(" 3/3 새 판을 설치합니다. 몇 분 걸립니다. USB를 뽑지 마세요.", flush=True)
    return call(python, "operator", "install", "auto") == 0 and start_and_talk(python)


def main():
    command, *rest = sys.argv[1:] or ["install"]
    if command == "restore":
        return child_restore()
    if command == "operator":
        return child_operator(*rest)
    if command == "watch":
        return child_watch(float(rest[0]), rest[1] == "ready")
    try:
        if command == "build":
            ensure_build()
        else:
            save("phase3_install", "ok" if install() else "not_finished", head=HEAD)
    except (Exception, KeyboardInterrupt) as error:
        with p1.LOG.open("a", encoding="utf-8") as log:
            traceback.print_exc(file=log)
        save(f"phase3_{command}", "failed", error=f"{type(error).__name__}: {error}")
    print("\n끝났습니다.")


if __name__ == "__main__":
    main()
