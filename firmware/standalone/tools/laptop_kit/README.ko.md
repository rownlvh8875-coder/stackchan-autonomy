# 노트북 설치 도구

Windows 노트북에서 상시 대화판을 만들고 USB로 로봇에 설치한다. 저장소의 `.local/agent/`로
복사해 실행한다. `.local/`은 Git에서 제외된다.

| 파일 | 하는 일 | 로봇에 쓰기 |
| --- | --- | --- |
| `StackChan-prepare.cmd` (`phase1.py`) | 보드 백업, ESP-IDF 6.1 설치, 공개판 빌드 | 없음 |
| `StackChan-install.cmd` (`phase3.py`) | 한 번 묻고 듣기·답·말하기 요청 확인, 빌드, 검사, 설치, 상태 확인 | OTA1만 |
| `phase2.py` | 비공개판 빌드와 검사에 쓰는 공통 단계 | 없음 |

## 시험과 조사 도구

| 파일 | 하는 일 | 소리 |
| --- | --- | --- |
| `check.py`, `StackChan-check.cmd` | 아래 도구를 골라 실행한다. `install:quiet,over`는 묻고 설치한 뒤 시험한다 | 시험에 따라 |
| `robot_talk.py` | 노트북 음성으로 로봇과 대화하고 로봇의 숫자를 적는다 | 남 |
| `lan_update.py` | [소유자 전용 무선 앱 설치](../../../../docs/JARVIS_LAN.ko.md#무선-펌웨어-설치)와 시험 부팅 확인 | 없음 |
| `show_talk.py` | 그 결과를 읽기 좋게 보여 준다 | 없음 |
| `robot_watch.py` | 몇 시간 동안 로봇의 상태만 적는다 | 없음 |
| `wake_trial.py` | "자비스"와 비슷한 말을 크기별로 들려준다 | 남 |
| `live_probe.py`, `live_setup_dump.cpp` | 로봇 없이 구글 서비스의 반응을 본다 | 없음 |
| `gemini_key.py`, `StackChan-gemini-key.cmd` | 복사한 구글 키를 `.env`에만 저장한다 | 없음 |
| `deploy.sh` | 한 커밋의 소스를 `src/`에 놓는다 | 없음 |

`robot_talk.py`를 비롯해 로봇에 묻는 시험은 사용 한도를 쓴다. 소리가 나는 시험은 밤에 하지 않는다. 끼어들기 판단은 로봇 없이
`../echo_sim/echo_sim.py`로도 볼 수 있다.

끼어들기 시험에서 질문이 끝나고 2.5~3초 뒤에도 답변이 시작되지 않을 수 있다.
무선 진단을 이미 연결했다면 로봇이 호출 대기 중일 때 `check.py talk:over-sync`를 실행한다.
USB는 연결해 두고, 같은 다섯 문항에서 Wi-Fi로 재생이 약 1초간 확인된 뒤에만 노트북이 끼어든다.
재생을 확인하지 못한 회차는 건너뛰고 결과에 따로 표시한다. 성공 횟수의 분모는 5회로 유지한다.
기존 고정 시간 시험은 `talk:over`로 실행하며 두 시험의 결과는 구분한다.

`diag/`에는 원인을 찾을 때만 쓴 변경분이 있다. 각 파일 첫 줄의 커밋에 `git apply`로 얹는다. **정식판이 아니므로 가지에 합치거나 로봇에 남겨 두지 않는다.**

| 파일 | 하는 일 |
| --- | --- |
| `words-of-camera-test.patch` | 카메라 시험 문장일 때만 받아쓴 글과 답을 USB로 보여 준다 |
| `companion-keys.patch` | USB 글자로 와이파이 끊기, 사진 한 장, 필터 속도 재기. 죽은 위치 알리기 |
| `wake-bench.patch` | 녹음한 음성을 USB로 넣어 호출어 인식을 잰다 |
| `link-trial.patch` | 소리와 요금 없이 핑과 TLS 연결만 잰다 |
| `all-wifi-rates.patch` | 802.11b/g/n을 처음부터 모두 허용한다. 약한 자리에서 더 나빴다 |

## 실행 전에 로컬에 두는 것

- `source-head.txt`: 빌드할 커밋의 전체 SHA
- `src/`: 그 커밋의 소스 (`git archive`)
- `owner_policy.py`: 소유자가 승인한 실행 정책을 만드는 `policy_text(mac, first_budget)`.
  **이 저장소는 공개이므로 올리지 않는다.**
- `../device-backup/k151-original-20261118-01/`: 순정 플래시 백업 두 벌
- 저장소 루트의 `.env`: `OPENAI_API_KEY`, Gemini 방식이면 `GEMINI_API_KEY`
- `voice-service.txt`: Gemini 방식이면 `gemini` ([조건](../../../../docs/GEMINI_LIVE.ko.md#쓰는-방법))

## 지키는 것

- 기존 USB 설치는 `y`를 입력하기 전에는 로봇에 쓰지 않는다. OTA1에 이 도구가 설치하지 않은 앱이 있으면 멈춘다.
- 무선 설치는 처음에 순정 보조 앱 교체를 승인받고 USB로 준비한 뒤 사용한다. `lan_update.py install`은 별도 대화창 없이 지정한 버전을 전송하고 시험 부팅을 확인한다. 기존 USB 설치기는 무선 전환 뒤 바뀐 부팅 정보를 거부할 수 있으므로 강제로 실행하지 않는다.
- 와이파이 비밀번호와 키는 화면, 기록, 파일에 남기지 않는다. 로봇에는 암호 없이 저장된다.
- 설치 뒤 20초 이상 듣는 상태를 유지하는지 보고, 노트북 스피커로 불러 질문한 뒤 답까지 확인한다.
  중간에 멈추면 설치 성공으로 처리하지 않는다.
- 상태 기록 `watch.json`에는 상태 이름, 시각, 멈춘 위치 번호만 있다.
- 와이파이만 바꿀 때는 `StackChan-install.cmd`를 다시 실행한다. 설정 4KB만 다시 쓴다.
