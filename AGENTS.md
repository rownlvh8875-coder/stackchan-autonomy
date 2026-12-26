# 이 저장소에서 일하는 에이전트에게

사용자는 한국어로 이야기한다. 답도 한국어로, 확인한 사실과 추측을 나눠서 짧게 한다.

**먼저 [docs/HANDOFF.ko.md](docs/HANDOFF.ko.md)를 읽는다.** 지금 로봇에 설치된 판, 남은 일, 시험 방법, 이미 틀린 것으로 확인한 추측이 있다.
최신 작업은 `main`이 아니라 `claude/companion` 가지에 있다.

## 만들기와 시험

```sh
uv sync --frozen
uv run --frozen ruff check . && uv run --frozen ruff format --check .
uv run --frozen pytest -q                                   # PC 쪽
cd firmware/standalone && uv run --frozen pytest -q tests   # 로봇 쪽, 5~6분, g++ 필요
```

- 로봇 코드의 규칙은 `firmware/standalone/core/`(표준 C++20, 하드웨어 없음)에, ESP32 연결부는 `esp_app/main/`에 있다. 새 규칙은 `core/`에 넣고
  컴퓨터 시험을 함께 쓴다.
- ESP32 빌드 확인: `gh workflow run standalone-esp32s3.yml --ref <가지>`. 로봇에 쓰지 않는다.
- 호스트 시험은 `-Wall -Wextra -Werror -pedantic`으로 빌드한다.

## 지킬 것

- **공개 저장소다.** 키, 와이파이 이름과 비밀번호, MAC, NVS 내용, 개인 경로, 사람의 목소리나 말, 집 사진을 올리지 않는다. `.env`는 읽지도 출력하지도 않는다.
- `owner_policy.py`와 `.local/`은 소유자 노트북에만 둔다.
- 로봇에 쓰는 일은 소유자가 허락한 때만 한다. 대화에 적힌 예전 승인을 새 승인으로 쓰지 않는다.
- 앰프 보호 확인(`k151_codec_port.cpp`, `k151_codec_control.hpp`)을 줄이거나 건너뛰지 않는다. 오류가 보이면 소리를 내지 않는다.
- 사용 한도, 암호화, 개인 정보 범위를 바꾸기 전에는 무엇이 달라지는지 알리고 묻는다.
- 소리가 나는 시험은 09:00~21:00에만 한다.
- `tools/laptop_kit/diag/`의 변경분은 원인을 찾을 때 잠깐만 쓰고, 끝나면 정식판을 다시 설치한다.
- 실물에서 확인하지 않은 것을 "된다"고 쓰지 않는다. 몇 번 가운데 몇 번인지 적는다.
