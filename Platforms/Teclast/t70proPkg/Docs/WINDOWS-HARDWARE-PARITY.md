# T70 Pro Windows 하드웨어 기능 대조표

목표: 순정 Android 펌웨어가 쓰는 하드웨어 기능을 Windows에서도 빠짐없이 쓰게 한다.
이 문서는 순정 펌웨어에서 기능을 전부 뽑아 적고, 기능마다 Windows 포트의 현재 상태와 빠진 것을 적는다.
기능 단위는 사용자가 알아차리는 단위다(카메라 하나, 센서 하나, 키 하나).

## 0. 기준과 표기

### 기준

| 대상 | 기준 |
|---|---|
| 펌웨어·드라이버 | Mu-Silicium `woa/integration` `281ed05` |
| ACPI | Silicium-ACPI `woa/integration` `379a06c`, `Platforms/Teclast/t70pro/*.asl` |
| 기기 상태 | 위 기준으로 설치한 기기의 드라이버 연결·시작 상태 |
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
| ◐ 일부 | 12 |
| ○ 안 됨 | 49 |
| ○ 중 제외(사용자 결정) | 1 |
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
| A2 | 화면 밝기 | ○ | 없음 | 없음 (MtkDisplay 안 PWM 코어만) | GPU 세션 |
| A3 | 화면 주사율 60 Hz | ● | DISP | 펌웨어 인계 화면 | — |
| A4 | 색 보정·야간 모드 | ○ | DISP | 없음 | GPU 세션 |
| A5 | 화면 끄기(대기·덮개) | ○ | DISP | 없음 | GPU 세션 |
| A6 | 자동 회전 | ○ | 없음 | 없음 | woa/sensors, GPU 세션 |
| A7 | 터치스크린 | ○ | HXT0 `HANA8313` | HimaxTouch 0.1.10.0 (설치, 고장) | woa/input-fix |
| A8 | 펜(능동 스타일러스) | ◐ | HXT0 | HimaxTouch 0.1.12.1 HID 보고서 3, 실기 미확인 | woa/pen |
| A9 | 전원 키 | ◐ | KPD0 `HANA6790`, BTN0 `PNP0C40` | MtkButtons 0.1.5.1 + msgpiowin32, 실기 확인 전 | woa/buttons |
| A10 | 음량 +/− 키 | ◐ | KPD0, BTN0 | 같음 | woa/buttons |
| A11 | 덮개(Hall) | ◐ | LID0 `PNP0C0D` | 기본 ACPI 덮개 (설치, 동작 없음) | woa/input-fix |
| A12 | 키보드 커버 키 | ◐ | USB0 | MtkUsb + 기본 HID (열거됨) | woa/usb-fix |
| A13 | 키보드 커버 터치패드 | ◐ | USB0 | 같음 | woa/pen (확인) |
| B1 | 가속도 센서 | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B2 | 자이로 | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B3 | 지자기(나침반) | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B4 | 조도·자동 밝기 | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B5 | 근접 | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B6 | 걸음 수·걸음 감지 | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B7 | 방향·회전 벡터·중력(융합) | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| B8 | 움직임·기울기 감지(깨우기 센서) | ◐ | SNS0 | MtkSensors 0.2.4.2, 실기 확인 전 | woa/sensors |
| C1 | 후면 주 카메라 | ○ | CAMS `HANA67AB`, CAM0 `HANA67A9` | MtkCameraHub 0.1.0.0 + MtkCamera 0.1.0.0 (빌드만, 미설치) | woa/camera |
| C2 | 후면 보조 카메라 | ○ | 없음 | 없음 (`cam2` 후보만, 순정 HAL 메타데이터에 없음) | woa/camera |
| C3 | 전면 카메라 | ○ | CAMS, CAM1 `HANA67AA` | C1과 같음 | woa/camera |
| C4 | 후면 자동 초점 | ◐ | CAMS | MtkCameraHub 0.1.2.0, 시작 시 탐색과 초점 재조정 | woa/camera |
| C5 | 플래시·손전등 | ○ | CAMS (GPIO154) | C1과 같음 (손전등·사진 플래시) | woa/camera |
| C6 | 카메라 하드웨어 처리(ISP·JPEG·얼굴 검출) | ○ | 없음 | 없음 (MtkCamera 소프트웨어 ISP로 대신) | woa/camera |
| D1 | 스피커 좌우 | ◐ | AFE0 `HANA6793` | MtkAudio 0.3.0.5 (설치, 재생됨) | woa/audio-diag |
| D2 | 내장 마이크 | ○ | AFE0 | MtkAudio (녹음 끝점 없음) | woa/mic |
| D3 | USB-C 아날로그 헤드셋 | ○ | 없음 | 없음 | 다음 묶음 |
| D4 | USB 디지털 오디오 | ○ | USB0 | 없음 (등시 전송 없음) | 다음 묶음 |
| D5 | Bluetooth 오디오 | ○ | WCN0, BTI0 | 없음 | woa/radios |
| D6 | 음성 호출 깨우기 | ○ | 없음 | 없음 | 다음 묶음 |
| E1 | Wi-Fi 2.4 GHz | ○ | WCN0 `HANA6796` | MtkConn 0.1.5.1 (설치, Code 37) | woa/radios, woa/conn-fix |
| E2 | Wi-Fi 5 GHz | ○ | WCN0 | 같음 | woa/radios |
| E3 | Wi-Fi Direct·핫스팟 | ○ | WCN0 | 같음 | woa/radios |
| E4 | Bluetooth | ○ | BTI0 `HANA6795` | MtkBtif 1.0.3.1 (장치 열거 안 됨) | woa/radios |
| E5 | GNSS | ○ | 없음 (WCN0 자식 예정) | MtkGnss 0.1.0.1 (자식 장치 없음) | woa/radios |
| E6 | FM 라디오 | ○ | 없음 | 없음 | woa/radios |
| F1 | LTE 데이터 | ○ | DPM0 `HANA6797`, CCF0 `HANA6798` | MtkWwan 0.1.3.0 (꾸러미에 없음, 드라이버 없음) | woa/wwan |
| F2 | SIM 2개·SIM 감지 | ○ | 없음 | 없음 | woa/wwan |
| F3 | SMS | ○ | DPM0 | 없음 | woa/wwan |
| F4 | 음성 통화·VoLTE·VoWiFi | ○ | DPM0 | 없음 | woa/wwan |
| G1 | USB-C 호스트(USB 2.0) | ◐ | USB0 `HANA678D` | MtkUsb 0.3.9.0 (설치, 실행) | woa/usb-fix |
| G2 | OTG 전원 공급 | ◐ | USB0 | MtkUsb `TypecSource` | woa/usb-fix |
| G3 | USB 장치 모드(PC 연결) | ○ | 없음 | 없음 | 다음 묶음 |
| G4 | Type-C 역할 전환·PD 협상 | ◐ | USB0 | MtkUsb | woa/power |
| G5 | 배터리 잔량·상태 | ◐ | BAT0 `HANA67AE` | MtkBattery 0.1.6.1 소스 | woa/power |
| G6 | 충전기 연결 표시 | ● | ACAD `ACPI0003` | 기본 CmBatt (설치, 실행) | — |
| G7 | 충전 제어·온도 보호 | ◐ | BAT0·SKN0 | MtkBattery 0.1.6.1 | woa/power |
| G8 | 고속 충전(PD 9 V) | ◐ | USB0·BAT0 | MtkUsb·MtkBattery | woa/power |
| G9 | 꺼진 상태 충전 화면 | ● | — | UEFI 충전 모드 (펌웨어) | — |
| H1 | 내장 UFS | ● | UFS0 `HANA678B` | MtkUfs 0.3.4.1 (설치, 실행) | — |
| H2 | microSD | ● | SDC1 `HANA6792` | MtkSd 0.2.14.1 (설치, 실행) | — |
| H3 | 온도 관리·냉각 | ◐ | NTC0 `HANA6794`, 측정 지점 `HANA679C` | MtkThermal 0.1.5.0 소스, 이전 실기 0.1.2.0 | woa/power |
| H4 | CPU 주파수 조절 | ◐ | CPFM `HANA6799` | MtkCpu 0.1.3.1 (설치, 실행) | woa/power (확인) |
| H5 | CPU 유휴 상태 | ◐ | CPU0–7 `_LPI` | 기본 (WFI만) | woa/power |
| H6 | 절전·대기 | ○ | SPM0 `HANA679A` | MtkSpm 0.1.0.0 (설치, 실행) | woa/power |
| H7 | 깨우기 원인 | ○ | GPO0 `_AEI` | 덮개·충전기 입력 선언, PMIC 공용 IRQ 처리 필요 | woa/power |
| H8 | RTC 시계 | ◐ | RTC0 (ACPI000E) | 기본 ACPI 시계와 UEFI 런타임 서비스 | woa/power (실기 확인) |
| H9 | RTC 알람·예약 켜짐 | ◐ | RTC0의 시각 기능 | UEFI 알람 설정·조회·해제, Windows 깨우기 경로 확인 필요 | woa/power |
| H10 | 하드웨어 워치독 | ○ | 없음 | 없음 | woa/power |
| H11 | 진동 | — | 없음 | 없음 | 해당 없음(부품 없음, 5절) |
| H12 | 충전·알림 LED | — | 없음 | 없음 | 해당 없음(부품 없음, 5절) |
| H13 | GPU 가속 | (별도) | MFG0 `HANA678F`, GPU0 `HANA678E` | MtkMali* (GPU 세션) | GPU 세션 |
| H14 | 하드웨어 영상 디코딩 | ○ | 없음 (GPU0 가지에 넣을 예정) | 없음 | GPU 세션 |
| H15 | 하드웨어 영상 인코딩 | ○ | 없음 (GPU0 가지에 넣을 예정) | 없음 | GPU 세션 |
| H16 | 보호 콘텐츠 재생 | ○ | 없음 | 없음 | 제외(사용자 결정) |
| H17 | 하드웨어 키 저장소·TPM | ○ | 없음 (TPM2 표·`MSFT0101` 예정) | 없음 | woa/tpm |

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

#### A2 화면 밝기 ○
- 순정: `mtk-leds/backlight` PWM `lcd-backlight`, 단계 255, 하드웨어 2047 (DT:2036). `disp_pwm0@1100e000` (DT:6099). `leds_mtk_pwm`·`rt4831a_drv` (VB). 밝기 HAL `lights-mtk-default` (V `etc/vintf/manifest/lights-mtk-default.xml`).
- ACPI: DISP에 PWM 자원이 없다.
- Windows: W `MtkDisplay/BacklightPwm.c`에 읽기·쓰기 코어만 있다. DOD 밝기 인터페이스에 연결되지 않았다(W `MtkDisplay/README.md:50`).
- 빠진 것: 밝기 인터페이스, GPU0 `_CRS`의 `disp_pwm0` MMIO, 순정 0–255→0–2047 대응, 백라이트 냉각(H3)이 쓰는 밝기 상한 항목.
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

#### A5 화면 끄기(대기·덮개) ○
- 순정: `panel1@0`의 `edp_en`·`bl_power`·`avdd`·`avee`·`vdd12/18/33` GPIO (DT:6350). 대기 때 패널 전원을 끈다.
- Windows: 펌웨어 인계 화면은 끌 수 없다. 대기·덮개 닫힘에서도 패널과 백라이트가 켜져 있다.
- 담당: GPU 세션. 패널 GPIO는 GPU0 `_CRS`로 받는다.
- 모델: [디스플레이 전원 상태][setpower].
- 규모·의존: M. A1, A2, GPO0, H6.

#### A6 자동 회전 ○
- 순정: 가속도 센서(B1)와 SCP 가상 센서 `dev_ori` (SCP 문자열 `%s.dev_ori`).
- Windows: 없음.
- 빠진 것: 가속도 센서(B1), 화면 드라이버의 경로 회전(A1), 센서 장착 방향.
- 담당: 센서 쪽은 woa/sensors, 화면 쪽 경로 회전은 GPU 세션.
- 모델: [동작·방향 센서 통합][motion], [경로 회전][vidpnpath].
- 규모·의존: S (B1·A1 뒤).

#### A7 터치스크린 ○
- 순정: `i2c@11e00000/himax_ts@48` `himax,hxcommon` (DT:4664), IRQ GPIO9, 리셋 GPIO152. `hxchipset_i2c.ko` (VD:104), `Himax_firmware.bin` (V `firmware/`). 다중 터치 기능 선언 (V `etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.prebuilt.xml`).
- ACPI: HXT0 `HANA8313` (`DSDT.asl:1132`), I2T0 위.
- Windows: W `HimaxTouch` 0.1.10.0 (VHF), 설치됨, 입력 없음.
- 모델: [VHF][vhf], [터치스크린][touch].
- 담당: woa/input-fix.

#### A8 펜(능동 스타일러스) ◐
- 순정: `ro.vendor.mtk_support_stylus=1` (V `build.prop:507`). 순정 `hxchipset_i2c.ko`에 펜 경로(근접·접촉·압력·기울기·옆 버튼, 따로 등록하는 `himax-stylus` 입력 장치)가 있다. 이 경로는 DT의 `himax,stylus-func` 값이 0이 아닐 때만 켜진다. 순정 DT 노드에는 이 값이 없다. 곧 순정 기본값에서는 스위치가 꺼져 있다. 패널의 펜 하드웨어와 펜 규격은 아직 확인되지 않았다(W `HimaxTouch/PEN-HANDOFF.md`).
- Windows의 `HimaxTouch` 0.1.12.1은 DT 선택 속성과 무관하게 68바이트 전체를 읽고 펜 접촉·근접·압력·기울기·측면 버튼·ID를 HID 보고서 3으로 전달한다. UEFI도 전체 체크섬을 검사하고 펜 접촉을 절대 포인터로 전달한다. 근접 상태에서는 누름을 해제한다.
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
- ACPI: LID0 `PNP0C0D` (`DSDT.asl:1288`), GPO0 `_AEI` GPIO0 `ExclusiveAndWake` (`DSDT.asl:1243`, `1251`).
- Windows: 기본 ACPI 덮개 드라이버 실행. 덮개 동작이 아직 없다.
- 빠진 것: GPIO0 사건→`Notify(LID0)`→덮개 닫힘 동작, 덮개로 깨우기. 화면 끄기는 A5.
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
- ACPI 장치 SNS0(HANA67A0)는 SCP 인계가 확인될 때 표시된다. MtkSensors 0.2.4.2은 순정 HAL의 29개 유형을 지원하며 현재 SCP 목록에서 확인한 센서만 생성한다. 실제 인식 여부는 MtkSensorsDiag와 Windows 장치 기록에서 확인해야 한다.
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
| B8 | 움직임·기울기 감지 | SCP `motion`, `tilt_detector`, `wakeup` | D0 이벤트 확인 및 절전 해제 경로 검증(H7) |

추가 후보는 기압·힌지 각도·글랜스·집어 들기·정지·움직임·RGBW·자이로 온도·SAR이다. 순정 HAL 기록과 센서 허브의 실시간 목록을 구분한다. 덮개 홀 센서는 힌지 각도와 별개다.

### C. 카메라

공통 근거:
- `kd-camera-hw1` (DT:1556)의 후보: `cam0` `ov13855`·`ov13b10main`, `cam1` `ov08d10`·`ov8856`, `cam2` `gc6153`·`gc030a`.
- 튜닝 라이브러리 (V `lib64/*_mipi_raw_tuning.so`): `ov13855`, `ov13b10main`, `ov08d10`, `ov8856`, `gc6153`, `gc030a`, `gc05a2f`.
- 모듈: `imgsensor_isp6s`(VD:126), `camera_isp`(130), `mainaf`(107), `subaf`(110), `flashlights-cp2155`(106), `camera_fdvt_isp51`(155), `mtk_jpeg`(76). HAL `camera.provider` (V `etc/vintf/manifest/manifest_cameraprovider.xml`).
- 기능 선언 (V `etc/permissions/android.hardware.camera.xml`): `camera.autofocus`, `camera.flash`, `camera.front`, `capability.raw`, `manual_sensor`.
- ACPI: `Camera.asl`(T70CAM 표). I²C4 `0x11eb1000`(전면)·I²C8 `0x11eb2000`(후면), CAMS `HANA67AB`(카메라 블록·CAMSV2 인터럽트·센서 주소·전원·리셋·플래시 GPIO·MCLK 핀), CAM0 `HANA67A9`·CAM1 `HANA67AA`(각자 `_PLD`). `0x11eb0000`(`cam2`), ISP, JPEG는 없다.
- Windows: W `MtkCameraHub`(KMDF, 카메라 하드웨어 전부·원시 프레임 고리) + `MtkCamera`(AVStream, 카메라마다, 소프트웨어 ISP로 NV12·YUY2, 자동 노출·화이트 밸런스, 손전등·사진 플래시). 호스트 시험과 빌드만, 미설치. 기록 `MtkCameraHubDiag`, 해독 `Tools/decode-camera-diag.py`.
- 모델: [AVStream][avstream]. 규모: XL (ISP와 3A 튜닝이 순정 바이너리). 담당: woa/camera.

| ID | 기능 | 순정 근거 | 빠진 것 |
|---|---|---|---|
| C1 | 후면 주 카메라 | `i2c@11eb2000/camera_main@1a` (DT:5093), EEPROM `@50` (5101) | 센서 ID 확정, CSI·ISP 수신, AVStream 끝점 |
| C2 | 후면 보조 카메라 | `i2c@11eb0000/camera_main_two@10` (DT:4726), `cam2` 후보 | 같은 것, HAL이 어떻게 쓰는지 확인 |
| C3 | 전면 카메라 | `i2c@11eb1000/camera_sub@1a` (DT:4761), EEPROM `@51` (4769) | 같은 것 |
| C4 | 후면 자동 초점 | `camera_main_af@72` (DT:5086), `camera_af_hw_node` (DT:1639), `mainaf` | [초점 모드][focus] |
| C5 | 플래시·손전등 | `flashlights_cp2155` (DT:1519), 켜기 핀 `hwen` = GPIO154 (pinmux `0x9a00`), `flashlights-cp2155.ko` (VD:106, GPIO 방식) | GPIO154 제어, [플래시][flash]·[손전등][torch] 속성 |
| C6 | ISP·JPEG·얼굴 검출 | `camisp_legacy@1a000000`(DT:6796), `aie@1b001000`(6764), `jpgenc@17030000`(6718) | ISP 처리, JPEG 가속, 얼굴 검출 |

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

#### D3 USB-C 아날로그 헤드셋 ○
- 순정: `accdet` (DT:3338)에 `tcpc = "type_c_port0"`, `headset-mic-sw-gpio` GPIO47, `headset-lr-en-gpio` GPIO46, 3키·4키 버튼 임계값. `mt6358-accdet.ko` (VD:54). 오디오 정책 `Wired Headset`(147), `Wired Headset Mic`(217). USB-C 오디오 액세서리 방식으로 헤드셋을 받는다.
- 후속 소스 MtkUsb 0.3.14.3은 HUSB311로 오디오 액세서리와 외부 전원을 구분한다. Windows 시간 원본이 있으면 분리 대기 200ms를 실제 경과 시간으로 확인한다. D0 이탈 때 정리가 실패해도 감지 중단을 알린다.
- 순정 mt6358-accdet 모듈의 연결 처리 구간을 Tests/test-stock-accdet.py에서 실행했다. type_c_port0, GPIO46·47, PMIC AUXADC 채널 9, 보정 후 399와 400의 전환 경계를 모의 확인했다.
- MtkButtons 0.1.5.5는 보정된 표본을 받으면 음량은 본체 키와 합치고 가운데 버튼은 VHF Consumer Control 재생/일시정지로 전송한다. 모의 공급자와 VHF를 사용해 절전·분리·실패 복구를 검사했다.
- 헤드셋 측정 API는 DT 채널 9를 MT6358 ADC5로 매핑한다. PMIC 중개 규약 v8은 순정 드라이버와 같은 MT6366 eFuse 115번 워드의 보정값 자동 읽기를 지원한다. 변환 중 배터리·온도 측정과 동일한 게이지 잠금을 사용한다.
- Windows 쪽 스위치 GPIO 제어, 연결·버튼 감지 후 측정 API를 호출하는 코드, 헤드폰 출력·헤드셋 마이크 경로와 잭 등록은 아직 필요하다. USB 액세서리 감지만으로 오디오 장치가 생기지는 않는다.
- 모델: [잭 설명·감지][jack], PortCls/[ACX][acx].
- 규모·의존: M. D2(MT6366 입력), G4(Type-C).
- 담당: 다음 묶음.

#### D4 USB 디지털 오디오 ○
- 순정: 오디오 정책 `USB Device Out`(203), `USB Headset Out`(205)과 입력. `android.hardware.usb.host`.
- Windows: 기본 USB 오디오 드라이버는 등시 전송이 필요하다. MtkUsb에는 등시 전송이 없다(W `README.md:241`). 같은 이유로 USB 웹캠도 안 된다.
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

공통 근거: `consys@18002000` (DT:6741), `wifi@18000000` (DT:7479), V `firmware/connfem.cfg`·`firmware/WMT_SOC.cfg`, `wmt_drv.ko` (V `etc/init/init.wmt_drv.rc:2`). 연결 칩 펌웨어 `soc2_2_ram_{mcu,wifi,bt}_*`, `WIFI_RAM_CODE_soc2_2_*`. Windows 공통 바탕은 WCN0 `HANA6796` (`Connectivity.asl:12`)의 W `MtkConn` 0.1.5.1이다. 지금 Code 37이다(woa/conn-fix).

| ID | 기능 | 순정 근거 | Windows·빠진 것 | 모델 | 규모 |
|---|---|---|---|---|---|
| E1 | Wi-Fi 2.4 GHz | `wlan_drv_gen4m_6789.ko` (`etc/init/init.wlan_drv.rc:5`, `ro.vendor.wlan.gen` `build.prop:570`), `android.hardware.wifi.xml` | MtkConn 위의 WLAN 클라이언트가 없다 | [WiFiCx][wificx] | XL |
| E2 | Wi-Fi 5 GHz | WLAN 모듈 문자열 `2G_5G`, `5GBAND1`~`4`, `VHT` | E1과 같다 | [WiFiCx][wificx] | E1에 포함 |
| E3 | Wi-Fi Direct·핫스팟 | `android.hardware.wifi.direct.xml`, `hostapd` HAL, `ro.vendor.wifi.sap.interface=ap0` (`build.prop:131`) | E1 뒤 | [WiFiCx][wificx] | M |
| E4 | Bluetooth | `btif@1100c000` (DT:4567), `bt_drv_connac1x` (`etc/init/init.bt_drv.rc:3`), `android.hardware.bluetooth_le.prebuilt.xml` | BTI0 `HANA6795` (`Btif.asl:11`)·W `MtkBtif` 1.0.3.1. BTI0이 열거되지 않는다. BTHX SCO 조건 미충족 | [BTHX][bthx] | L |
| E5 | GNSS | `gps@18c00000` (DT:7966), `gps_drv_stp` (`build.prop:566`), MNL, GPS·GLONASS·BeiDou·Galileo (V `etc/gnss/agps_profiles_conf2.xml:579-581`), L5 (`MNL_Config.xml:21`) | W `MtkGnss` 0.1.0.1 UMDF는 `MTK\MT6789_GNSS` 자식을 기다리는데 MtkConn이 만들지 않는다. 수신기 공급자·위치 엔진이 없다(W `MtkGnss/ASSISTANCE-HANDOFF.md`) | [GNSS][gnss] | XL |
| E6 | FM 라디오 | `fmradio_drv_mt6631_6635.ko` (VD:102), `ro.vendor.fm.platform` (`build.prop:568`), `/dev/fm` (V `etc/init/hw/init.mt6789.rc:486-487`), `mt6631_fm_v1_*`, 오디오 정책 `FM Tuner In` (231) | 없음. Windows에 기본 FM 앱도 없어 앱이 함께 필요하다 | [FM 수신 속성][fmrx] | L |

담당: 모두 woa/radios. E1은 woa/conn-fix도 걸린다.

### F. 셀룰러

공통 근거: `dpmaif@10014000` (DT:4227), `ccifdriver@10209000` (DT:4240), `mddriver` (DT:4256), `ccci_md_all`(VD:17), `ccci_dpmaif`(19), `ccmni`(21), 순정 패키지의 모뎀 이미지 `Firmware/md1img.img`. ACPI: DPM0 `HANA6797` (`Cellular.asl:8`), CCF0 `HANA6798` (`Cellular.asl:30`). Windows: W `MtkWwan` 0.1.3.0 (NDIS 무선 WAN 미니포트, `OID_GEN_*`만 있고 `OID_WWAN_*`은 없다. LK가 모뎀을 올렸다는 인계 기록이 있을 때만 DPMAIF에 손댄다). 설치 꾸러미에 들어간 적이 없고 두 장치에 드라이버가 없다. 담당: woa/wwan. 음성 통화·VoLTE(F4)도 범위 안이다.

| ID | 기능 | 순정 근거 | 빠진 것 | 모델 | 규모 |
|---|---|---|---|---|---|
| F1 | LTE 데이터 | `android.hardware.radio.data` (V `etc/vintf/manifest.xml:25`), `ro.vendor.mtk_lte_support=1` (`build.prop:736`), `Lf/Lt/W/G` (735) | 모뎀 기동, CCCI 제어, 데이터 경로, WWAN 표준 인터페이스 | [MBBCx][mbbcx] 또는 [MB][mb] | XL |
| F2 | SIM 2개·SIM 감지 | `MD1-SIM1/SIM2-HOT-PLUG-EINT` (DT:4309, 4320), `gpio_usage_mapping` SIM 핀 (DT:4295), `ro.telephony.sim.count=2` (`build.prop:123`), `dsds` (120), `radio.sim` (manifest.xml:66), `se.omapi.uicc` | SIM 상태·PIN, 두 슬롯 선택 | [MB][mb] | F1에 포함 |
| F3 | SMS | `radio.messaging` (manifest.xml:37), `telephony.messaging` | 문자 송수신 | [MB SMS][mbsms] | M |
| F4 | 음성 통화·VoLTE·VoWiFi | `radio.voice` (manifest.xml:76), `radio.ims`, `persist.vendor.volte_support=1` (147), `ims_support` (144), `viwifi_support` (150), `init.volte_*.rc` | 모뎀 쪽 IMS·음성 경로, 통화 오디오, 통화용 드라이버 전용 인터페이스, 전화 앱. Windows 문서의 모바일 광대역은 데이터·SMS·USSD만 다룬다 | 표준 Windows 모델 없음 (드라이버 전용 인터페이스 + 전화 앱) | XL |

모뎀 송신 전력 제한(`md-cooler`, DT:528)은 H3 냉각 장치에서 다룬다.

### G. USB·충전

#### G1 USB-C 호스트(USB 2.0) ◐
- 순정: `usb0@11200000` `mediatek,mt6789-usb20` (DT:7369), `usb-phy@11f40000` (DT:7397), `musb_hdrc`(VB), `android.hardware.usb.host`. USB 3은 없다(5절).
- ACPI: USB0 `HANA678D` (`DSDT.asl:367`).
- Windows: W `MtkUsb` 0.3.9.0 실행, 커버 키보드가 열거된다.
- 빠진 것: 전송이 IRQ를 가린 PIO 폴링이다. DMA(QMU)가 없다. 등시 전송이 없다(W `README.md:241`). USB 이더넷 등은 woa/usb-fix.
- 모델: [UCX][ucx].
- 담당: woa/usb-fix.

#### G2 OTG 전원 공급 ◐
- 순정: HUSB311 공급 PDO 5 V/0.5 A (`pd-data`, DT:5004), `sc8989x@6A` 승압 (DT:4953).
- Windows: W `MtkUsb/TypecSource.c`가 커버 키보드에 전원을 준다. 다른 OTG 기기, 과전류 처리는 확인 기록이 없다.
- 담당: woa/usb-fix.

#### G3 USB 장치 모드(PC 연결) ○
- 순정: USB 가젯 HAL (V `etc/vintf/manifest/android.hardware.usb.gadget-aidl-service.mediatek.xml`), 가젯 기능 `ffs.adb`·`ffs.mtp`·`accessory.gs2`·`mtk_rndis.gs4`·`midi.gs5` (V `etc/init/hw/init.mt6789.usb.rc:19-26`), `mtk_usb_f_rndis.ko` (VD:28), 기능 선언 `android.hardware.usb.accessory`·`android.software.midi`.
- Windows: 없음.
- 빠진 것: MUSB 장치 역할, 역할 전환, Windows가 PC 쪽에 무엇을 내보일지(파일·네트워크) 결정.
- 모델: [UFX][ufx], [URS][urs].
- 규모·의존: L. G4.
- 담당: 다음 묶음.

#### G4 Type-C 역할 전환·PD 협상 ◐
- 순정: `husb311@4e` `dpm_caps` `local_dr_power`·`local_dr_data` (DT:5027), `tcpc_husb311`·`rt_pd_manager`·`tcpci_late_sync` (VB), USB HAL (V `etc/vintf/manifest/android.hardware.usb-aidl-service.mediatek.xml`).
- Windows에서는 MtkUsb가 Type-C 역할 전환과 고정 PD 협상을 처리한다. USB 데이터 장치 역할은 별도 검증이 필요하다.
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

#### G6 충전기 연결 표시 ●
- 순정: `sc8989x@6A` 상태.
- ACPI: ACAD `ACPI0003` (`DSDT.asl:1393`), I2C6 `0x6A`의 `PG_STAT`. GPIO12 알림(`DSDT.asl:1248`).
- Windows: 기본 CmBatt 실행.

#### G7 충전 제어·온도 보호 ◐
- 순정: `charger` (DT:7889), `mtk_charger_framework`·`sc8989x_charger` (VB), 충전 냉각 `charger-cooler` (DT:542). 온도별 충전 전류 제한과 완충 처리를 소프트웨어가 한다.
- Windows에서 MtkBattery 0.1.6.1은 SC89890H의 충전 전압과 전류, 온도별 제한, 과전압 중지와 상태 보고를 처리한다. SKN0의 _TZD에 BAT0를 포함해 표면 온도에 따른 Windows 수동 냉각 요청을 받는다.
- 배터리 충전 전류에만 제한을 적용한다. Windows 허용 성능 100%에서 추가 제한이 없고 0%에서는 충전을 멈춘다. 중간 값은 허용 비율과 순정 충전 냉각 단계의 상한 중 낮은 값을 사용한다. 실제 제한 전환과 전류는 실기 확인이 남아 있다.
- 모델: [UcmCx][ucm] 충전 보고 + [배터리 미니포트][battery] 충전 상태.
- 규모·의존: L. G4, H3.
- 담당: 다음 묶음.

#### G8 고속 충전(PD 9 V) ◐
- 순정: 수전 PDO 5 V/2 A·9 V/2 A (`pd-data` `0x190c8 0x2d0c8`, DT:5004), `pdc` (DT:7780), `pe5` (DT:7835) 켜짐. `pe`·`pe2`·`pe45`는 꺼짐. `ro.vendor.mtk_fast_charging_support=1` (`build.prop:755`), `mtk_pd_charging` (VB).
- MtkUsb가 고정 PD 계약을 전달하고 MtkBattery가 이를 적용한다. 5V·9V 수전 계약을 모의 시험했다. PPS와 Pump Express는 실기 호환성이 확인되지 않았다.
- 규모·의존: M. G4, G7.
- 담당: 다음 묶음.

#### G9 꺼진 상태 충전 화면 ●
- 순정: `lk-charger` (DT:7717).
- UEFI의 `Library/DeviceBootManagerLib/ChargerMode.c`가 부팅 모드 8·9를 처리한다. 외부 전원 연결과 SC89890H의 충전 단계를 구별한다. 충전 중에만 잔량 막대가 움직이고, 대기·완료 상태에서는 전압으로 추정한 잔량을 정지 화면으로 표시한다.
- 전원 버튼을 2초 누른 시점에 전압과 외부 전원을 다시 읽는다. Windows 배터리 저전압 해제 기준인 3,500mV 미만이거나 측정에 실패하면 해당 누름으로 재시작하지 않는다.
- 일반 부팅 모드 0에서는 보정된 배터리 전압이 3,450mV 미만으로 확인되면 장치 연결을 보류한다. 3,500mV 이상을 500ms 간격으로 확인하면 현재 부팅을 이어간다. 전원이 연결되지 않은 상태와 낮은 전압이 10초간 확인되면 전원을 끈다.
- 대기 중 I²C 충전 상태 확인을 유지한다. BDS가 부팅을 허용하면 USB 호스트, 포고 허브 및 USB-C 전원 공급 준비를 시작한다.
- 모의 PMIC·화면으로 충전 루프를 시험했다. 실기 표시와 실제 부팅 중 충전 전류는 별도 확인이 필요하다.

### H. 플랫폼

#### H1 내장 UFS ●
- 순정: `ufshci@11270000` (DT:5444), `ufs_mediatek_mod`·`phy_mtk_ufs` (VB).
- ACPI: UFS0 `HANA678B` (`DSDT.asl:758`).
- Windows: W `MtkUfs` 0.3.4.1 실행. 전원 필터 W `MtkUfsPower` 0.2.5.1은 설치하지 않았다. 그래서 실행 중 전원 관리가 없다.
- 모델: [Storport][storport].

#### H2 microSD ●
- 순정: `mmc@11240000` (DT:5490), 카드 감지 GPIO7, `mtk_mmc` (VB).
- ACPI: SDC1 `HANA6792` (`DSDT.asl:787`). SD 부팅이 MtkGpio에 기대지 않도록 `GpioInt`를 뺐다(`DSDT.asl:1045`).
- Windows: W `MtkSd` 0.2.14.1 실행. 지금 부팅 매체다.
- 빠진 것: 카드 꽂음·뺌 알림(부팅 매체가 UFS로 옮겨 가면 필요).
- 모델: [SD][sd].

#### H3 온도 관리·냉각 ◐
- 순정: `lvts@1100B000` (DT:5431), `thermal-ntc1/2` (DT:500, 509), `mt6366_temp` (DT:518). 냉각 장치 `md-cooler`(528), `charger-cooler`(542), `backlight-cooler`(548). HAL `thermal-mediatek`.
- `NTC0` (`HANA6794`)가 온도 레지스터를 관리한다. `SOC0`은 13개 지점의 최고 온도를 사용한다. `TSKN`과 `TPA1`은 각각 보드와 LTE 전력 증폭기의 온도를 `SKN0`과 `LTPA`에 제공한다.
- `MtkThermal` 0.1.3.0부터 `HANA679C`의 `CHAN` 값 0과 1은 기존 AUXADC 채널을, 0x101~0x10D는 DT의 LVTS ID 1~13을 선택한다. `LV01`~`LV13`과 `TZ01`~`TZ13` 순서는 CPU little 1~4, CPU big 1~4, GPU 2, GPU 1, SoC 1, SoC 2, 모뎀이다. 개별 열 구역은 측정 전용이며 기존 `SOC0`과 `SKN0`의 냉각 정책을 유지한다.
- 0.1.4.0은 MT6366의 PMU·VCORE·VPROC·VGPU를 `PT00`~`PT03`과 `TP00`~`TP03`에 연결한다. `CHAN` 0x200~0x203을 사용한다. 펌웨어 PRM의 배터리 측정과 같은 잠금으로 보정용 셀과 ADC를 읽는다. 측정 실패 시 가상의 온도를 반환하지 않는다. `Tests/test-mt6366-temperature.py`의 인수는 순서대로 pmic_temp.ko, mt635x-auxadc.ko, 병합 DTB다.
- 0.1.5.0은 `/thermal-zones/consys`를 `CNTS`와 `TCNS`로 연결한다. `MtkBtif` 1.0.9.0과 활성 공유 무선 세션이 필요하다. 무선 장치를 깨우거나 별도로 전원을 켜지는 않는다.
- 순정 `imgsensor_isp6s.ko`의 카메라 기능 3063은 7개 구현 중 5개에서 측정 없이 끝나고 2개에서 20°C로 고정된다. 카메라 3개 열 구역은 실제 온도를 얻을 경로가 확인될 때까지 Windows에 등록하지 않는다. `Tests/test-stock-radio-thermal.py`로 두 순정 모듈과 DT를 대조한다.
- 새 ACPI 적용 전에 드라이버를 갱신한다. 이전 버전은 추가 채널을 거부한다. 실제 Windows에서 열 구역 열거와 온도 응답 확인이 남아 있다.
- SKN0에 GPU0과 BAT0를 연결했다. 실제 화면 밝기와 충전 전류 제한은 실기 확인이 남아 있다.
- LTPA는 DT ltepa_ntc의 113500 m°C 수동 냉각 임계값을 사용한다. Windows에서는 MDM0을 연결해 MtkMdm 0.1.5.4가 일반 데이터 처리량 제한 1~7단계를 요청한다. 통신 서비스가 제한되는 순정 8·9단계는 사용하지 않는다. 실제 모뎀 응답과 온도 변화는 실기 확인이 필요하다.
- 모델: [Windows 열 관리][thermal].
- 담당: woa/power.

#### H4 CPU 주파수 조절 ◐
- 순정: `cpuhvfs@00114400` (DT:1227), `performance-controller@0011bc00` `mediatek,cpufreq-hw` (DT:1991), `mediatek_cpufreq_hw` (VB).
- ACPI: CPFM `HANA6799` (`DSDT.asl:1502`).
- Windows: W `MtkCpu` 0.1.3.1 실행(PEP).
- 빠진 것: 실제 주파수 전환 측정 기록, 순정 전압·지속 성능 한계 근거.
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

#### H7 깨우기 원인 ○
- 순정: 전원 키 `wakeup-source` (DT:3441), 덮개 `wakeup-source` (DT:7276), RTC 알람, 충전기, 모뎀·Wi-Fi.
- ACPI: GPO0의 `_AEI`는 보드 준비 상태에 따라 덮개 GPIO0과 충전기 GPIO12를 깨우기 자원으로 제공한다.
- PMIC 공용 IRQ는 물리 EINT137을 Windows 논리 GPIO188에 연결한다. RTC와 전원 키의 상태를 각 소유자에게 전달하는 Windows 처리 경로가 필요하다. 공유 입력은 수준·높음이므로 처리하지 못한 원인이 남을 때 인터럽트 반복을 제어해야 한다. 무선 깨우기와 실기 전원 전환 확인도 남았다.
- 규모·의존: M. H6.
- 담당: woa/power.

#### H8 RTC 시계 ◐
- 순정: `mt6358rtc` (DT:3928), `rtc_mt6397` (VB, K `drivers/rtc/rtc-mt6397.c`).
- Windows: RTC0의 `_GRT`·`_SRT`가 UEFI 시간 서비스와 같은 MT6366 RTC를 사용한다. QEMU에서 부팅 서비스 종료 뒤 PRM으로 쓴 시각을 UEFI에서도 읽었다. 실기 Windows에서 시간 유지·동기화 확인이 남았다.
- 담당: woa/power (확인).

#### H9 RTC 알람·예약 켜짐 ◐
- 순정: `rtc_mt6397`로 PMIC 비교기와 예약 켜짐 시각을 설정한다. 알람은 PMIC SCK 도메인과 EINT137을 통해 전달된다.
- UEFI: 순정과 같은 레지스터로 알람을 설정하고 두 시각 기록을 읽어 확인한다. QEMU에서 부팅 서비스 종료 뒤 시각 설정·조회·해제를 확인했다. 실기 예약 켜짐 확인이 남았다.
- Windows: RTC0은 시각을 제공한다. MtkGpio의 가상 핀188을 쓰는 PMIC 공용 인터럽트 처리와 RTC 깨우기 통지가 필요하다.
- 모델: [ACPI 시간·알람 장치][acpidev].
- 규모: M.
- 담당: woa/power.

#### H10 하드웨어 워치독 ○
- 순정: `watchdog@10007000` (DT:3169), `reboot-mode` (DT:3174), `mtk_wdt` (VB, K `mindone/modules/mtk_wdt`).
- Windows: 없음. GTDT에 감시 타이머가 없다.
- 모델: WDAT 표(Microsoft 하드웨어 감시 타이머 규격. Learn 문서는 없다).
- 규모: S~M.
- 담당: woa/power.

#### H11 진동 —
- 순정 소프트웨어 경로(`regulator-vibrator` DT:2058, `ldo-vibr` DT:3555, 진동 HAL)는 켜져 있지만 이 기기에는 진동기가 없다. 5절 참고.

#### H12 충전·알림 LED —
- 순정 소프트웨어 경로(`odm/gpio-leds` DT:7248, 밝기 HAL의 배터리·알림 경로)는 켜져 있지만 이 기기에는 LED가 없다. 5절 참고.

#### H13 GPU 가속 (별도)
- 순정: `mali@13000000` `arm,mali-valhall` (DT:5521), Vulkan 1.3·OpenGL ES AEP 기능 선언.
- ACPI: MFG0 `HANA678F` (없앨 예정), GPU0 `HANA678E`. Windows: MtkMali*.
- GPU 세션 담당이다. 개수에서 뺐다.

#### H14 하드웨어 영상 디코딩 ○
- 순정: `vdec@16000000` (DT:6978), `vcu@16000000` (6958), `vdec-fmt@16080000` (6689), `mtk-vcodec-dec` (VD:80). 코덱: H.264 (V `etc/media_codecs_c2.xml:138`), HEVC (171), VP9 (224), VP8 (210), MPEG-2 (256), MPEG-4 (117), H.263 (131), HEIF (203).
- Windows: 없음. 영상은 CPU로만 푼다.
- 담당: GPU 세션. maliwddm과 사용자 모드 드라이버가 D3D11 영상 디코딩 DDI(DXVA)를 낸다. `vdec`·`vcu` 자원은 GPU0 ACPI 가지에 넣는다.
- 모델: [D3D11 영상 디코더 DDI][d3d11vd].
- 규모·의존: XL. GPU0 ACPI 자원.

#### H15 하드웨어 영상 인코딩 ○
- 순정: `venc@17000000` (DT:7013), `mtk-vcodec-enc` (VD:81), H.264 (`media_codecs_c2.xml:401`), HEVC (428).
- Windows: 없음.
- 담당: GPU 세션. 하드웨어 인코더 MFT로 낸다. `venc` 자원은 GPU0 ACPI 가지에 넣는다.
- 모델: [하드웨어 MFT][mft].
- 규모·의존: L. H14와 같은 VCU 기반.

#### H16 보호 콘텐츠 재생 ○
- 순정: `drm_wv` (DT:7458), `mtee_svp`·`SecureVideoPath` (DT:7464), `ro.vendor.mtk_sec_video_path_support=1` (`build.prop:156`), 보안 디코더 `c2.mtk.*.decoder.secure`, TEE `tkcore` (DT:4393).
- Windows: 없음. 하드웨어 DRM(SL3000)은 TEE 기반 구현이 필요하다.
- 제외(사용자 결정): TEE를 고치지 않으므로 SL3000은 만들지 않는다. 보호 콘텐츠는 Windows 소프트웨어 DRM(SL2000)으로 재생된다.
- 모델: [PlayReady 보안 등급][playready].

#### H17 하드웨어 키 저장소·TPM ○
- 순정: KeyMint 4.0·Gatekeeper·SecureClock (V `etc/vintf/manifest/android.hardware.security.keymint@4.0-service.trustkernel.xml` 등), `android.hardware.hardware_keystore` 400, `tkcore`.
- Windows: TPM 2.0이 없다.
- 담당: woa/tpm. TEE는 고치지 않고, 보안 세계 밖의 펌웨어가 TPM 2.0을 흉내 낸다. Windows 기본 `tpm.sys`가 TPM2 ACPI 표와 `MSFT0101` 장치로 찾는다.
- 빠진 것: 흉내 낸 TPM 2.0, TPM2 표와 `MSFT0101`, 측정 부팅, 꺼져도 남는 NV 저장.
- 범위: Windows 11 설치 검사, Hello PIN, BitLocker가 동작하는 기능 수준이다. OS와 격리되지 않으므로 하드웨어 보안 경계는 주지 않는다.
- 모델: [TPM][tpm].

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
| SCP | 없음 | 없음 | — | B, D6 |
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
| H16 하드웨어 보호 콘텐츠(SL3000) | TEE 기반 구현이 필요하고, TEE는 고치지 않는다 | Windows 소프트웨어 DRM(SL2000)으로 재생 |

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
