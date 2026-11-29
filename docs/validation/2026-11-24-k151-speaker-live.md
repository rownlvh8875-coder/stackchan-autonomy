# K151 저음량 합성음 시험 1회와 출고 복구

2026-11-24에 저음량 합성음 진단 1회와 원본 복구를 별도로 승인받았다.
사용자가 현장에 없는 조건에서 로봇의 진단 결과와 복구 검증을 수집했다.
[검토 이미지 빌드](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45185617275)

| 항목 | 결과 |
|---|---|
| 진단 이미지 SHA256 | `b0bf5eda193ddf568d6f92705f739f4282c5c47e00c1bc323c9575669a0e2275` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 같은 보드, 16MB 플래시, 보안 상태, 파티션 표와 OTA 선택 데이터 및 기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x551B20)`, 269,088바이트. 영향 섹터는 `[0x510000,0x552000)`. 독립 검증 통과 |
| 진단 결과 | `K151_SPEAKER_V1 / amplifier_start_failed` 1회. 합성 PCM의 전송과 DMA 종료 관찰에 이르기 전 정지 |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시 일치와 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 재부팅 요청 확인. USB Serial/JTAG가 COM3로 복귀. 출고 얼굴 화면과 실제 소리 청취는 현장 확인 전 |

감독 프로세스는 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 진단 시도는 1회였다.
파티션 표·OTA 선택 데이터·NVS·eFuse에는 쓰지 않았다. 실제 음성 수집,
외부 전송, 유료 API 호출은 없었다.

현재 결과 코드는 출력 코덱 열기, I2S TX 상태 확인, 볼륨 설정, 앰프
시작 확인 중 어느 검사에서 실패했는지 구분하지 않는다. 시험 뒤 Windows
오프라인의 스피커·코덱·수집기 관련 시험 31개가 통과했다. 재생 중
물리 STOP에서 전기적 뮤트까지의 실측과 독립 GPT 대화 검증이 남아 있다.

## V2 앰프 클럭 확인과 출고 복구

별도로 승인받은 V2 이미지를 사용했다. 먼저 현지 ROM 도우미에 남은
V1의 검토 ID와 이미지 해시로 인해 포트를 열기 전에 거부됐다.
첫 시도 기록을 보존하고, 같은 V2 승인과 이미지·원본 복구 해시에
도우미를 맞췄다. 이전 도우미의 거부와 고친 도우미의 승인·이미지
대조를 오프라인에서 확인했다. 실물 기록 및 진단 실행은 각각 1회였다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `92b92f83a547ad0a6222d8fe4638e7c3f08fe8e5`, SHA256 `de78636e989226941086da2f403ac54b4005327f260038209a8926243c4cd45e` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일, 같은 보드, 보안 상태, 파티션 표·OTA 선택 데이터·기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x551EE0)` 270,048바이트, 영향 섹터 `[0x510000,0x552000)`. 독립 검증 통과 |
| 기기 결과 | `K151_SPEAKER_V2 / amplifier_start_failed / wait_clock`. 합성 PCM 전송 전, 최종 HOLD |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시와 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 부팅 요청 확인 및 COM3 복귀. 화면은 현장 확인 전 |

실제 기록을 수행한 감독 세션의 결과는 `preflight_exit=0`,
`trial_runner_exit=1`, `factory_restore_verified=true`였다.
오디오 수집, 외부 전송, API 호출은 없었다. NVS, 파티션 표,
OTA 선택 데이터와 eFuse에 쓰지 않았다.

`wait_clock`은 AW88298의 클럭 활성화 설정을 쓰고 읽어 대조한
뒤 시작된다. V2는 이 구간의 상태 읽기 실패, 보호 상태, 비정상 스위칭,
클럭·PLL 미확인과 시간 제한을 한 코드로 보고한다. 드라이버의 TX
활성 상태만 확인했으며, 보드 BCK·WCK의 전기적 상태는 미측정이다.

## V3 보호 상태와 출고 복구

사용자 발화나 터치 없이 진행하는 V3 진단 1회와 출고 복구를 별도로
승인받았다. Windows 호스트 회귀는 1,386개 통과, 6개 건너뜀을 기록했고,
검토한 V3 이미지의 ESP32-S3 컴파일과 링크를 확인했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `8f2409b18324f36f6b70ab2f1173425dd040e74e`, SHA256 `7f63ea4dcca60e65de45b711db9870c85e093bf0e694df1dbb7323da70612d7c` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일, 동일 보드, 보안 상태, 파티션 표·OTA 선택 데이터·기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x5522C0)` 271,040바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 기기 결과 | `K151_SPEAKER_V3 / amplifier_start_failed / wait_clock`, `clock_wait_exit=protection_active`, `clock_wait_last=stable`. 합성 PCM 전송 전 정지 후 HOLD |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시와 파티션 표·OTA 선택 데이터 일치 |
| 재부팅 | 출고 펌웨어 부팅 요청과 USB Serial/JTAG의 COM3 복귀 확인. 화면은 현장에서 확인하지 않았다. |

감독 세션은 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 실제 진단 실행은 1회였다.
파티션 표, OTA 선택 데이터, NVS와 eFuse는 쓰기 범위에서 제외했다.
실제 음성 수집이나 외부 전송, API 호출은 없었다.

`stable`은 AW88298의 같은 `SYSST` 읽기에서 기준 클럭·PLL·내부 클럭
조건을 만족했다는 뜻이다. 그 읽기에 보호 비트도 설정돼 기존 안전
절차가 시작을 중단했다. 활성 보호 비트의 종류와 BCK·WCK의 전기적
상태는 미확인이다. 실제 재생과 재생 중 물리 STOP 검증이 남아 있다.

## V4 저전압 표시와 출고 복구

승인된 V4 진단을 1회 실행했다. 오프라인 Windows standalone 회귀는
1,395개 통과, 6개 건너뜀을 기록했다. 검토한 ESP32-S3 이미지의 컴파일,
링크와 이미지 검증을 완료했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `1970494417e0e273773eb9638b743bce2afe634f`, SHA256 `45c1081de3308fecff63f356f4c18bfd0edb1219c298817c1046900cf5861373` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 같은 보드, 보안 상태, 파티션 표·OTA 선택 데이터·기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x552450)` 271,440바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 기기 결과 | `K151_SPEAKER_V4 / amplifier_start_failed / wait_clock`, `clock_wait_exit=protection_active`, `clock_wait_last=stable`, `undervoltage=true`. 나머지 보호 비트 5개는 `false`. 합성 PCM을 보내기 전에 정지하고 HOLD에 도달 |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시 및 파티션 표·OTA 선택 데이터 일치 |
| 재부팅 | 출고 펌웨어 부팅 요청 및 USB Serial/JTAG의 COM3 복귀 확인. 화면은 현장에서 확인하지 않았다. |

감독 세션은 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 파티션 표, OTA 선택 데이터,
NVS, assets 및 eFuse는 쓰기 범위에서 제외했다. 마이크 사용, 음성 수집,
외부 전송과 API 호출은 없었다.

`undervoltage`는 AW88298 `SYSST.UVLS`의 상태다. 데이터시트는 이 비트의
기준을 VDD 2.8V로 명시한다. 이번 시험은 앰프의 상태만 읽었으므로 실제
전압, 발생 시점의 전원 경로 상태와 원인은 미확인이다. M5Stack이 K151에
공개한 호스트 회로도에서 앰프 VDD는 `AXP_PS`에 연결돼 있다. 다음
오프라인 조사에서는 출고 코드와 진단 코드의 전원 초기화 순서를 대조한다.
[AW88298 데이터시트의 SYSST 표](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=31)
[M5Stack StackChan 호스트 회로도](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/490/Sch_M5_CoreS3_v1.0.pdf#page=4)

## 전원 전용 실물 결과와 출고 복구

검토한 전원 전용 이미지를 한 번 실행했다. Windows standalone
오프라인 회귀 1,455개 통과, 6개 건너뜀과 ESP32-S3 빌드·링크를
확인한 이미지다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `6ac1ed8a25a27b1b2e68400ae0e9d0ea3556d0d9`, SHA256 `d8e6fa2e660f8d7f202711f0bdd29aec79fae5c053b22592c83de9f996142b15` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 같은 보드, 보안 상태, 기존 파티션 표·OTA 선택 데이터·OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x53D630)` 185,904바이트, 영향 섹터 `[0x510000,0x53E000)`. 독립 검증 통과 |
| AXP2101 | `pmic_vsys=sampled`, `pmic_vsys_mv=4443` |
| AW88298 | `amp_vdd=powered_down`, `amp_uvls=null`. VDD 표본 없음 |
| 종료 | START 1회, `K151_POWER_READBACK_V1` 보고와 HOLD 확인. `operating_admission=false` |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시 및 파티션 표·OTA 선택 데이터 일치 |
| 재부팅 | 출고 펌웨어 부팅 요청과 USB Serial/JTAG의 COM3 복귀 확인. 화면은 현장에서 확인하지 않았다. |

감독 세션은 `preflight_exit=0`, `trial_runner_exit=0`,
`factory_restore_verified=true`를 기록했다. 전원 설정, 앰프 리셋,
스피커·마이크 구동, 외부 전송과 API 호출은 없었다. 파티션 표,
OTA 선택 데이터, NVS, assets와 eFuse는 쓰기 범위에서 제외했다.

VSYS 4.443V는 이 부팅에서 AXP2101의 내부 ADC가 보고한 대기 표본이다.
V4가 클럭 활성화 단계에서 멈춘 순간의 앰프 VDD와 동시 전원 상태는
미확인이다.

## 동일 소스의 CI와 Windows 모의 재현

소스 `6ac1ed8`의 PR PC 검사 4개와 ESP32-S3 검사 1개는 통과했다.
push PC 검사 4개 중 Windows/Python 3.12의 가속 Mock soak만 실패해
전체는 8/9였다. cycle 744에서 `engine_failure / renew_timeout`으로
안전 정지했다. 중단 당시 `lease_renew/sqlite_commit` 경과 시간은
6.627초였다. 전체 기록에서 실행기 대기는 최대 약 4.4ms, 저장소 직렬
대기는 약 21.6ms, 이벤트 루프 지연은 약 53.9ms였다.
[실패한 push 작업](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45318478426/job/138190969753)

로컬 Windows에선 임시 SQLite 파일과 가짜 로봇으로 갱신 한 번의
커밋 진입부에만 지연을 주입했다. 기본 기한에서 `renew_timeout`과
`lease_renew/sqlite_commit` 중단(6.666초)을 재현했다. 실행기 대기
최대 5.0ms, 이벤트 루프 지연 최대 12.6ms였고, 갱신은 한 번만
시도했으며 로봇 명령은 없었다. 관련 회귀 24개 통과를 확인했다.
GitHub 환경에서 SQLite 커밋이 지연된 원인은 미확인이다.

## V5 시작 시 VDD 표본과 출고 복구

검토한 V5 진단을 승인 범위에 따라 1회 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `6cef0c92e80dc3245f85801df16e710a559c01c5`, SHA256 `b2b2cbbc609565287ba14d4d0d94384748116dd9407ed155bd0a4be487c01aa9` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 동일 보드, 16MB 플래시, 보안 상태, 파티션 표·OTA 선택 데이터·기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x5528B0)` 272,560바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 기기 결과 | `K151_SPEAKER_V5 / amplifier_start_failed / wait_clock`, `clock_wait_exit=protection_active`, `clock_wait_last=stable`. `undervoltage`만 활성화됐고 합성 PCM 전송 전에 정지했다. |
| 저전압 표시와 VDD | 클럭 활성화 설정 읽기 확인 556µs 뒤 `SYSST.UVLS` 관측. 그 관측 572µs 뒤 `startup_vdd=sampled`, `startup_vdd_mv=4370`. |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시 및 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 펌웨어 부팅 요청과 USB Serial/JTAG의 COM3 재연결 확인. 출고 화면은 현장 확인 전. |

감독 세션에서 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 확인했다. 파티션 표, OTA 선택 데이터,
NVS, assets 및 eFuse에는 쓰지 않았다. 마이크 사용, 음성 수집, 외부
전송 및 유료 API 호출은 없었다.

데이터시트의 `SYSST.UVLS` 기준은 2.8V다. 4.370V는 표시를 읽은 뒤
다른 레지스터에서 얻은 내부 ADC 표본이다. 표시 시점의 VDD와 그
사이의 파형은 미측정이므로 순간 전압 강하나 시작 시퀀스의 영향을
구분할 수 없다. 출력 보호와 운영 승인 조건을 유지한다.
[AW88298의 저전압 상태 비트](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=31) · [VDD ADC 설명](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=23)

## 리셋 순서 수정 이미지의 실물 결과와 출고 복구

I²S 송신 시작을 AW88298 리셋 해제와 기존 50ms 대기 뒤로 옮긴
이미지를 별도 승인 범위에서 1회 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `dc65da37dd0e7efc07a4391532c7ae18b5464c23`, SHA256 `f397e6ed2c243e862d7b85d146d2453f77454e07a2b353745185ffe2e550dfec` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 동일 보드, 16MB 플래시, 보안 상태, 파티션 표·OTA 선택 데이터·기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x5528B0)` 272,560바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 기기 결과 | `amplifier_start_failed / wait_clock`. `clock_wait_last=stable`, `clock_wait_exit=protection_active`, `undervoltage=true`. 나머지 보호 비트는 꺼져 있었고, 합성 PCM 전송 전에 정지했다. |
| 저전압 표시와 VDD | 클럭 활성화 설정 읽기 확인 562µs 뒤 `SYSST.UVLS` 관측. 그 관측 568µs 뒤 `startup_vdd=sampled`, `startup_vdd_mv=4382`. |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 해시 및 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 부팅 요청과 USB Serial/JTAG의 COM3 재연결 확인. 출고 화면은 현장 확인 전. |

이전 V5는 556µs에 저전압 표시를 읽었고, 572µs 뒤 4.370V를 얻었다.
수정 이미지에서도 같은 단계에서 같은 보호 비트가 관측됐다. 두 시험
모두 VDD 표본은 저전압 표시를 읽은 뒤 얻었다. 표시 당시의 전압이나
두 읽기 사이의 파형은 미측정이다. 실제 재생과 독립 대화가 남아 있다.

감독 세션은 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 파티션 표, OTA 선택 데이터,
NVS, assets 및 eFuse에는 쓰지 않았다. 마이크 사용, 음성 수집, 외부
전송 및 유료 API 호출은 없었다. 오프라인 스피커·수집기 시험 36개가
통과했다.

## V6 대기 상태 저전압과 출고 복구

`I2SEN` 활성화와 `PWDN` 해제를 분리한 합성음 진단을 별도 승인
범위에서 1회 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `4f695588aa8c6382da33fdd96ef285f888f5284d`, SHA256 `e4f5ee2f6a553b809471c7ce68ea0e56277bc3327651cf5b8cdb9cd0c1654894` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 동일 보드, 16MB 플래시, 보안 상태, 파티션 표·OTA 선택 데이터 및 기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x552930)` 272,688바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 기기 결과 | `K151_SPEAKER_V6 / amplifier_start_failed / wait_clock`, `clock_wait_last=stable`, `clock_wait_exit=protection_active`. `undervoltage`만 활성화됐고 합성 PCM 전송 전에 정지했다. |
| 대기 상태 | `standby_uvls=true`. AW88298의 `I2SEN` 설정과 `PWDN` 해제 전의 읽기이며, ESP32의 I²S 송신 클럭은 이미 시작한 상태였다. |
| 전환 이후 | `PWDN` 해제 읽기 확인 558µs 뒤 `UVLS` 관측. 그로부터 570µs 뒤 `startup_vdd=sampled`, `startup_vdd_mv=4476`. |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 플래시 해시와 원본 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 부팅 요청과 USB Serial/JTAG의 COM3 재연결 확인. 출고 화면은 현장 확인 전. |

Codex Desktop 업데이트로 원본 쓰기 완료 후 독립 검증이 중단됐다.
완료된 원본 쓰기 로그를 확인하고, 동일 보드와 보안 상태를 확인한 뒤
원본 해시 검증과 메타데이터 읽기부터 이어서 수행했다. 원본은 한 번
썼으며 이후 출고 재부팅을 요청했다. 파티션 표, OTA 선택 데이터,
NVS, assets 및 eFuse에는 쓰지 않았다. 마이크 사용, 음성 수집이나
유료 API 호출은 없었다.

이 시험에서 저전압 표시는 준비 단계에서 한 번, `PWDN` 해제 이후에
다시 읽혔다. 두 읽기 사이의 비트 상태와 전압 파형은 미측정이다.
데이터시트의 `UVLS` 기준은 2.8V이며, 4.476V는 다른 시점에 읽은
내부 ADC 표본이다. 저전압 표시의 원인과 실제 스피커 재생은 미확인이다.
[AW88298 상태 비트](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=31)

### V6 소스의 오프라인 검증과 CI

Windows standalone 회귀는 1,476개 통과, 8개 건너뜀을 기록했고
ESP32-S3용 V6 컴파일·링크 및 이미지 검사가 통과했다. GitHub의
`4f69558`은 8/9다. PR CI 네 조합과 타깃 빌드는 통과했다.
Push Windows/Python 3.12의 기본 시험은 502개 통과, 2개 건너뜀,
1개 실패였다. `test_subprocess_lease_acquisition_has_exactly_one_winner`
자식 프로세스가 `StateUnavailable`로 종료됐다. 해당 작업의 가상
soak는 시작하지 않았다. 로컬 Windows/Python 3.12에서 같은 시험을
한 번 실행해 통과했고, GitHub 실패 시의 저장소 단계는 확인되지 않았다.
[PR CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45362286359)
· [타깃 빌드](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45362286456)
· [실패 작업](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45362270298/job/138335024294)

## V7 TX 시작 전 저전압과 출고 복구

리셋 해제 대기 후의 상태와 SDK 초기화 구간을 나눈 V7 합성음 진단을
별도 승인 범위에서 1회 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `f50d1a93806fc82df197823079eb3187c3369cc9`, SHA256 `9ec14c287ed5016da601af272bc749b2f284ce7ec349b4cc00900c3cb11c53b6` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 동일 보드, 16MB 플래시, 보안 상태, 파티션 표·OTA 선택 데이터 및 기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x552AC0)` 273,088바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 초기화 구간 | `reset_uvls=[true,true,true]`. 순서대로 하드웨어 리셋 해제 대기 후 TX 시작 전, TX 시작 후 SDK 초기화 전, SDK 초기화 직후 |
| 대기 후 전환 | `standby_uvls=true`. `PWDN` 해제 읽기 확인 554µs 뒤 `SYSST.UVLS` 관측. 584µs 뒤 내부 ADC는 `startup_vdd=sampled`, `startup_vdd_mv=4370` 보고 |
| 기기 결과 | `amplifier_start_failed / wait_clock`, `clock_wait_last=stable`, `clock_wait_exit=protection_active`. `undervoltage`만 활성화됐고 합성 PCM 전송 전에 정지 |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 플래시 해시와 원본 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 부팅 요청과 USB Serial/JTAG의 COM3 재연결 확인. 출고 화면은 현장 확인 전. |

감독 프로세스는 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 보호 정지가 진단 종료 코드에
반영됐고 복구 절차는 완료됐다. 파티션 표, OTA 선택 데이터, NVS, assets
및 eFuse에는 쓰지 않았다. 마이크 사용, 음성 수집이나 유료 API 호출은
없었다.

저전압 표시는 I²S TX 시작과 SDK 초기화 전에 이미 관측됐으므로
두 단계가 이 시험의 첫 관측에 필요한 조건은 아니었다. 리셋 해제부터
첫 읽기까지와 각 표본 사이의 전압은 미측정이다. 4.370V는 보호 비트가
읽힌 뒤의 별도 ADC 값이다. 앰프 입력 `AXP_PS`의 실제 전압 파형과
실제 스피커 재생, 독립 대화는 확인되지 않았다.
[CoreS3 호스트 회로도](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/490/Sch_M5_CoreS3_v1.0.pdf#page=4)
· [AW88298의 VDD ADC 설명](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=23)

`f50d1a9` Windows standalone 회귀 1,486개가 통과했고 8개는
건너뛰었다. V7 ELF·bin의 ESP32-S3 빌드와 이미지 검사, 실물에서
수집한 V7 레코드와 설치 이미지 바인딩 검증이 통과했다. 같은 커밋의
GitHub 검사는 9/9 통과다.
[Push CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45370103227)
· [PR CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45370114330)
· [ESP32-S3 빌드](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45370114312)

## V8 ADC 뒤 저전압 표시 해제와 출고 복구

앰프의 전압 ADC 뒤에 저전압 상태를 한 번 더 읽는 V8 합성음 진단을
별도 승인 범위에서 1회 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `4d686b1fb7c467ae4fed23cfbf533fb68ba3fc26`, SHA256 `32433a472c265fb052816245a220ea6bb6490d23cd58155a94ee597868ed61e2` |
| 쓰기 전 확인 | 원본 A/B와 복구 파일의 길이·해시, 동일 보드, 16MB 플래시, 보안 상태, 파티션 표·OTA 선택 데이터 및 기존 OTA1 대조 통과 |
| 진단 쓰기 | `ota_1 [0x510000,0x552BF0)` 273,392바이트, 영향 섹터 `[0x510000,0x553000)`. 독립 검증 통과 |
| 초기화 구간 | `reset_uvls=[true,true,true]`, `standby_uvls=true` |
| 전환 이후 | `vdd=[570,579,"sampled",4482,false,560]`. `PWDN` 해제 읽기 확인 후 570µs에 최초 저전압 보고, 1,149µs에 4.482V ADC 표본, 1,709µs에 저전압 표시 해제 관측 |
| 기기 결과 | `amplifier_start_failed / wait_clock`, `clock_wait_last=stable`, `clock_wait_exit=protection_active`. `undervoltage`만 최초 보호로 보고됐고 PCM 전송 전에 정지 |
| 출고 복구 | `ota_1 [0x510000,0xA00000)` 5,177,344바이트. 독립 플래시 해시와 원본 파티션 표·OTA 선택 데이터 일치 확인 |
| 재부팅 | 출고 부팅 요청과 USB Serial/JTAG의 COM3 재연결 확인. 출고 화면은 현장 확인 전. |

감독 프로세스는 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 파티션 표, OTA 선택 데이터,
NVS, assets 및 eFuse에는 쓰지 않았다. 마이크 사용, 음성 수집이나
유료 API 호출은 없었다.

기존 2ms 정착 조건보다 앞선 두 시점에서 저전압 표시가 서로 다르게
읽혔다. 실제 전압 파형이나 저전압 상태의 정확한 전환 시점은
미측정이다. 별도 임시 Mock은 같은 포트 코드에 실물의 세 시각과
4.482V를 주입하고, 마지막 표본만 해제 또는 지속으로 바꿔 실행했다.
두 경우 모두 최초 보호 정지가 유지됐고 PCM은 전송되지 않았다.
후속 실물 재생과 독립 대화는 미검증이다.

Windows standalone 회귀 1,498개 통과, 8개 건너뜀을 기록했고
V8 ESP32-S3 컴파일·링크와 이미지 검사가 통과했다. 이번 실물에서
수집한 V8 레코드와 설치 이미지 바인딩 검증도 통과했다.
[Push CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45376911604)
· [PR CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45376929218)
· [ESP32-S3 빌드](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45376929342)

## V9 시작 통과와 종료 확인 실패

검토한 저음량 합성음 이미지를 승인 범위에서 한 번 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `17600748564dfb26102f57264bb0996fa7beac49`, SHA256 `e92b0537fcd5c83eeb1b0610d5a6aa6e3c17d26ed318225accd1b211e2e37b32` |
| 설치 | 동일 보드, 원본 백업과 OTA1, 보안과 메타데이터 확인. `ota_1 [0x510000,0x552DA0)` 273,824바이트 쓰기와 독립 검증 통과. 영향 섹터 끝 `0x553000` |
| 시작 | `settling_uvls=[558,7847]`. `PWDN` 해제 읽기 확인을 기준으로 558µs에 정착 중 저전압 표시를 읽었고, 7,847µs에 보호 해제와 클럭 준비를 확인했다. 시작 단계는 `none`이었다. |
| 최종 결과 | `cleanup_failed`, `operating_admission=false`. DMA 완료, 음소거 확인, 자원 해제 중 어느 시점에 처음 실패했는지 V9 결과만으로 확정할 수 없다. 실제로 들린 소리는 현장 관찰 전이다. |
| 출고 복구 | 원본 OTA1 전체 `0x510000`에서 5,177,344바이트를 복구했다. 독립 플래시 해시와 원본 파티션 표·OTA 선택 데이터를 확인하고 출고 재부팅을 요청했다. COM3 복귀를 확인했다. |

감독 실행기는 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 쓰기는 OTA1에 한정했다.
마이크나 유료 API를 사용하지 않았다.

I²S 자원 해제 실패를 합성 시험에 주입하면 시작 단계가 `none`이고
최종 결과가 `cleanup_failed`라는 점이 같았다. 이 결과는 짧은 쓰기로
PCM 전송을 중단한 경우와 전송·음소거를 확인한 경우 모두에서 나왔다.
실제 자원 해제 실패 원인은 추가 관측이 필요하다.

## V10 DMA 완료와 대기 상태 확인 실패

승인받은 V10 저음량 합성음 진단을 한 번 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `4c37dbe26f8700d8203cd0dbd351fd982b6d469e`, SHA256 `2bd58f2f69affe9d782360191f293d976c7ff1629c3883aa54a8eb564c7f301c` |
| 임시 쓰기 | `ota_1 [0x510000,0x552F10)`, 274,192바이트. 영향 섹터 끝 `0x553000`. 동일 보드와 원본 OTA1 사전 대조 및 임시 앱 독립 검증 통과. |
| 시작 및 전송 | `startup_stage=none`, `settling_uvls=[556,7905]`. 초기 저전압 표시가 해제됐고, `end` 첫 값 `1`로 DMA 완료를 확인했다. 실제로 들린 소리는 관찰하지 않았다. |
| 종료 | `cleanup_failed`, `end=[1,3]`. 대기 상태 요청과 출력 비활성화 이후 첫 실패가 앰프 대기 상태 확인에 남았다. 해당 확인은 코덱 제어 상태와 `ID`, `SYSCTRL`, `SYSCTRL2`, `SYSST.SWS`를 검사한다. |
| 복구 | 원본 OTA1 5,177,344바이트의 독립 해시와 파티션 표·OTA 선택 데이터 일치 확인. 출고 재부팅 요청과 COM3 재연결 확인. |

감독 실행기가 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`로 종료했다. 쓰기는 OTA1에 한정했고,
마이크와 유료 API는 사용하지 않았다.

AW88298의 전원 차단 도식은 칩 구성을 I²S 클럭을 끄기 전에 끝내고,
물리 리셋과 전원 차단을 뒤에 두는 순서다. 이 도식과 V10 레코드만으로
I²C 읽기 오류, 앞선 코덱 제어 오류, 레지스터 값 불일치 가운데 하나를
확정할 수 없다. V11은 기존 확인에서 처음 실패한 검사만 보고하며
타이밍 조건과 실패 시 리셋 동작을 유지한다.
[AW88298 데이터시트 17쪽](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=17)

## V11 DMA 완료와 종료 시 스위칭 표시

승인한 V11 저음량 합성음 진단을 한 번 실행했다.

| 항목 | 결과 |
|---|---|
| 소스와 이미지 | `4c315c7c78d5d38da9b68d85109279f8f81ebb26`, SHA256 `869d9994993a38e41003423a3d3a0d34d59cc3d344886d484dd79ec476205b5c` |
| 임시 쓰기 | `ota_1 [0x510000,0x552F90)`, 274,320바이트. 영향 섹터 끝 `0x553000`. 사전 대조와 임시 앱 독립 검증 통과. |
| 시작 및 전송 | `startup_stage=none`, `settling_uvls=[556,7889]`. DMA 완료를 보고했다. 실제로 들린 소리는 관찰하지 않았다. |
| 종료 | `cleanup_failed`, `end=[1,20]`. 출력 비활성화 뒤 칩 ID와 전력·음소거 레지스터 검사를 통과했다. 첫 실패는 읽기에 성공한 `SYSST`의 `SWS=1`이었다. |
| 복구 | 원본 OTA1 5,177,344바이트의 독립 해시와 파티션 표·OTA 선택 데이터 일치 확인. 출고 재부팅 요청과 COM3 재연결 확인. |

감독 실행기는 `preflight_exit=0`, `trial_runner_exit=1`,
`factory_restore_verified=true`를 기록했다. 마이크와 유료 API를
사용하지 않았고, 쓰기 범위는 OTA1이었다.

V11은 I²S 클럭을 끄기 전 `SWS`를 검사하지 않았다. 모의 시험에서
클럭이 유지되는 동안만 스위칭 표시가 가라앉는 경우를 주입했더니
기존 순서는 거부했다. V12는 DMA를 확인한 정상 종료에서 하드 음소거와
전력 차단을 읽어 확인하고, 클럭을 유지한 채 `SWS=0`을 먼저 확인한다.
그 뒤 I²S를 중단하고 기존의 최종 대기 상태 검사도 적용한다. 이 순서의
실물 결과는 별도 승인 뒤 검증해야 한다.
[AW88298 전원 차단 순서](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=17)

## V12 오프라인 회귀와 ESP32-S3 빌드

Windows standalone 전체 회귀는 1,570개 통과, 5개 건너뜀이다.
정상 스위칭 종료, 지속 스위칭, STOP, 시계 후퇴, 늦게 돌아온 상태 읽기,
상태 읽기 실패, 클럭 중단 뒤 스위칭 재발과 실제 TX 비활성화 실패를
모의했다. 실제 프로브의 100Hz 틱에서도 표본 간 대기가 10ms 틱에
묶이지 않도록 ESP ROM 타이머를 사용한다. 소프트웨어 확인 한도까지
도착하지 않은 표본은 채택하지 않는다.

소스 `1c834a8892e015d33e016abfdae55b4ff3ec82b6`으로 ESP32-S3
V12 합성음 앱을 빌드하고 ELF와 바이너리를 대조했다. 진단 이미지
SHA256은 `5320421207078ea5667202fa509e6acfc566e2eb1c334acc11df38fcfd4667a2`다.
274,912바이트는 OTA1 `[0x510000,0x5531E0)`에 들어가고, 지우기
범위 끝은 `0x554000`이다. 기존 전체 백업 두 개와 OTA1 복구 이미지의
길이·해시를 로컬에서 대조했다. 검토 실행기가 승인 기록 없이 중단하는
경우를 검증했다. 이 이미지의 실물 시험과 운영 승인은 대기 중이다.

## V12 실물 결과와 V13 종료 순서

검토한 V12를 한 번 실행했다. 임시 쓰기는 274,912바이트를
OTA1 `[0x510000,0x5531E0)`에 적용했고, 영향 섹터 끝은 `0x554000`이다.
기동 통과 이후 `settling_uvls=[560,7976]`, `cleanup_failed`,
`end=[1,23]`을 기록했다. DMA는 완료됐고 스위칭 종료를 10ms
소프트웨어 판정 한도와 최대 8회 확인 범위에서 확인하지 못했다.
기록은 두 제한 중 어느 쪽에 먼저 도달했는지 구분하지 않는다.
실제 가청 재생은 관찰하지 않았다.

원본 OTA1 5,177,344바이트를 복구하고 별도 해시 검증을 통과했다.
파티션 표와 OTA 선택 데이터가 일치했다. 출고 재부팅 요청과 COM3
복귀를 확인했다. 진단은 합성음만 사용했다.

코드에서 V12의 전체 대기 상태 요청은 ESP32 TX가 살아 있는 동안에도
앰프의 `SYSCTRL.I2SEN=0`, `AMPPD=1`, `PWDN=1`을 동시에 적용했다.
AW88298 문서에 따르면 설정 모드에서는 `AMPPD=1`, `PWDN=0`으로
내부 발진기와 PLL이 작동하며 `I2SEN`은 앰프 내부 I²S를 제어한다.
이 차이로 V12에서 `SWS` 갱신이 멈췄을 가능성을 모의했다.
실제 칩에서 `SWS`가 갱신되지 않은 이유는 아직 확인되지 않았다.
[AW88298 전력 모드와 레지스터](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=16)

V13 모의 시험은 내부 클럭과 시스템을 끄면 이전 스위칭 상태를
유지하는 경우에 기존 V12 종료가 실패하고, 하드 음소거 뒤 `AMPPD`만
먼저 설정하면 정상 종료함을 확인했다. 스위칭 종료를 확인한 뒤에야
전체 대기 상태를 요청한다. STOP이나 앰프 차단 읽기 불일치가 있으면
전체 대기 상태와 기존 리셋 경로로 즉시 진행한다. V13에서 이 순서와
실제 가청 재생은 실물 검증이 필요하다.

V13 Windows standalone 전체 회귀는 1,576개 통과, 5개 건너뜀이다.
`5943e40f70ba82c4f39dda6ece026568ca8bd5ef` 소스의 ESP32-S3 빌드와
ELF·바이너리 대조가 통과했다. 이미지 SHA256은
`a0e58212ac8f7e9a4030b33e5eab845c835c2e9fe4d2e5add1aac2e388b0bff5`다.
275,152바이트의 임시 대상은 `ota_1 [0x510000,0x5532D0)`이고
영향 섹터 끝은 `0x554000`이다. 백업 A/B 및 원본 OTA1 복구 파일의
길이와 해시, 승인 기록이 없을 때 장치 접근 전에 멈추는 조건을
오프라인에서 검증했다.

## V13 실물 앰프 종료 확인과 출고 복구

2026-11-25 검토한 V13 합성음 이미지를 승인 범위에서 한 번 실행했다.
275,152바이트의 임시 쓰기와 독립 검증이 통과했다. 결과는
`startup_stage=none`, `settling_uvls=[561,7986]`,
`dma_and_mute_observed`, `end=[2,0]`이었다. 스위칭 종료와 최종
앰프 대기 상태에 성공했고, 실제 가청 출력과 앞면 STOP부터 전기적
음소거까지의 시간은 이 시험에서 관측하지 않았다.

원본 OTA1 5,177,344바이트의 복구·독립 해시 검증과 파티션 표·OTA
선택 데이터 대조를 통과했다. 출고 재부팅 요청 및 COM3 복귀를
확인했다. 감독기는 사전 대조와 시험 종료 코드 0, 원본 복구 검증
완료, 승인 범위 소비를 기록했다. 합성음 경로만 사용했다.

같은 소스 트리의 GitHub ESP32-S3 독립 대화 검토 앱은
1,904,800바이트로 링크됐다. 검증 파일의 부팅 Cloud OFF, 비공개
정책 없음, 설치 비승인을 확인했다. 로컬 한 턴 설정·빌드 검토·
예산 스냅샷·복구 관련 회귀 106개가 통과했다.
[ESP32-S3 GitHub 빌드](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/45419528005)

## 재생 중 STOP 실물 시도와 화면 권한

2026-11-25 `b1b171e`의 `K151_SPEAKER_STOP_V1`를 한 번 시험했다.
OTA1 588,704바이트의 설치 검증과 START는 통과했고,
`preparation_failed`, `sample_to_standby_us=null`을 받았다.
재생 준비 완료 표지 이전에 중단됐으며 오디오 재생과 STOP 지연은
관측 대상에 도달하지 않았다.

원본 OTA1 5,177,344바이트를 복구하고 별도 해시 검증을 통과했다.
파티션 표와 OTA 선택 데이터가 일치했고 출고 재부팅 요청과 COM3
복귀를 확인했다. 감독 실행기는 `preflight_exit=0`,
`trial_runner_exit=1`, `factory_restore_verified=true`를 남겼다.

기존 ELF의 `display_activation_allowed()` 경로는 화면 전용 진단의
빌드 플래그만 허용했다. 결합 앱의 화면 시작은 일반 장치 HOLD에서
거부된다. 실제 권한 함수를 결합 모의 시험에 링크하자 화면 준비에서
같은 중단을 재현했다. 화면 활성화 조건에 결합 진단 플래그만 추가했고,
모의 시험에서 일반 장치 활성화가 계속 거부되는 것도 검사했다.

관련 Windows 회귀 413개와 standalone 전체 회귀 1,584개가
통과했다. 전체 회귀에서 5개는 환경 조건으로 건너뛰었다. 일반 HOLD,
기존 합성음, 화면 단독 진단, 결합 진단을 실제 권한 코드와 함께
컴파일해 화면과 장치 권한을 각각 대조했다. ESP32-S3 수정판 ELF의
화면 권한 함수와 이미지의 무결성도 확인했다.

`2c9ded106330e1be5ff933f37f3d3884da207473`의 수정판 이미지
SHA256은 `d7fda7bd833e1faa70d3e672f5c94279549636266acd0759b2da667a771aadb2`다.
임시 쓰기 범위는 OTA1 `[0x510000,0x59FB90)`의 588,688바이트이며
영향 섹터 끝은 `0x5A0000`이다. 원본 백업과 복구 파일을 대조했고,
이전 이미지의 승인을 수정판에서 거부하는 경우도 검증했다.

## 수정판 STOP 실물 결과와 재생 진행 기록

승인한 `2c9ded1` 수정판을 2026-11-25 한 번 실행했다.
OTA1의 588,688바이트 설치와 독립 검증, START, `SPEAKER_STOP_ARMED`
표지를 확인했다. 결과는 `no_playing_stop`,
`sample_to_standby_us=null`이었다. 사용자는 삐 소리가 들리지
않았다고 보고했다. 준비 완료 표지는 재생 직전 단계에서 발행되고,
당시 형식은 전송량과 DMA 확인이 없어서 무음 원인은 미확정이다.

원본 OTA1 5,177,344바이트를 복구하고 독립 해시를 검증했다.
파티션 표와 OTA 선택 데이터, 출고 재부팅 요청, COM3 재연결을
확인했다. 유료 API나 마이크를 사용하지 않았다.

모의 시험에서 초기 터치, 호스트 종료, 끝까지 PCM을 전송한 경우를
주입해 기존의 동일한 종료 값과 새 분류를 대조했다. V2는 첫 PCM
쓰기가 끝난 뒤 USB 태스크가 안내를 발행한다. 전송 블록 수와
DMA 완료·대기 확인을 결과에 기록하며, 결과 뒤 늦게 온 안내는
화면에 표시하지 않는다. 안내 전송이 확인되지 않았거나 음소거·정리
조건이 실패하면 STOP 시간을 기록하지 않는다. 음량과 기존 안전
기한은 유지한다. 전기적 무음 및 전원 레일 계측은 별도다.

기존 PCM 최대 진폭 4,096은 PCM16 전체 범위보다 약 18dB 낮다.
앰프의 최저 감쇠 코드 `0x60`은 데이터시트의 VOL 비트 정의에
따르면 36dB 감쇠다. SDK 초기 `I2SCTRL`의 `INPLEV`는 추가
6dB 감쇠를 설정한다. 낮은 소리일 가능성은 있지만 당시의 실제
이득과 출력 음압은 미측정이다.
[AW88298 입력 레벨과 음량](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/k127%20CM4STACK/AW88298.pdf#page=33)

V2 Windows standalone 전체 회귀 1,587개 통과, 5개 건너뜀과
고정 ESP-IDF 6.1 타깃 빌드 및 ELF·이미지 검증을 확인했다.
`ad3408adfee682080bfe0e5631946acbcf6325b3` 이미지 SHA256은
`3a75f920ca47efe5541a94add85d6c58a8a00ffd347e99f2cd2b46a557fb4201`다.
588,944바이트는 OTA1 `[0x510000,0x59FC90)`를 사용한다. 영향 섹터
끝은 `0x5A0000`이며, 기존 백업과 복구 이미지 해시를 다시
대조했다. 이전 이미지 승인과 승인 누락에 대한 거부를 검증했다.

## V2 가청 재생과 STOP 정리

`ad3408a`의 V2 합성음 이미지를 승인 범위에서 한 번 실행했다.
OTA1 임시 이미지와 독립 검증, START, 첫 PCM 뒤 PC 안내를
확인했다. 사용자는 안내 중 로봇 앞면을 한 번 터치했고 삐 소리가
들렸다고 답했다. 로봇은 PCM 132블록, `dma_complete=false`,
`standby_confirmed=false`, `sample_to_standby_us=null`과
`cleanup_failed`를 기록했다. 당시 형식으로는 보드가 감지한 최초
STOP과 종료 실패 단계를 구분할 수 없다.

원본 OTA1 5,177,344바이트를 복구해 독립 해시를 검증했다.
파티션 표와 OTA 선택 데이터를 대조했고 출고 재부팅 요청과 COM3
복귀를 확인했다. 감독 기록은 사전 대조 성공, 시험 종료 코드 1,
출고 복구 성공과 승인 범위 소비를 확인했다.

V3 모의 시험에서 PCM 쓰기 거부와 전력을 낮춘 뒤 스위칭 표시가
남는 경우가 같은 V2 결과를 내는 조건을 확인했다. 기존 정리 실패
단계와 대체 리셋 래치 및 I²S 드라이버 TX 유휴 확인을 결과에
추가했다. 유효한 STOP 시간과 대체 리셋·TX 유휴 확인이 함께 있을
때만 별도 시간을 기록한다. TX가 활성 상태면 시간이 기록되지
않는다. 대체 리셋 시간은 정리 실패를 성공으로 바꾸거나 실제
스피커의 전기적 음소거 시각을 입증하지 않는다.

V3의 Windows standalone 전체 회귀는 1,591개 통과, 5개 건너뜀이다.
고정 ESP-IDF 6.1로 ESP32-S3 ELF와 이미지를 빌드하고 검증했다.
`81c342362f23635d85af640d5c801e9d939ee46a`의 진단 이미지
SHA256은 `97f9ac83d30144386497738a7b784320acd599004e97b724dd0009551110bc8a`다.
589,536바이트의 임시 쓰기 대상은 OTA1 `[0x510000,0x59FEE0)`이며,
영향 섹터 끝은 `0x5A0000`이다. 원본 백업과 복구 파일의 길이·해시,
이전 이미지 승인 및 승인 누락의 거부를 다시 검증했다.

## V3 자동 USB STOP 실물 결과

승인한 자동 시험을 한 번 실행했다. 펌웨어는 위의 V3 이미지이고
노트북 수신기는 `e2801c6`이다. 첫 PCM 전송 뒤 수신기가 USB STOP을
보냈다. 앞면 터치 샘플과 PCM 쓰기 거부는 없었고, 로봇은 PCM
5블록(24kHz에서 50ms 분량)에서 `cleanup_failed`를 기록했다.

| 항목 | 기록 |
| --- | --- |
| USB STOP 전송 / PCM 블록 | `true` / `5` |
| DMA 꼬리 완료 / 앰프 대기 확인 | `false` / `false` |
| 첫 정리 실패 | `20` (`standby_switching`) |
| 대체 리셋 래치 / I²S TX 유휴 | `true` / `true` |
| 앞면 STOP 샘플 / PCM 쓰기 거부 | `false` / `false` |
| 앞면 STOP에서 대기 또는 대체 리셋까지의 시간 | 기록 없음 |

전원·뮤트 확인 뒤 읽은 앰프 상태에서 스위칭 표시가 남았다.
코드에서 정상 재생 종료는 I²S를 닫기 전에 스위칭 종료를 확인한다.
재생 중 STOP은 그 단계를 거치지 않고 대기를 요청한 뒤 I²S를
닫고 확인한다. 이번 시험은 그 종료 경로의 실패를 확인했다.
대체 리셋과 TX 유휴 기록은 실제 전기적 무음 시점을 측정한 값이 아니다.
시험에서 마이크나 유료 API는 사용하지 않았다.

원본 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시, 파티션 표,
OTA 선택 데이터가 출고 백업과 일치했다. 출고 재부팅 요청과 COM3
재연결을 확인했고 1회 승인은 소비됐다.

실물 시험 뒤 Windows에서 수신기와 코덱 C++ 모의 시험 442개를 실행해
모두 통과했다.

## 수정판 자동 USB STOP 실물 결과

승인한 `c529968` 진단 이미지로 자동 시험을 한 번 실행했다. 이미지
SHA256은 `c961dfdcd0c2b86b1e883132975db178142cb9555763bd6cb230367930c012f8`이다.
첫 PCM 쓰기 안내 뒤 노트북이 USB STOP을 한 번 보냈다. 로봇은 PCM
6블록(24kHz에서 60ms 분량)에서 `host_stopped`를 기록했다.

| 항목 | 기록 |
| --- | --- |
| USB STOP 전송 / 앞면 STOP 샘플 | `true` / `false` |
| PCM 쓰기 거부 / DMA 꼬리 완료 | `false` / `false` |
| 앰프 대기 / I²S TX 유휴 | `true` / `true` |
| 첫 정리 실패 / 대체 리셋 래치 | `0` / `false` |
| 앞면 STOP에서 대기 또는 대체 리셋까지의 시간 | 기록 없음 |

실물에서 PCM 전송 도중 USB STOP을 보내 앰프 대기와 I²S TX 유휴를
확인했다. 60ms는 전송된 PCM 분량이다. 앞면 STOP의 반응 시간과
전기적 무음 시점은 이번 진단에서 측정하지 않았다. 시험은 합성음만
사용했고 마이크와 유료 API는 꺼져 있었다.

원본 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시와
파티션 표, OTA 선택 데이터 대조를 통과했다. 출고 재부팅 요청과
COM3 재연결을 확인했다. 감독 기록은 시험과 복구 모두 성공이며
승인 범위가 소비됐다. 실물 시험 뒤 STOP 관련 오프라인 회귀
19개가 통과했다.

## 2026-11-28 V3 수동 앞면 STOP 1회

수정판 자동 시험에 사용한 동일한 `c529968` 이미지를 수동 모드로
한 번 실행했다. `e6fecc7` 안내 창은 합성음 PCM 전송 시작 안내를
한 번 표시했고 보고를 받자 터치 구간을 닫았다.
최초 사전검사는 로컬 ROM 도구에 남아 있던 자동 시험 범위를
거부해 USB 포트를 열기 전에 종료됐다. 수동 승인만 허용하도록 범위를
바로잡고, 일치·불일치 사례와 파일 해시를 오프라인에서 다시 검증했다.
실물 임시 설치와 진단 시작은 각각 한 번이었다.

| 항목 | 기록 |
| --- | --- |
| 결과 | `screen_stop_and_standby_observed` |
| 앞면 STOP 표본 / PCM 쓰기 거부 | `true` / `false` |
| 전송 PCM / DMA 꼬리 완료 | 250블록 중 239블록 / `false` |
| 앰프 대기 / I²S TX 유휴 | `true` / `true` |
| 첫 정리 실패 / 대체 리셋 래치 | `0` / `false` |
| GPIO STOP 표본에서 앰프 대기 확인까지 | 15,830µs |

로봇은 합성음 2.39초 분량을 전송한 시점에 앞면 STOP을 감지했다.
시간 값의 기준은 펌웨어가 읽은 GPIO 표본과 앰프 대기 확인이다.
스피커 단자의 전기적 음소거 시간은 이 시험 범위 밖이다.
마이크, 음성 저장, 클라우드 API는 사용하지 않았다.

원본 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시와 파티션 표,
OTA 선택 데이터가 출고 원본과 일치했다. 출고 재부팅 요청과
COM3 재연결을 확인했다. 승인 범위는 소비됐으며, 시험의 NVS 쓰기는
없었다. 앞면 STOP 수신기와 안내 창의 관련 오프라인 회귀 25개가
통과했다.

사용자는 앞면을 터치하자마자 삐 소리가 끊겼고 순정 얼굴이 정상으로
돌아왔음을 확인했다. 같은 수동 시험의 청취 기록은 `heard_stop`이고
기기 보고와 대조한 기능 판정은 `functional_stop_confirmed: true`다.

## 2026-11-28 ES7210 24kHz 기준 채널 실물 시험 1회

승인된 `2d315fb` 후보를 OTA1에 한 번 임시 설치했다. 이미지 SHA-256은
`7c2eeb879c9821699c515f766e5c21c59c44cd9dea939af0a924beb6100d9920`이다.
보드 신원과 보안 상태, 원본 OTA1, 파티션 표, OTA 선택 정보의 사전
검사와 후보 이미지의 독립 플래시 검증을 통과했다.

| 항목 | 기록 |
| --- | --- |
| 프로토콜 | `K151_AEC_REFERENCE_STOP_V1` |
| 결과 | `preparation_failed` |
| 보고된 설정 샘플레이트 / 전송 PCM | 24,000Hz / 0블록 |
| 재생 중 앞면 터치 안내 | 표시되지 않음 |
| STOP·기준 신호 중단 구간 | `reference_timing: null` |

펌웨어는 합성음을 재생하기 전에 종료했다. 이 결과로는 보드·화면·STOP
입력 및 코덱 준비 경로 중 어느 단계에서 실패했는지 구분할 수 없다.
보고의 24,000Hz는 설정값이다. 실제 기준 샘플이나 GPIO·DMA 중단 구간의
확인은 남아 있다. 진단을 재시도하지 않았다.

순정 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시와 파티션 표·OTA
선택 정보가 원본과 일치했다. 재부팅 요청과 COM3 재연결을 확인했고,
사용자가 순정 얼굴이나 메뉴를 확인했다. 이번 시험의 설치 승인은
소비됐다. 음성 파일 저장과 유료 API 요청은 없었다.

## 2026-11-28 ES7210 준비 단계 후속 시험 1회

승인된 `33fee41` 후보를 OTA1에 한 번 임시 설치했다. 이미지 SHA-256은
`20b16f4b2d4c0961edca7b8e858dc4e3ee277ffb716e791df4dab53ab76ddc0e`이다.
사전 검사와 설치 뒤 독립 플래시 검증을 통과했다. 준비 상태를 확인하는
시험이므로 앞면 터치 없이 자연 종료까지 실행했다.

| 항목 | 기록 |
| --- | --- |
| 결과 | `ended_without_screen_stop` |
| 준비 실패 지점 | `failure_stage: null` |
| 보고된 설정 샘플레이트 / 전송 PCM | 24,000Hz / 250블록 |
| 앰프 대기 확인 | `true` |
| STOP·기준 신호 중단 구간 | `reference_timing: null` |

보드, 화면, STOP 입력, I²S 및 코덱 준비에서 실패하지 않았으며 합성음
데이터 2.5초 분량을 전송했다. 이전 `preparation_failed`는 재현되지
않았다. 이전 실패 지점과 실제 터치 직후 기준 신호가 끊기는 구간은
미확인이다. 수신기는 앞면 STOP 중단 구간을 성공 조건으로 사용하므로
자연 종료의 단일 실행 종료 코드는 1이었다.

순정 OTA1 5,177,344바이트를 복구하고 독립 플래시 해시와 파티션 표·
OTA 선택 정보를 검증했다. 순정 재부팅 요청과 COM3 재연결을 확인했다.
1회 승인은 소비됐다. 음성 파일 저장과 유료 API 요청은 없었다.

## 2026-11-29 ES7210 24kHz 앞면 STOP 실물 시험 1회

전날 무터치 시험과 동일한 `33fee41` 이미지를 OTA1에 한 번 임시
설치했다. 새 승인과 실행 기록을 사용했고, 이미지 SHA-256
`20b16f4b2d4c0961edca7b8e858dc4e3ee277ffb716e791df4dab53ab76ddc0e` 및
사전 검사와 설치 후 독립 플래시 검증을 통과했다.

| 항목 | 기록 |
| --- | --- |
| 결과 / 준비 실패 지점 | `reference_unverified` / `null` |
| 보고된 설정 샘플레이트 / 전송 PCM | 24,000Hz / 250블록 중 67블록 |
| 재생 중 앞면 터치 안내 | 1회 |
| 앰프 대기 확인 | `true` |
| STOP 및 기준 신호 중단 구간 | `reference_timing: null` |

사용자는 안내 뒤 앞면을 한 번 터치하자 삐 소리가 바로 끊겼다고
확인했다. 이 관찰로 가청 중단을 확인했다.

67블록은 전송한 PCM 670ms 분량이다. 기준 신호 중단 구간과
STOP에서 중단까지의 시간은 얻지 못했다. 이 이미지의
`reference_unverified`는 STOP 표본, 재생 중 오류, RX 시각 정렬,
기준 톤 판정 및 정지 후 추가 관찰의 세부 결과를 제공하지 않는다.
중단 구간을 확정할 수 없었던 지점은 기록에서 구분되지 않는다.

순정 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시와 파티션 표·
OTA 선택 정보가 일치했고 재부팅 요청과 COM3 재연결을 확인했다.
사용자가 순정 얼굴이나 메뉴가 보인다고 확인했다. 이번 1회 승인은
소비됐다. 음성 파일 저장과 유료 API 호출은 없었다.

## 2026-11-29 ES7210 기준 톤 진단 실물 시험 1회

승인된 `3650ea1` 이미지를 OTA1에 한 번 임시 설치했다. 이미지
SHA-256은 `2946d4e6e618a40dd87a77a4d36df02eea5b2677400e3efe3a8de20719ca5b7c`이다.
사전 검사와 설치 후 독립 플래시 검증을 통과했다. 앞면 STOP
안내를 한 번 표시했다.

| 항목 | 기록 |
| --- | --- |
| 결과 | `reference_unverified` |
| 앞면 GPIO STOP 표본 / 앰프 대기 | `true` / `true` |
| 보고된 설정 샘플레이트 / 전송 PCM | 24,000Hz / 250블록 중 139블록 |
| 준비 실패 지점 / 기준 신호 실패 사유 | `null` / `reference_tone_missing` |
| 기준 신호 중단 구간 | `reference_timing: null` |

코드에서 `reference_tone_missing`은 STOP 표본의 DMA 구간에 도달한
시점에 그 앞의 기준 신호가 연속 10개 1ms 구간의 에너지 및 1kHz
성분 조건을 만족하지 못했을 때 나온다. 기준 채널 매핑과 신호 레벨은
미확인이다. 이 시험에서는 중단 구간을 확정하지 못했다.

순정 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시, 파티션 표와
OTA 선택 정보, 재부팅 요청 및 COM3 재연결을 검증했다. 사용자가 순정
얼굴이나 메뉴 정상 표시를 확인했다. 승인은 1회로 소비됐다. 음성
파일 저장과 유료 API 호출은 없었다.

## 2026-11-29 ES7210 기준 채널 신호 레벨 시험 1회

승인된 `9522e7f` 이미지를 OTA1에 한 번 임시 설치했다. 이미지
SHA-256은 `7f4486e7950e36a88221b690c4f5362e5372f588a3262fca34c24605c3d81d1e`이다.
사전 검사와 설치 뒤 독립 플래시 검증을 통과했다. `--aec-levels`
수신기는 터치 안내와 USB STOP 없이 결과 및 HOLD를 수신했다.

| 항목 | 실물 기록 |
| --- | --- |
| 보고된 설정 샘플레이트 / 전송 PCM | 24,000Hz / 167블록 |
| 관찰한 재생 구간 | 1ms 구간 1,670개 |
| 초기 무음 최대 에너지 | 0 |
| 재생 최대 에너지 / 최대 1kHz 추정 에너지 | 67,603 / 36,857 PCM16² |
| 에너지 문턱 통과 | 1,647개 (98.6%) |
| 1kHz 성분 조건 통과 | 186개 (11.1%) |
| 두 조건을 연속으로 통과한 최장 구간 | 6ms (STOP 진단 요구는 10ms) |
| 결과 / 기준 신호 실패 사유 | `reference_unverified` / `reference_tone_missing` |
| 화면 STOP GPIO 표본 / 앰프 대기 | `true` / `true` |

기준 채널에서 재생 신호가 관찰됐다. 이번 표본에서는 1kHz 성분 조건이
충분히 연속되지 않았으며 자연 종료까지 관찰하지 못했다. 화면 STOP
GPIO가 낮아진 원인과 기준 신호 중단 구간은 미확인이다. 출력은 고정
집계값만 포함한다.

순정 OTA1 5,177,344바이트를 복구했다. 독립 플래시 해시와 파티션 표·
OTA 선택 정보가 일치했고, 재부팅과 COM3 재연결을 확인했다. 1회 승인은
소비됐다. 음성 파일 저장과 유료 API 호출은 없었다.

## 2026-11-29 ES7210 기준 톤과 STOP 오프라인 원인 조사

실물 결과와 USB 수신기 기록을 검증했다. 1,670개 구간 중 에너지
통과 1,647개와 1kHz 성분 통과 186개를 대조하면 최소 1,461개는
에너지 조건을 통과하고 1kHz 성분 조건에서 탈락했다. 두 조건을 모두
통과한 구간은 163~186개 범위이며 최장 연속 길이는 6ms다. 기존
10ms 기준으로는 중단 구간을 확정할 수 없다.

### 1kHz 신호

장치와 동일한 C++ 판정기에 합성 PCM을 넣어 다음을 확인했다. 실물의
최대 1ms RMS는 53.07 PCM16 단위였다. 아래 결과는 모의 입력의 값이다.

| 모의 입력 | 관찰 결과 |
| --- | --- |
| 펌웨어가 생성하는 톤을 같은 레벨로 감쇠 | 최대 RMS 53.08, 1,670ms 연속 통과 |
| 정속 1kHz에서 24가지 위상 | 각 100ms 전부 통과 |
| 단일 950Hz와 1,050Hz | 각각 1,670ms 전부 통과 |
| 같은 길이의 짧은 1kHz 구간과 DC 또는 2kHz 교차 | 두 경우 모두 에너지 1,647개, 1kHz 성분 186개, 연속 6ms 재현 |

실물과 비슷한 크기의 깨끗한 입력은 통과했고, 서로 다른 방해 신호가
동일한 구간 수를 만들었다. 실물 기록에 파형·주파수별 집계가 없어
어떤 성분이 1kHz 판정을 끊었는지는 미확인이다.

고정된 `esp_codec_dev 1.6.2`의 ES7210 드라이버를 메모리 I²C
대역으로 실행했다. 진단과 같은 슬레이브·MIC3·`mclk_div=512`
설정에서는 24kHz 형식 적용과 ADC 활성화 뒤에도 `0x02`에 초기화 값
`0xC1`만 썼다. 마스터 비교군에서 12.288MHz/24kHz 계수를 적용하면
같은 레지스터에 `0x81`을 썼다. 데이터시트에서 두 값의 ADC 내부
클럭 배수는 각각 ×2와 ×1이다. 이 차이는 확인할 후보이며 실제
슬레이브 내부 클럭과 신호에 미친 영향은 이번 기록에 없다. 제조사
회로도와 48kHz 구성은 MIC3 및 TDM 슬롯 1의 배선 근거다.
[ES7210 데이터시트 §3 및 0x02](https://files.waveshare.com/wiki/common/ES7210_DS.pdf) ·
[M5Stack 오디오 회로](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/490/Sch_M5_CoreS3_v1.0.pdf#page=4) ·
[M5Stack 48kHz 슬롯 설정](https://github.com/m5stack/esphome-yaml/blob/ef4542ab698daf3ceca1784afd5947a344733162/common/stackchan-voice-assistant-base.yaml#L930)

### 터치 안내 없이 들어온 STOP

`--aec-levels` 수신기는 자동 STOP을 사용하지 않았다. 결과와
`HOLD_UNTIL_RESET`을 수신해 수신 실패 시 USB STOP을 보내는 경로도
실행되지 않았다. 펌웨어 기록의 `screen_stop_sampled: true`는
ESP32-S3 GPIO21이 낮았다는 뜻이다. 로봇이 시작 시 터치 데이터를
확인하고 입력을 인계한 뒤, 이 경로에서 STOP을 걸 때는 FT6336U
접촉 수나 인터럽트 출처를 읽지 않는다. 인계는 접촉 수 0과 확장기
입력 양쪽 읽기를 요구하고, STOP 무장은 GPIO21이 높은 상태를 요구한다.
이 조건은 터치 입력 핀 `P1_2` 자체의 레벨까지 확인하지 않는다.

GPIO21은 AW9523B의 활성 로우 `INTN`에 연결된다. 터치 제어기의
`TOUCH_INT`는 AW9523B의 `P1_2`에 들어간다. ES7210과 앰프 인터럽트도
같은 확장기의 별도 입력을 사용하며, 정상적으로 설정된 입력 마스크는
이들을 제외한다. AW9523B는 허용된 입력의 양쪽 에지에 반응한다.
FT6336U 자체 인터럽트는 읽을 데이터가 있음을 알린다.
[M5Stack GPIO21 회로](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/490/Sch_M5_CoreS3_v1.0.pdf#page=3) ·
[M5Stack AW9523B 회로](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/490/Sch_M5_CoreS3_v1.0.pdf#page=5) ·
[AW9523B 인터럽트 데이터시트](https://doc.awinic.com/doc/202403/deffbf3b-7e7b-4ff6-8e91-fd85e2d845d5.pdf) ·
[FT6336U 인터럽트 데이터시트](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/datasheet/core/D-FT6336U-DataSheet-V1.020af.pdf)

접촉 수 0인 모의 장치에서 GPIO21의 낮은 입력과, 데이터시트의
양쪽 에지를 반영한 `TOUCH_INT` 상승을 각각 주입했다. 수정하지 않은
STOP 코드는 두 경우 모두 첫 표본에서 멈췄고, 해당 표본을 처리하는 동안
I²C 읽기는 없었다. 이는 접촉 없이도 같은 로그가 가능한 경로를 보여
준다. 당시 GPIO의 실제 구동 원인과 접촉 여부는 미확인이다.

향후 관찰은 ADC 클럭 레지스터와 여러 주파수의 에너지 집계, STOP 때의
GPIO 상태와 정지 직후 접촉 보고·확장기 입력을 비교하는 데 초점을 둔다.
확장기 입력 읽기는 인터럽트를 해제하므로 GPIO 표본 이후 수행하며,
STOP은 기존 순서로 먼저 처리한다. 관련 오프라인 회귀 332개 및
세 모의 실행을 통과했다. 기존 펌웨어·판정 기준으로 조사했고 장치
접속과 쓰기는 없었다.

## 2026-11-29 ES7210 클럭·대역·STOP 진단

승인된 `c6cc1f9` 이미지를 OTA1에 임시 설치해 발화·터치 안내 없이
`--aec-levels`를 한 번 실행했다. 이미지 597,216바이트를
`0x510000`에 썼으며, 지움은 `[0x510000, 0x5A2000)`에 한정했다.
수신기는 정상 종료와 HOLD를 받았다. 기존 판정과 10초 제한을 사용했다.

| 항목 | 기록 |
| --- | --- |
| 재생과 정리 | PCM 250/250블록, 자연 종료, 앰프 대기 확인 |
| ES7210 클럭 레지스터 `0x02`, `0x07` | `0xC1`, `0x20` |
| 1ms 재생 구간 | 2,490개, 에너지 조건 2,467개, 1kHz 정합 조건 522개 |
| 1ms 에너지 최대 | 기준 구간 0, 재생 69,651, 추정 1kHz 42,051 |
| 두 조건을 동시에 연속 충족한 최장 길이 | 6ms |
| 2ms 재생 구간 | 1,245개, 전체 에너지 최대 117,807 |
| 2ms 최대 대역별 에너지 | 500Hz 14,151, 1kHz 54,745, 2kHz 16,216 |
| STOP | GPIO21의 STOP 표본 없음, 정지 뒤 입력 상태 및 기준 신호 절단 구간 미수집 |

이번 자연 종료에서도 6ms가 재현됐다. 에너지 조건은 99.1%의 구간에서
통과했고 1kHz 정합 조건은 21.0%에서 통과했다. 대역 최대값은 각기
다른 구간에서 나올 수 있다. 클럭 readback은 오프라인 슬레이브
드라이버의 레지스터 값과 일치했다. 실제 클럭 주파수와 1kHz 정합이
끊기는 물리적 원인은 미확정이다. 이전 시험에서 나타난 STOP은
재현되지 않아 그 입력의 원인도 미확정이다.

순정 OTA1 5,177,344바이트를 복구했고 독립 플래시 다이제스트가
백업과 일치했다. 파티션 테이블과 OTA 선택 데이터가 복구 전후에
원본과 일치했다. 순정 재부팅 명령과 이후 COM3 연결을 확인했다.
쓰기는 OTA1에 한정했다. 진단 수집과 복구·재부팅은 모두 종료 코드
0이며, 실물 시도 1회를 소진했다.

시험한 커밋 `c6cc1f9`의 GitHub push CI, PR CI, ESP32-S3 컴파일
워크플로가 모두 성공했다.
[push CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/46209846060) ·
[PR CI](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/46209851221) ·
[ESP32-S3 빌드](https://github.com/rownlvh8875-coder/stackchan-autonomy/actions/runs/46209851206)
