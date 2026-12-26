# 차량용 음성비서 작업 인수인계

> 이전 기록이다. 지금은 [이어서 작업하기](HANDOFF.ko.md)에서 시작한다.

**2026-12-18 기준 다음 작업은 상시판의 첫 설정, 독립 대화와 STOP 확인이다.**
[8단계 계획](K151_CAR_MODE.ko.md) · [K151 현재 상태](K151_STATUS.ko.md) · [오프라인 시험 환경](CI.md)

## Codex에서 이어서 시작할 때

> `fix/scps-first-frame-diagnostics`의 최신 변경과 로컬 작업을 먼저 확인해 주세요.
> 아래 1단계 오프라인 검사를 실행하고, 실제 설치본과 시험 후보를 구분해 주세요.
> 실물에서 확인하지 못한 항목은 미검증으로 남겨 주세요. 장치가 없으면 2단계의
> 통신 단절 모의시험부터 진행하고 기존 동작과 기대 동작의 차이를 기록해 주세요.

### 출발점

| 근거 | 확인 범위 |
| --- | --- |
| [2026-12-13 설치 기록](validation/2026-12-13-k151-si12t-operating-live.ko.md) | `4241bdf`를 설치한 뒤 머리 센서 초기화와 설정 입력 대기까지 확인했다. 무터치 종료 후 상시판을 유지했다. 현재 장치 상태는 다시 확인한다. |
| [수정판 검증](validation/2026-12-13-k151-continuous-voice-offline.ko.md) | `8d5df2a`는 질문 시작 안내, 사용량 제한 후 복귀, 첫 설정 재개를 오프라인에서 검증했다. 문서에 이미지 SHA256이 있다. |
| [2026-12-18 기록](https://github.com/rownlvh8875-coder/stackchan-autonomy/commit/80082725e7fc11a4e8378dae41d5f3323242e5b9) | 수정판 시험 결과를 기록한 문서 커밋이다. 이 기록에는 기기 재설치나 유료 대화 시험이 없다. |

## 1단계 · 상시판 검증

### 장치 없이 먼저 할 일

저장소 루트에서 작업한다. 로컬 변경을 보존하고 원격 브랜치가 더 진행됐는지 비교한다.
작업본에 개발 브랜치의 변경이 없다면 기존 작업을 보존하고 해당 브랜치를 기반으로 작업본을 준비한다.
이미 병합됐다면 해당 변경을 포함하는 최신 브랜치에서 이어간다.

```sh
git status --short --branch
git fetch origin
git log -1 --oneline HEAD
git branch -r --contains 80082725e
git diff --stat 80082725e HEAD
```

[CI와 같은 의존성](../.github/workflows/ci.yml)을 준비한다. C++ 호스트 검사는 Linux와 C++20을 지원하는
`g++` 환경을 우선한다. 건너뛴 시험과 이유를 별도 기록한다.

```sh
uv sync --frozen
uv run --frozen pytest -q -ra firmware/standalone/tests/test_continuous_operator.py firmware/standalone/tests/test_continuous_resume.py firmware/standalone/tests/test_trial_budget_snapshot.py
uv run --frozen pytest -q -ra firmware/standalone/tests/test_native_wake_build.py firmware/standalone/tests/test_question_capture_build.py firmware/standalone/tests/test_k151_voice_runtime_build.py
```

[설정 도구](../firmware/standalone/tools/continuous_operator.py)의 설치, 설정 재개, 복구는 서로 다른 경로다.
`--setup`도 장치를 재부팅할 수 있다. 위 모의검사에 실기 명령을 섞지 않는다.

### 실물에서 확인할 순서

펌웨어 설치, 장치 쓰기, 녹음과 유료 요청은 소유자가 승인한 기기·이미지·시험 범위에서만 진행한다.
작업대에서 먼저 시험한다. 공개 검토판의 HOLD, 소유자 확인, 잠금, STOP과 사용량 제한은 유지한다.

1. **설치본 식별** — 기기와 설치 이력, 후보 이미지 해시, 이전 슬롯과 NVS 백업의 복구 가능 여부를 대조한다.
   불일치하거나 확인할 수 없으면 쓰기를 중단한다. 이미 설치된 판을 임의로 덮어쓰지 않는다.
2. **설정 확인** — 기존 설정이 있으면 잠금 해제 경로를 쓴다. 첫 등록이면 `Saved tap accepted` 뒤
   `PAID OPENAI VOICE`에서 앞면을 1초 누르고 뗀다. `Setup saved on robot`까지 확인한다.
   중단된 등록은 기존 사용량과 무결성을 확인한다. 사용 이력을 지워서 재등록하지 않는다.
3. **독립 한 턴** — USB를 분리하고 `“자비스” 하고 불러 주세요`에서 호출한다. `네, 잠깐만요`가 끝나고
   `말씀하세요`가 뜨면 짧은 한국어 질문을 한다. 답변을 들었는지, 추가 조작 없이 다시
   호출 대기 화면으로 돌아왔는지 각각 기록한다. `잠깐 쉬는 중`이면 해제 후 새로 호출한다.
4. **STOP** — 별도 허용된 재생 중 앞면을 터치해 가청 중단과 자동 재생 재개 여부를 확인한다.
   중단 실패나 예상 밖의 마이크·스피커 동작이 있으면 시험을 종료한다. 가청 중단과 전기적 음소거 지연은 구분한다.
5. **결과 정리** — 마지막 화면과 관찰값을 기록하고 실패한 첫 단계부터 조사한다.
   상시판은 유지한다. 순정 복구는 소유자가 명시적으로 요청했을 때만 기존 절차로 진행한다.

## 2단계 · 재시동과 핫스팟 복구

재부팅 후 잠금 해제, 사용량 유지, USB 없이 두 번의 새 호출과 대기 복귀를 각각 검증한다.
현재 [음성 루프](../firmware/standalone/core/native_voice_loop.hpp)는 준비 상태를 잃으면 세션을 종료할 수 있다.
아래 표는 **목표 동작**이다. [런타임 모의시험](../firmware/standalone/tests/k151_voice_runtime_test.cpp)에
먼저 재현 사례를 추가하고 [실행부](../firmware/standalone/esp_app/main/k151_voice_runtime.cpp)와
[연결 처리](../firmware/standalone/esp_app/main/k151_wifi_time.cpp)의 상태 전환을 비교한다.

| 모의 입력 | 확인할 결과 |
| --- | --- |
| 부팅 뒤 핫스팟이 늦게 켜짐 | 네트워크와 시계가 준비되기 전에는 녹음·유료 호출이 없다. 준비 후 새 호출을 기다린다. |
| 호출 대기 중 단절 또는 IP 변경 | 마이크를 닫는다. 연결·시계·동의·예산을 재확인한 후 새 호출 대기로 복귀한다. |
| 녹음, 전사, 답변 생성, 합성 단계별 단절 | 미완료 질문을 폐기한다. 이전 요청을 다시 보내지 않고 이미 예약한 사용량을 유지한다. |
| 복구 도중 STOP, 동의 철회, 저장 실패, 시계 이상 | 연결이 돌아와도 자동으로 녹음·재생하지 않는다. 통신 오류와 차단 사유를 구분한다. |

## 별도 확인 · PC 제어권 시험

[2026-12-18 Ubuntu 24.04 / Python 3.12 로그](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/50232589144/job/154925935780)에서
제어권 획득자는 1개였으나 자식 2개가 `sqlite_synchronous`와 `sqlite_begin`에서 각각 `busy`로 종료했다.
이 결과는 PC의 SQLite 경합 시험에 해당한다. [이전 Windows 경합 기록](validation/2026-12-13-windows-lease-race.ko.md)과
환경을 구분하고 별도 변경으로 다룬다.

```sh
uv run --frozen pytest -q -ra tests/test_coordination.py::test_subprocess_lease_acquisition_has_exactly_one_winner
```

정상 결과는 6개 프로세스 모두 정상 종료, 1개 획득, 5개 정상 거절이다.
한 번의 재통과만으로 원인이 해소됐다고 판정하지 않는다.

## 다음 실행 기록 양식

`docs/validation/`에 날짜별로 남기고 [현재 상태](K151_STATUS.ko.md)에서 연결한다.
아래 항목은 시작 시 모두 미확인이다. 기기 식별자, 비밀값, 네트워크 이름, 원음, 대화 내용과 NVS 원본은 제외한다.

```text
시험 일시(KST) / 작업 커밋 / 실제 설치 버전 / 후보 이미지 SHA256
환경(호스트 모의·작업대·정차 차량) / 시험 범위
검사별 결과(통과·실패·미실행) / 건너뛴 사유
설정 저장 또는 잠금 해제 / 재부팅 전후 사용량 유지 여부
USB 분리 여부 / 실제 답변 청취 / 대기 복귀 / STOP 관찰
통신 단절 시점 / 복구 후 상태 / 중복 요청 여부
마지막 화면 또는 오류 단계 / 기기 최종 상태 / 다음 작업 한 가지
```
