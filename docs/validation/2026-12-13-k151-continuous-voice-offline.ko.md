# K151 상시 대화 수정판 오프라인 검증

2026-12-13에 Windows에서 [수정판 8d5df2a](https://github.com/rownlvh8875-coder/stackchan-autonomy/commit/8d5df2af36f56b5d463b4b3ac10641d0d0e29078)를
검증하고 ESP32-S3용 이미지를 빌드했다. [마지막 실물 부팅 기록](2026-12-13-k151-si12t-operating-live.ko.md)은
`4241bdf`다. 이번 검증에서 로봇 접속, 펌웨어 설치, 유료 API 호출은 모두 0회였다.

## 확인한 동작

| 상황 | 재현과 수정 후 결과 |
| --- | --- |
| 호출 직후 질문 누락 | 합성 입력에서 호출 직후 480ms만 조용하면 질문이 누락됐다. 500ms 무음 조건과 5초 발화 시작 기한은 유지했다. 이제 화면은 24번째 무음 프레임까지 `Wait for quiet`를 표시하고 25번째 프레임 이후에 `Say your question`으로 바뀐다. 각 프레임은 20ms다. |
| 분당 한도 도달 | 0초와 20초에 예산을 예약한 뒤 59초에는 마이크가 닫힌 채로 남은 시간을 표시했다. 60초에 새 호출을 기다렸고 새 질문에 대해서만 모의 API 세 단계를 실행했다. 시간당 30턴과 24시간당 100턴의 경계, STOP, 시계 후퇴와 저장 실패도 검사했다. |
| 첫 예산 저장 후 설정 중단 | 고정된 ESP-IDF 파서와 보관한 NVS의 메모리 복사본으로 재현했다. 승인된 최초 예산이 미사용 상태로 추가된 경우만 설정 재개를 허용했다. 사용 이력과 CRC 손상은 차단했다. 모의 기기에서 설정 저장 성공, 저장 실패, 저장 후 대조 실패 모두 예산을 다시 쓰지 않았다. |

관련 회귀 시험은 [호출과 한도](../../firmware/standalone/tests/native_wake_controller_test.cpp),
[음성 실행 흐름](../../firmware/standalone/tests/k151_voice_runtime_test.cpp),
[화면 표시](../../firmware/standalone/tests/k151_lcd_panel_test.cpp),
[설정 재개](../../firmware/standalone/tests/test_continuous_resume.py)에서 확인할 수 있다.

## 시험과 빌드

| 구분 | 결과 |
| --- | --- |
| Windows Python 3.12 | 554개 통과, 11개 건너뜀 |
| 펌웨어 호스트 시험 | 2,114개 통과, 6개 건너뜀. 제외 항목은 PSA 호스트 바이너리 1건, 심볼릭 링크 2건, 선택적 SAPI 1건, 시스템 cJSON 개발 환경 2건이다. |
| Ruff | 검사와 서식 확인 통과 |
| [6c22130의 GitHub CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/49104141535) | Windows와 Ubuntu에서 Python 3.11, 3.12, 3.13 조합 6건이 통과했다. push에서 제외되는 Linux Assist 복구 리허설 1건은 건너뛰었다. `8d5df2a`와 펌웨어 소스가 동일하다. |
| ESP32-S3 | ESP-IDF 6.1 `fff9895c82d744c7237be8847347bdd1b07c6643`에서 컴파일과 링크를 완료했다. ELF, 앱 버전, 파티션 표, 이미지 무결성과 음성 모델을 확인했다. |
| 복구 모의 시험 | 보관 자료로 메모리에서 OTA1 교체 후 직전 슬롯 전체를 복원하고 순정 복구 시나리오 4개를 검증했다. |

## 로컬 산출물 대조값

| 항목 | 값 |
| --- | --- |
| 이미지 SHA256 | `b64b416e4dba9fca90edd1bb609c46165c04b5643aa5c5f64c01ba364cff7634` |
| 오프라인 검토서 SHA256 | `989cb83078c14bb6efa293dfd4d4e25df7ed12990a19eb3a4a759cf232900610` |
| OTA1 예상 범위 | 시작 `0x510000`, 이미지 1,934,752바이트, 섹터 지우기 범위 1,937,408바이트 |
| 음성 모델 | `gpt-realtime-2.1-mini` |

이 검토서는 오프라인 대조용이다. 최신 보드 상태 확인과 설치 승인은 포함하지 않는다.
수정판의 실제 설정 저장, USB 없이 대화하고 대기로 돌아오는 동작, 재부팅 후 잠금 해제는 실물 확인이 남았다.
전기적 음소거 지연은 미측정이며 `electrical_safety_proven`은 `false`다.
