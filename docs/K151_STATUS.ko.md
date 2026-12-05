# K151 독립 대화 현재 상태

2026-12-01 기준. 목표는 K151이 노트북이나 별도 호스트 없이
`Hi StackChan`을 감지하고, 질문 녹음·발화 종료, OpenAI
STT·GPT·TTS, 답변 재생, 호출 대기 복귀를 수행하는 것이다.

## 실물에서 확인한 것

- 11월 27일 USB를 분리한 상태에서 GPT 대화 한 턴과 대기 복귀를
  확인했다. 시험 뒤 순정 OTA1과 시험 직전 NVS를 독립 검증해 복구했다.
  [한 턴 시험 기록](NEXT_STEPS.md#2026-11-27-usb를-분리한-독립-gpt-한-턴-실물-성공)
- 앞면 터치 STOP으로 합성음이 끊긴 동작과 앰프 대기·TX 유휴를
  확인했다. 12월 1일에는 DC를 분리해도 기존 저에너지 조건을
  통과한 1ms 구간이 0/120이어서 중단 시점은 미확정이었다.
  시험 뒤 순정 OTA1 해시와 재부팅 후 COM3 재연결을 확인했다.
  [STOP 시험 기록](validation/2026-11-29-k151-aec-gain-offline.ko.md#2026-12-01-dc-분리-stop-실물-결과)

## 남은 작업

1. **출력 근거 보완.** 전원 레일, 리셋 순서, 전기적 음소거와
   STOP 지연을 확인한다. 보드 내부 기준 채널과 음소거 레지스터가
   보여 주는 범위는 설치 검토 문서에 나와 있다.
   [전원·STOP 검증 범위](K151_NATIVE_INSTALL_PREP.ko.md#계측기-없이-확인할-수-있는-기능과-기존-기록)
2. **재부팅 통합 시험.** 기존 출력 허용 조건을 만족한 뒤,
   재부팅 전 한 턴으로 예산을 기록하고 전원을 다시 켠 뒤 예산
   유지, USB 없이 두 턴 대화, 대기 복귀와 STOP을 확인한다.
   시험 범위의 OTA1과 NVS는 결과에 관계없이 복구한다.
   [통합 시험 절차](K151_NATIVE_INSTALL_PREP.ko.md#설치-보류와-통합-시험-절차)
3. **상시 사용 전환.** 통합 실물 시험을 통과한 뒤 검토한 운영
   이미지와 순정 복구 수단을 준비해 전환한다. 공개 검토용 펌웨어는
   HOLD로 부팅한다. [설치 검토](K151_NATIVE_INSTALL_PREP.ko.md)

## 호출어와 브랜치

독립 대화 경로는 내장 WakeNet의 `Hi StackChan`을 사용한다.
`조수`는 PC용 연구·개인 등록 도구와 함께 보존한다. 개인 등록의
최근 보정 결과는 `calibration_not_separable`였고 운영 경로에
채택되지 않았다. [내장 호출어 검증](K151_BUILTIN_WAKE.ko.md)

현재 작업 브랜치는 `feat/wakeword-josu`다. PR #3은 `main`을
대상으로 검토 중이다. 기존 standalone 펌웨어 변경이 포함되어
PR #2의 검토는 PR #3으로 이어진다.
[PR #3](https://github.com/rownlvh8875-coder/stackchan-autonomy/pull/3) ·
[이전 PR #2](https://github.com/rownlvh8875-coder/stackchan-autonomy/pull/2)

[검증·의사결정 이력](NEXT_STEPS.md) · [작업 로그](WORK_LOG.md)
