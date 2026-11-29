2026-11-17 노드별 재검사: 1,095개 노드·5,468개 속성 목록 대조. 민감한 bootargs 1개를 제외한 5,467개 원본 바이트 확인. 노드별 담당·ACPI 처리·남은 속성을 기록했으며 속성 의미·실제 소비·담당 범위 1,197곳은 미확정이다. SD ACPI와 OPP 검사기를 수정하고 같은 새 펌웨어로 SD·USB·UFS QEMU 부팅·설치 ACPI 대조를 통과했다. 전체 ACPI/OS 드라이버 구현과 실기 USB/UFS 문제는 미완료다. [최신 결과](NODE-ACPI-AUDIT.txt)와 [전체 체크리스트](CHECKLIST.md)를 따른다.

2026-11-17 정정: DT 참조 검사 누락 146개와 Linux 기능별 적재 계획 차이를 확인했다. 전체 연결 검수 통과로 해석하지 않는다. 아래의 이전 검사 기록은 당시 범위의 근거로 보존한다. 현재 범위와 남은 항목은 [전체 체크리스트](CHECKLIST.md)와 [DT 재검사 결과](DTB-REFERENCE-REVIEW.json)를 따른다.

# T70Pro 장치 드라이버 전수 검수

2026년 11월 17일 제출 · 현재 trial129 후보 기준

**실행 가능한 검사는 다시 돌렸고, 실물 USB 부팅·ESC 실패와 미구현 드라이버가 남아 있다. 대부분 기능이 작동하고 경미한 버그만 남은 단계는 아니다.**

UEFI·공통 제품 C 52개, Windows 10종 검사와 현재 펌웨어 QEMU 부팅 4회는 통과했다. Linux 순정 모듈 검사 20개 중 2개는 실패했다. 원인은 집계 대상 혼용과 이전 부분집합을 고정한 기대값으로 확인했으며, 제품 코드와 검사는 이번 읽기 중심 검수에서 수정하지 않았다.

[전체 107개 체크리스트](CHECKLIST.md) · [8개 장비군](HARDWARE-REVIEW.md) · [구조화된 결과](driver-audit.json) · [판정/근거 확인](driver-audit-validation.json)

## 검수 범위

| 대상 | 이번 확인 범위 |
| --- | --- |
| UEFI FDF | 모듈 64개·개별 FFS 존재 64개. 보드/MediaTek/키패드 관련 20개 포함 |
| Windows | 드라이버 계열 10종·INF 11개. ARM64 산출물 빌드와 실제 처리 함수 실행 |
| Linux 원본 모듈 | 바이너리 출처/내용 변형 429개를 새로 분석. 현재 기능 계획 11개 |
| 장치 트리 | 전체 1,095개·활성 1,076개·활성 compatible 537개·형식 있는 공급 관계 2,074개 |
| 연결 근거 | 모듈 설명 정보와 연결 288개·내장/다른 버스 근거 필요 244개·컨테이너 5개 |

FDF에는 SEC·공통 기반 코드·앱·ACPI도 포함하므로 64개를 물리 장치 드라이버 수로 쓰지 않는다. 모듈 429개도 장치 429종이 아니다. 내장/다른 버스 근거가 필요한 244개는 미지원 장치로 확정한 수가 아니다.

[UEFI 모듈 전체 목록](driver-firmware-inventory.csv) · [Windows 전체 목록](driver-windows-inventory.csv) · [순정 모듈 전체 목록](driver-stock-module-inventory.csv) · [장치 트리 전체 목록](driver-device-tree-coverage.csv)

## 실행 결과

| 검사 | 결과 | 실행 범위 |
| --- | --- | --- |
| UEFI·공통 제품 C | [52개 프로그램 모두 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-mediatek.json) | ARM64 Linux·ASan/UBSan·모의 MMIO |
| Windows 10개 드라이버 계열 | [10종 빌드·처리 함수 검사 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/execution.json) | ARM64 PE·Unicorn·모의 Windows API/MMIO. Windows 적재 미실행 |
| Linux 초기 실행 | [96개 중 95개 통과·1개 생략](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/linux-early-userspace.log) | 실제 코드·보조 함수 실행. macOS 전용 검사 생략 |
| Linux 데스크톱 시작 | [14개 모두 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/linux-desktop-startup-tests.json) | 첫 실행은 중복 잠금으로 미실행. 올바른 잠금 인수로 재실행 통과. 실제 udev/Weston 미실행 |
| Linux 통신 보조 | [24개 모두 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/linux-connectivity.log) | 실제 셸 흐름과 대체 장치/통신 응답 |
| Linux 순정 모듈 검사 | [20개 중 18개 통과·2개 실패](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/linux-stock-module-tests.log) | 실제 전체 원본 목록. 별도 분석으로 집계 범위 차이 확인·검사 미수정 |
| DTB·ACPI | [런타임 DTB·실제 AML 검사 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/execution.json) | 실제 라이브러리·acpiexec, 상태/자원 응답은 합성 |
| 순정 SIM 설정 | [ARM64 35가지 모두 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/sim-tray-arm64.log) | 원본 함수 명령·대체 커널 API/DT, 모뎀 실행 없음 |
| 전체 원본 모듈/DT 연결 | [429개 분석·537개 활성 compatible 항목 목록화](/Users/you/.tmp/teclast-t70pro/docs/driver-inventory.json) | 정적 연결/공급 근거. 실제 드라이버 연결은 별도 |
| 현재 Image QEMU 부팅 | [4회 모두 통과](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/execution.json) | EL1/EL2 SEC→DXE→UiApp, 외장 EFI 셸·입력·SD/USB, OS 커널 없음 |

원본 모듈 검사 실패 로그를 성공으로 바꾸지 않았다. 데스크톱 검사의 첫 실행은 실행기의 잠금 인수 누락으로 시작하지 못했으며, 올바른 인수로 다시 실행한 14개 결과를 사용한다.

## 실제 부팅/입력/매체 실행

| 현재 후보의 QEMU 실행 | 관찰한 동작 |
| --- | --- |
| [빈 파일 탐색기 · EL2](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/empty-file-explorer/execution.json) | 파일시스템 0개인 실제 Boot From File 화면을 열고 ESC로 상위 메뉴 복귀를 두 번 확인 |
| [USB 허브 · EL2](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/usb-hub/execution.json) | 키보드·저장장치 동시 사용, 각 장치 분리/재연결, 방향키/Enter/ESC, FAT 478,720바이트 일치, 쓰기 거부, USB 경로의 EFI 셸 프롬프트 |
| [SDSC 2MiB · EL2](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/sdsc/execution.json) | 끝 섹터·범위 초과 거부·제거/재삽입·FAT·쓰기 거부·전체 가상 매체 해시 보존·EFI 셸 |
| [SDHC 4GiB · EL1](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/sdhc/execution.json) | SDSC 범위를 넘는 용량·끝 섹터·제거/재삽입·FAT·쓰기 거부·전체 가상 매체 해시 보존·EFI 셸 |

4회 모두 SEC→DXE→UiApp와 MMU·캐시·GIC·타이머를 실행했고 1초 유휴 동안 프레임버퍼 쓰기 0페이지였다. 펌웨어는 실행 전후 같은 해시다. 외장 EFI는 디버거에서 실제 UEFI LoadImage/StartImage를 호출했으며, WinPE·Linux 커널은 실행하지 않았다.

전원·PMIC·PHY 준비 상태와 일부 보드 MMIO는 대체 응답이다. 실제 MT6789 전체·Type-C/포고 전기 신호·패널·GPU·모뎀은 재현하지 않는다. QEMU 통과가 실물 USB 실패 해결의 근거는 아니다.

## 실기기 trial129 판정

사용자 사진에서 UEFI 화면과 `USB: host driver connected S=0000 D=5d I=00 U=04`를 확인했다. `U=04`는 EFI_USB_IO 인터페이스 4개다. 디스크 4개나 FAT 파일시스템 생성 성공을 뜻하지 않는다. `D=5d`만으로 오류 코드를 해석하지 않는다.

사용자 결과는 **USB 부팅 실패·빈 파일 목록·키보드 ESC 무반응·전원 버튼만 반응**이다. 원인은 미해결이다. 실제 파일 탐색기의 빈 목록과 ESC 처리는 QEMU에서 작동하므로, 빈 목록 조건 자체가 ESC를 막는다고 단정한 설명은 철회한다. 최상위 첫 화면의 ESC 무시 정책과 파일 탐색기 복귀는 구분한다.

[사진과 원문 값](USB-TRIAL129-physical-feedback.json) · [원본 RAM 부팅 요청 기록](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/lk-ram-boot/device-test-129.json)

## 남은 문제와 구현 공백

### D01 · P0 · 실물 USB 부팅·키보드 ESC 실패 지속

**판정:** 실물 실패 · 직접 확인. trial129 사용자 사진: host driver connected S=0000 D=5d I=00 U=04. UEFI 화면과 EFI_USB_IO 인터페이스 4개는 관찰됐지만 디스크·FAT 파일시스템 생성은 미확인. USB 부팅 실패, 키보드 ESC는 반응하지 않고 전원 버튼만 반응한다는 사용자 결과. 원인 미해결.

**영향:** 기본 부팅 매체 선택과 메뉴 복귀가 막혀 설치 시험을 진행할 수 없음.

**필요 작업:** 인터페이스 종류→USB 저장장치 연결→BOT/SENSE→BlockIO→FAT 단계를 구분하고 실물 오류 조건을 QEMU에 넣어 재현한 뒤 수정.

근거: [USB-TRIAL129-physical-feedback.json](/Users/you/.tmp/teclast-t70pro/docs/USB-TRIAL129-physical-feedback.json) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/empty-file-explorer/execution.json) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/usb-hub/execution.json)

### D02 · P0 · USB 저장장치 준비 대기가 키보드 처리를 지연할 가능성

**판정:** 확인 필요 · 코드에서 대기 조건 확인·실물 인과 미확인. UsbBootExecCmdWithRetry는 EFI_NOT_READY를 최대 60초 재시도한다. UsbMass 시작/읽기는 TPL_CALLBACK에서 실행되고 MUSB 키보드 타이머도 같은 단계다. 건강한 매체의 이번 QEMU에서는 정지가 재현되지 않았다.

**영향:** 준비되지 않은 매체 연결/파일 열거 중 키보드 콜백이 밀릴 가능성이 있다. 물리 ESC 실패의 확정 원인은 아니다.

**필요 작업:** NOT_READY·느린 SENSE 응답을 주입하고 실제 USB 키보드 타이머 간격·ESC 도달 시간을 측정. 재현된 호출에 대해 비동기 연결 또는 제한된 작업 분할을 검토.

근거: [UsbMassBoot.c](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Mu_Basecore/MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassBoot.c) · [UsbMassImpl.c](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Mu_Basecore/MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassImpl.c) · [MusbHostDxe.c](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Silicon/MediaTek/MediaTekPkg/Drivers/MusbHostDxe/MusbHostDxe.c)

### D03 · P1 · Windows SD 호스트 경로 없음

**판정:** 미완성 · 직접 확인. UEFI MsdcDxe/SdDxe와 현재 SDSC·SDHC QEMU는 통과하지만 Windows 10종 INF 목록에는 SD 호스트/슬롯 드라이버가 없다.

**영향:** UEFI가 SD 부팅 파일을 읽어도 Windows 커널 이후 SD 루트/설치 매체를 유지할 수 있다고 볼 수 없음.

**필요 작업:** MSDC 호스트의 Windows 버스/IRQ/DMA·전원·카드 감지·제거 경로 구현 후 SD 기반 OS 매체 지속 접근 확인.

근거: [driver-windows-inventory.csv](/Users/you/.tmp/teclast-t70pro/docs/driver-windows-inventory.csv) · [DSDT.asl](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Silicium-ACPI/Platforms/Teclast/t70pro/DSDT.asl) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/sdhc/execution.json)

### D04 · P1 · Windows 주요 주변 장치 드라이버·서비스 누락

**판정:** 미완성 · 직접 확인. 현재 목록은 I2C·GPIO·터치·버튼·USB·UFS·UFS전원·화면·GNSS·Mali뿐. 전용 오디오·셀룰러·Wi-Fi/BT·센서·배터리/충전 제어 및 카메라 드라이버 패키지가 없다.

**영향:** 일반 컴퓨터의 소리·통신·센서·배터리 표시/관리 등 대부분 기능을 바로 사용할 단계가 아님.

**필요 작업:** 보드 자원과 전원 제공자를 정리한 뒤 장치별 OS 드라이버·사용자 서비스 구현. 기능 46개 체크리스트에서 실제 장착 여부와 검증 기준 적용.

근거: [driver-windows-inventory.csv](/Users/you/.tmp/teclast-t70pro/docs/driver-windows-inventory.csv) · [DSDT.asl](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Silicium-ACPI/Platforms/Teclast/t70pro/DSDT.asl)

### D05 · P1 · GPU 구성 요소 통과와 실제 가속 드라이버 완성 사이의 공백

**판정:** 미완성 · 직접 확인. Mali 전체 검사와 unsigned SYS 빌드는 통과. 현재 보고서의 miniport_INF_created_or_installed, miniport_board_provider_implemented, physical_gpu_irq_binding_implemented, render_miniport_registered, hardware_directx_implemented, windows_runtime_executed는 모두 false.

**영향:** 일반 D3D/Windows 가속 화면·Present 또는 Linux GPU 가속 데스크톱 작동은 미확인.

**필요 작업:** 실제 전원/OPP·IRQ·OS 자원 제공자와 미니포트 설치/UMD 연결, 작업 제출·픽셀 결과·절전 복귀를 순서대로 검증.

근거: [mali-verification.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/windows-gpu/mali-verification.json) · [build.py](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Windows/MtkMali/build.py)

### D06 · P1 · Windows GNSS 수신기 버스 제공자 없음

**판정:** 미완성 · 직접 확인. MtkGnss.inf는 실제 conninfra 버스가 생성할 MTK\MT6789_GNSS 하위 장치를 요구한다. GNSS 처리 검사는 통과했지만 실제 버스 제공자는 없다.

**영향:** 드라이버 파일을 복사해도 수신기가 열거되거나 위치가 제공되지 않음.

**필요 작업:** 실제 conninfra/수신기 버스 소유권·기동·전원과 하위 장치 생성 및 OS 위치 서비스 연결 구현.

근거: [MtkGnss.inf](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Windows/MtkGnss/MtkGnss.inf) · [mtkgnss-verification.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/windows-gnss/mtkgnss-verification.json)

### D07 · P1 · 전체 전원 손실 뒤 복귀와 OS 절전 경로 미완성

**판정:** 미완성 · 직접 확인. Windows GPIO MgControllerStart는 GPIO/EINT/IOCFG 전원 재확인 제공자가 없어 Restore 요청을 STATUS_NOT_SUPPORTED로 거부한다. GPU 실제 전원 제공자와 전체 기기 절전 정책도 미완성.

**영향:** 초기 인계 상태에서 일부 코드가 동작해도 D3→D0·절전·재시작 뒤 정상 작동을 보장하지 못함.

**필요 작업:** 물리 레일/클록 준비를 다시 확인하는 제공자를 연결하고 GPIO·I2C·터치·표시·GPU·UFS 순서와 실패 후 복구를 장치별 확인. 현재 안전 거부를 성공으로 바꾸지 않음.

근거: [Driver.c](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Windows/MtkGpio/Driver.c) · [mali-verification.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/windows-gpu/mali-verification.json) · [mtkufspower-verification.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/windows-ufs-power/mtkufspower-verification.json)

### D08 · P1 · Linux 모듈 검사의 집계 범위 불일치 2개

**판정:** 검사 실패 · 직접 확인. 20개 중 2개 실패. 버전 정보가 있는 원본 행 173개와 고유 모듈 내용 170개를 동일 개수로 기대한다. mtk_mbox·mtk_rpmsg_mbox·mtk_tinysys_ipi가 같은 해시로 두 출처에 있다. 전체 목록은 429행/서명85행인데 검사는 이전 부분집합 8개를 기대한다.

**영향:** 전체 검사 성공 판정을 내릴 수 없고 향후 실제 누락·잘못된 선택을 집계 오류와 구별하기 어렵다.

**필요 작업:** 전체 원본 목록·기능별 선택 집합·고유 name+hash 집합을 분리해 검사를 수정한 뒤 재실행. 내용 무결성/누락 오류는 이번 독립 분석에서 0개. 실패 원본 결과는 보존.

근거: [test_stock_modules.py](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Platforms/Teclast/t70proPkg/Linux/Tests/test_stock_modules.py) · [linux-stock-module-tests.log](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/linux-stock-module-tests.log) · [module-populations.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/module-populations.json)

### D09 · P1 · Linux 실제 커널·모듈·사용자 서비스 실행 미확인

**판정:** 미완성 · 직접 확인. 최신 11개 계획의 정적 적재 정책은 통과했고 정확한 순정 Image 및 묶음 해시와 펌웨어32개를 확인했다. 커널·모듈 적재·Wayland·무선/오디오/모뎀 서비스는 실제 새 OS에서 실행하지 않았다.

**영향:** 순정 모듈 보유만으로 일반 Debian Live 호환이나 대부분 장치 작동을 보장할 수 없음.

**필요 작업:** 정확한 순정 커널의 독립 초기 실행→기능별 모듈 적재/실제 OF 연결→서비스·장치 확인. 일반 Debian 커널은 별도 ABI/보드 지원 대조.

근거: [module-populations.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/module-populations.json) · [current-feature-module-audit.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/current-feature-module-audit.json) · [linux-early-userspace.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/linux-early-userspace.json)

### D10 · P1 · SIM 실제 제거 이벤트와 두 IMEI 조회 경로 미완성

**판정:** 미완성 · 직접 확인. 순정 SIM 설정 ARM64 35가지는 통과했다. 트레이 전기 신호→CCCI→모뎀/새 OS 이벤트 전달은 미실행. 두 IMEI를 각각 조회·회선과 연결하는 새 OS 서비스 경로는 없다.

**영향:** SD 제거 성공으로 SIM 제거를 대신 판정할 수 없고 회선별 식별·등록/재연결 기능이 완료되지 않음.

**필요 작업:** 두 슬롯의 독립 이벤트/모뎀 전달과 실제 두 식별값 조회 경로 구현. 원문 식별값은 로그/보고서에 보관하지 않고 구분/일관성만 확인.

근거: [sim-tray-arm64.log](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/sim-tray-arm64.log) · [hardware-core8.json](/Users/you/.tmp/teclast-t70pro/docs/hardware-core8.json) · [checklist.json](/Users/you/.tmp/teclast-t70pro/docs/checklist.json)

### D11 · P1 · 원본 장치 트리의 공급·실장·선택 근거 미확정

**판정:** 확인 필요 · 정적 참조/해석 한계 확인·물리 영향 미확인. 5개 활성 노드에 꺼진 공급자/비표준 문자열 참조가 남아 있다. IT6151 OF 표 1개는 제한된 해석 범위에서 종료를 확인하지 못했다. 패널 후보 선택·cpuhvfs 자원 이름·APU/일부 센서 실장은 별도 미확정.

**영향:** 활성 템플릿을 실제 장착·동작 드라이버로 계산하면 지원 상태를 과장하거나 잘못된 레일/핀을 사용할 수 있음.

**필요 작업:** 원본 소비 코드와 실장/런타임 근거로 사용하는 공급자·패널을 확정. 244개 내장/다른 버스 확인 필요 항목을 미지원 장치로 단정하거나 원본 노드를 일괄 수정하지 않음.

근거: [driver-inventory.json](/Users/you/.tmp/teclast-t70pro/docs/driver-inventory.json) · [driver-device-tree-coverage.csv](/Users/you/.tmp/teclast-t70pro/docs/driver-device-tree-coverage.csv) · [checklist.json](/Users/you/.tmp/teclast-t70pro/docs/checklist.json)

## Linux 파일과 서명 판정 보충

버전 정보 173행과 고유 내용 170개 차이는 같은 `mtk_mbox`, `mtk_rpmsg_mbox`, `mtk_tinysys_ipi`가 두 출처에 중복된 결과다. 현재 묶음의 누락·내용 무결성 오류는 독립 검사에서 0개였다. 전체 서명85행 중82행은 정확한 순정 Image의 공개 인증서로 확인했고, `vendor_dlkm_a`의 `libarc4`·`rfkill`·`zsmalloc` 3행은 미확인이다.

최신 초기 실행 패키지는 순정 커널과 맞는 `system_dlkm`의 `rfkill`을 선택하도록 이미 처리됐다. 11개 기능 계획의 적재 정책은 통과했다. 이전 모듈 목록의 서명/ABI 미확인을 최신 패키지의 실패로 옮겨 쓰지 않는다. 반대로 정적 조건 통과를 실제 커널 모듈 적재 성공으로 간주하지 않는다.

정확한 순정 커널은 `6.12.38-android16-5-g3c4da6410bcb-ab13872285-4k`이며 펌웨어 32개가 포함돼 있다. 일반 Debian Live 커널은 별도의 보드 지원·ABI/서명·사용자 서비스 연결이 필요하다.

## 완료 기준과 작업 상태

전체 체크리스트는 **107개: 로컬 검사 범위 통과 26개·남은 항목 79개·제외 2개**다. C06의 실패 2개 때문에 기존 완료 표시를 해제했다. 이 수치는 기능 완성률이 아니다. 새 OS에서 실기기로 검증을 끝낸 기능은 0개다.

이번 작업은 검토와 실행 검사, 목록·체크리스트·보고서 갱신이다. 제품 코드/기존 검사 수정·새 펌웨어 빌드·새 실기기 부팅 요청·OS 설치/저장·파티션 변경·커밋·푸시는 미실행이다. trial129의 Android 복귀는 기존 ADB 감시로 확인하며, 이번 보고서의 감시 상태는 JSON에 기록한 시각의 관찰값이다.

우선 해결 대상은 실물 USB/ESC 실패다. 이후 Linux 검사 2개를 바로잡고 실제 커널 진입·입력·부팅 매체 지속 접근을 확인해야 한다. SD·오디오·통신·센서·전원·GPU는 누락 구현과 실제 장치 실행까지 기능별 기준을 채워야 한다.

## 현재 산출물

| 파일 | 바이트 | SHA256 |
| --- | ---: | --- |
| [T70Pro-UEFI-Trial.Image](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Build/t70proPkg/RELEASE_CLANGPDB/T70Pro-UEFI-Trial.Image) | 4,198,400 | `f863dad2aff6bdfcf1ddb83c1c2f507cba6eb1f61fea867f0571f686eed489c1` |
| [T70Pro-UEFI-Trial-boot.img](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Build/t70proPkg/RELEASE_CLANGPDB/T70Pro-UEFI-Trial-boot.img) | 663,552 | `0d7e2e4019b46d16528f4ea31d34b862fb8704f408dd9fc67fa7d81a9509f68b` |
| [SILICIUM_UEFI.fd](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium/Build/t70proPkg/RELEASE_CLANGPDB/FV/SILICIUM_UEFI.fd) | 4,194,304 | `e0461db5be93d9e1eba8977642322d36c94c3549b7e94ca95d3175d2354e689a` |
