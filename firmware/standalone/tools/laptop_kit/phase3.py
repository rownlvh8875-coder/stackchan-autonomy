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
# "gemini" chooses the free Google speech-to-speech service with GEMINI_API_KEY.
# Writing it here is the owner's agreement that Google may use the conversations.
SERVICE = HERE / "voice-service.txt"


def gemini():
    return SERVICE.exists() and SERVICE.read_text(encoding="utf-8").strip() == "gemini"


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


WIFI_SCANS = 30  # Five minutes.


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
        for _ in range(WIFI_SCANS):  # A weak network is missing from some scans.
            if nearby or nearby is None:
                break
            print(" 저장된 2.4GHz 와이파이가 아직 안 잡힙니다. 다시 찾는 중입니다.", flush=True)
            time.sleep(6)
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
                *(["--live-model", "gemini-4-live"] if gemini() else []),
            ],
            wifi=wifi,
        )
    )


READY = """
 이제 직접 말해 보셔도 됩니다. 3분 동안 상태만 기록합니다 (말한 내용은 기록하지 않습니다).
 다 해 보셨으면 이 창은 닫아도 됩니다. 로봇은 노트북 없이 계속 동작합니다.
"""
TALK_S = 180
APPROVED_BY = "owner answered y in the local console"
RESULTS = {
    "answered_twice": "통과: 부른 뒤의 질문과 부르지 않고 이어서 한 질문에 모두 끝까지 말했습니다.",
    "answered": "일부 통과: 첫 질문에는 끝까지 답했지만 이어서 한 질문에는 답하지 못했습니다.",
    "no_wake": "확인 필요: 로봇은 듣고 있지만 노트북 소리로 부른 말에는 반응하지 않았습니다.",
    "no_answer": "확인 필요: 부르는 말은 들었지만 답을 끝까지 말하지 못했습니다.",
    "stopped": "실패: 로봇이 듣던 중에 멈췄습니다. 이유를 기록했습니다.",
    "not_ready": "실패: 로봇이 듣는 상태까지 가지 못했습니다.",
    "no_voices": "노트북에 한국어나 영어 음성이 없어 자동으로 말을 걸지 못했습니다.",
}

SAY = {
    "starting": "로봇이 켜졌습니다.",
    "connecting": "와이파이에 연결하는 중입니다.",
    "synchronizing_time": "와이파이 연결됨. 시계를 맞추는 중입니다.",
    "starting_audio": "마이크를 준비하는 중입니다.",
    "listening": "듣고 있습니다.",
    "question": "불렀습니다. 질문하세요.",
    "recording": "질문을 듣는 중입니다.",
    "returning": "대답을 마쳤습니다.",
    "follow_up": "부르지 않고 바로 이어서 말해도 됩니다.",
    "turn_failed": "이번 답은 받지 못했습니다. 다시 불러 보세요.",
    "budget_wait": "1분 사용 한도에 닿아 잠시 기다립니다.",
    "alarm": "타이머가 울렸습니다.",
    "model_check": "OpenAI 키나 모델 사용 권한에 문제가 있습니다.",
}


def child_watch():
    """Ops venv. One open port from boot to the end. Status names and times only."""
    tools()
    import winsound

    from run_report import follow, windows_port
    from speech_check import SpeechCheck, make_lines

    def play(name):
        seen.append([round(time.monotonic() - start, 1), f"laptop plays {name}"])
        print(
            f"  - 노트북이 말합니다: {'자비스' if name == 'wake.wav' else '일 더하기 일은 뭐야?'}"
        )
        winsound.PlaySound(str(REVIEW / name), winsound.SND_FILENAME | winsound.SND_ASYNC)

    voices = make_lines(REVIEW)
    start, seen, report = time.monotonic(), [], REVIEW / "watch.json"
    check, verdict, talk_from = SpeechCheck(play), [None], [None]

    def write():
        report.write_text(json.dumps({"result": verdict[0], "seen": seen}, indent=1))

    def decide(result):
        verdict[0], talk_from[0] = result, time.monotonic()
        write()
        print(f"\n 자동 시험 {RESULTS[result]}\n{READY}", flush=True)

    def on_change(state):
        seen.append([round(time.monotonic() - start, 1), state])
        write()
        if state.startswith("turn "):
            return False  # Numbers for the record: stage, HTTP status, source lines.
        if state.startswith("ended"):
            print("  - 로봇이 멈췄습니다. 스스로 다시 켜집니다.", flush=True)
            if verdict[0] is None:
                decide("stopped")
        elif state in SAY:
            print(f"  - {SAY[state]}", flush=True)
        if verdict[0] is None:
            check.on_state(state)
        return state == "model_check"

    def tick():
        now = time.monotonic()
        if verdict[0] is None:
            heard_robot = any(state == "listening" for _, state in seen)
            if not heard_robot and now - start > 120:
                return True
            if voices:
                check.tick()
            elif check.state == "listening" and now - check.since > 60:
                check.result = "no_voices"
            if check.result:
                decide(check.result)
        return talk_from[0] is not None and now - talk_from[0] > TALK_S

    write()
    follow(windows_port(PORT), 600, on_change, give_up=tick)
    if verdict[0] is None:
        verdict[0] = "not_ready"
        write()
    sys.exit(0 if verdict[0] in ("answered_twice", "answered", "no_wake", "no_voices") else 3)


def call(python, *args):
    return subprocess.call([str(python), __file__, *map(str, args)])


def start_and_talk(python):
    """The install counts as done only after the robot itself kept working."""
    for attempt in range(3):
        print(
            "\n 로봇이 켜지는지 확인하고, 20초 넘게 듣고 있으면 노트북이 말을 겁니다.\n"
            " 노트북 소리를 켜고 로봇을 가까이 두세요. 이 시험 동안은 조용히 해 주세요.",
            flush=True,
        )
        passed = call(python, "watch") == 0
        watch = json.loads((REVIEW / "watch.json").read_text())
        save("robot_check", watch["result"], head=HEAD)
        if passed:
            return True
        last = watch["seen"][-1][1] if watch["seen"] else None
        print(f" 마지막 상태: {last or '응답 없음'}")
        if watch["result"] != "not_ready" or last not in ("connecting", "starting") or attempt == 2:
            return False
        print(" 와이파이에 연결하지 못한 것으로 보입니다. 다른 2.4GHz 와이파이로 다시 해 봅니다.")
        if call(python, "operator", "setup", "ask") != 0:
            return False
    return False


def check_voice_chain(python):
    """Send the robot's three requests from the PC before touching the robot."""
    if gemini():
        return True  # Those three paid requests are not used.
    print("\n 듣기, 답, 말하기 요청을 로봇과 같은 형식으로 확인합니다.", flush=True)
    tools()
    from speech_check import make_lines

    folder = HERE / "voice-check"
    folder.mkdir(exist_ok=True)
    if not make_lines(folder):
        print(" 노트북에 한국어 음성이 없어 확인용 질문을 만들지 못했습니다.")
        return False
    reply = subprocess.run(
        [
            str(python),
            str(p2.KIT / "voice_chain_check.py"),
            str(folder / "question.wav"),
            "--env-file",
            str(ENV),
            "--save",
            str(folder),
        ],
        capture_output=True,
    )
    (HERE / "request-check.txt").write_bytes(reply.stdout)
    return reply.returncode == 0


def install():
    python = p1.ops_python()
    run(
        [python, "-m", "pip", "install", "-q", "--disable-pip-version-check"]
        + ["python-dotenv", "websockets"]
    )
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
 2. 설치 전에 유료 요청을 네 번(듣기, 답, 말하기 두 가지) 보내 확인하고, 그 뒤에는 부를 때마다 보냅니다.
    한도는 1분 6번(지금 2번), 1시간 30번, 하루 100번입니다.
 3. 대답한 뒤 8초 동안은 부르지 않아도 주변 말을 듣고 OpenAI로 보냅니다.
 4. 로봇의 앱 영역(OTA1)을 바꿉니다. 순정 백업으로 되돌릴 수 있습니다.
 5. 설치 뒤 노트북 스피커로 로봇을 불러 질문하고 답을 확인합니다 (유료 대화 1~2번).
 6. 스피커 전기 안전(전원 파형, 음소거 지연)은 측정되지 않았습니다. 12월 5일에 승인하신 조건입니다.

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
    if not check_voice_chain(python):
        print(" OpenAI 요청 확인에서 멈췄습니다. 로봇에는 아무것도 쓰지 않았습니다.")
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
                "google_free_tier_data_use": gemini(),
                "turns_per_minute": 6,
                "follow_up_listening": True,
                "approved_at": answered,
                "approved_by": APPROVED_BY,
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
        return child_watch()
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
