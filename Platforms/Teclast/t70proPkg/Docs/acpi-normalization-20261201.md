# ACPI 정상화 점검과 계획 (2026-12-01)

사용자 지시: "모든 이슈는 ACPI가 해결한다", "ACPI 위반하고 대충 짠 것을 정상화하자".
펌웨어가 Windows에 넘기는 플랫폼은 ACPI가 약속한 대로 동작해야 한다. Windows를 뒤에서 고쳐 쓰지 않는다.

이 문서는 두 갈래 정적 점검과 계획이다.
- 점검 1: ACPI 표 자체(규격, 순정 DT와의 대조)
- 점검 2: ACPI를 우회하는 펌웨어·드라이버 코드

실기 확인은 아직 없다. 항목 번호는 아래 표의 것이다.

## 점검 방법

- **표**
  - iasl 20251212로 DSDT·SSDT 4개를 `-vi -w3`로 컴파일했다. 오류와 경고는 0이다.
  - acpiexec로 표 5개를 함께 적재했다(객체 461개).
  - FADT·MADT·GTDT·PPTT는 디스어셈블했다.
  - 모든 GSIV(= DT SPI + 32, 트리거·극성 포함), `_CRS` 주소, MPIDR, GTDT 타이머, `_LPI` 값(cpuoff_l/b)을 순정 DT(`acpi-audit-dtb/merged.dts`)와 대조했다. 모두 일치한다.
- **코드**
  - Windows 드라이버 전부, 설치 런처·키트, t70proPkg·MediaTekPkg 펌웨어를 읽었다.
  - ExitBootServices·ReadyToBoot 동작, 하드코딩 주소·핀·레지스터를 찾았다.
- **Windows 26300.9457 확인**
  - `acpi.sys`(기호 acpi.pdb)에 `prmopregion.obj`/`PrmOpregionHandler`가 있다. AML에서 PRM 처리기를 부를 수 있다.
  - `ACPIProcessorContainerEvaluateLpiObjects`가 있다.
  - `msgpioclx.sys`에 FunctionConfig 경로가 있다.

## 1단계: 표만 고친 것 (이번 판)

| 항목 | 문제 | 고침 |
|---|---|---|
| WCN0 `_CCA` | Wi-Fi WFDMA는 DRAM을 DMA로 쓰는데 `_CCA`가 없었다. ACPI 6.5 §6.2.17은 Arm DMA 장치에 이를 요구한다. 순정 DT에는 dma-coherent가 없다. | `Name (_CCA, Zero)` |
| PPTT | 코어를 A55 6개와 A76 2개의 두 클러스터로 기술했다. 실제로는 DynamIQ DSU 하나에 8개다. 순정 `/soc/dsu-pmu-0` cpus가 8개이고, MPIDR Aff2는 모두 0이다. | 클러스터 하나에 코어 8개. A55·A76 구분은 MADT 효율 등급이 이미 기술한다. `verify-acpi.py`는 DSU 8개와 `cpu-map` 묶음별 성능 영역을 검사한다. |
| USB0 `_CLS` | 0C/03/00은 UHCI를 뜻한다. MUSB는 UHCI가 아니다. | 0C/03/80 |
| ACAD `_PCL` | 전원 공급원 객체인데 `_PCL`이 없었다. | `Package () { \_SB }` |

미룬 것:
- **DISP `_CLS`** (03/00/00, VGA 호환): Windows 디스플레이 계층이 부팅 화면 소유권을 넘길 때 이 값을 쓰는지 확인하지 못했다. 화면 단계(4단계)에서 실기와 함께 03/80/00으로 바꾼다.
- **OEM 표기**: FADT·MADT·GTDT·PPTT는 "MTK", DSDT는 "TECLST", SSDT는 "T70PRO"다. 표를 만든 쪽을 적는 문자열일 뿐이라 규격 위반이 아니다.

## 핵심 문제: 장치 기술이 하드웨어가 아니라 펌웨어 인계에 묶여 있다

- **RAM 기록 페이지 0x43F7F000** (EfiReservedMemoryType, 쓰기 되돌림 캐시)
  - UEFI 드라이버가 ExitBootServices·ReadyToBoot에 "준비 완료" 기록을 쓴다.
  - 그러려고 장치를 일부러 켜 둔 채 넘긴다.

| 기록 | 쓰는 곳 | 쓰는 시점 | 그 기록에 `_STA`가 달린 장치 |
|---|---|---|---|
| I2HO 0x080 / I1HO 0x140 | I2cPlatformDxe | EBS | I2T0·I2C6·I2T1, 그리고 이들을 거치는 HXT0·ACAD·USB0·AFE0 |
| GPHO 0x090 | GpioPlatformDxe | EBS | GPO0, 그리고 이를 거치는 SDC1·HXT0·LID0·ACAD |
| HXHO 0x0A0 | GpioPlatformDxe | EBS (터치 IC 확인, 리셋 해제 상태로 둠) | HXT0 |
| UFHO 0x0B0 | MtkUfsHandoffDxe | EBS (링크·클럭·refclk·VEMC 켜 둠) | UFS0 |
| DFHO 0x0C0 | FramebufferGopDxe | EBS | DISP |
| HLHO 0x0F0 | GpioPlatformDxe | EBS | LID0, GPO0._AEI |
| MHHO 0x100 | MusbHandoffDxe | EBS (호스트·PHY·PLL·허브 GPIO·VBUS 켜 둠) | USB0 |
| PWHO 0x144 | GpioPlatformDxe | EBS | ACAD |
| 0x180 모뎀 / 0x1C0 connsys EMI | MemoryMapLib | 부팅 초기 | DPM0·CCF0 / WCN0 (`_CRS`에 기록 주소를 장치 메모리로 넣음) |
| 0x200 오디오 / GPHR 0x500 | AudioPowerDxe / GpuPowerDxe | ReadyToBoot | AFE0 / GPU0 |

- `_STA`는 장치가 있는지를 알리는 객체다. 펌웨어 드라이버가 돌았는지를 알리는 데 쓰면 안 된다.
  - GPO0 하나가 사라지면 SD·터치·덮개·AC가 함께 사라진다.
- `_PS0`/`_PS3`/`_RST`가 하나도 없다. 전원 자원은 NTC0의 AXCK 하나뿐이다.
- 그 대신 다음이 쓰인다.
  - 드라이버가 이름으로 부르는 자체 AML 메서드: MCLK/MGON/MROU/MTCV, IRDY/IRCK/IRRS, SCOP/SDTC/SDCD, LVON/CKST, HMXR/HMRD, GRDY, DFBI
  - PMIC 레지스터 번호를 그대로 넘기는 PRM 직접 호출
  - GPU·GPIO 드라이버가 내보내는 사적 인터페이스: ConnPower, ConnPins, GpsLna
- 그래서 Windows 전원 관리가 순서를 잡지 못한다. 다음 경우에 물려받은 상태가 사라지면 되살릴 수 없다.
  - D3cold, 최대 절전, 크래시 덤프, 시스템 절전
  - 인계 드라이버가 없는 펌웨어

## 그 밖의 위반·땜질 (점검 2 번호)

| 번호 | 내용 |
|---|---|
| A3·B3 | MFG0(GPU)가 SPM·INFRACFG_AO·TOPCKGEN·APMIXED 네 페이지 전체를 `_CRS`로 독점한다. AML(USB0·SDC1·AXCK·NTC0)도 같은 페이지를 공용 Mutex 없이 쓴다. **실제 경합:** MtkConn 인터럽트 처리기와 MtkMaliSoc가 INFRACFG_AO+0xF00을 각각 읽고-고치고-쓴다. |
| A4·C3 | USB·Type-C: VBUS·역할·PHY 조정을 펌웨어가 정한다. HUSB311에 장치가 없고 GPIO13 인터럽트도 없다. USB0가 Type-C 칩을 AML로 직접 읽는다. |
| A5 | PMIC가 ACPI에 보이지 않는다. 전원 키를 20 ms마다 폴링해서 깨우기가 안 된다. 실제로는 EINT 137 → MtkGpio 가상 핀 188이 있다. |
| A6 | 오디오는 AudioPowerDxe가 ReadyToBoot에 켜 두고 끄지 않는다. DRAM 요청을 쥔 채 둔다. |
| A7·C4 | CONN·BT·GNSS·WWAN이 사적 대여를 쓴다. CONN 리셋은 와치독 블록의 키 쓰기이고, EMI 주소는 RAM 기록에서 읽는다. GNSS는 ACPI 장치가 없다. |
| A8·C2 | AML이 GPIO 드라이버 몰래 핀 레지스터를 읽고 쓴다(SDPC·SDCD·UGIO·HTGP·IPIO). `MsftFunctionConfig`이 없다. |
| A9 | I2C 공유 대상을 주소 0x4E·0x6A 허용 목록으로 처리한다. |
| A10 | 터치 리셋 GPIO152가 HXT0 `_CRS`에 없다. 드라이버가 칩을 리셋할 수 없다. |
| A11 | SD 전원이 PMIC 주소 PRM 호출과 SCOP·SDTC로 처리된다. 카드 감지는 레지스터를 직접 읽는다. |
| A12 | 커밋된 MemoryMapLib는 no-map이 아닌 고정 예약 영역(gz-log·SCP·SSPM·connsys 등)을 BootServicesData로 넘긴다. 작업 트리에서만 고쳐져 있어 커밋이 필요하다. 기록 페이지를 장치 메모리로 `_CRS`에 넣은 장치가 5개다. MemoryMapLib 진단이 0x080~0x0AF를 겹쳐 쓴다. |
| A13 | GPU0 `_STA`가 GpuPowerDxe 기록에 달려 있다. 드라이버가 MFGPLL과 VGPU를 직접 다룬다. |
| A14 | 온도: LVTS를 누가 설정해 둔 상태에 의존한다. 게이트는 LVON 자체 메서드로 연다. |
| A15·A2·B2 | 절전: `_LPI`(core off)를 기술해 놓고, MtkCpu PEP가 모든 절전을 거부한다(IdleStateCount 0). 플랫폼 `\_SB._OSC`가 없다. 클러스터·시스템 절전은 빠져 있다. core off는 GenieZone 수정(`gz-psci-context.md`)이 있어야 안전하다. |
| A16 | 화면: DFHO가 GOP 정보를 중복한다. 패널·백라이트 끄기(`_PS3`, `_BCL`)가 없다. |
| A17 | UEFI 변수가 RAM에만 있다. 그래서 BootOrder를 부팅마다 다시 만들고, 보안 부팅이 꺼져 있다. |
| A18 | 설치 런처의 LabConfig RAM·Storage 우회에는 근거가 없다. USB 먼저 적재(drvload 순서)는 MtkUfs가 시작 중 디스크를 잃는 결함을 덮는다. |
| A19 | MtkUfs가 GPT 내용을 바꿔 보여 준다(GptView). 전송 드라이버가 할 일이 아니다. 별도 필터나 디스크 속성으로 옮긴다. |
| A20 | 드라이버가 `_CRS`를 컴파일된 상수와 맞춰 보고 상수를 매핑한다. 번역된 자원과 `_DSD`를 써야 한다. |
| A4(표) | `_HID` 접두사 "HANA"는 등록되지 않았다(사용자 결정 필요). `_SUB`가 없다. |
| A5(표) | DBG2(커널 디버그 포트)와 FPDT가 없다. |

## 단계

| 단계 | 내용 |
|---|---|
| 1 | (이번) 위 표의 표 수정 |
| 2 | **SoC 클럭·전원 블록**: SPM·INFRACFG·TOPCKGEN·APMIXED OpRegion과 Mutex 하나를 `\_SB`에 둔다. 전원 영역·클럭 게이트·PLL 전원 자원을 만든다(PMFG·PCON·PAUD, BTCK·ADCK·UFS·SD·USB·I2C·LVTS 게이트, APL2·MFPL·USBPLL). MFG0의 `_CRS`에서 네 페이지를 빼고 ConnPower 인터페이스를 없앤다. 0xF00 경합은 소유자를 하나로 정해 끝낸다. |
| 3 | **PMIC 레일**: 전원 자원 `_ON`/`_OFF`가 PRM OpRegion으로 의미 단위 처리기(레일 id, µV)를 부르게 한다. 드라이버의 PMIC 레지스터 번호를 없앤다. 전원 키는 GpioInt 188(ExclusiveAndWake)로 바꾼다. |
| 4 | **장치별 전환**: `_STA`는 고정 0x0F로 하고, `_PS0`/`_PS3`/`_PR0`/`_PR3`/`_RST`·GpioIo·`MsftFunctionConfig`·`_DSD`를 넣는다. 드라이버는 스스로 초기화하고, 번역된 자원과 장치 리셋 인터페이스를 쓴다. 순서: GPIO → I2C → 터치 → 온도 → SD → USB(+TCPC 장치) → 오디오 → CONN·BT·GNSS → 모뎀 → GPU → 화면 → UFS(부팅 디스크라 마지막, MtkUfsColdHost·MtkUfsPowerCore의 기존 초기화 순서 사용) |
| 5 | **기록 제거와 절전**: 기록 페이지와 인계 DXE·BootShim 지우기를 없앤다. 남는 값은 `_DSD`로 옮긴다. `\_SB._OSC`를 넣는다(PRM 비트 처리 확인 뒤). PEP가 PSCI 절전을 실제로 수행하게 하거나, `_LPI`로 일원화한다. |
| 6 | **설치 메모리**: LabConfig는 TPM·CPU만 남긴다. drvload 순서 땜질은 MtkUfs 디스크 결함을 고친 뒤 없앤다. GptView를 필터 또는 디스크 속성으로 옮긴다. |
| 별도 | NV 변수 저장소와 보안 부팅(내장 저장소에 변수 영역 필요), `_HID` 접두사 등록, DBG2·FPDT |

## 오래된 기록 바로잡기

- **driver-audit-20261129.md**
  - M7 "MFG0는 서비스를 제공하지 않음": 틀렸다. ConnPower·BTIF 클럭·SCO 마스크·EMI를 빌려준다(MtkMali Soc.c 21-262, Host.c:378).
  - U4 "리셋·링크 시작 없음": 코드는 MtkUfsPowerCore.c 1556-1565에 있다. MtkUfs가 쓰지 않을 뿐이다.
  - M12 "no-map 아닌 예약 메모리": 작업 트리에서만 고쳐져 있다.
- **CHECKLIST.md:207** "EBS에서 전원·GPIO 쓰기 없음": I2C 관찰자에만 맞는 말이다. MusbHandoffDxe는 EBS에 쓴다.
- **DSDT 머리말 "BootShim이 이 영역을 지운다"**: 0x080~0x1BF와 0x800만 지운다.
- **DRIVER-AUDIT.md D03/D04** "SD·오디오·셀룰러·Wi-Fi/BT·배터리 드라이버 없음": 지금은 모두 있다.
