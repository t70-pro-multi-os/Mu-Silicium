# T70 Pro Windows 하드웨어 기능 대조표

실장 하드웨어를 Windows에서 사용할 수 있도록 순정 DT와 펌웨어를 대조한다.
Android에서 사용하는 기능, 비활성 노드, Android가 노출하지 않는 실장 후보와 현재 Windows 지원 상태를 함께 기록한다.
기능 단위는 사용자가 알아차리는 단위다(카메라 하나, 센서 하나, 키 하나).

## 0. 기준과 표기

### 기준

| 대상 | 기준 |
|---|---|
| 펌웨어·드라이버 | Mu-Silicium `woa/integration` `281ed05` |
| ACPI | Silicium-ACPI `woa/integration` `379a06c`, `Platforms/Teclast/t70pro/*.asl` |
| 기기 상태 | 위 기준으로 설치한 기기의 드라이버 연결·시작 상태. H4·H13·H16·H17은 2026-12-26 실기 `686ce7a2`와 Windows `20261226e` 결과로 갱신했다. C1·C3·H2에는 2026-12-27 사용자 제보와 배포본 대조 결과를 반영했다. 20261227e 관련 결과는 모의 시험과 배포 파일 검사다. |
| GPU | GPU 가속(H13)은 GPU 세션 담당이라 적기만 하고 개수에서 뺀다. 화면·영상 코덱 항목은 담당만 GPU 세션이고 개수에 넣는다 |

### 근거 약어

| 약어 | 원본 | 줄 번호 기준 |
|---|---|---|
| DT | 순정 유효 장치 트리 `effective.dtb`, SHA-256 `a3dd45e28ee284f1995374091eca9634f68c88dfddc5ecd27a37cdcc877dd391` | `dtc 1.7.2 -I dtb -O dts` 출력의 줄 |
| V | 순정 `vendor.img`, SHA-256 `366bdb07a485ce2b4fa07e43d8f5539c6275580a380943988e1ebe0db306d065` (V1.08 패키지에서 `device/teclast/t70pro/extract-files.py`가 만든 것) | `/vendor` 아래 경로:줄 |
| VD | 순정 `vendor_dlkm.img`, SHA-256 `fc45c47a8f3cc5337979e22f602421ee69595c535b37d5df4b95abb11f7a32eb` | `lib/modules/modules.load:줄` |
| VB | 순정 `vendor_boot_a` 1단계 램디스크의 모듈 161개 | 모듈 이름 |
| SCP | 순정 V1.08 패키지 `Firmware/scp.img`, SHA-256 `2b8987e9a523494e9705fd899e4f99e3b25416657aa070367df5ae62b4534058` | 문자열 |
| K | `kernel-reference` (MT6789 6.12 커널, `a71515dba`) | 경로 |
| ACPI | Silicium-ACPI `379a06c` `Platforms/Teclast/t70pro/<파일>.asl` | 파일:줄 |
| W | Mu-Silicium `Windows/<드라이버>` (판은 저장소 INF의 `DriverVer`) | 경로 |

### 상태 기호

- ● 동작: 기기에서 기능이 동작한다.
- ◐ 일부: 드라이버가 실행되지만 기능 일부만 되거나, 기능 확인 기록이 없다.
- ○ 안 됨: 드라이버가 없거나, 설치되지 않았거나, 설치됐지만 기능이 동작하지 않는다.
- — 해당 없음: 순정에도 사용자 기능으로 없다. 5절에 따로 적고 개수에서 뺀다.

### 담당 표기

- 가지 이름(`woa/...`)이나 GPU 세션: 그 묶음이 맡는다.
- 다음 묶음: 아직 담당이 정해지지 않았다.
- 제외(사용자 결정): 만들지 않기로 정했다. 6.3절에 대체 동작을 적는다.

### 규모

한 사람 기준 대략치다. S는 1주 이하, M은 1~3주, L은 1~2달, XL은 2달 넘거나 순정 바이너리의 통신 규약을 풀어야 하는 일이다.

## 1. 요약

| 구분 | 개수 |
|---|---:|
| 순정 기능 (GPU 제외) | 66 |
| ● 동작 | 5 |
| ◐ 일부 | 48 |
| ○ 안 됨 | 13 |
| ◐ 중 하드웨어 보호 경로 미지원 | 1 |
| 5절 해당 없음·실장 확인 필요 | 15 |

- 동작하는 것: 화면 주사율(펌웨어가 켠 60 Hz 화면), 충전기 연결 표시, 꺼진 상태 충전 화면(UEFI), 내장 UFS, microSD.
- 담당이 정해진 것(6.1절):
  - GPU 세션: 화면 드라이버, 밝기, 색 보정·야간 모드, 화면 끄기, 화면 쪽 회전, 영상 디코딩·인코딩.
  - woa/pen: 펜, 커버 터치패드 확인.
  - woa/power: 냉각 장치, CPU 깊은 유휴, 대기, 깨우기, RTC, 워치독.
  - woa/tpm: 펌웨어에서 흉내 내는 TPM 2.0.
  - 그 밖의 묶음: 터치, 덮개, 키, 마이크, 스피커 보정, USB-C 호스트, Wi-Fi·Bluetooth·GNSS·FM, 셀룰러(음성 통화 포함), 센서, 카메라(플래시 포함).
- 다음 묶음(6.2절): USB 장치 모드, Type-C 역할·PD, 충전 제어·고속 충전, 배터리 정확도, USB-C 아날로그 헤드셋, USB 오디오, 음성 호출 깨우기.
- 제외(6.3절): 하드웨어 보호 콘텐츠(SL3000).
- 진동기와 충전·알림 LED는 이 기기에 없어 5절로 옮겼다.

## 2. 한눈 표

| ID | 기능 | 상태 | ACPI | Windows 드라이버 (기기 설치) | 담당 |
|---|---|:-:|---|---|---|
| A1 | 내장 화면 표시 | ◐ | DISP `HANA678C` | MtkDisplay 0.1.4.0 (설치, Code 43) | GPU 세션 |
| A2 | 화면 밝기 | ◐ | DISP의 DISP_PWM0 | MtkDisplay 0.1.4.3 | woa/display-bus |
| A3 | 화면 주사율 60 Hz | ● | DISP | 펌웨어 인계 화면 | — |
| A4 | 색 보정·야간 모드 | ○ | DISP | 없음 | GPU 세션 |
| A5 | 화면 끄기(대기·덮개) | ◐ | DISP | MtkDisplay 0.1.4.3 PWM 끄기와 밝기 복원 | GPU 세션 |
| A6 | 자동 회전 | ◐ | SNS0, DISP | 방향 센서와 VidPn 회전 구현, 실기 연동 미확인 | woa/sensors, GPU 세션 |
| A7 | 터치스크린 | ◐ | HXT0 `HANA8313` | HimaxTouch 0.1.12.3 복귀 모의시험 통과 | woa/input-fix |
| A8 | 펜(능동 스타일러스) | ◐ | HXT0 | HimaxTouch 0.1.12.3 HID 보고서 3, 실기 미확인 | woa/pen |
| A9 | 전원 키 | ◐ | KPD0 `HANA6790`, BTN0 `PNP0C40` | MtkButtons 0.1.5.1 + msgpiowin32, 실기 확인 전 | woa/buttons |
| A10 | 음량 +/− 키 | ◐ | KPD0, BTN0 | 같음 | woa/buttons |
| A11 | 덮개(Hall) | ◐ | LID0 `PNP0C0D` | 기본 ACPI 덮개, MtkGpio 0.1.7.6 모의시험 통과 | woa/input-fix |
| A12 | 키보드 커버 키 | ◐ | USB0 | MtkUsb + 기본 HID (열거됨) | woa/usb-fix |
| A13 | 키보드 커버 터치패드 | ◐ | USB0 | 같음 | woa/pen (확인) |
| B1 | 가속도 센서 | ◐ | SNS0 | MtkSensors 0.2.4.7, 배치 전송 모의시험 통과 | woa/sensors |
| B2 | 자이로 | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| B3 | 지자기(나침반) | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| B4 | 조도·자동 밝기 | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| B5 | 근접 | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| B6 | 걸음 수·걸음 감지 | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| B7 | 방향·회전 벡터·중력(융합) | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| B8 | 움직임·기울기 감지(깨우기 센서) | ◐ | SNS0 | MtkSensors 0.2.4.7, 실기 확인 전 | woa/sensors |
| C1 | 후면 주 카메라 | ○ | CAMS `HANA67AF`, CAM0 `HANA67A9` | OV13855 인식, 장치 코드 0. 후면 전환 시 중단 제보 | woa/camera |
| C2 | 후면 보조 카메라 | ○ | CAMS `HANA67AF`, CAM2 `HANA67B1` | 후보 ID 불일치로 CAM2 미노출. GC030A 영상 경로는 모의 검증 | woa/camera |
| C3 | 전면 카메라 | ◐ | CAMS, CAM1 `HANA67AA` | OV08D10 인식, 장치 코드 0. 미리보기 표시, 전환·재개 미확인 | woa/camera |
| C4 | 후면 자동 초점 | ◐ | CAMS | MtkCameraHub 0.1.2.0, 시작 시 탐색과 초점 재조정 | woa/camera |
| C5 | 플래시·손전등 | ○ | CAMS (GPIO154) | 손전등·사진 플래시 실기 확인 필요 | woa/camera |
| C6 | 카메라 하드웨어 처리(ISP·JPEG·얼굴 검출) | ○ | 없음 | 없음 (MtkCamera 소프트웨어 ISP로 대신) | woa/camera |
| D1 | 스피커 좌우 | ◐ | AFE0 `HANA6793` | MtkAudio 0.3.0.5 (설치, 재생됨) | woa/audio-diag |
| D2 | 내장 마이크 | ○ | AFE0 | MtkAudio (녹음 끝점 없음) | woa/mic |
| D3 | USB-C 아날로그 헤드셋 | ◐ | USB0, KPD0, AFE0 | MtkAudio 0.3.3.1 및 MtkButtons 0.1.5.11, 실기 확인 전 | woa/audio-diag |
| D4 | USB 디지털 오디오 | ◐ | USB0 | MtkUsb의 전속·고속 등시 전송. 실기 연결·스트리밍 확인 필요 | woa/usb-fix |
| D5 | Bluetooth 오디오 | ○ | WCN0, BTI0 | 없음 | woa/radios |
| D6 | 음성 호출 깨우기 | ○ | 없음 | 없음 | 다음 묶음 |
| E1 | Wi-Fi 2.4 GHz | ◐ | WLN0 `HANA67B0`, WCN0 | MtkWlan 0.1.0.4, 두 순정 펌웨어의 모의 시험 통과 | woa/radios, woa/conn-fix |
| E2 | Wi-Fi 5 GHz | ◐ | WLN0, WCN0 | 지원 대역과 채널을 펌웨어에서 확인. 실기 AP 연결 확인 필요 | woa/radios |
| E3 | Wi-Fi Direct·핫스팟 | ○ | WLN0, WCN0 | P2P·AP 모드 미구현 | woa/radios |
| E4 | Bluetooth | ○ | BTI0 `HANA6795` | MtkBtif 1.0.3.1 (장치 열거 안 됨) | woa/radios |
| E5 | GNSS | ◐ | WCN0 자식 `MTK\MT6789_GNSS` | MtkGnss 0.2.0.2, CONN 및 위치 응답 모의 시험 통과 | woa/radios |
| E6 | FM 라디오 | ◐ | WCN0 자식 `MTK\MT6789_FM`, AFE0 | MtkFm, FM Radio 앱 및 FM 캡처 경로. 실기 청취 확인 필요 | woa/radios |
| F1 | LTE 데이터 | ◐ | MDM0 `HANA67B8` | MtkMdm·MtkMdmNet 0.1.5.41, 기동 복구 ARM64 모의 검사 통과. 실기 등록 확인 필요 | woa/wwan |
| F2 | SIM 2개·SIM 감지 | ◐ | MDM0 | 활성 SIM 감지·PIN, 제거·재삽입 모의 시험 통과, 두 슬롯 선택 미구현 | woa/wwan |
| F3 | SMS | ◐ | MDM0 | PDU 방식 송신·조회·삭제 및 수신 알림 구현, 실기 확인 필요 | woa/wwan |
| F4 | 음성 통화·VoLTE·VoWiFi | ○ | MDM0 | 통화 제어와 음성 오디오 경로 미구현 | woa/wwan |
| G1 | USB-C 호스트(USB 2.0) | ◐ | USB0 또는 URS0 호스트 자식 | MtkUsb 0.3.14.11 소스, 커버 키보드는 이전 설치에서 열거됨 | woa/usb-fix |
| G2 | OTG 전원 공급 | ◐ | USB0 또는 TCPC | MtkUsb TypecSource | woa/usb-fix |
| G3 | USB 장치 모드(PC 연결) | ◐ | URS0 함수 자식·USBFN | MtkUsbRole·MtkUsbFunction·MTP 응답기 모의 검증, 실제 PC 열거는 검증 전 | woa/usb-fix |
| G4 | Type-C 역할 전환·PD 협상 | ◐ | USB0 또는 TCPC·URS0 | MtkUsb와 MtkUsbConnector | woa/power |
| G5 | 배터리 잔량·상태 | ◐ | BAT0 `HANA67AE` | MtkBattery 0.1.6.1 소스 | woa/power |
| G6 | 충전기 연결 표시 | ● | ACAD `ACPI0003` | 기본 CmBatt (설치, 실행) | — |
| G7 | 충전 제어·온도 보호 | ◐ | BAT0 | MtkBattery 소스 | woa/power |
| G8 | 고속 충전(PD 9 V) | ◐ | USB0·BAT0 | MtkUsb·MtkBattery | woa/power |
| G9 | 꺼진 상태 충전 화면 | ● | — | UEFI 충전 모드 (펌웨어) | — |
| H1 | 내장 UFS | ● | UFS0 `HANA678B` | MtkUfs 0.3.4.4·MtkUfsPower 0.2.6.2 소스, 전원 전환 모의 확인 | woa/storage |
| H2 | microSD | ● | SDC1 `HANA6792` | MtkSd 0.2.15.15 소스, 프로그램 동작 중 초기화 방지 모의 확인 | woa/storage |
| H3 | 온도 관리·냉각 | ◐ | NTC0 `HANA6794`, 측정 지점 `HANA679C` | MtkThermal 0.1.6.1 소스, 이전 실기 0.1.2.0 | woa/power |
| H4 | CPU 주파수 조절 | ◐ | CPFM `HANA6799` | MtkCpu 0.1.5.11. 부하 시 양쪽 도메인의 선택값 확인 | woa/power |
| H5 | CPU 유휴 상태 | ◐ | CPU0–7 `_LPI` | 기본 (WFI만) | woa/power |
| H6 | 절전·대기 | ○ | SPM0 `HANA679A` | MtkSpm 0.1.0.0 (설치, 실행) | woa/power |
| H7 | 깨우기 원인 | ◐ | GPO0 `_AEI`, PWK0 | 덮개·충전기 깨우기 마스크 유지, PMIC 이벤트 분배 | woa/power |
| H8 | RTC 시계 | ◐ | RTC0 (ACPI000E) | 기본 ACPI 시계와 UEFI 런타임 서비스 | woa/power (실기 확인) |
| H9 | RTC 알람·예약 켜짐 | ◐ | RTC0, PWK0, MtkPmicWake | ACPI S0 예약 타이머와 UEFI 알람. 실기 깨우기 확인 필요 | woa/power |
| H10 | 하드웨어 워치독 | ○ | WDAT | Windows가 이 WDAT를 쓰지 않는다(최대 31초, 아래 H10). 멈춘 Windows는 스스로 재시작하지 않는다 | woa/power |
| H11 | 진동 | — | 없음 | 없음 | 해당 없음(부품 없음, 5절) |
| H12 | 충전·알림 LED | — | 없음 | 없음 | 해당 없음(부품 없음, 5절) |
| H13 | GPU 가속 | (별도) | GPU0 `HANA678E` | maliwddm 1.0.104.0. 실기 2D 경로 9개, 그리기 89개 통과 | GPU 세션 |
| H14 | 하드웨어 영상 디코딩 | ◐ | VCU0 `HANA67C8`·SPM0 | mtkvcu 및 Vcore 요청 경로. 하드웨어 프레임 처리 검증 전 | GPU 세션 |
| H15 | 하드웨어 영상 인코딩 | ◐ | VCU0 `HANA67C8`·SPM0 | mtkvcu 및 Vcore 요청 경로. Windows 인코더 MFT 미완 | GPU 세션 |
| H16 | 보호 콘텐츠 재생 | ◐ | GPU0·VCU0 | Edge Widevine 동작, PlayReady 프레임 미확인 | GPU·영상 |
| H17 | 하드웨어 키 저장소·TPM | ◐ | TPM2·`MSFT0101`·`HANA67C0` | tpm.sys와 EmuTpmNv, 소프트웨어 TPM 준비 완료 | woa/tpm |

## 3. 항목별 상세

### A. 화면·입력

#### A1 내장 화면 표시 ◐
- 순정: DSI 패널 `dsi@14013000/panel1@0` `cyx,cv101wu_lh1038b` (DT:6350), DSI→eDP 다리 `i2c@11017000/it6151_edp@58` (DT:4788). 패널 모듈 `panel_along_cyx_cv101wu_lh1038b`·`lcm_it6151_i2c` (VB). 2240×1400, 60 Hz (`chosen` `atag,videolfb-fps = 0x1770`, DT:35). 밀도 280 (V `build.prop:90`), 패널 장착 방향 270° (V `build.prop:182`).
- ACPI: DISP `HANA678C` (`DSDT.asl:694`). 펌웨어 인계 화면 기록(`0x43F7F0C0`)만 자원으로 준다.
- Windows: W `MtkDisplay` 0.1.4.0, 설치됨, Code 43. 화면은 펌웨어가 넘긴 프레임버퍼로 나온다.
- 빠진 것: 펌웨어 인계 없이 패널·DSI를 켜는 냉간 시작이 없다(W `MtkDisplay/README.md:50`). 그래서 펌웨어가 켠 화면만 쓴다. 수직 동기 알림이 없다. 후속 소스에서는 IT6151이 있는 `i2c@11017000`을 I2C5로 추가했다. 브리지 실물 식별과 화면 복구는 미확인이다.
- 담당: GPU 세션(maliwddm). GPU0에서 MtkDisplay를 대신하는 디스플레이 드라이버가 화면 경로까지 맡는다.
- 모델: WDDM 디스플레이 미니포트. 지금 MtkDisplay는 [KMDOD][kmdod]다.
- 규모·의존: 냉간 시작은 L. GPO0, PMIC 중개(PRM), IT6151 I²C 버스.

#### A2 화면 밝기 ◐
- 순정: `mtk-leds/backlight` PWM `lcd-backlight`, 단계 255, 하드웨어 2047 (DT:2036). `disp_pwm0@1100e000` (DT:6099). `leds_mtk_pwm`·`rt4831a_drv` (VB). 밝기 HAL `lights-mtk-default` (V `etc/vintf/manifest/lights-mtk-default.xml`).
- ACPI: DISP에 PWM 자원이 없다.
- DISP가 `disp_pwm0`을 할당받고 `MtkDisplay` 0.1.4.2가 WDDM 밝기 인터페이스 1·2를 제공한다. 부트로더가 구성한 PWM 주기를 기준으로 밝기 비율을 계산한다.
- ARM64 모의시험에서 밝기 읽기·조절, 단계적 전환, 절전 및 새 요청에 의한 전환 취소를 확인했다. 실기 밝기 슬라이더, 조도 연동, 열 관리용 밝기 상한은 후속 확인 항목이다.
- 담당: GPU 세션.
- 모델: [밝기 제어][brightness].
- 규모·의존: S~M. A1.

#### A3 화면 주사율 ●
- 순정: 60 Hz 하나뿐이다 (DT:35 `atag,videolfb-fps`). 다른 주사율 모드가 없다.
- Windows: 펌웨어가 켠 화면을 하드웨어가 60 Hz로 계속 내보낸다. 순정과 같다.
- 빠진 것: 없음. 수직 동기 알림은 A1.

#### A4 색 보정·야간 모드 ○
- 순정: 화면 경로의 `disp_color0`(DT:6205)·`disp_ccorr0`(6219)·`disp_aal0`(6233)·`disp_gamma0`(6245)·`disp_dither0`(6271). `ro.vendor.mtk_pq_support=2` (V `build.prop:502`), `ro.vendor.pq.mtk_disp_gamma_support=1` (539), 블루라이트 `ro.vendor.mtk_blulight_def_support=1` (137), `vendor.mediatek.hardware.pq_aidl` HAL.
- Windows: 없음. 야간 모드에 쓰는 감마 램프를 받을 드라이버가 없다.
- 담당: GPU 세션. 감마와 3×4 색 행렬을 받는다.
- 모델: [경로 갱신·감마 램프][vidpnpath].
- 규모·의존: M. A1.

#### A5 화면 끄기(대기·덮개) ◐
- 순정: `panel1@0`의 `edp_en`·`bl_power`·`avdd`·`avee`·`vdd12/18/33` GPIO (DT:6350). 대기 때 패널 전원을 끈다.
- Windows: MtkDisplay가 화면 숨김과 D1–D3에서 DISP_PWM0 듀티를 0으로 내린다. 화면을 다시 보이는 D0에서 보관한 밝기를 복원한다. ARM64 모의시험에서 숨김·절전 중 밝기 변경, 복귀 및 펌웨어 화면 인계를 확인했다. 패널 전원 레일 제어와 실기 전력은 별도 검증이 남아 있다.
- 담당: GPU 세션. 패널 GPIO는 GPU0 `_CRS`로 받는다.
- 모델: [디스플레이 전원 상태][setpower].
- 규모·의존: M. A1, A2, GPO0, H6.

#### A6 자동 회전 ◐
- 순정: 가속도 센서(B1)와 SCP 가상 센서 `dev_ori` (SCP 문자열 `%s.dev_ori`).
- MtkSensors가 `dev_ori`를 SimpleDeviceOrientation으로 제공한다. 화면 드라이버는 VidPn 경로에서 90·180·270도 회전을 지원한다.
- MtkSensors 0.2.4.12에 가속도와 방향을 나누어 회신하면 첫 목록에 없는 방향 센서가 등록되지 않았다. 0.2.4.13은 유효한 목록을 합치고 D0에서 500 ms 간격으로 최대 세 번 더 조회한다. SCP 재시작 뒤 다시 조회하며 활성 가속도 센서의 객체와 단위는 유지한다. ARM64 모의 시험에서 분할 응답, 늦은 등록, 재시작 후 방향 이벤트를 확인했다.
- 제품 펌웨어의 SMBIOS Type 3은 탈착식(0x20)이다. 실제 회전이 멈췄을 때 `Collect-T70Display.cmd`의 `GetAutoRotationState`, T7SC, HANA67A0과 방향값을 확인한다. `AR_NOSENSOR`와 `AR_DOCKED`·`AR_LAPTOP`을 구분한다.
- 실기에서는 센서 장착 방향과 화면 자동 회전 연동을 확인해야 한다.
- 담당: 센서 쪽은 woa/sensors, 화면 쪽 경로 회전은 GPU 세션.
- 모델: [동작·방향 센서 통합][motion], [경로 회전][vidpnpath].
- 규모·의존: S (B1·A1 뒤).

#### A7 터치스크린 ◐
- 순정: `i2c@11e00000/himax_ts@48` `himax,hxcommon` (DT:4664), IRQ GPIO9, 리셋 GPIO152. `hxchipset_i2c.ko` (VD:104), `Himax_firmware.bin` (V `firmware/`). 다중 터치 기능 선언 (V `etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.prebuilt.xml`).
- ACPI: HXT0 `HANA8313` (`DSDT.asl:1132`), I2T0 위.
- 준비된 Windows 이미지에는 HimaxTouch 0.1.12.1이 등록돼 있다. 0.1.12.3은 부팅과 복귀에서 SenseOn 뒤 펌웨어 실행 상태를 확인하고, 복구에 실패하면 입력 읽기와 인터럽트 활성화를 보류한다. ARM64 모의시험을 통과했다.
- 모델: [VHF][vhf], [터치스크린][touch].
- 담당: woa/input-fix.

#### A8 펜(능동 스타일러스) ◐
- 순정: `ro.vendor.mtk_support_stylus=1` (V `build.prop:507`). 순정 `hxchipset_i2c.ko`에 펜 경로(근접·접촉·압력·기울기·옆 버튼, 따로 등록하는 `himax-stylus` 입력 장치)가 있다. 이 경로는 DT의 `himax,stylus-func` 값이 0이 아닐 때만 켜진다. 순정 DT 노드에는 이 값이 없다. 곧 순정 기본값에서는 스위치가 꺼져 있다. 패널의 펜 하드웨어와 펜 규격은 아직 확인되지 않았다(W `HimaxTouch/PEN-HANDOFF.md`).
- Windows의 HimaxTouch 0.1.12.3은 실행 중인 칩에서 순정 펜 형식 2와 좌표 비율 10을 확인한 뒤 68바이트 이벤트의 접촉·근접·압력·기울기·측면 버튼·ID를 HID 보고서 3으로 전달한다. 펜이 비활성인 펌웨어에서는 짧은 터치 보고서를 읽는다. UEFI도 전체 체크섬을 검사해 펜 접촉을 절대 포인터로 전달한다.
- 순정 DT를 사용하는 `hxchipset_i2c`에는 `Tools/build-himax-pen.py`로 단일 속성 오버레이를 생성한다. Windows에는 이 오버레이가 필요 없다. 실제 펜 호환성과 입력은 실기 확인이 남아 있다.
- 모델: [Windows 펜][pen], [VHF][vhf].
- 규모·의존: M. A7.
- 담당: woa/pen.

#### A9 전원 키 ◐
- 순정: PMIC `mt6366keys/power` `KEY_POWER(116)`, `wakeup-source` (DT:3441). `mtk_pmic_keys` (VB).
- ACPI: KPD0 `HANA6790` (`DSDT.asl:265`), BTN0 `HANA6791`/`PNP0C40` (`DSDT.asl:257`).
- Windows: W `MtkButtons` 0.1.4.0 실행, BTN0에 기본 msgpiowin32 실행. 키에 반응이 없다.
- 모델: [하드웨어 버튼][gpiobtn], [ACPI 버튼 장치][buttons].
- 담당: woa/buttons.

#### A10 음량 +/− 키 ◐
- 순정: `kp@10010000` `mediatek,hw-init-map = <0x73 0x72 …>` = `KEY_VOLUMEUP`·`KEY_VOLUMEDOWN` (DT:4070). `mtk_kpd` (VB, K `mindone/modules/mtk_kpd`).
- KPD0의 전용 인터럽트에서 KP_MEM1~5와 시각을 기록하고 작업자가 누름과 해제를 순서대로 처리한다. 대기열이 넘치면 현재 상태로 맞춘다. 읽기 전용 자원에는 쓰지 않는다. 폴링만 가능한 환경에서는 조회 사이의 짧은 입력이 누락될 수 있다.
- 0.1.5.1의 ARM64 모의 시험에서 60ms 탭, 폴링 중 입력, 절전 경계와 인터럽트 폭주를 확인했다. 실제 장치의 신호 전달과 절전 해제는 확인 전이다.
- 담당: woa/buttons.

#### A11 덮개(Hall) ◐
- 순정: `odm/hall_para` `MH248`, GPIO0, `wakeup-source` (DT:7276). `hall_sensor_p.ko` (VD:167). 덮개를 닫으면 화면을 끈다.
- GPO0의 `_AEI`가 GPIO0을 `ExclusiveAndWake`로 신고한다. `_EVT`는 덮개 입력이 연결돼 있을 때 LID0(`PNP0C0D`)에 상태 변경을 통지한다.
- `MtkGpio` 0.1.7.6은 GPIO 제어기의 상태가 유지되는 절전 전환에서 Windows가 열어 둔 덮개 인터럽트를 유지한다. 실기 화면 전환과 깨우기 확인이 남아 있다.
- 모델: [ACPI 정의 장치(덮개)][acpidev].
- 담당: woa/input-fix.

#### A12 키보드 커버 키 ◐
- 순정: 포고핀 키보드는 USB HID로 열거된다(`CHECKLIST.md` K01). 순정 DT에 별도 포고·도크 노드는 없다. ID 핀 `otg_iddig` (DT:7339).
- ACPI: USB0 `HANA678D` (`DSDT.asl:367`).
- Windows: MtkUsb와 기본 HID. `VID_1A86&PID_1305`가 열거된다.
- 빠진 것: 키 전체·분리와 재장착·대기 복귀 확인 기록.
- 모델: [UCX][ucx] + 기본 HID.
- 담당: woa/usb-fix(전송 경로).

#### A13 키보드 커버 터치패드 ◐
- 순정: 같은 USB 장치. 다중 손가락 지원(`CHECKLIST.md` K07).
- Windows: 같은 장치로 열거된다. 보고 형식과 정밀 터치패드 여부를 확인하지 않았다.
- 모델: [정밀 터치패드][ptp].
- 규모: S~M (보고 형식에 따라).
- 담당: woa/pen (보고 형식 확인과 정밀 터치패드 연결).
- 참고: 순정 Android는 키보드가 붙으면 화면 키보드를 숨긴다. Windows도 하드웨어 키보드 유무로 같은 일을 한다. 커버 분리를 태블릿 자세로 알리려면 [노트북·슬레이트 모드][slate] 표시기가 따로 필요하다(선택).

### B. 센서

공통 근거:
- 순정 센서는 SCP(센서 허브)가 돌린다. `scp@10500000` (DT:5304), `scp.ko`(VD:125), `hf_manager.ko`(VD:135), `sensorhub.ko`(VD:136), K `mindone/modules/hf_manager`·`mindone/modules/include/drivers/misc/mediatek/sensor/2.0/sensorhub`.
- HAL: `android.hardware.sensors` multihal (V `etc/vintf/manifest/android.hardware.sensors-multihal.xml`), 하위 HAL `sensors.mt6789.so`, `ro.vendor.mtk.sensor.support=yes` (V `build.prop:756`).
- SCP 펌웨어의 부품 드라이버: `icm4n607` (`detect ICM42607-P id`, 가속·자이로), `qmi8658` (가속·자이로, 다른 부품 후보), `qmc6308` (지자기), `stk3x1x` (`[ALS/PS]`, 조도·근접). 가상 센서: `STEP_RECOGNITION`, `tilt_detector`, `motion`(any/no motion), `dev_ori`, `fusion`, `uncali`, `wakeup`. 실제 실장 부품은 SCP 탐지 결과로 정한다.
- SNS0(HANA67A0)은 SCP 인계가 끝나면 열거된다. MtkSensors 0.2.4.7는 순정 HAL의 29개 유형을 지원하며 같은 SCP 부팅 또는 재시작에서 받은 부분 목록을 모아 확인된 센서를 생성한다. 첫 통신에서 SCP 응답이 누락되면 D0에서 초기화를 재시도한다. 대기 중 늦은 READY를 받은 경우에도 목록을 다시 가져온다. 가속도 배치 지연을 SCP에 전달하고, 샘플마다 측정 시각을 유지해 순서대로 전달한다.
- 순정 DT `/soc/scp@10500000`의 메일박스 2는 GSIV502(level high)다. 순정 SCP 드라이버는 이 IRQ에 깨우기를 설정한다. Windows에서 SNS0은 이를 S0 깨우기 자원으로 내보내며, 드라이버는 SensorsCx가 요청한 깨우기 센서만 절전에 남긴다. 모의 시험을 통과했으며 실기에서 `MtkSensorsDiag`의 깨우기 요청·활성 마스크와 복귀 신호를 확인해야 한다.
- 모델: [센서 드라이버(SensorsCx)][sensors]. 규모: SCP 소유자 L, 센서마다 S. 담당: woa/sensors.

| ID | 기능 | 순정 근거 | 빠진 것 |
|---|---|---|---|
| B1 | 가속도 | `android.hardware.sensor.accelerometer.prebuilt.xml`, `icm4n607`/`qmi8658`, `Cal#\|Accel` | 장착 축과 중력 방향 실측 |
| B2 | 자이로 | `android.hardware.sensor.gyroscope.prebuilt.xml`, `GYRO_CAL` 온라인 보정 | 회전 방향과 보정값 유지 확인 |
| B3 | 지자기(나침반) | `android.hardware.sensor.compass.prebuilt.xml`, `qmc6308`, `Cal#\|Mag` | 정확도·보정 확인 |
| B4 | 조도·자동 밝기 | `android.hardware.sensor.light.prebuilt.xml`, `stk3x1x` `als report data` | A2 자동 밝기 연동 |
| B5 | 근접 | `android.hardware.sensor.proximity.prebuilt.xml`, `stk3x1x` `prox_raw_data` | 근접·이탈 전환 확인 |
| B6 | 걸음 수·걸음 감지 | `android.hardware.sensor.stepcounter/stepdetector.prebuilt.xml`, `STEP_RECOGNITION` | 걸음 수와 이벤트 대조 |
| B7 | 방향·회전 벡터·중력 | SCP `fusion`, `dev_ori`, `uncali` | 화면 자동 회전 확인 |
| B8 | 움직임·기울기 감지 | SCP `motion`, `tilt_detector`, `wakeup` | D0 이벤트와 움직임 감지의 S0 깨우기 실측 |

추가 후보는 기압·힌지 각도·글랜스·집어 들기·정지·움직임·RGBW·자이로 온도·SAR이다. 순정 HAL 기록과 센서 허브의 실시간 목록을 구분한다. 덮개 홀 센서는 힌지 각도와 별개다.

### C. 카메라

공통 근거:
- `kd-camera-hw1` (DT:1556)의 후보: `cam0` `ov13855`·`ov13b10main`, `cam1` `ov08d10`·`ov8856`, `cam2` `gc6153`·`gc030a`.
- 튜닝 라이브러리 (V `lib64/*_mipi_raw_tuning.so`): `ov13855`, `ov13b10main`, `ov08d10`, `ov8856`, `gc6153`, `gc030a`, `gc05a2f`.
- 모듈: `imgsensor_isp6s`(VD:126), `camera_isp`(130), `mainaf`(107), `subaf`(110), `flashlights-cp2155`(106), `camera_fdvt_isp51`(155), `mtk_jpeg`(76). HAL `camera.provider` (V `etc/vintf/manifest/manifest_cameraprovider.xml`).
- 기능 선언 (V `etc/permissions/android.hardware.camera.xml`): `camera.autofocus`, `camera.flash`, `camera.front`, `capability.raw`, `manual_sensor`.
- ACPI: `Camera.asl`(T70CAM 표). I²C4 `0x11eb1000`(전면)·I²C8 `0x11eb2000`(후면), CAMS `HANA67AF`(카메라 블록·센서 버스·전원·클록), CAM0 `HANA67A9`, CAM1 `HANA67AA`, CAM2 `HANA67B1`(각자 `_PLD`). CAM2는 지원하는 보조 센서가 응답한 경우 ACPI Device Check로 열거한다. CAMS 자원에는 ISP와 JPEG가 빠져 있다.
- Windows: W `MtkCameraHub`(KMDF, 카메라 하드웨어 전부·원시 프레임 고리) + `MtkCamera`(AVStream, 카메라마다, 소프트웨어 ISP로 NV12·YUY2, 자동 노출·화이트 밸런스, 손전등·사진 플래시). 허브가 `MtkCameraHubDiag`에 상태를 기록한다. [기록 해석기](../Tools/decode-camera-diag.py)를 사용한다.
- 2026-12-27 사용자 실기에서 전면 미리보기는 나왔다. 후면으로 전환할 때 오류와 재시작을 보고했다. 12:20 KST에 Windows에서 CAM0, CAM1, CAMS의 장치 문제 코드는 모두 0이었고 CAM2는 조회 결과에 없었다. 13시 14분경 카메라를 다시 열 때 Windows 전체가 멈췄다고 보고했다. 그 시점에 열린 센서와 스택을 직접 확인할 수 있는 덤프는 없었다. 재부팅하면 허브가 새 기록을 쓰므로 현재 부팅의 기록만으로는 이전 세션의 오류를 판단할 수 없다.
- 2026-12-27 실기에서 CAMS `HANA67AF` 0.1.3.5와 두 캡처 장치 0.1.0.4를 확인했다. 592바이트 허브 기록의 CAM0은 OV13855(`0xd855`, I²C 주소 `0x10`, 2112×1568), CAM1은 OV08D10(`0x5608`, `0x36`, 1632×1224)이었다. 이전 허브 `HANA67AB`의 560바이트 기록도 같은 센서를 가리켰다. 현재 기록은 스트림 시작 0회여서 센서 식별까지만 확인된다.
- CAM2의 GC6153 후보에서는 `0xba40`을 읽었고 GC030A 후보의 `0xffffffff`는 ID를 읽지 못했다는 표시다. 허브는 지원하는 센서를 찾지 못해 CAM2를 노출하지 않았다. 이 값으로 실장 여부나 다른 칩의 종류를 확정할 수 없다.
- RAW10 버퍼 5개는 각각 4,141,056바이트다. 후면의 한 줄은 2,640바이트이며 1,568줄과 CAMSV 헤더 64바이트를 합하면 4,139,584바이트다. 1,472바이트의 여유가 있다. 이 계산으로 DMA 완료나 카메라 전환 시점의 버퍼 반환은 확인할 수 없다.
- 2026-12-26 16:48:46 KST의 [0x133](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/bug-check-0x133-dpc-watchdog-violation) 덤프는 높은 IRQL에서의 누적 시간 초과(인자 1)였다. ARM64 인터럽트 프레임의 PC는 `MtkCameraHub+0x5168`, LR은 `+0xc560`이었다. 배포본 0.1.3.5의 이미지 식별자 `68B7CA4419000`과 체크섬이 일치했다. CAMSV2(영역 5)의 `INT_STATUS`(0x1c)를 읽은 직후 값은 `0x10000`(`SV_IMGO_ERR`)이었다. 이 한 시점으로 최초 출력 오류의 원인이나 당시 슬롯을 결정할 수 없다.
- 0.1.3.6은 오류가 반복돼도 다음 정상 SOF까지 해당 오류의 인터럽트만 제한한다. 이미지와 64바이트 헤더의 주소를 준비한 뒤 인터럽트를 켜고, 종료나 시작 실패 시 해당 장치의 DPC를 회수한다. 정상 프레임이 오면 재시작하지 않는다. IMGO 오류 후 첫 프레임 또는 촬영 중 완료 신호가 끊기면 400 ms 대기 후 각 경로에서 한 번만 재시도한다. 실제 센서 조합의 호스트 모의 검사에서 한 프레임 중 같은 오류가 4,096번 재발해도 인터럽트 처리에 한 번만 진입했고, 손상된 프레임을 버린 뒤 다음 프레임을 전달했다.
- `20261226e`·`20261226f`·`20261227a` 세트 모두 `MtkCamera` 0.1.0.4와 `MtkCameraHub` 0.1.3.5를 포함한다. 각 드라이버의 SYS와 INF는 세 세트에서 각각 SHA-256이 같다.
- 전면 OV08D10에서 흰 조명의 중심부만 자홍색으로 보였다. 화면의 중심부 RGB 중앙값은 234/55/247, 테두리는 227/237/239였다. 캡처 0.1.0.4에서 포화된 RAW10에 전면 D65 이득(491/256/350)을 적용하면 RGB 255/131/255가 된다. 빨강과 파랑이 흰색 기준을 넘고 색 보정 행렬의 음수 계수가 초록을 떨어뜨렸다. 당시 센서 원본과 자동 이득은 기록되지 않았다.
- 20261227d의 `MtkCamera` 0.1.0.5는 화이트밸런스를 적용한 각 채널을 센서 흰색 기준까지로 제한한 뒤 행렬을 계산한다. 같은 합성 입력에서 RGB 255/255/255, 제한 범위 YUV 235/128/128을 얻었다. [ISP 검사](../../../../Windows/MtkCamera/CameraIspTest.c)는 전후면 프로필과 노출 20단계를 다룬다. 두 센서로 흰 조명과 자홍색 물체, 회색 배경을 함께 합성한 캡처 검사에서도 NV12·YUY2, 640×360·1280×720의 208프레임에서 두 색이 구분됐다. 실기 조명과 스트림 전환은 추가 확인이 필요하다.
- CAM0 `HANA67A9`은 ACPI와 캡처 드라이버에서 후면 주 카메라로 지정된다. `20261227g`의 `Set-T70RearCamera.cmd`는 이 장치를 Windows 비디오 카메라 인터페이스의 기본값으로 선택한다. 가상 Windows의 SetupAPI에서 후면 기본값 재조회, 전면 연결 유지, 대상 없음 및 중복 거부를 확인했다. 앱이 자체 설정으로 카메라를 지정하는 경우에는 해당 앱의 선택을 따른다.
- 모델: [AVStream][avstream]. 규모: XL (ISP와 3A 튜닝이 순정 바이너리). 담당: woa/camera.

| ID | 기능 | 순정 근거 | 빠진 것 |
|---|---|---|---|
| C1 | 후면 주 카메라 | `i2c@11eb2000/camera_main@1a` (DT:5093), EEPROM `@50` (5101) | 전환 시 선택된 장치, 센서 시작과 첫 프레임, 앞 스트림 종료 상태 |
| C2 | 후면 보조 카메라 | `i2c@11eb0000/camera_main_two@10` (DT:4726), `cam2` 후보 | 실기 칩 ID, CSI 경로·회전 확인과 GC6153 영상 모드 |
| C3 | 전면 카메라 | `i2c@11eb1000/camera_sub@1a` (DT:4761), EEPROM `@51` (4769) | 흰 조명의 중심부 색, 미리보기 종료·재개와 후면 전환 |
| C4 | 후면 자동 초점 | `camera_main_af@72` (DT:5086), `camera_af_hw_node` (DT:1639), `mainaf` | [초점 모드][focus] |
| C5 | 플래시·손전등 | `flashlights_cp2155` (DT:1519), 켜기 핀 `hwen` = GPIO154 (pinmux `0x9a00`), `flashlights-cp2155.ko` (VD:106, GPIO 방식) | GPIO154 제어, [플래시][flash]·[손전등][torch] 속성 |
| C6 | ISP·JPEG·얼굴 검출 | `camisp_legacy@1a000000`(DT:6796), `aie@1b001000`(6764), `jpgenc@17030000`(6718) | ISP 처리, JPEG 가속, 얼굴 검출 |

Teclast는 후면 보조 카메라를 0.08MP로 표기한다. DT의 두 후보 중 GC6153은 320×240, GC030A는 640×480이다. V1.08의 `imgsensor_isp6s.ko`에는 두 센서 코드가 들어 있고, GC6153의 칩 ID 분기는 상수 `0x6153`을 쓴다. 실제 칩은 I2C2의 7비트 주소 `0x40`(GC6153) 또는 `0x21`(GC030A)에서 ID 레지스터 `0xF0`·`0xF1`의 응답으로 확인해야 한다. [Teclast 제품 사양][teclast-t70pro], [GalaxyCore 센서 사양][galaxycore-sensors]

DT의 cam2 자원은 PDN GPIO21, RST GPIO22, MCLK GPIO129(CMMCLK3), AVDD GPIO150, DVDD GPIO151, DOVDD GPIO159다. DOVDD GPIO159는 앞·뒤 주 카메라와 공유한다. MtkCameraHub 0.1.3.0은 이 자원으로 칩 ID를 읽는다. GC030A의 640×480 RAW10 수신·DMA·전원 종료는 모의 시험으로 확인했다. GC6153의 순정 초기화 표에 1600×1200 창 설정이 있어 320×240 스트림 형식 확인이 남아 있다.

플래시는 이 기기에 있다. `i2c@1101a000/lm3643@63` (DT:4915)도 켜진 채 선언돼 있지만, 순정 `vendor_dlkm`의 플래시 모듈은 `flashlight.ko`(VD:105)와 `flashlights-cp2155.ko`(VD:106)뿐이다. 순정이 구동하는 플래시는 GPIO154로 켜는 CP2155다.

### D. 소리

#### D1 스피커 좌우 ◐
- 순정: `i2c@11e01000/aw882xx@34`(채널 0, DT:4700)·`@35`(채널 1, DT:4689), AFE `mt6789-afe-pcm@11210000` (DT:5366). `snd-soc-aw882xx`(VD:57), `snd-soc-mt6789-afe`(VD:66), `aw882xx_acf.bin`.
- ACPI: AFE0 `HANA6793` (`Audio.asl:10`), I²C `0x34`·`0x35`.
- Windows: W `MtkAudio` 0.3.0.5, 설치됨, 스피커 재생된다.
- 빠진 것: 재생 보정.
- 모델: PortCls WaveRT 또는 [ACX][acx].
- 담당: woa/audio-diag.

#### D2 내장 마이크 ○
- 순정: 오디오 정책 `Built-In Mic` (V `etc/audio_policy_configuration.xml:207`), `Built-In Back Mic` (212). `mt6358codec` `mediatek,mic-type = 1` (DT:3916). 경로 `builtin_Mic_Mic1/Mic2/DualMic` (V `etc/audio_device.xml:85-163`). 기능 선언 `android.hardware.microphone.xml`.
- 후속 Windows 소스 MtkAudio 0.3.2.1은 내장 마이크와 FM의 녹음 끝점을 등록한다. PortCls 하위 장치 6개를 예약하며 ACPI가 스피커 앰프 연결 2개를 모두 생략하면 녹음만 시작한다. 모의 절전 복귀와 동시 녹음 시험을 통과했고 실기 녹음은 미확인이다.
- 담당: woa/mic.

#### D3 USB-C 아날로그 헤드셋 ◐
- 순정: `accdet` (DT:3338)에 `tcpc = "type_c_port0"`, `headset-mic-sw-gpio` GPIO47, `headset-lr-en-gpio` GPIO46, 3키·4키 버튼 임계값. `mt6358-accdet.ko` (VD:54). 오디오 정책 `Wired Headset`(147), `Wired Headset Mic`(217). USB-C 오디오 액세서리 방식으로 헤드셋을 받는다.
- 후속 소스 MtkUsb 0.3.14.3은 HUSB311로 오디오 액세서리와 외부 전원을 구분한다. Windows 시간 원본이 있으면 분리 대기 200ms를 실제 경과 시간으로 확인한다. D0 이탈 때 정리가 실패해도 감지 중단을 알린다.
- 순정 mt6358-accdet 모듈의 연결 처리 구간을 Tests/test-stock-accdet.py에서 실행했다. type_c_port0, GPIO46·47, PMIC AUXADC 채널 9, 보정 후 399와 400의 전환 경계를 모의 확인했다.
- MtkButtons 0.1.5.5는 보정된 표본을 받으면 음량은 본체 키와 합치고 가운데 버튼은 VHF Consumer Control 재생/일시정지로 전송한다. 모의 공급자와 VHF를 사용해 절전·분리·실패 복구를 검사했다.
- 헤드셋 측정 API는 DT 채널 9를 MT6358 ADC5로 매핑한다. PMIC 중개 규약 v8은 순정 드라이버와 같은 MT6366 eFuse 115번 워드의 보정값 자동 읽기를 지원한다. 변환 중 배터리·온도 측정과 동일한 게이지 잠금을 사용한다.
- MtkButtons 0.1.5.11은 GPIO46·47의 연결과 ACCDET 마이크 판정을 확인한 뒤 경로 상태를 게시한다. MtkAudio 0.3.3.1은 공유 재생·녹음 엔드포인트에서 내장 및 USB-C 잭 상태와 변경 알림을 Windows에 제공한다. 재생은 출력 전환을 따르고 녹음은 RUN에 들어갈 때 확인된 입력을 선택한다. 소리·마이크·버튼과 Windows의 실기 잭 표시 확인이 남아 있다.
- 모델: [잭 설명·감지][jack], PortCls/[ACX][acx].
- 규모·의존: M. D2(MT6366 입력), G4(Type-C).
- 담당: 다음 묶음.

#### D4 USB 디지털 오디오 ◐
- 순정: 오디오 정책 `USB Device Out`(203), `USB Headset Out`(205)과 입력. `android.hardware.usb.host`.
- Windows: MtkUsb 0.3.14.6은 USB2 전속 1 ms와 고속 125µs~1ms 등시 전송을 UCX에 연결한다. 컨트롤러 기능과 유휴 FIFO를 확인해 전속 1,023바이트, 고속 단일 거래 1,024바이트, 고속 다중 거래 최대 3,072바이트를 처리한다. USB 오디오·웹캠 실기 스트리밍과 MT6789의 방향별 고대역폭 기능 확인이 남아 있다.
- 모델: [UCX][ucx], [USB Audio 2.0][usbaudio].
- 규모·의존: L (등시 전송과 DMA). G1.
- 담당: 다음 묶음.

#### D5 Bluetooth 오디오 ○
- 순정: A2DP 오프로드 `sbc-aac` (V `build.prop:332`), `bluetooth_audio` HAL, `le_audio_codec_capabilities.xml`, SCO `mtk-btcvsd-snd@18050000` (DT:7499), `mtk-btcvsd.ko` (VD:63).
- Windows: 없음. BTHX가 `ScoSupportNone`이라 스택이 올라오지 않는다. MtkConn SCO 코어는 링크되지 않았다(`../WORKLIST.md:54`).
- 모델: [BTHX][bthx], [HFP 우회 오디오][hfp].
- 담당: woa/radios (+ MtkAudio HFP 끝점).

#### D6 음성 호출 깨우기 ○
- 순정: `com.mediatek.hardware.vow`·`vow_dsp` 기능 (V `etc/permissions/com.mediatek.hardware.vow*.xml`), `android.hardware.soundtrigger3` (V `etc/vintf/manifest.xml:89`), `vow_pmic_efuse` (DT:5296), `mtk-scp-vow.ko` (VD:123), SCP 문자열 `vow MTK detect! keyword`.
- Windows: 없음.
- 모델: [음성 활성화][vow] (하드웨어 키워드 탐지).
- 규모·의존: L. SCP 소유자(woa/sensors), D2.
- 담당: 다음 묶음.

### E. 무선

공통 근거: `consys@18002000` (DT:6741), `wifi@18000000` (DT:7479), V `firmware/connfem.cfg`·`firmware/WMT_SOC.cfg`, `wmt_drv.ko` (V `etc/init/init.wmt_drv.rc:2`). 연결 칩 펌웨어 `soc2_2_ram_{mcu,wifi,bt}_*`, `WIFI_RAM_CODE_soc2_2_*`. Windows 공통 바탕은 WCN0 `HANA6796` (`Connectivity.asl:12`)의 MtkConn 0.1.16.1이다. 이전 0.1.5.1 설치본의 Code 37 기록은 woa/conn-fix에 있다.

| ID | 기능 | 순정 근거 | Windows·빠진 것 | 모델 | 규모 |
|---|---|---|---|---|---|
| E1 | Wi-Fi 2.4 GHz | `wlan_drv_gen4m_6789.ko` (`etc/init/init.wlan_drv.rc:5`, `ro.vendor.wlan.gen` `build.prop:570`), `android.hardware.wifi.xml` | WLN0의 MtkWlan WiFiCx 클라이언트가 WCN0의 자원 인터페이스를 사용한다. 무선 끄기 요청은 검색 종료와 BSS 해제 뒤 완료한다. 실제 AP 연결을 확인해야 한다. | [WiFiCx][wificx] | XL |
| E2 | Wi-Fi 5 GHz | WLAN 모듈 문자열 `2G_5G`, `5GBAND1`~`4`, `VHT` | 펌웨어가 보고한 5 GHz 대역과 채널을 사용한다. 실제 연결을 확인해야 한다. | [WiFiCx][wificx] | E1에 포함 |
| E3 | Wi-Fi Direct·핫스팟 | `android.hardware.wifi.direct.xml`, `hostapd` HAL, `ro.vendor.wifi.sap.interface=ap0` (`build.prop:131`) | P2P·AP 모드와 공유 네트워크 경로 | [WiFiCx][wificx] | M |
| E4 | Bluetooth | `btif@1100c000` (DT:4567), `bt_drv_connac1x` (`etc/init/init.bt_drv.rc:3`), `android.hardware.bluetooth_le.prebuilt.xml` | BTI0 `HANA6795` (`Btif.asl:11`)·W `MtkBtif` 1.0.3.1. BTI0이 열거되지 않는다. BTHX SCO 조건 미충족 | [BTHX][bthx] | L |
| E5 | GNSS | `gps@18c00000` (DT:7966), `gps_drv_stp` (`build.prop:566`), MNL, GPS·GLONASS·BeiDou·Galileo (V `etc/gnss/agps_profiles_conf2.xml:579-581`), L5 (`MNL_Config.xml:21`) | WCN0가 GNSS 자식을 게시한다. MtkGnss가 순정 MNL 엔진의 단일 위치 요청을 제공한다. DSP 기동·위치·보조 데이터 주입은 실기 확인이 필요하다. | [GNSS][gnss] | XL |
| E6 | FM 라디오 | `fmradio_drv_mt6631_6635.ko` (VD:102), `ro.vendor.fm.platform` (`build.prop:568`), `/dev/fm` (V `etc/init/hw/init.mt6789.rc:486-487`), `mt6631_fm_v1_*`, 오디오 정책 `FM Tuner In` (231) | WCN0가 FM 자식을 게시한다. MtkFm과 MtkAudio의 AFE 캡처 경로를 FM Radio 앱이 연결한다. 수신·절전 복귀를 실기에서 확인해야 한다. | [FM 수신 속성][fmrx] | L |

담당: 모두 woa/radios. E1은 woa/conn-fix도 걸린다.

### F. 셀룰러

순정 DT는 `dpmaif@10014000`, `ccifdriver@10209000`, `mddriver`를 정의한다(DT:4227, 4240, 4256). Windows 포트의 ACPI는 `Modem.asl`에서 이 자원을 MDM0(`HANA67B8`)으로 묶는다. MtkMdm은 UEFI가 남긴 모뎀 이미지 인계 정보를 사용하며 CCIF의 CCCI 초기화, MBBCx 제어, DPMAIF의 IPv4/IPv6 데이터 전송을 처리한다. 작업 담당은 woa/wwan이다. [MtkMdm 빌드와 검증 범위](../../../../Windows/MtkWwan/README.md)

2026-12-27 실기 0.1.5.39의 `MtkMdmExReason=2`는 13:18:01 KST에 HS2가 시간 초과됐음을 나타낸다. 13:18:09의 [0xCE](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/bug-check-0xce--driver-unloaded-without-cancelling-pending-operations) 덤프는 부팅 약 75초 뒤에 기록됐다. 실행이 중단된 위치는 이미 내려간 `MbbCx.sys+0x254e0`이며, 설치된 MbbCx 10.0.26100.9818의 공개 심볼에서 `McGenControlCallbackV2`에 해당한다. 이 덤프에서는 두 카메라 드라이버가 여전히 적재돼 있었다.

0.1.5.41은 HS1·HS2 시간 초과 시 모뎀 전체를 PnP로 제거하는 대신 모뎀 스레드가 DMA·CCIF·전원을 정리한다. 정리 성공과 종료 요청 유무를 확인하고 동일 D0 구간에서 한 번만 다시 기동한다. 통합 세트는 본체와 두 자식 장치를 지원하는 네트워크 드라이버의 버전이 같아야 한다. 가상 검사에서는 연속 시간 초과, 두 번째 시도 성공, 전원 회수 실패와 정지 요청을 다뤘다. 실기 재발 여부는 별도 확인이 필요하다.

| ID | 기능 | 순정 근거 | 빠진 것 | 모델 | 규모 |
|---|---|---|---|---|---|
| F1 | LTE 데이터 | `android.hardware.radio.data` (V `etc/vintf/manifest.xml:25`), `ro.vendor.mtk_lte_support=1` (`build.prop:736`), `Lf/Lt/W/G` (735) | 모뎀 기동, 망 등록, IPv4/IPv6 양방향 전송 및 절전 복귀 실기 확인 | [MBBCx][mbbcx] | XL |
| F2 | SIM 2개·SIM 감지 | `MD1-SIM1/SIM2-HOT-PLUG-EINT` (DT:4309, 4320), `gpio_usage_mapping` SIM 핀 (DT:4295), `ro.telephony.sim.count=2` (`build.prop:123`), `dsds` (120), `radio.sim` (manifest.xml:66), `se.omapi.uicc` | 두 슬롯의 상태·선택과 실기 삽입·제거 검증. 활성 SIM 제거가 확인되면 이전 데이터 연결과 가입자 상태를 지우고 새 상태를 조회한다. | [MBBCx][mbbcx] | F1에 포함 |
| F3 | SMS | `radio.messaging` (manifest.xml:37), `telephony.messaging` | 실제 통신망에서 문자 송수신과 저장소 상태 확인 | [MB SMS][mbsms] | M |
| F4 | 음성 통화·VoLTE·VoWiFi | `radio.voice` (manifest.xml:76), `radio.ims`, `persist.vendor.volte_support=1` (147), `ims_support` (144), `viwifi_support` (150), `init.volte_*.rc` | 모뎀 쪽 IMS·음성 경로, 통화 오디오, 통화용 드라이버 전용 인터페이스, 전화 앱. Windows 문서의 모바일 광대역은 데이터·SMS·USSD만 다룬다 | 표준 Windows 모델 없음 (드라이버 전용 인터페이스 + 전화 앱) | XL |

모뎀 송신 전력 제한(`md-cooler`, DT:528)은 H3 냉각 장치에서 다룬다.

### G. USB·충전

#### G1 USB-C 호스트(USB 2.0) ◐
- 순정: `usb0@11200000` `mediatek,mt6789-usb20` (DT:7369), `usb-phy@11f40000` (DT:7397), `musb_hdrc`(VB), `android.hardware.usb.host`. USB 3은 없다(5절).
- 현재 ACPI의 USB0는 `HANA67AC`으로 MtkUsb에 연결된다. 이전 설치에서 커버 키보드가 열거됐다.
- MtkUsb 0.3.14.6 소스에는 IRQ 기반 PIO와 USB 전속·고속 등시 전송이 있다. QMU DMA와 실기 등시 스트리밍 검증이 남아 있다. USB 이더넷 등은 woa/usb-fix가 맡는다.
- 모델: [UCX][ucx].
- 담당: woa/usb-fix.

#### G2 OTG 전원 공급 ◐
- 순정: HUSB311 공급 PDO 5 V/0.5 A (`pd-data`, DT:5004), `sc8989x@6A` 승압 (DT:4953).
- Windows: W `MtkUsb/TypecSource.c`가 커버 키보드에 전원을 준다. 다른 OTG 기기, 과전류 처리는 확인 기록이 없다.
- 담당: woa/usb-fix.

#### G3 USB 장치 모드(PC 연결) ◐
- 순정: USB 가젯 HAL (V `etc/vintf/manifest/android.hardware.usb.gadget-aidl-service.mediatek.xml`), 가젯 기능 `ffs.adb`·`ffs.mtp`·`accessory.gs2`·`mtk_rndis.gs4`·`midi.gs5` (V `etc/init/hw/init.mt6789.usb.rc:19-26`), `mtk_usb_f_rndis.ko` (VD:28), 기능 선언 `android.hardware.usb.accessory`·`android.software.midi`.
- MtkUsb 0.3.14.11은 PD 통신 지원 비트 또는 BC1.2의 SDP·CDP 판정과 최신 Type-C 수전 상태를 확인한다. MtkBattery 0.1.6.6에 SC89890H 데이터선 해제를 요청하고 연결이 유지되는지 다시 읽는다. [SC89890H 데이터시트][sc89890h]
- 설치용 Windows 11 Pro ARM64 이미지와 준비된 SD 이미지에 UFX 1.1, URS, UcmCx, GenericUsbFn이 들어 있다. Setup WinPE에는 UFX가 빠져 있다.
- MtkUsbRole은 이전 역할의 제어권 반환을 확인하고 MUSB를 정지한 뒤 새 역할을 요청한다. MtkUsbFunction은 ARM64 UFX 1.1의 EP0 제어, EP1 벌크 및 EP2 인터럽트 IN을 연결하며, 연결 직전에 BAT0와 데이터선 해제를 재확인한다. 전체 Windows용 ACPI는 T70_WINDOWS_URS=1로 빌드한다. MTP 구성은 순정의 MTP 전용 USB ID와 Windows GenericUSBFn을 쓰며, ARM64 응답기는 지정된 폴더의 열거·읽기·업로드를 처리한다. 실제 PC 인식과 전송은 실기 검증 항목이다. [Windows USB 파일 전송](../../../../Windows/MtkUsbMtp/README.md)
- 모델: [UFX][ufx], [URS][urs].
- 규모·의존: L. G4.
- 담당: 다음 묶음.

#### G4 Type-C 역할 전환·PD 협상 ◐
- 순정: `husb311@4e` `dpm_caps` `local_dr_power`·`local_dr_data` (DT:5027), `tcpc_husb311`·`rt_pd_manager`·`tcpci_late_sync` (VB), USB HAL (V `etc/vintf/manifest/android.hardware.usb-aidl-service.mediatek.xml`).
- MtkUsb는 Type-C 상태와 고정 PD 협상을 처리한다. 새 MtkUsbConnector 드라이버는 HUSB311·BAT0 연결을 UCX 호스트와 분리해 Type-C 연결·분리와 PD 계약을 UcmCx에 전달한다. 전체 Windows용 구성에서 HANA67B2 커넥터가 HUSB311의 단일 소유자가 되며 MtkUsbRole에 역할 상태를 전달한다. MtkUsbConnector 0.1.0.4는 USB 통신을 지원하는 수전 PD 연결에서 Windows가 요청한 DR_Swap을 처리한다. 상대가 수락하면 HUSB311의 데이터 역할을 바꾸고 UcmCx에 결과를 보고한다. 도크의 외부 VBUS와 BAT0의 데이터선 해제를 확인하면 MtkUsbUrsHost 0.3.14.11이 호스트를 시작한다. 9 V/2 A 계약을 유지하며 역할을 바꾸는 경로와 거절 시 기존 역할 유지가 모의 시험을 통과했다. Windows가 요청하는 PR_Swap은 양방향을 처리한다. VBUS가 안전한 저전압으로 떨어진 뒤 공급자를 바꾸며, 태블릿이 공급하기 전에는 BAT0의 입력을 차단한다. 새 공급자의 VBUS와 PS_RDY를 확인한 뒤 UcmCx에 완료를 알린다. ARM64 모의 시험에서 VBUS가 남아 있을 때 전환 보류, 거절 시 기존 전원 유지, 두 방향의 완료 알림을 확인했다. 실제 도크 연결과 데이터 전송은 실기 검증 항목이다.
- GPIO 출력 공급자가 준비되기 전에는 BAT0가 확인한 승압 출력 정지와 TCPC의 외부 Rp를 근거로 수전 PD를 시작한다. 모의 시험에서 9 V 계약을 얻었으며 GPIO 준비 뒤 같은 계약으로 역할 전환 정책을 복원했다.
- 모델: [UcmTcpciCx][ucmtcpci] 또는 [UcmCx][ucm].
- 규모·의존: L. I2C6, GPO0.
- 담당: 다음 묶음.

#### G5 배터리 잔량·상태 ◐
- 순정: `mtk-gauge` (DT:3952)에 온도별 배터리 곡선, `mt6358_battery`(VB), 사용자 공간 게이지 `fuelgauged` (V `etc/init/fuelgauged_init.rc`), health HAL.
- ACPI: BAT0 `HANA67AE`.
- Windows: W `MtkBattery` 0.1.4.1 실행. 정적 곡선으로 시작해 소프트웨어로 적산한다. 순정 게이지 알고리즘과 다르다(`../WORKLIST.md:49`).
- MtkBattery 0.1.6.1은 충전 완료 신호가 측정 전압·방전 전류와 충돌할 때 완충 보정을 건너뛰고 진단 StateFlags에 0x10을 기록한다. 절전 직전 충전기 상태는 첫 정상 복귀 측정에서만 사용한다.
- 실제 잔량 정확도와 장기 보정은 실기 검증이 남아 있다.
- 모델: [배터리 미니포트][battery].
- 규모: M.
- 담당: 다음 묶음.

- 절전 잔량 알림 후보는 MT6366 BM의 BAT1 쿨롱 카운터 비교기를 GPIO188에 연결한다. MtkBattery는 Windows 잔량 범위를 비교기에 등록하고, 인터럽트 뒤 배터리를 다시 측정해 클래스 드라이버에 알린다. RTC·전원 키와 공유하는 선에서는 BAT1 비트만 처리하며 실기 절전 복귀 검증이 남아 있다.

#### G6 충전기 연결 표시 ●
- 순정: `sc8989x@6A` 상태.
- ACPI: ACAD `ACPI0003` (`DSDT.asl:1393`), I2C6 `0x6A`의 `PG_STAT`. GPIO12 알림(`DSDT.asl:1248`).
- Windows: 기본 CmBatt 실행.

#### G7 충전 제어·온도 보호 ◐

- EDK2 부팅 중에는 `MusbHandoffDxe`가 SC89890H의 입력과 GPIO48을 제어한다. 외부 전원이 확인되고 배터리 온도가 0°C 이상, 60°C 미만일 때 충전한다. 5 V 입력의 한도는 HUSB311의 Rp와 SC89890H의 BC1.2 판정에 따라 최대 2,050 mA까지 적용한다. 공급 전류를 확인할 수 없는 입력에는 100 mA 한도를 적용한다.
- SC89890H의 충전 종료 기능과 안전 타이머를 사용한다. ExitBootServices에서 입력을 100 mA로 낮추고 EDK2 제어를 종료한다. 충전 제어와 PD 협상은 OS 드라이버가 이어받는다. 실기기에서 배터리 순전류를 측정하는 검증이 남아 있다. [SC89890H 데이터시트][sc89890h]
- 순정: `charger` (DT:7889), `mtk_charger_framework`·`sc8989x_charger` (VB), 충전 냉각 `charger-cooler` (DT:542). 온도별 충전 전류 제한과 완충 처리를 소프트웨어가 한다.
- Windows에서 MtkBattery 0.1.6.7은 SC89890H의 충전 전압과 전류, 온도별 제한, 과전압 중지와 상태 보고를 처리한다. 입력 과전압이 확인되면 유효한 VBUS 측정값이 정상 범위로 돌아올 때까지 충전을 중지한다. 충전기는 어떤 열 구역에도 넣지 않는다. 순정 DT는 `/charger-cooler`에 열 구역을 연결하지 않고, `mtk_charger.c`의 열 제한 초기값은 -1(제한 없음)이다.
- 배터리 충전 전류에만 제한을 적용한다. Windows 허용 성능 100%에서 추가 제한이 없고 0%에서는 충전을 멈춘다. 중간 값은 허용 비율과 순정 충전 냉각 단계의 상한 중 낮은 값을 사용한다. 실제 제한 전환과 전류는 실기 확인이 남아 있다.
- 모델: [UcmCx][ucm] 충전 보고 + [배터리 미니포트][battery] 충전 상태.
- 규모·의존: L. G4, H3.
- 담당: 다음 묶음.

#### G8 고속 충전(PD 9 V) ◐
- 순정: 수전 PDO 5 V/2 A·9 V/2 A (`pd-data` `0x190c8 0x2d0c8`, DT:5004), `pdc` (DT:7780), `pe5` (DT:7835) 켜짐. `pe`·`pe2`·`pe45`는 꺼짐. `ro.vendor.mtk_fast_charging_support=1` (`build.prop:755`), `mtk_pd_charging` (VB).
- EDK2 충전 모드는 Windows와 같은 PD 엔진으로 5 V/2 A 또는 9 V/2 A 고정 PDO를 요청한다. PS_RDY와 VBUS ADC가 계약 전압을 확인하면 SC89890H 입력 한도를 올린다. 계약을 얻지 못한 충전기는 Type-C 수전을 사용한다.
- ExitBootServices에서 외부 VBUS와 USB-C 수전 연결이 확인되면 HUSB311에 고정 Rd를 설정한다. Windows의 수전 드라이버는 이 상태에서 PD 협상을 시작한다. Windows 드라이버의 보드 모델에서 VBUS가 있는 DRP 상태와 고정 Rd 상태를 비교해, 고정 Rd에서 9 V/2 A 계약을 확인했다.
- MtkUsb가 고정 PD 계약을 전달하고 MtkBattery가 이를 적용한다. 5 V·9 V 수전 계약을 모의 시험했다. PPS와 Pump Express는 실기 호환성이 확인되지 않았다.
- 규모·의존: M. G4, G7.
- 담당: 다음 묶음.

실기 Windows 연결 비교 (2026-12-31). 허브 경유 시 PD 계약은 5 V·2 A,
SC89890H 입력은 4.6 V였고 전압 제한이 동작했다. Windows는 외부 전원을 감지했으며
배터리는 약 2.4 W로 방전됐다. 같은 세션에서 벽 충전기를 직결하자 Type-C 5 V·3 A로
전환됐고 배터리는 1분간 1.2–2.9 W로 충전됐다. 이 기록은 Windows 실행 중 연결을 바꾼
결과다. 직결 상태에서 새로 부팅하는 검증은 남아 있다.

#### G9 꺼진 상태 충전 화면

- LK가 `/chosen/atag,boot`에 모드 8 또는 9를 전달하면 UEFI가 충전 화면에 머물러 G7·G8의 충전 제어를 실행한다. 배터리 화면은 실제 충전 상태를 표시하고 몇 초 뒤 꺼진다.
- LK에서 이어받은 백라이트는 초기 샘플링 동안 유지한다. 패널 출력 핀은 GPIO 출력 래치로 확인한다. Type-C 외부 전원과 충분한 배터리 전압이 확인되면 충전 칩이 입력을 분류하는 동안에도 정지 화면을 표시한다.
- 순정 리소스를 포함한 빌드는 G3D1 V1.08 배터리 그림과 숫자를 그린다. 9 V PD 계약과 입력 전압이 확인되면 파란색 고속 충전 그림을 표시한다.
- 전원 키를 한 번 누르면 순정 LK의 재시작 경로와 같은 PSCI SYSTEM_RESET을 요청한다. 외부 전원 분리가 10초간 지속되면 종료한다.
- 충전 모드 8·9, 전원 키의 즉시 재시작 요청과 PD 전환을 모의 시험했다. 실기에서 리셋 이후 LK 부팅 모드와 충전 전류를 확인해야 한다.

### H. 플랫폼

- H13 확인 기준: maliwddm은 GPU 초기화에 실패하면 화면 출력 전용(GpuUp=0)으로 내려가 계속 동작한다(adapter.c). 그래서 WoaSetup의 COMPLETE와 화면 표시만으로는 가속을 증명하지 못한다. GpuUp=1, GPU 메모리 되읽기, 픽셀 시험, D3→D0 복귀를 함께 확인한다.

#### H1 내장 UFS ●
- 순정: `ufshci@11270000` (DT:5444), `ufs_mediatek_mod`·`phy_mtk_ufs` (VB).
- ACPI: UFS0 `HANA678B` (`DSDT.asl:758`).
- MtkUfs 0.3.4.4는 Storport의 전원 SRB를 처리한다. MtkUfsPower 0.2.6.2는 PRM이 사전 조회에서 제어권을 거절하면 D3 요청과 후속 D0을 Storport 경로에 전달한다. 필터가 제어하는 전환과 양보하는 전환의 모의 시험을 실행했으며 새 필터의 실제 절전·복귀 검증이 남았다.
- 모델: [Storport][storport].

#### H2 microSD ●
- 순정: `mmc@11240000` (DT:5490), 카드 감지 GPIO7, `mtk_mmc` (VB).
- SDC1 `HANA6792`에는 MSDC1 자원만 선언해 microSD 부팅 의존성을 유지한다. GPO0가 시작되면 `_AEI`의 GPIO7 양엣지와 `_EVT`가 SDC1으로 카드 상태를 전달한다.
- MtkSd 0.2.15.1은 카드가 빠지면 진행 중인 I/O를 중단한다. 빠르게 다시 꽂는 경우에도 기존 요청은 종료하고 다음 호스트 재설정에서 카드 상태를 확인한다.
- 12월 26일과 27일의 기존 두 덤프에서 `MtkSd.sys`와 `dump_MtkSd.sys`의 PE 타임스탬프, 이미지 크기, 체크섬이 모두 0.2.15.13과 일치했다. 두 기록은 20261227b 전달 전이다. 사용자가 이후 SD 카드 손상을 보고했지만 손상 당시의 드라이버와 매체 상태, 파일 시스템 오류의 원인은 미확인이다.
- 가상 카드에 30초 쓰기 지연을 주면 0.2.15.14에서 카드가 PRG를 보고한 뒤에도 복구 절차가 전원 차단 또는 CMD0으로 이어졌다. [SD 물리 계층 규격 7.10의 4.3절](https://www.sdcard.org/cms/wp-content/themes/sdcard-org/dl.php?f=Part1_Physical_Layer_Simplified_Specification_Ver7.10.pdf#page=64)은 저장 중인 카드에 CMD0·CMD15를 보내면 데이터가 손상될 수 있다고 설명한다.
- 20261227e의 0.2.15.15는 요청 시간 초과와 카드의 쓰기 완료를 구분한다. 쓰기·지우기 후 DAT0과 CMD13 상태를 확인해 카드 초기화, 선택 해제, 전원 차단을 막는다. CMD8과 CMD7을 재시도할 때의 선행 명령도 검사한다. PRG 확인 후에는 TRAN과 READY_FOR_DATA를 새로 확인해야 한다. [가상 카드 시험](../../../../Windows/MtkSd/CardTest.c)에서 응답 유실, 절전 재시도, 감지 핀의 순간 변화, 제거·재삽입 후의 읽기와 쓰기를 확인했다. 이 시험은 실물 카드 손상에 대한 원인 판정이 아니다.
- Windows에서 GPIO 알림이 전달되는지, 삽입 뒤 SDPORT가 카드 자식을 다시 열거하는지는 실기 검증이 남았다.
- 모델: [SD][sd].

#### H3 온도 관리·냉각 ◐
- 순정: `lvts@1100B000` (DT:5431), `thermal-ntc1/2` (DT:500, 509), `mt6366_temp` (DT:518). 냉각 장치 `md-cooler`(528), `charger-cooler`(542), `backlight-cooler`(548). HAL `thermal-mediatek`.
- `NTC0` (`HANA6794`)가 온도 레지스터를 관리한다. `SOC0`은 13개 지점의 최고 온도를 사용한다. `TSKN`과 `TPA1`은 각각 보드와 LTE 전력 증폭기의 온도를 `SKN0`과 `LTPA`에 제공한다.
- `MtkThermal` 0.1.3.0부터 `HANA679C`의 `CHAN` 값 0과 1은 기존 AUXADC 채널을, 0x101~0x10D는 DT의 LVTS ID 1~13을 선택한다. `LV01`~`LV13`과 `TZ01`~`TZ13` 순서는 CPU little 1~4, CPU big 1~4, GPU 2, GPU 1, SoC 1, SoC 2, 모뎀이다. 각 구역은 자기 센서 하나에만 온도 대기를 걸고 69°C를 넘는 동안 온도 변화 1°C당 4%포인트씩 8코어의 상한을 조절한다.
- 0.1.4.0은 MT6366의 PMU·VCORE·VPROC·VGPU를 `PT00`~`PT03`과 `TP00`~`TP03`에 연결한다. `CHAN` 0x200~0x203을 사용한다. 펌웨어 PRM의 배터리 측정과 같은 잠금으로 보정용 셀과 ADC를 읽는다. 측정 실패 시 가상의 온도를 반환하지 않는다. `Tests/test-mt6366-temperature.py`의 인수는 순서대로 pmic_temp.ko, mt635x-auxadc.ko, 병합 DTB다.
- 0.1.6.0은 부팅 또는 절전 복귀에서 LVTS의 네 뱅크가 비어 있을 때 순정 MT6789 방식으로 초기화한다. 공장 eFuse와 실측 RCK로 13개 지점을 보정하고 하드웨어 재시작 임계값 113.5°C를 설정한다. 이미 작동 중인 센서의 설정과 보호를 보존한다.
- 0.1.5.0은 `/thermal-zones/consys`를 `CNTS`와 `TCNS`로 연결한다. `MtkBtif` 1.0.9.0과 활성 공유 무선 세션이 필요하다. 무선 장치를 깨우거나 별도로 전원을 켜지는 않는다.
- 순정 `imgsensor_isp6s.ko`의 카메라 기능 3063은 7개 구현 중 5개에서 측정 없이 끝나고 2개에서 20°C로 고정된다. 카메라 3개 열 구역은 실제 온도를 얻을 경로가 확인될 때까지 Windows에 등록하지 않는다. `Tests/test-stock-radio-thermal.py`로 두 순정 모듈과 DT를 대조한다.
- 새 ACPI 적용 전에 0.1.6.0 드라이버를 설치한다. 이번 ACPI는 NTC0의 LVTS 레지스터를 읽기·쓰기 자원으로 선언한다. Windows 실기에서 열 구역 열거, 냉간·절전 복귀 온도 응답, 보호 동작을 확인해야 한다.
- `SOC0`은 칩 13곳의 최고 온도가 85°C에 도달하면 최저 동작점을 강제한다. 85°C에 처음 도달할 때도 제한이 걸리도록 0.1 K 단위의 대기 경계를 3580에 둔다. 3582에서 0.2°C 차이에 응답한다. 위험 온도는 113.5°C로 유지한다.
- `SKN0`은 61°C부터 보드 온도 1°C당 10%포인트씩 CPU와 GPU0의 백라이트 상한을 조절한다. 68°C 최대 절전 요청 및 85°C 긴급 종료는 유지한다. 실제 화면 밝기 제한은 실기 확인이 남아 있다.
- LTPA는 DT ltepa_ntc의 113500 m°C 수동 냉각 임계값을 사용한다. Windows에서는 MDM0을 연결해 MtkMdm 0.1.5.4가 일반 데이터 처리량 제한 1~7단계를 요청한다. 통신 서비스가 제한되는 순정 8·9단계는 사용하지 않는다. 실제 모뎀 응답과 온도 변화는 실기 확인이 필요하다.
- 모델: [Windows 열 관리][thermal].
- 담당: woa/power.

#### H4 CPU 주파수 조절 ◐
- 순정: `cpuhvfs@00114400` (DT:1227), `performance-controller@0011bc00` `mediatek,cpufreq-hw` (DT:1991), `mediatek_cpufreq_hw` (VB).
- ACPI: CPFM `HANA6799` (`DSDT.asl:1502`).
- MtkThermal 0.1.6.9는 LK devinfo의 보정값을 사용한다. 잘못된 LVTS 보정값으로 온도를 38.5°C 높게 읽어 최저 주파수를 계속 요청하던 문제가 있었다.
- 실기 AC 전원 12초 동안 보드 47.000~47.266°C, 칩 61.445~63.952°C였다. 8코어 96행에서 파킹은 0회, CPFM 선택값은 A55 2000 MHz, A76 2200 MHz였다. 두 A76의 평균 사용률은 각각 54.2%, 55.6%여서 유휴 전환은 별도 확인이 필요하다.
- 20261227e의 MtkCpu 0.1.5.12는 0.1.5.11의 실행 코드를 유지하고 INF에서 균형 조정과 절전 계획의 A55 최소 성능 기본값을 조정한다. 해당 세트의 Windows 소스에서 다시 만든 실행 코드와 설치 설정을 대조했다. 별도 진행 중인 깊은 유휴 상태 실험은 포함하지 않는다.
- 모델: [PEP][pep].
- 담당: woa/power (측정 확인).

#### H5 CPU 유휴 상태 ◐
- 순정: `idle-states` `cpuoff_l/b`, `clusteroff_l/b`, `mcusysoff`, `system_mem/pll/bus`, `s2idle` (DT:183-263), `mtk_lpm` (DT:7547).
- ACPI: `_LPI`에 WFI만 있다(`DSDT.asl:1516`). 항상 켜진 깨우기 타이머가 GTDT에 없어 코어 끄기 상태를 내면 버그체크가 난다. GTDT에 플랫폼 타이머가 없다(Silicium-ACPI `Silicon/MediaTek/MT6789/GTDT.aslc`).
- 빠진 것: 항상 켜진 타이머, 코어·클러스터 끄기 `_LPI`.
- 모델: [PEP][pep], [Modern Standby][standby].
- 규모: M.
- 담당: woa/power.

#### H6 절전·대기 ○
- 순정: `s2idle` (DT:263), `sleep@10006000` (DT:3163), 순정 패키지의 SPM 펌웨어 `Firmware/spmfw.img`, `mtk_lpm` (DT:7547).
- ACPI: SPM0 `HANA679A` (`DSDT.asl:290`). FADT는 `HW_REDUCED_ACPI`뿐이고 저전력 S0 유휴를 알리지 않는다(Silicium-ACPI `Silicon/MediaTek/MT6789/FADT.aslc:17-18`).
- Windows: W `MtkSpm` 0.1.0.0 실행(전원 영역 소유자). 대기 진입·복귀 경로가 없다.
- 빠진 것: Modern Standby 선언, SoC 저전력 상태 진입, 장치별 D3 복귀.
- 모델: [Modern Standby][standby], [PEP][pep].
- 규모·의존: XL. H5, H7, A5.
- 담당: woa/power.

#### H7 깨우기 원인 ◐
- 순정: 전원 키 `wakeup-source` (DT:3441), 덮개 `wakeup-source` (DT:7276), RTC 알람, 충전기, 모뎀·Wi-Fi.
- ACPI: GPO0의 `_AEI`는 보드 준비 상태에 따라 덮개 GPIO0과 충전기 GPIO12를 깨우기 자원으로 제공한다.
- `MtkGpio` 0.1.7.6은 해당 자원 중 Windows가 마스킹을 해제한 입력을 절전 전환에 유지한다. 복귀 시 대기 중인 에지를 지우지 않고 실행 중의 원래 마스크를 복원한다. ARM64 모의시험에서 두 입력과 마스킹된 입력을 확인했다.
- `MtkPmicWake`는 물리 EINT137에 연결된 논리 GPIO188의 공유 입력을 받아 RTC와 전원 키 이벤트를 전달한다. 실기 전원 전환과 무선 깨우기 확인이 남아 있다.
- 규모·의존: M. H6.
- 담당: woa/power.

#### H8 RTC 시계 ◐
- 순정: `mt6358rtc` (DT:3928), `rtc_mt6397` (VB, K `drivers/rtc/rtc-mt6397.c`).
- Windows: RTC0의 `_GRT`·`_SRT`가 UEFI 시간 서비스와 같은 MT6366 RTC를 사용한다. QEMU에서 부팅 서비스 종료 뒤 PRM으로 쓴 시각을 UEFI에서도 읽었다. 실기 Windows에서 시간 유지·동기화 확인이 남았다.
- 담당: woa/power (확인).

#### H9 RTC 알람·예약 켜짐 ◐
- 순정: `rtc_mt6397`로 PMIC 비교기와 예약 켜짐 시각을 설정한다. 알람은 PMIC SCK 도메인과 EINT137을 통해 전달된다.
- UEFI: 순정과 같은 레지스터로 알람을 설정하고 두 시각 기록을 읽어 확인한다. QEMU에서 부팅 서비스 종료 뒤 시각 설정·조회·해제를 확인했다. 실기 예약 켜짐 확인이 남았다.
- Windows에서는 RTC0이 단일 S0 타이머를 제공한다. MtkGpio 가상 핀188과 PWK0가 PMIC RTC 원인을 전달한다. 시각 변경 때 남은 시간을 보존하며, 실제 Windows 예약 깨우기는 기기에서 확인해야 한다.
- 모델: [ACPI 시간·알람 장치][acpidev].
- 규모: M.
- 담당: woa/power.

#### H10 하드웨어 워치독 ○
- 순정: `watchdog@10007000` (DT:3169), `reboot-mode` (DT:3174), `mtk_wdt` (VB, K `mindone/modules/mtk_wdt`).
- Windows: WDAT에 TOPRGU의 순정 키·카운트·재시작 명령을 적었고 레지스터 모의 모델에서 대조했지만, Windows는 이 워치독을 고르지 않는다. ntoskrnl 26100.9457의 선택 함수(RVA 0x476e28)는 주기가 30초 미만인 워치독을 버리고, 300초 미만이면 WDAT 워치독에는 없는 플래그를 요구한다. TOPRGU는 31초까지만 센다. SEC가 워치독을 멈춘 상태로 Windows에 넘긴다.
- 재시작 원인: ResetReasonDxe가 LK의 부팅 원인과 TOPRGU `NONRST_REG`를 SMBIOS OEM 문자열로 전달한다. `(Get-CimInstance Win32_ComputerSystem).OEMStringArray`로 읽는다. 둘째 값의 비트 10:4는 보안 영역이 남긴 코드다(0 없음, 1 워치독, 4 mrdump, 9 TF-A, 0xB GenieZone).
- 모델: WDAT 표(Microsoft 하드웨어 감시 타이머 규격. Learn 문서는 없다).
- 규모: S~M.
- 담당: woa/power.

#### H11 진동 —
- 순정 소프트웨어 경로(`regulator-vibrator` DT:2058, `ldo-vibr` DT:3555, 진동 HAL)는 켜져 있지만 이 기기에는 진동기가 없다. 5절 참고.

#### H12 충전·알림 LED —
- 순정 소프트웨어 경로(`odm/gpio-leds` DT:7248, 밝기 HAL의 배터리·알림 경로)는 켜져 있지만 이 기기에는 LED가 없다. 5절 참고.

#### H13 GPU 가속 (별도)
- 순정: `mali@13000000` `arm,mali-valhall` (DT:5521), Vulkan 1.3·OpenGL ES AEP 기능 선언.
- 실기 GPU0 `HANA678E`에서 104의 ARM64·x64·x86 사용자 모드 DLL이 각각 적재됐다. 세 아키텍처 모두 DirectDraw 7 Blt, D3D9 HAL, Direct2D에서 32×32 화면 밖 표면의 픽셀 불일치가 없었다.
- Windows `da766fe`의 `T70GraphicsCheck`를 104가 설치된 태블릿의 잠금 해제된 로컬 데스크톱에서 실행했다. ARM64 29/29, x64 29/29, x86 31/31로 세 로그 모두 `UnconfirmedMask=0`이었다. 4배 다중 샘플링, YUY2 → RGB, D3D9Ex와 D3D11 간 양방향 표면 공유, D3D9Ex 창 플립이 포함된다. 105·106에서의 결과는 별도로 확인해야 한다.
- 펌웨어 `FwGpuSegment=2048`, 드라이버 `SegmentMb=2048`, DXGI 공유 2048 MiB, 전용 0 MiB였다. 필요할 때 할당되는 공유 메모리다. 이 검사는 영상 디코더나 모든 그리기 호출의 하드웨어 실행을 입증하지 않는다.

#### H14 하드웨어 영상 디코딩 ◐
- 순정: `vdec@16000000` (DT:6978), `vcu@16000000` (6958), `vdec-fmt@16080000` (6689), `mtk-vcodec-dec` (VD:80). 코덱: H.264 (V `etc/media_codecs_c2.xml:138`), HEVC (171), VP9 (224), VP8 (210), MPEG-2 (256), MPEG-4 (117), H.263 (131), HEIF (203).
- ACPI VCU0 `HANA67C8`에 VDEC·VENC·공유 자원을 기재했다. 커널 패키지 mtkvcu가 이 ID에 바인딩된다.
- 펌웨어가 순정 DT의 DVFSRC를 초기화해 활성 OPP를 확인하면 SPM0의 _CRS가 해당 페이지를 제공한다. MtkSpm 0.1.2.3은 코덱 전원 임대 중 순정 550·600·650·725mV 단계 중 요청을 충족하는 단계를 선택하고 하드웨어 적용을 확인한다. 전환 실패나 임대 반환 시 이전 요청을 복원한다.
- 담당: GPU 세션. D3D11 영상 디코딩과 실제 프레임 제출·완료 처리가 남아 있다.
- 모델: [D3D11 영상 디코더 DDI][d3d11vd].
- 규모·의존: XL. GPU0 ACPI 자원.

#### H15 하드웨어 영상 인코딩 ◐
- 순정: `venc@17000000` (DT:7013), `mtk-vcodec-enc` (VD:81), H.264 (`media_codecs_c2.xml:401`), HEVC (428).
- ACPI VCU0에 VENC 자원을 연결하고 SPM0에서 코덱의 Vcore 요청을 처리한다.
- 담당: GPU 세션. 하드웨어 인코더 MFT와 실제 프레임 처리가 남아 있다.
- 모델: [하드웨어 MFT][mft].
- 규모·의존: L. H14와 같은 VCU 기반.

#### H16 보호 콘텐츠 재생 ◐
- 순정: `drm_wv` (DT:7458), `mtee_svp`·`SecureVideoPath` (DT:7464), `ro.vendor.mtk_sec_video_path_support=1` (`build.prop:156`), 보안 디코더 `c2.mtk.*.decoder.secure`, TEE `tkcore` (DT:4393).
- Windows 11 ARM64, Edge 159, 그래픽 104의 공개 시험 영상 결과다. Widevine의 H.264 1920×818 영상은 6.125초 동안 148프레임을 표시했고 드롭은 없었다. 표시 폭은 1921픽셀로 보고됐다. AAC는 지원 여부만 조회했고 Netflix 계정·콘텐츠는 사용하지 않았다.
- Microsoft PlayReady CENC와 CBCS는 모두 라이선스 상태 `usable`, 버퍼 8초 이상이었지만 디코딩된 프레임은 0개였다. 재생 시각에 `maliumd.dll` 페이지 해시가 없다는 Code Integrity 3002가 29회 기록됐다.
- 105 시험 서명본은 11개 PE 파일의 SHA-256 페이지 해시를 포함한다. 105의 실기 재생 여부와 3002 해소 여부는 설치 후 `Diagnostics\Test-T70Media.cmd`로 각각 확인해야 한다. 시험 서명은 보호 미디어 경로 인증을 보장하지 않는다.
- 20261227e의 그래픽 107에서도 maliwddm·mtkvcu 패키지의 PE 11개에서 SHA-256 페이지 해시를 확인했다. 이 파일 검사로 107의 실제 콘텐츠 재생 여부를 판정할 수 없다.
- 하드웨어 PlayReady는 `NotSupported`였다. SL3000에는 [Windows용 하드웨어 DRM 구현](https://learn.microsoft.com/en-us/windows/uwp/audio-video-camera/hardware-drm)이 필요하다. [PlayReady 보안 등급][playready].

#### H17 하드웨어 키 저장소·TPM ◐
- 순정: KeyMint 4.0·Gatekeeper·SecureClock (V `etc/vintf/manifest/android.hardware.security.keymint@4.0-service.trustkernel.xml` 등), `android.hardware.hardware_keystore` 400, `tkcore`.
- Windows의 `MSFT0101`과 `HANA67C0`이 시작됐다. `IsReadyInformation`에서 `IsReady=True`, `Information=0x40000`을 확인했다. 제조사 EK 인증서는 없다. TBS 제조사 조회가 성공했고 SD 저장 순번과 RAM 순번은 모두 461이었다.
- [소프트웨어 TPM](emulated-tpm.md)은 SD ESP의 평문 NV 파일을 사용한다. TrustKernel과 Android 보안 저장소를 변경하지 않는다. TPM 준비 여부와 보호 영상의 하드웨어 신뢰 경로는 별개다.
- [TPM][tpm].

## 4. 기반 장치

사용자 기능 아래에 있는 버스·전원 장치다. 위 기능의 의존 관계를 읽을 때 쓴다.

| 기반 | ACPI | Windows 드라이버 | 기기 상태 | 이 위의 기능 |
|---|---|---|---|---|
| I²C | I2T0·I2T1·I2C6 `HANA6789` (`DSDT.asl:1307`, `1464`, `1343`) | MtkI2c 0.1.4.1 | 실행 | A7, D1, G6, G7 |
| 후속 I²C 소스 | I2C2·4·8(카메라), I2C5(화면 브리지) | MtkI2c 0.1.4.4 | 버스 모의 시험 통과. 보조 센서·EEPROM·IT6151 실물 확인 필요. RT5133은 GPIO15 충돌 | C, A1 |
| GPIO·EINT | GPO0 `HANA678A` (`DSDT.asl:1189`) | MtkGpio 0.1.5.0 | 실행 | A11, G6, D3, C5 |
| SoC 전원 | SPM0 `HANA679A` | MtkSpm 0.1.0.0 | 실행 | E, H6, GPU |
| PMIC 중개 | 펌웨어 PRM | 펌웨어 | — | A9, G5, GPU |
| 연결 칩(CONN) | WCN0 `HANA6796` | MtkConn 0.1.5.1 | Code 37 (woa/conn-fix) | E1–E6, D5 |
| BTIF | BTI0 `HANA6795` | MtkBtif 1.0.3.1 | 열거 안 됨 | E4, D5 |
| SCP 센서 허브 | SNS0 `HANA67A0` | MtkSensors 0.2.4.7 후보 | 센서 데이터·가속도 배치·S0 깨우기 모의 시험 통과 | B |
| 모뎀 | DPM0·CCF0 | 없음 | 드라이버 없음 | F |
| AFE | AFE0 `HANA6793` | MtkAudio 0.3.0.5 | 실행 | D1–D4 |

최초 조사 빌드의 ACPI에는 CPU 8개를 빼고 25개 장치가 있었다. 당시 ACPI 장치가 빠진 순정 기능: SCP, 카메라 경로 전체, 영상 코덱(VDEC·VENC·VCU, GPU0 가지에 넣을 예정)과 JPEG, HUSB311·SC8989x 전용 장치(USB0·ACAD 자원에만 있음), accdet, 플래시, RTC, 워치독, GNSS 자식, FM.

## 5. 순정에도 사용자 기능이 없는 것

"없다"고 적기 전에 스위치(속성·HAL·DT 값·모듈)를 함께 봤다. 스위치가 켜져 있는데 쓰임을 못 찾은 것은 "확인 필요"로 둔다.

| 기능 | 순정 근거 | 판정 |
|---|---|---|
| 지문 | `fingerprint` 노드(DT:4626)에 호환 문자열만 있고 자원이 없다. VINTF에 생체 HAL이 없고 기능 선언도 없다 | 해당 없음 |
| 얼굴 인식 하드웨어 | 생체 얼굴 HAL이 없고 IR 카메라 후보도 없다 | 해당 없음 |
| NFC | NFC HAL·기능 선언·컨트롤러 노드가 없다. 클록 버퍼 `XO-NFC`(DT:3881)와 공장 스크립트의 import(V `etc/init/hw/factory_init.rc:24-25`)만 있고, 가져오는 `init.stnfc.rc`는 vendor에 없다 | 해당 없음 |
| 적외선 송신 | 유효 DT에 `irtx_pwm` 노드가 있고 순정 이미지에 `mtk_irtx_pwm.ko`가 있다. 순정 모듈 로드 목록과 `android.hardware.ir` HAL·`consumerir` 선언에는 없다 | 모듈이 사용하는 속성과 DT의 PWM 설정 이름이 다르다. 송신 LED 실장과 PWM 핀 연결 확인이 남았다 |
| 기압·SAR·심박 | 기능 선언이 없고 SCP에 해당 부품 드라이버가 없다 | 해당 없음 |
| 외부 화면(DP 대체 모드·HDMI) | `husb311` `attempt_enter_dp_mode`·`displayport`(DT:5027, 5040)는 공용 TCPC 설정이다. SoC DT에 DSI0 말고 DP·HDMI 송신기가 없다 | 해당 없음 |
| USB 3 | `usb-phy` `mediatek,fpga-u3phy`가 꺼져 있다(DT:7425). 컨트롤러는 `mt6789-usb20` | 해당 없음 |
| eSIM | eUICC 기능 선언이 없다 | 해당 없음 |
| NPU(APU) | `ro.vendor.mtk_nn.option`은 있지만 NN HAL과 APU 노드가 없다 | 해당 없음 |
| 수화부 | 오디오 정책에 `Earpiece`가 있다(공용 틀). DT의 스피커 앰프는 `aw882xx` 둘뿐이다 | 실장 확인 필요 |
| 초음파 근접 | `snd-scp-ultra`(DT:7509)와 `mtk-scp-ultra.ko`(VD:67)가 켜져 있다. 근접은 `stk3x1x`가 맡는다 | 쓰임 확인 필요 |
| SPI 터치·TD4330 패널 | `spi0_ts@0` focaltech(DT:4555), `panel2@0` `truly,td4330,cmd`(DT:6334). 순정 `vendor_dlkm`에 해당 모듈이 없다 | 다른 부품 후보. 해당 없음 |
| LM3643 플래시 칩 | `lm3643@63`(DT:4915). 순정 `vendor_dlkm`에 모듈이 없다 | 순정이 구동하지 않는 다른 부품 후보. 플래시 기능은 CP2155로 있다(C5, woa/camera) |
| 진동 | `regulator-vibrator`(DT:2058), `ldo-vibr`(DT:3555), 진동 HAL이 켜져 있다 | 이 기기에는 진동기가 없다. 해당 없음 |
| 충전·알림 LED | `odm/gpio-leds` GPIO45·44·42(DT:7248), 밝기 HAL의 배터리·알림 경로가 켜져 있다 | 이 기기에는 LED가 없다. 해당 없음 |

진동(H11)과 LED(H12)는 순정 소프트웨어 경로가 켜져 있지만 부품이 없다. 2절 표에는 ID만 남겼다.

### 유효 DT의 비활성 노드

순정 `effective.dtb`(SHA-256 `a3dd45e28ee284f1995374091eca9634f68c88dfddc5ecd27a37cdcc877dd391`)에서 `status = "disabled"`가 설정된 노드는 8개다.

| 노드 | Windows에서의 처리 또는 남은 확인 |
|---|---|
| `/soc/i2c@11017000/rt5133@18` | 카메라 전원 후보. 활성화 핀 GPIO15가 선택된 패널 전원과 겹친다. V01의 실장·핀 소유권·전압 확인이 필요하다. |
| `/soc/usb-phy` | FPGA용 PHY 정의. 실기 USB 2.0은 `/soc/usb0@11200000`의 PHY 연결을 사용한다. |
| `/scp_audio_mbox@107ff000` | SCP 스피커 처리용 bank 4. 순정 V1.08 SCP SRAM의 초기화 테이블 `0x79488`에는 bank 0–3만 있다. Windows의 재생·녹음은 AFE0을 사용한다. |
| `/snd_scp_audio` | 처리 씬 26은 bank 4의 오디오 메시지와 bank 2의 재생 소비 알림 IPI 42에 의존한다. 순정 V1.08 SCP의 송신 테이블 `0x79558`에는 IPI 42가 없다. 이 경로에는 두 통신 채널을 포함하는 보드용 SCP 이미지가 필요하다. |
| `/pe` | MediaTek Pump Express 충전 정책. 현재 USB-C 충전은 HUSB311과 SC8989x의 USB PD·기본 입력 경로를 사용한다. |
| `/pe2` | Pump Express 2 충전 정책. 위와 같은 충전기에서 별개의 전압 협상 방식이다. |
| `/pe45` | Pump Express 4.5 충전 정책. 이 보드의 순정 USB PD 정책은 `/pdc`에 있다. |
| `/nebula-log` | Android Nebula 진단 로그 채널. Windows로 옮기는 장치 기능 범위 밖이다. |

## 6. 빠진 것과 작업 묶음

### 6.1 담당이 정해진 묶음

| 묶음 | 맡은 항목 |
|---|---|
| GPU 세션 (maliwddm) | A1 디스플레이 드라이버(GPU0에서 MtkDisplay 대체), A2 밝기(`disp_pwm0`, 백라이트 냉각용 밝기 상한 항목 포함), A4 감마·3×4 색 행렬, A5 대기·덮개 화면 끄기(패널 GPIO는 GPU0 `_CRS`), A6 화면 쪽 경로 회전, H14 영상 디코딩(D3D11 영상 디코딩 DDI), H15 영상 인코딩(하드웨어 인코더 MFT), H13 GPU 가속 |
| woa/pen | A8 펜, A13 커버 터치패드 확인 |
| woa/power | H3 냉각 장치, H4 주파수 확인, H5 깊은 유휴, H6 Modern Standby, H7 깨우기, H8 RTC 확인, H9 RTC 알람, H10 워치독 |
| woa/tpm | H17 펌웨어 TPM 2.0 흉내(TPM2 표·`MSFT0101`, 측정 부팅, 꺼져도 남는 NV) |
| woa/mic | D2 |
| woa/buttons | A9, A10 |
| woa/usb-fix | G1, G2, A12(전송 경로), USB 이더넷 |
| woa/conn-fix | MtkConn Code 37 (E1–E6, D5의 바탕) |
| woa/audio-diag | D1 재생 보정 |
| woa/input-fix | A7, A11 |
| woa/sensors | B1–B8, A6의 센서 쪽, B4의 조도 쪽 |
| woa/camera | C1–C6 (C5 플래시 포함) |
| woa/wwan | F1–F4 (F4 음성 통화·VoLTE 포함) |
| woa/radios | E1–E6, D5 |

### 6.2 다음 묶음

아직 담당이 없는 항목이다.

| 항목 | 순정 근거 | 모델 | 규모 | 의존 |
|---|---|---|---|---|
| G3 USB 장치 모드 | 가젯 HAL, `init.mt6789.usb.rc:19-26`, VD:28 | [UFX][ufx], [URS][urs] | L | G4 |
| G4 Type-C 역할 전환·PD 협상 | DT:4990–5040 | [UcmTcpciCx][ucmtcpci], [UcmCx][ucm] | L | I2C6, woa/usb-fix와 경계 조율 |
| G7 충전 제어·온도 보호 | DT:7889, 542 | [UcmCx][ucm], [배터리][battery] | L | G4, H3 |
| G8 고속 충전(PD 9 V) | DT:5004, 7780, 7835 | [UcmTcpciCx][ucmtcpci] | M | G4, G7 |
| G5 배터리 잔량 정확도 | DT:3952, `fuelgauged` | [배터리][battery] | M | — |
| D3 USB-C 아날로그 헤드셋 | DT:3338, VD:54 | [잭 설명][jack], [ACX][acx] | M | woa/mic, G4 |
| D4 USB 오디오 클래스 | 오디오 정책 203·205 | [UCX][ucx], [USB Audio 2.0][usbaudio] | L | 등시 전송·DMA(woa/usb-fix) |
| D6 음성 호출 깨우기 | VD:123, SCP `vow` | [음성 활성화][vow] | L | SCP 소유자(woa/sensors), woa/mic |
| H1 UFS 전원 필터 설치, H2 카드 꽂음 감지 | 각 항목 | — | S | — |

### 6.3 제외 (사용자 결정)

| 항목 | 까닭 | 대신 |
|---|---|---|
| H16 하드웨어 보호 콘텐츠(SL3000) | TEE 기반 구현이 필요하고, TEE는 고치지 않는다 | 서비스가 허용하는 Widevine 재생만 실기 확인 |

## 7. 근거 다시 만들기

빌더에서 아래처럼 뽑았다. 결과물은 지운다.

```sh
dtc -I dtb -O dts -o effective.dts ~/teclast-t70pro/analysis/stock-fdt/effective.dtb
fsck.erofs --extract=vendor --no-preserve <halium>/vendor/teclast/t70pro/images/vendor.img
fsck.erofs --extract=vendor_dlkm --no-preserve <halium>/vendor/teclast/t70pro/images/vendor_dlkm.img
bsdtar -xf '<V1.08 패키지>.rar' Firmware/scp.img
strings -n 4 Firmware/scp.img | grep -E 'icm4n607|qmi8658|qmc6308|stk3x1x|vow'
grep -ho '<feature name="[^"]*"' vendor/etc/permissions/*.xml | sort -u
grep -ho '<name>[^<]*</name>' vendor/etc/vintf/manifest.xml vendor/etc/vintf/manifest/*.xml | sort -u
```

[kmdod]: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_presentdisplayonly
[brightness]: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/supporting-brightness-controls-on-integrated-display-panels
[vidpnpath]: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_updateactivevidpnpresentpath
[setpower]: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dispmprt/nc-dispmprt-dxgkddi_set_power_state
[vhf]: https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-
[touch]: https://learn.microsoft.com/en-us/windows-hardware/design/component-guidelines/touchscreen-devices
[pen]: https://learn.microsoft.com/en-us/windows-hardware/design/component-guidelines/windows-pen-designs
[ptp]: https://learn.microsoft.com/en-us/windows-hardware/design/component-guidelines/touchpad-devices
[slate]: https://learn.microsoft.com/en-us/windows-hardware/drivers/gpiobtn/laptop-slate-mode-toggling-between-states
[gpiobtn]: https://learn.microsoft.com/en-us/windows-hardware/drivers/gpiobtn/
[buttons]: https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/acpi-button-device
[acpidev]: https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/acpi-defined-devices
[sensors]: https://learn.microsoft.com/en-us/windows-hardware/drivers/sensors/
[motion]: https://learn.microsoft.com/en-us/windows-hardware/design/whitepapers/integrating-motion-and-orientation-sensors
[als]: https://learn.microsoft.com/en-us/windows-hardware/design/whitepapers/integrating-ambient-light-sensors-with-computers-running-windows-10-creators-update
[avstream]: https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/avstream-overview
[flash]: https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/ksproperty-cameracontrol-extended-flashmode
[torch]: https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/ksproperty-cameracontrol-extended-torchmode
[focus]: https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/ksproperty-cameracontrol-extended-focusmode
[acx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/acx-audio-class-extensions-overview
[jack]: https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/jack-description-property
[usbaudio]: https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/usb-2-0-audio-drivers
[hfp]: https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/bluetooth-hfp-bypass-audio-streaming
[vow]: https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/voice-activation
[fmrx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/kspropsetid-fmrxtopology
[wificx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx
[bthx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthxddi/ni-bthxddi-ioctl_bthx_query_capabilities
[gnss]: https://learn.microsoft.com/en-us/windows-hardware/drivers/gnss/
[mbbcx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/mobile-broadband-mbb-wdf-class-extension-mbbcx
[mb]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/mb-interface-overview
[mbsms]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/mb-sms-operations
[ucx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/developing-windows-drivers-for-usb-host-controllers
[teclast-t70pro]: https://www.teclast.tw/T/T70Pro
[galaxycore-sensors]: https://static.sse.com.cn/stock/disclosure/announcement/c/202010/000658_20201028_5CKU.pdf#page=160
[sc89890h]: https://cn.southchip.com/upload/file/SC89890H_Final_Datasheet_v1_0_0.pdf#page=30
[ufx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/developing-windows-drivers-for-usb-function-controllers
[urs]: https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-dual-role-driver-stack-architecture
[ucmtcpci]: https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/write-a-usb-type-c-port-controller-driver
[ucm]: https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/bring-up-a-usb-type-c-connector-on-a-windows-system
[battery]: https://learn.microsoft.com/en-us/windows-hardware/drivers/battery/
[storport]: https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/storport-miniport-drivers
[sd]: https://learn.microsoft.com/en-us/windows-hardware/drivers/sd/
[thermal]: https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/thermal-management-in-windows
[pep]: https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/using-peps-for-acpi-services
[standby]: https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/modern-standby
[mft]: https://learn.microsoft.com/en-us/windows/win32/medfound/hardware-mfts
[d3d11vd]: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d11_1ddi_createvideodecoder
[playready]: https://learn.microsoft.com/en-us/playready/overview/security-level
[tpm]: https://learn.microsoft.com/en-us/windows/security/hardware-security/tpm/trusted-platform-module-overview
