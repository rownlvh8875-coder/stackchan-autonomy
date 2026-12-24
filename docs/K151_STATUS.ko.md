# K151 독립 대화 현재 상태

2026-12-13 기준. 목표는 K151이 노트북이나 별도 호스트 없이
`Hi StackChan`을 감지하고, 질문 녹음·발화 종료, OpenAI
STT·GPT·TTS, 답변 재생, 호출 대기 복귀를 수행하는 것이다.

차량용 확장 계획은 [8단계 로드맵](K151_CAR_MODE.ko.md)에 정리했다.
다음 시험은 [Codex 인수인계와 확인 순서](K151_CAR_HANDOFF.ko.md)를 따른다.
2026-12-24에 맥락, 웹 검색, 장기 기억을 갖춘 [GPT 에이전트](GPT_AGENT.ko.md)를 상시판에 추가했다.
오프라인 시험만 마쳤고 실물 설치와 유료 응답은 미확인이다.

## 실물에서 확인한 것

- 12월 13일 상시판 `4241bdf`에서 머리 센서 초기화와 설정 입력 대기를
  확인했다. 무터치로 종료한 시험이어서 이 판에서 설정 저장과 대화는
  확인하지 않았다. [부팅 기록](validation/2026-12-13-k151-si12t-operating-live.ko.md)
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

현재는 상시판을 유지한다. 순정 OTA1과 NVS 백업은 보관하고 소유자가
명시적으로 복구를 요청할 때만 사용한다. 이전 한정 시험의 자동 복구
절차는 상시판에 적용하지 않는다. 공개 검토용 이미지는 HOLD 상태다.

## 상시판 수정 내역과 사용 순서

아래 동작은 `8d5df2a` 기준이다. 마지막 실물 설치 기록은 `4241bdf`다.
[수정판 오프라인 검증 결과와 이미지 해시](validation/2026-12-13-k151-continuous-voice-offline.ko.md)

1. 첫 설정에서 `Saved tap accepted`는 터치 접수 표시다. 잠금 코드를
   따로 보관한다. `PAID OPENAI VOICE`에서 앞면을 1초 누르고 뗀 뒤
   `Setup saved on robot`이 떠야 예산과 암호화 설정의 저장 확인이 끝난다.
   이후 앞면 터치는 STOP으로 동작한다.
2. `Say Hi StackChan`에서 호출한다. `Wait for quiet` 동안 조용히
   기다리고 `Say your question`이 뜨면 질문한다. 기존 500ms 무음 조건과
   호출 후 5초 발화 시작 기한을 유지한다. `Recording question`은 발화가
   감지된 뒤에 뜬다.
3. 최근 60초 2턴, 1시간 30턴, 24시간 100턴 중 하나라도 한도에 도달하면
   마이크를 닫고 `Turn limit`에 남은 초를 표시한다. 모든 한도에 여유가
   생기고 권한과 장치 상태가 유효하면 자동으로 새 호출을 기다린다.
   이전 질문을 재전송하지 않는다. STOP, 시계 이상과 저장 실패는 계속 차단한다.
4. 전원을 다시 켜면 유효한 설정과 예산이 있는 경우 로봇에서 한 번 잠금을 푼다.
   첫 예산 생성과 설정 저장 사이에 중단된 경우 PC의 최신
   `continuous_operator.py --setup` 경로는 승인된 최초 생성과 일치하는
   미사용 예산만 확인해서 그대로 이어간다. 검토 당시 NVS와 비교해
   기존 레코드 변경, 손상, 예상하지 않은 추가 항목이 있으면 재등록을 중단한다.
   이 검사는 고정 버전 ESP-IDF의 NVS 파서를 사용한다.

수정판의 첫 설정 저장, USB 없이 답변과 호출 대기 복귀, 재부팅 후 잠금 해제와
연속 대화는 실물 확인이 남아 있다.

## 호출어와 브랜치

독립 대화 경로는 내장 WakeNet의 `Hi StackChan`을 사용한다.
`조수`는 PC용 연구·개인 등록 도구와 함께 보존한다. 개인 등록의
최근 보정 결과는 `calibration_not_separable`였고 운영 경로에
채택되지 않았다. [내장 호출어 검증](K151_BUILTIN_WAKE.ko.md)

PR #3은 기존 standalone 변경과 함께 `main`에 일반 병합됐다.
B 정책과 PC 설정 개선은 PR #4와 #5로 병합됐다.
[PR #3](https://github.com/rownlvh8875-coder/stackchan-autonomy/pull/3) ·
[이전 PR #2](https://github.com/rownlvh8875-coder/stackchan-autonomy/pull/2)

[검증·의사결정 이력](NEXT_STEPS.md) · [작업 로그](WORK_LOG.md)
