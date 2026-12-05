# K151 독립 대화 현재 상태

2026-12-05 기준. 목표는 K151이 노트북이나 별도 호스트 없이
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

## 소유자 결정과 남은 작업

소유자 이준호는 2026-12-05에 가정용 K151의 연속 대화와 상시
재생에 B 정책을 적용하기로 결정했다. 앞면 STOP 뒤 가청 중단,
앰프 대기 읽기, I²S TX 유휴와 PCM 제출 중단을 기존 실물 기록에서
확인해 `functional_evidence_accepted_by_owner`로 판정한다.
전원 레일 파형, 물리 리셋 순서, 스피커 단자 전기 신호,
STOP에서 전기적 음소거까지의 지연은 미측정이다.
`electrical_safety_proven`은 `false`다.
[승인 기록과 근거](K151_NATIVE_INSTALL_PREP.ko.md#설치-보류와-통합-시험-절차)

1. **재부팅 통합 시험.** 최신 장치 상태를 검토하고 별도 승인을 받은 뒤
   전원 차단 전 한 턴과 재부팅 후 USB 없는 두 턴을 시험한다.
   새 요청 전에 예산 바이트 일치, 마지막 응답 뒤 대기 복귀를 확인한다.
   결과와 관계없이 순정 OTA1과 시험 직전 NVS를 복구한다.
   [통합 시험 절차](K151_NATIVE_INSTALL_PREP.ko.md#설치-보류와-통합-시험-절차)
2. **상시 사용 전환.** 통합 시험을 통과한 뒤 운영 이미지와 순정 복구
   수단을 검토해 전환한다. 공개 검토용 펌웨어는 HOLD로 부팅한다.
   [설치 검토](K151_NATIVE_INSTALL_PREP.ko.md)

## 호출어와 브랜치

독립 대화 경로는 내장 WakeNet의 `Hi StackChan`을 사용한다.
`조수`는 PC용 연구·개인 등록 도구와 함께 보존한다. 개인 등록의
최근 보정 결과는 `calibration_not_separable`였고 운영 경로에
채택되지 않았다. [내장 호출어 검증](K151_BUILTIN_WAKE.ko.md)

PR #3은 기존 standalone 변경과 함께 `main`에 일반 병합됐다.
B 정책 작업은 `feat/policy-b-functional-evidence`에서 검토한다.
[PR #3](https://github.com/rownlvh8875-coder/stackchan-autonomy/pull/3) ·
[이전 PR #2](https://github.com/rownlvh8875-coder/stackchan-autonomy/pull/2)

[검증·의사결정 이력](NEXT_STEPS.md) · [작업 로그](WORK_LOG.md)
