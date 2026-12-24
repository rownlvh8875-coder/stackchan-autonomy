# 노트북 설치 도구

Windows 노트북에서 상시 대화판을 만들고 USB로 로봇에 설치한다. 저장소의 `.local/agent/`로
복사해 실행한다. `.local/`은 Git에서 제외된다.

| 파일 | 하는 일 | 로봇에 쓰기 |
| --- | --- | --- |
| `StackChan-prepare.cmd` (`phase1.py`) | 보드 백업, ESP-IDF 6.1 설치, 공개판 빌드 | 없음 |
| `StackChan-install.cmd` (`phase3.py`) | 한 번 묻고 GPT 요청 확인, 빌드, 검사, 설치, 상태 확인 | OTA1만 |
| `phase2.py` | 비공개판 빌드와 검사에 쓰는 공통 단계 | 없음 |

## 실행 전에 로컬에 두는 것

- `source-head.txt`: 빌드할 커밋의 전체 SHA
- `src/`: 그 커밋의 소스 (`git archive`)
- `owner_policy.py`: 소유자가 승인한 실행 정책을 만드는 `policy_text(mac, first_budget)`.
  **이 저장소는 공개이므로 올리지 않는다.**
- `../device-backup/k151-original-20261118-01/`: 순정 플래시 백업 두 벌
- 저장소 루트의 `.env`: `OPENAI_API_KEY`

## 지키는 것

- `y`를 입력하기 전에는 로봇에 쓰지 않는다. OTA1에 이 도구가 설치하지 않은 앱이 있으면 멈춘다.
- 와이파이 비밀번호와 키는 화면, 기록, 파일에 남기지 않는다. 로봇에는 암호 없이 저장된다.
- 설치 뒤 20초 이상 듣는 상태를 유지하는지 보고, 노트북 스피커로 불러 질문한 뒤 답까지 확인한다.
  중간에 멈추면 설치 성공으로 처리하지 않는다.
- 상태 기록 `watch.json`에는 상태 이름, 시각, 멈춘 위치 번호만 있다.
- 와이파이만 바꿀 때는 `StackChan-install.cmd`를 다시 실행한다. 설정 4KB만 다시 쓴다.
