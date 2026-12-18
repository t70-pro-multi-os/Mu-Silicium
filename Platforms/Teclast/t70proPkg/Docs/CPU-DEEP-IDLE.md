# Windows CPU 깊은 절전 (cpuoff · clusteroff · mcusysoff)

> **안정판 MtkCpu 0.1.5.5**: ACPI의 WFI만 사용합니다. 이전 버전이 자동 기록한 정책값과 상시 타이머 등록 여부에 관계없이 깊은 상태는 노출·무장하지 않습니다. CPU 성능 제어(DVFS)는 유지합니다. 아래 깊은 상태 설명과 결과는 실험 설계 기록입니다.

## 결론

- 순정 DT의 코어 전원 끔(cpuoff), 클러스터 전원 끔(clusteroff), MCUSYS 전원 끔(mcusysoff)을
  Windows에서 쓴다. 펌웨어 파티션(TEE·ATF·GenieZone·LK·preloader)은 건드리지 않는다.
  Windows 코드나 메모리도 고치지 않는다. 시험 서명만 쓴다.
- 길은 두 가지를 함께 쓴다.
  1. **상시 타이머 HAL 확장** `HalExtMtkSyst.dll`(Windows/MtkSystTimer).
     CSRT가 SoC 시스템 타이머(`systimer@10017000`)를 가리킨다.
     winload가 이 확장을 싣고, HAL이 이를 `HalpAlwaysOnTimer`로 쓴다.
  2. **PEP가 상태를 알리고 직접 들어가기** (Windows/MtkCpu).
     MtkCpu가 PEP V2 프로세서 상태 4개를 알린다.
     깊은 상태는 커널의 `ProcessorHalt`(PSCI CPU_SUSPEND)로 들어간다.
- `_LPI`는 WFI만 남긴다. 상시 타이머가 이번 부팅에 살아 있을 때만 PEP가 깊은 상태를 알린다.
  그때 PEP가 `_LPI`를 덮어쓴다.
- 부팅 가드가 있다. 새 상태에서 멈추면 다음 부팅은 WFI만 쓴다. 그 사실은 레지스트리와 기록 페이지에 남는다.
- 시스템 상태(system_mem·system_pll·system_bus·s2idle, SPM)와 DRIPS 플랫폼 상태는 아직 없다.
  이유와 필요한 것은 "남은 것"에 있다.

## 순정이 정의하는 상태 (`/cpus/idle-states`, PSCI original format, 플랫폼 조정 모드)

| 상태 | A55 (CPU0-5) | A76 (CPU6-7) | 진입+복귀 지연 | 최소 체류 |
|---|---|---|---|---|
| cpuoff | `0x00010001` | `0x00010002` | 50+100 µs | 1600 µs (A76 1400) |
| clusteroff | `0x01010101` | `0x01010102` | 100+250 µs | 2100 µs (A76 1900) |
| mcusysoff | `0x01010701` | 같음 | 450+600 µs | 4000 µs |
| system_mem·pll·bus | `0x01010F01..03` | 같음 | — | — |
| s2idle | `0x01011F01` | 같음 | — | — |

모든 상태에 `local-timer-stop`이 있다. 코어 타이머(CNTV/CNTP)가 멈추므로 다른 깨우기 타이머가 꼭 필요하다.
리눅스는 `mediatek,mt6765-timer`(SYST, SPI 265, 13 MHz)를 그 브로드캐스트 타이머로 쓴다.
`verify-acpi.py`가 아래 PEP 표와 CSRT를 이 DT와 맞춰 본다.

## 경로별 증거

### 경로 1: HAL 확장 상시 타이머 (채택)

- winload는 CSRT 자원 그룹(VendorId·DeviceId·Revision)과 같은 이름의
  `HKLM\SYSTEM\CurrentControlSet\Control\OsExtensionDatabase\VEN_MTKS&DEV_0001&REV_0001` → `HALExtension`
  을 읽고 그 DLL을 싣는다.
- 서명 조건: 서명 인증서에 EKU `1.3.6.1.4.1.311.61.5.1`(HAL Extension)이 있어야 한다.
  `testsigning on`은 루트 신뢰만 풀고 EKU 검사는 풀지 않는다. EKU가 없는 같은 DLL은 실리지 않는다.
  그래서 `Sign-TestDrivers.ps1`의 시험 인증서에 코드 서명 EKU와 이 EKU를 함께 넣는다.
- QEMU(HVF) WinPE 26300 시험(`--dll` + CSRT 주입, 서명 루트는 신뢰 저장소에 없음, `testsigning on`):
  - 모듈 목록에 `\SystemRoot\System32\HalExtMtkSyst.dll`이 실린다.
  - 커널 메모리를 읽어 보면 `HalpAlwaysOnTimer`가 채워져 있다.
    이것은 HAL의 VPPT 감싸개(`HalpVpptInitialize`·`ArmTimer`·`Stop`·`AcknowledgeInterrupt`)다.
    그 +0x08이 우리 타이머(GSI 30, ARM_PHYS)를 가리킨다. 시계 타이머 능력값은 `0x218231`이다.
  - 확장이 없으면 `HalpAlwaysOnTimer`는 NULL이고 능력값은 `0x210231`이다.
- 확장이 등록하는 타이머: `TIMER_ALWAYS_ON | ONE_SHOT | LINE_BASED`.
  - SYST 비교기(`CON`=+0x40, `VAL`=+0x44)에 13 MHz 틱으로 시간을 건다.
  - 순서는 `EN`; `EN|IRQ_CLR`; `VAL`; `EN|IRQ_EN`이다.
    남은 수준 인터럽트를 먼저 지운다. 그래서 옛 인터럽트 확인이 새 설정의 `IRQ_EN`을 지우는 일(깨우기 분실)이 없다.

### 경로 2: Arm 메모리 맵 Generic Timer Block (불가)

- GTDT의 GT Block은 `CNTCTLBase`와 프레임 `CNTBaseN`이 있어야 한다.
- 순정 DT와 SoC 자료 어디에도 이 블록이 없다. 타이머 노드는 `arm,armv8-timer`(13 MHz, PPI)와 `systimer@10017000`뿐이다.
- `systimer`의 +0x40/+0x44는 MediaTek 고유 `CON`/`VAL`이다. Arm 프레임 레이아웃(`CNTP_CVAL` 등)이 아니다.
  GTDT GT Block으로 내놓으면 Windows가 엉뚱한 레지스터를 쓴다.
- GTDT의 always-on 플래그도 켤 수 없다. 코어 타이머는 cpuoff에서 멈춘다(`local-timer-stop`).

### 경로 3: PEP가 관리하는 진입 (채택, 경로 1과 함께)

- fxppm이 상태를 고르는 순서: PEP V2 상태(`PEP_NOTIFY_PPM_QUERY_IDLE_STATES_V2`) → `_LPI` → `_CST`.
  PEP가 `PEP_NOTIFY_PPM_LPI_SUPPORTED`에서 `OverrideLpiStates = TRUE`를 돌려주면 `_LPI`를 쓰지 않는다.
- 기기에서 지금 fxppm은 MtkCpu를 PEP로 두고 `_LPI`를 쓴다.
  예전에 `_LPI`에 core-off를 넣었을 때 `HalpAlwaysOnTimer` 없이 들어가서 BugCheck 0x5C(0x113, 0x21)가 났다.
- 커널의 `ProcessorHalt`(`PEP_KERNEL_INFORMATION_STRUCT_V3`)는 `HalpProcessorHalt`이다. 규칙:
  - `FLUSH_OVERRIDE(1)`과 `COHERENT(2)` 중 정확히 하나. 문맥을 잃는 상태는 `FLUSH_OVERRIDE`.
  - `VIA_PSCI_CPU_SUSPEND(0x10)`이면 Halt 함수는 NULL, Context는 `power_state`를 가리킨다.
    power-down 비트는 "문맥 잃음"과 같아야 한다.
  - HAL의 PSCI 문맥(+0x68)에 CPU_SUSPEND 지원 비트(bit 3)가 있어야 한다.
  - HAL이 문맥을 저장하고, 시계 타이머를 상시 타이머로 옮기고, 재시작 진입점으로 CPU_SUSPEND를 부른다.
  - 결과: 재시작 진입점으로 돌아오면 `STATUS_SUCCESS`. PSCI가 0으로 그냥 돌아오면(깨우기 대기)
    `0xC0000001`(치명 아님). 다른 PSCI 오류는 치명이다.
  - fxppm 자신도 같은 방식이다(power-down `0x11`, retention `0x16`).
- MtkCpu는 깊은 상태를 `PROCESSOR_HALT_VIA_PSCI_CPU_SUSPEND | PROCESSOR_HALT_CACHE_FLUSH_OVERRIDE`(0x11)로 부른다.
  `_LPI`의 Arm 상태에서 커널이 만드는 것과 같은 플래그다.

### 경로 4: 그 밖

- `_LPI`에 깊은 상태를 바로 넣기: 상시 타이머 확장이 안 실린 부팅(서명 문제, 설치 전, 복구 환경)에도 들어간다.
  그러면 0x5C로 죽는다. 부팅 가드도 걸 수 없다. 버린다.
- 펌웨어가 Windows 메모리나 HAL을 고치는 방식: 규칙상 금지다.
- PSCI `CPU_SUSPEND`의 GenieZone 복귀 경로: CPU_ON과 같은 `context_id` 결함은 lk_b bl2_ext의 수정이 고친다
  (`gz-psci-context.md`). CPU_ON은 기기에서 확인됐다. CPU_SUSPEND 복귀는 Unicorn 모사로만 확인했다.

## 설계

### 구성 요소

| 위치 | 무엇 |
|---|---|
| `t70proPkg/Library/MemoryMapLib` | "Deep idle record" `0x43F5E000` 4 KiB, 예약·비캐시. Bootstrap RAM을 4 KiB 줄였다. |
| `t70proPkg/Drivers/IdleRecordDxe` | 부팅마다 기록 페이지의 부팅 번호를 올린다(`MtkIdleBootAdvance`). |
| `MediaTekPkg/Include/Library/MtkIdleRecord.h` | 기록 페이지 구조(펌웨어·커널·호스트 시험 공용). |
| Silicium-ACPI `t70pro/CSRT.aslc` | MTKS/1 그룹: SYST 기준 주소·SPI 265·13 MHz·기록 페이지. |
| Silicium-ACPI `t70pro/DSDT.asl` | `\_SB.SYST`(`HANA67D0`, 자원 없음) — 드라이버 꾸러미가 붙는 자리. `_LPI`는 WFI만. |
| `Windows/MtkSystTimer` | HAL 확장과 INF(`OsExtensionDatabase` 등록). |
| `Windows/MtkCpu` | PEP 상태·진입·부팅 가드·기록(`DeepIdleCore.c`), 해독기 `decode-idle-record.py`. |

### 흐름

1. 펌웨어: `IdleRecordDxe`가 기록 페이지 머리를 검사한다.
   - 머리가 온전하면(RAM이 재시작을 넘겨 살아남음) 이전 세션을 그대로 두고 `Retained = 1`로 적는다.
   - 아니면 페이지를 지운다.
   - 타이머 영역은 늘 지운다. 그 뒤 `Sequence`를 하나 올린다.
2. winload: CSRT와 레지스트리가 맞으면 `HalExtMtkSyst.dll`을 싣는다.
   확장은 기록 페이지 +0x000에 타이머 상태를 적는다. 등록 결과와 이번 부팅 번호(`BootSequence`)도 적는다.
3. MtkCpu `DriverEntry`(PEP 등록 전, PASSIVE):
   - `ExGetSystemFirmwareTable('ACPI','CSRT')`로 기록 페이지를 찾는다.
   - 이번 부팅에 상시 타이머가 살아 있는지 본다. 머리가 온전하고, 타이머 상태의 부팅 번호가 같고, 등록이 성공했고, 초기화가 됐어야 한다.
   - 이전 세션이 남아 있으면 레지스트리 `DeepIdlePrevious`로 옮긴다.
   - 부팅 가드로 이번 부팅의 단계를 정한다.
4. 커널 질의:
   - `QUERY_CAPABILITIES`: 4개(타이머가 살아 있고 단계 > 0일 때만). 아니면 지금처럼 0개다.
   - `QUERY_IDLE_STATES_V2`: WFI(`0x87`)와 깊은 상태 3개(`0x81`, 문맥·일관성 잃음). 지연·손익분기는 100 ns 단위.
   - `LPI_SUPPORTED`: `OverrideLpiStates = TRUE`.
5. 무장: 부팅 60초 뒤 시스템 하이브가 파일에 붙었는지 본다(`hivelist`의 `\REGISTRY\MACHINE\SYSTEM`).
   붙었으면 `DeepIdleRunning = 단계`를 쓰고 `ZwFlushKey`한다. 성공해야 깊은 상태의 거부를 푼다.
   그 전에는 `TEST_IDLE_STATE`가 깊은 상태를 거부한다(사유 1 "Deep idle not armed by the boot guard").
6. `IDLE_EXECUTE`(HIGH_LEVEL, 잠금 없음): 자기 CPU 칸에 "들어감"을 적고 `DSB`.
   - WFI면 `wfi`.
   - 허용된 깊은 상태면 `ProcessorHalt(0x11, &power_state, NULL)`.
   - 나오면 체류 틱, 결과(복귀/즉시 반환/실패), 손익분기 미달을 적고 "나옴"을 적는다.
   - 허용 안 된 상태를 요청받으면 WFI로 쉬고 실패를 돌려준다.
7. 10분마다 페이지 사본을 `DeepIdleSession`에 쓴다.
8. 정상 종료·재시작(`IRP_MJ_SHUTDOWN`): 먼저 깊은 상태를 끈다.
   그 뒤 가드를 "깨끗한 끝"으로 적고 사본을 쓰고 `ZwFlushKey`한다.

## 부팅 가드

값은 `HKLM\SYSTEM\CurrentControlSet\Services\MtkCpu\Parameters`에 있다.

| 값 | 뜻 |
|---|---|
| `DeepIdlePolicy` | 허용할 최고 단계(0=WFI만, 1=cpuoff, 2=clusteroff, 3=mcusysoff). 기본 3. 사람이 낮출 수 있다. |
| `DeepIdleCap` | 가드가 정한 상한. 실패한 단계 바로 아래로 내려간다. |
| `DeepIdleConfirmed` | 깨끗하게 끝난 부팅에서 가장 깊은 상태로 64번 이상 다녀온 단계. |
| `DeepIdleRunning` | 무장한 단계. 깨끗한 끝에서 0이 된다. 다음 부팅에 0이 아니면 그 부팅은 멈춘 것이다. |
| `DeepIdleStrikes` · `DeepIdleFallbacks` · `DeepIdleLastFailure` · `DeepIdleBoots` | 확인된 단계의 실패 횟수, 대체 횟수, 마지막 실패 단계, 부팅 수. |
| `DeepIdleBootLevel` · `DeepIdleBootFlags` · `DeepIdleRecordStatus` | 이번 부팅의 단계, 표시(대체·타이머 없음·무장 실패·종료·이전 세션), 기록 페이지를 못 찾은 이유. |

- 단계는 깨끗한 부팅 한 번마다 하나씩 오른다: cpuoff → clusteroff → mcusysoff.
- 무장한 부팅이 깨끗하게 끝나지 않으면 다음 부팅은 WFI만 쓴다(`fallback`).
  - 확인 안 된 단계였으면 상한을 바로 그 아래로 내린다.
  - 확인된 단계였으면 두 번 실패할 때 내린다.
- 표시는 레지스트리와 기록 페이지 세션(`GuardFlags`)에 함께 남는다.
- 강제 종료(전원 길게 누르기)도 실패로 센다. 그래서 확인된 단계는 두 번까지 기다린다.
- 빠른 시작(하이브리드 종료)에서는 종료 알림이 없다. 다음 켜기는 최대 절전에서 돌아오는 것이라 가드 검사가 다시 돌지 않는다.
  최대 절전 파일을 버리고 새로 부팅하면 실패 한 번으로 센다.

## 기록 페이지 (`MtkIdleRecord.h`)

| 위치 | 쓰는 쪽 | 내용 |
|---|---|---|
| +0x000 | HAL 확장 | `SYST_DIAG`: 등록 결과, 초기화·설정·확인·정지 횟수, 최대 지연 틱, `BootSequence` |
| +0x100 | 펌웨어 | 부팅 머리: `Sequence`·`~Sequence`·`PreviousSequence`·`Retained` |
| +0x200 | MtkCpu | 세션: 단계·무장·카운터 주파수·표시, CPU 8개 × (현재 상태, 마지막, 들어간/나온 카운터, 상태 4개 × 횟수·복귀·즉시 반환·실패·짧음·체류 틱) |

해독:

```sh
reg export HKLM\SYSTEM\CurrentControlSet\Services\MtkCpu\Parameters idle.reg
python3 Windows/MtkCpu/decode-idle-record.py idle.reg          # 사람이 읽는 출력
python3 Windows/MtkCpu/decode-idle-record.py idle.reg --json   # 기계가 읽는 출력
```

`DeepIdlePrevious`에서 "stopped inside: cpuN 상태"가 나오면 그 CPU가 그 상태에서 돌아오지 못한 것이다.

## 서명과 설치

- `Sign-TestDrivers.ps1`의 시험 인증서는 코드 서명 EKU와 HAL Extension EKU를 함께 가진다.
  HAL 확장과 드라이버를 같은 인증서로 서명한다.
- 확장 꾸러미: `python3 Windows/build.py --systimer --output-dir OUT`(`--test`는 호스트 시험 포함).
  - 결과는 `OUT/MtkSystTimer/{HalExtMtkSyst.dll, MtkSystTimer.inf}`이다.
  - INF는 `ACPI\HANA67D0`에 붙는다. DLL을 System32에 넣고 `OsExtensionDatabase`를 등록한다.
  - 다음 부팅부터 winload가 싣는다.
- MtkCpu는 0.1.4.0이다. 확장이 없는 부팅에서는 이전 판과 똑같이 동작한다(상태 0개, `_LPI` WFI).

## 시험

- 호스트(gcc ASan/UBSan):
  - `SystTimerCore` 92개. 설정 순서, 만료, 확인/정지, 틱 범위, 13·26·24 MHz 환산, 마감 대비 깨우기 지연, 남은 인터럽트 경쟁, 만료 전 재설정, 리셋 뒤 초기화, ARM 물리 타이머.
  - `DeepIdleCore` 117개. DT와 상태 표, 가드 사다리·대체·두 번 실패·깨진 값, 차가운/따뜻한/찢긴 리셋에서 페이지 소유, CSRT 파싱 경계, 회계(복귀·즉시 반환·짧음·실패·뒤로 가는 카운터·CPU 8개 교차·상태 안에서 꺼진 CPU·포화).
  - 해독기 13개. 실제 C가 쓴 페이지와 `reg export` 형식을 쓴다.
- Windows ARM64 PEP 코드(Unicorn, 커널·KMDF 모의):
  - 타이머 없으면 상태 0개, `_LPI` 유지.
  - 상태 표·플래그·100 ns 단위.
  - 무장 전 거부와 WFI 대체.
  - `ProcessorHalt` 플래그 0x11과 `power_state`(A55/A76).
  - 즉시 반환 회계, 범위 밖·모르는 핸들 거부, 모든 요청 뒤 "나옴", 거부 사유 이름, 종료 알림 등록.
- `test-package.py`:
  - 깊은 절전 경로에 잠금·할당·레지스트리 없음.
  - 무장은 표시를 파일에 쓴 뒤에만.
  - 종료 때 먼저 끔.
  - 이번 부팅의 타이머가 필요함.
- `verify-acpi.py`:
  - CSRT가 DT `systimer` reg·SPI·`/timer` 주파수, 메모리 맵 기록 페이지, `IdleRecordDxe` 주소와 같다.
  - PEP 상태 표가 CPU 8개 각각의 DT `cpu-idle-states` 앞 3개와 같다.
  - `\_SB.SYST`는 자원이 없다.
  - `_LPI`는 WFI만.
- 펌웨어 빌드(`build.sh firmware`)가 통과했다. `IdleRecordDxe`가 FV에 들어간다.
- `build-acpi-host.py`로 만든 표와 FV 안의 표가 같다(`verify-acpi-fv.py`, CSRT 포함).

## 가상 머신 결과

QEMU(HVF, CPU 4개) WinPE 26300, `testsigning on`. 넣은 것:

- 시험 서명한 `HalExtMtkSyst.dll`과 `MtkCpu.sys`(부팅 시작 서비스).
- CSRT. 시험용 UEFI 앱이 예약 페이지 하나를 기록 페이지로 잡아 CSRT에 적고 `MtkIdleBootAdvance`를 부른다.
- `_LPI`는 WFI만.
- 시험 때만 QEMU의 `\_SB.C00n`을 `\_SB.CPUn`으로 바꿔 MtkCpu가 프로세서를 받게 했다.

확인된 것:

- 실행 중에 물리 메모리에서 기록 페이지를 떠서 해독했다.
  - 상시 타이머: `register 0x00000000, init 1`. 확장이 실리고 등록됐다.
  - 세션: `level cpuoff`. 무장 뒤에는 `armed 1`.
- `DeepIdleRecordStatus = 0`: MtkCpu `DriverEntry`에서 `ExGetSystemFirmwareTable('ACPI','CSRT')`가 된다.
- 가드: `DeepIdleBoots = 1`, `DeepIdleBootLevel = 1`. 첫 부팅이므로 cpuoff에서 시작한다.
- 판정용 빌드에서 확인한 것:
  - PEP가 `\_SB.CPU0..3`을 받았다.
  - `QUERY_CAPABILITIES`·`QUERY_IDLE_STATES_V2`·`LPI_SUPPORTED`·거부 사유 질의가 왔다.
  - 판정용 빌드는 장치 ID와 받은 알림 종류를 기록 페이지 빈칸에 적는 시험 전용 빌드다. 커밋하지 않았다.
- fxppm 메모리를 실행 중에 읽어 보니 PEP 상태 4개가 그대로 들어가 있다.
  - `0x87/10/10`, `0x81/1500/16000`, `0x81/3500/21000`, `0x81/10500/40000`.
  - `_LPI` 비트는 꺼져 있다. 덮어쓰기가 먹었다.
- 무장:
  - WinPE에서는 `hivelist`에 `\REGISTRY\MACHINE\SYSTEM`이 없다(하이브가 램디스크에 있음). 그래서 제품 빌드는 끝까지 무장하지 않는다(`DeepIdleRunning = 0`).
  - 설치·복구 환경에서 깊은 상태를 쓰지 않는다는 뜻이고, 의도한 동작이다.
  - 하이브 검사를 시험 빌드에서만 참으로 바꾸면 60초 뒤 `DeepIdleRunning = 1`, 페이지 `armed 1`이 된다.
- `decode-idle-record.py`가 실행 중에 뜬 페이지와 `reg export`를 둘 다 읽는다.

가상 머신에서 확인할 수 없는 것:

- `IDLE_EXECUTE`가 한 번도 오지 않는다. 기록 페이지의 CPU별 칸이 모두 `no entries`다.
- 원인:
  - 이 가상 머신에서는 `HvlGetHypervisorVendorId`가 0이 아니다.
  - 그래서 fxppm이 손님 모드 등록 함수(`RegisterGuestIdleStates`)를 고른다. 이 함수는 PEP V2 상태도 `_LPI` 상태도 커널에 올리지 않는다.
  - 결과로 프로세서마다 fxppm의 커널 등록 칸(`+0x258`)이 비어 있다. 커널 PRCB의 유휴 상태는 기본 1개(WFI)뿐이다.
- 이전에 `_LPI`에 core-off를 넣어 돌린 가상 머신 실행도 같은 이유로 깊은 상태를 쓰지 않았다.
- 그래서 `ProcessorHalt`→PSCI `CPU_SUSPEND` 진입과 복귀, 손익분기 회계는 가상 머신이 아니라 Unicorn 모의 시험과 기기에서 확인한다.
- 기기는 손님 모드가 아니다. 근거는 예전 `_LPI` core-off가 기기에서 실제로 들어가 BugCheck 0x5C를 낸 것이다.

## 기기에서만 확인할 것과 방법

1. 확장이 실렸는지와 상시 타이머 등록:
   `decode-idle-record.py`의 "always-on timer mediatek-syst: register 0x00000000".
   설정·확인 횟수가 부팅 뒤 계속 늘어야 한다.
2. 상태가 실제로 쓰이는지:
   - 부팅 몇 분 뒤 CPU별 칸에 WFI 횟수가 늘어야 한다.
   - 모두 `no entries`면 fxppm이 PEP 상태를 커널에 올리지 않은 것이다.
     가상 머신의 손님 모드처럼 등록 함수가 바뀐 경우다.
   - 이때는 깊은 상태도 쓰이지 않고, 동작은 이전 판과 같다.
3. GenieZone CPU_SUSPEND 복귀:
   cpuoff의 `resumed`가 늘고 `failed`가 0인지 본다.
   `returned`만 늘면 PSCI가 전원을 끄지 않고 돌아온 것이다.
4. SPI 265가 클러스터·MCUSYS 전원 끔에서 코어를 깨우는지:
   clusteroff·mcusysoff의 `resumed`와 체류 시간이 늘고 멈춤이 없어야 한다.
   타이머 `max late` 틱이 작아야 한다(13 MHz에서 수백 틱 이하).
5. 단계 오르기: 깨끗한 재시작마다 `DeepIdleConfirmed`가 1→2→3으로 오른다(부팅마다 64번 이상 다녀와야 함).
6. 멈췄을 때: 다음 부팅에서 `DeepIdleBootFlags`에 `fallback`이 있다.
   - RAM이 살아남았으면 `DeepIdlePrevious`에 "stopped inside"가 나온다.
   - 살아남지 않았으면 마지막 10분 사본(`DeepIdleSession`)만 남는다.
7. 체류: 화면을 끄고 5분 둔 뒤 `reg export` → 해독.
   - 상태별 체류(ms)를 본다.
   - 짧음(`short`) 비율이 높으면 손익분기 값이 맞지 않는 것이다.
   - `powercfg /sleepstudy`와 소비 전류도 함께 본다.

## 남은 것

- 시스템 상태(system_mem·pll·bus, s2idle)와 Modern Standby DRIPS:
  - SPM 펌웨어와 자원 요청 규약(어떤 장치가 어떤 전원·클록을 잡고 있는지)이 있어야 한다.
  - PEP 플랫폼 상태(`PEP_NOTIFY_PPM_QUERY_PLATFORM_STATES`)와 SPM 체류 카운터 연결이 필요하다.
  - MtkSpm 쪽 일이다. 이 가지는 CPU 상태까지다.
- RAM이 따뜻한 리셋을 넘겨 살아남는지는 기기에서만 알 수 있다(`Retained`).
- `HalpPowerPsciContext`의 CPU_SUSPEND 비트는 기기 HAL에서 확인해야 한다.
  0이면 `ProcessorHalt`가 실패를 돌려준다. 그 경우 `failed`가 늘고 WFI처럼 동작한다.
