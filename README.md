# StackChan Autonomy

M5Stack StackChan **K151**(CoreS3, ESP32-S3)을 노트북 없이 혼자 대화하는 한국어 AI 로봇으로 만드는 프로젝트다.
"자비스"라고 부르면 와이파이로 구글 Gemini Live와 실시간으로 이야기한다.

## 할 수 있는 것

| 기능 | 예 | 실물 확인 |
| --- | --- | --- |
| 실시간 대화 | "자비스" → "호주의 수도는 어디야?" 답한 뒤 8초는 다시 부르지 않아도 된다 | 됨 |
| 날씨, 타이머, 음량 | "서울 날씨 어때?", "십 초 타이머 맞춰 줘" | 됨 |
| 기억하기 | "기억해 줘", "다 잊어 줘". 부탁이 없어도 오래 갈 이야기는 적어 둔다 | 부탁한 기억은 됨. 스스로 적는 것은 실물 미확인 |
| 말 끊고 끼어들기 | 로봇이 말하는 중에 "잠깐만" | 5번 중 5번 멈춤(1.1~3.7초). 끼어든 질문은 놓칠 수 있음 |
| 먼저 말 걸기 | 09:00~20:30, 하루 두 번까지 | 1번 확인 |
| 카메라로 보기 | "앞에 뭐가 보이는지 카메라로 봐 줘" | 6번 중 5번 |
| 얼굴과 머리 움직임 | 말하는 낱말에 맞춘 표정 | 됨 |

**와이파이 신호가 중요하다.** 신호가 좋을 때는 24번 답하는 동안 끊긴 시간이 모두 0.02초였다. 약한 자리(-75dBm 아래)에서는 답이 끊기거나 아예
나오지 않는다. 로봇은 2.4GHz만 쓴다. 마지막 설치판을 공유기 가까이에서 재는 일이 남아 있다.
[측정값과 한계](docs/GEMINI_LIVE.ko.md)

## 어떻게 도나

```text
마이크 ─ "자비스" 인식(로봇 안) ─ 질문 녹음 ─┐
                                           ├─ Gemini Live 연결 하나 ─ 답 소리 ─ 스피커, 얼굴, 머리
카메라 한 장(부탁할 때만), 메모, 날씨 ───────┘
```

- 호출어 인식, 말이 끝났는지 판단, 끼어들기 감지는 로봇 안에서 한다.
- 메모와 설정은 로봇 플래시에 **암호 없이** 저장되고, 메모는 대화할 때 구글로 간다. 무료 등급의 대화와 사진은 구글 제품 개선에 쓰일 수 있다.
- OpenAI를 쓰는 [GPT 방식](docs/GPT_AGENT.ko.md)도 들어 있고 설치할 때 고른다. 답까지 15~17초로 느리다.

## 시작하기

| 하고 싶은 일 | 볼 곳 |
| --- | --- |
| 이어서 개발하기 | **[docs/HANDOFF.ko.md](docs/HANDOFF.ko.md)** — 현재 상태, 남은 일, 코드 지도, 로봇이 내보내는 숫자의 뜻 |
| Codex, Claude 같은 에이전트에게 맡기기 | [AGENTS.md](AGENTS.md) |
| 로봇에 설치하고 시험하기 | [노트북 도구](firmware/standalone/tools/laptop_kit/README.ko.md) |
| 기능과 측정값 | [docs/GEMINI_LIVE.ko.md](docs/GEMINI_LIVE.ko.md) |
| 지난 기록까지 모두 | [문서 목록](docs/README.md) |

컴퓨터에서 하는 시험에는 로봇도 키도 필요 없다. Python 3.11 이상, [uv](https://docs.astral.sh/uv/getting-started/installation/), `g++`(C++20)를 쓴다.

```sh
uv sync --frozen
uv run --frozen pytest -q                                  # PC 쪽
cd firmware/standalone && uv run --frozen pytest -q tests  # 로봇 쪽, 5분쯤
```

로봇에 설치하려면 소유자 노트북에만 있는 승인 정책 파일과 순정 백업이 필요하다. 공개 저장소의 코드를 그대로 빌드한 검토판은 아무 동작도 하지 않는다(HOLD).

## 폴더

| 폴더 | 내용 |
| --- | --- |
| `firmware/standalone/core/` | 로봇의 규칙. 하드웨어 없는 C++20 |
| `firmware/standalone/esp_app/` | ESP32-S3 앱(ESP-IDF 6.1) |
| `firmware/standalone/tests/`, `tools/` | 컴퓨터 시험, 설치와 조사 도구 |
| `src/`, `tests/`, `config/` | 11월에 만든 [PC 자율행동 프로그램](docs/PC_AUTONOMY.ko.md). 가상 로봇 전용 |
| `docs/` | 문서와 날짜별 검증 기록 |

순정 펌웨어를 복사하지 않았다. 함께 쓰는 라이브러리의 고지는
[THIRD_PARTY_NOTICES](src/stackchan_autonomy/data/THIRD_PARTY_NOTICES.md)와 각 폴더의 라이선스 파일에 있다.
