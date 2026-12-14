# Windows 코어 1개 문제 — GenieZone이 PSCI 규약(context_id)을 어김 (2026-12-01)

## 증상

T70 Pro에서 Windows 11 설치 화면이 "이 PC에서는 Windows 11을 실행할 수 없음"을 띄운다.
LabConfig 우회가 모두 켜진 상태였다.

- winsetup.dll의 검사 4개 가운데 VerifyProcessorSupported만 LabConfig를 보지 않는다.
- 이 검사는 `GetActiveProcessorCount(0xFFFF) >= 2`를 요구한다. Windows가 켠 코어는 1개였다.
- 같은 기기에서 리눅스(우분투 터치)는 PSCI로 8개 코어를 모두 켠다.

## ACPI가 약속하는 것

- `FADT` ARM 부팅 플래그: PSCI 준수, SMC로 부름.
- `MADT`: GICv3 코어 8개(MPIDR 0x000~0x700).
- `DSDT` 프로세서 `_LPI`: "WFI"와 "A55 core off"(PSCI CPU_SUSPEND 0x00010001, 전원 끔 상태).

PSCI 규약(Arm DEN0022)은 CPU_ON, 전원을 끄는 CPU_SUSPEND, SYSTEM_SUSPEND 모두 같다.
깨어난 코어는 entry_point_address에서 **x0 = context_id**로 시작해야 한다.
이 PSCI를 실제로 처리하는 것은 EL2의 MediaTek GenieZone(`gz` 파티션)이다.
UEFI와 OS는 그 아래 EL1에서 돈다.

## 원인 1: Windows는 x0을 쓴다 (ntoskrnl 26300.9457, 기호 ntkrnlmp.pdb)

- `HalpInterruptStartProcessor` → `HalpInterruptStartProcessorPsci` → `HalpPowerPsciCpuOn` → `PsciCpuOn`이 CPU_ON을 부른다.
  - 인자: 대상 MPIDR, 진입 = `HalpInterruptGlobalStartupCodePhysical`, context_id = 코어별 시작 블록.
- `HalpStartupStub`(0x1402000c0)은 x0을 시작 블록으로 쓴다. 이 블록에서 TTBR·TCR·MAIR·SP·SCTLR을 읽는다.
- 깊은 절전에서 깨어날 때도 진입과 블록이 같다(`HalpInterruptQueryProcessorRestartEntryPoint`).
- 코어 시작 실패는 `HalpInterruptSetProblemEx`(0xd, 0xe)로만 남는다. Windows는 코어 하나로 계속 간다.

## 원인 2: GenieZone이 context_id를 버린다 (순정 G3D1 V1.08 gz.img)

`gz.img` 머리말 0x200 뒤를 0번지로 놓고 분해했다. sha256은 `7fe3c74e…9148`이다.

- **CPU_ON** (호스트 SMC 처리 0x4969c~0x497a0):
  - 대상 코어의 레지스터 틀(코어별 블록 +0x1000)을 memset(0, 0x34c) 한다(0x49728).
  - ELR = 진입, SPSR = 0x3c5만 채운다.
  - 호출자의 x3(context_id, 호출자 틀 +24)는 읽지 않는다.
  - 보안 모니터(ATF)에는 자기 EL2 진입과 x3 = 0을 넘긴다.
- **CPU_SUSPEND / SYSTEM_SUSPEND** (0x474b8):
  - 같은 방식으로 틀을 지우고 ELR·SPSR만 채운다(0x47588). 문맥값(x27)은 보안 모니터에만 넘긴다.
  - 전원이 실제로 꺼졌다 깨어나면 GenieZone 웜 진입(0x34c → 0x3d4 `mov x0, x19`)이 모니터가 돌려준 x0을 버린다.
  - 그래서 손님은 지워진 틀에서 x0 = 0으로 돌아간다.
- **손님 복귀 경로** (0x2fc4c 등 → 0x1bf4 → 0x1c7c): 틀 +0에서 x0, +0x100에서 ELR_EL2, +0x108에서 SPSR_EL2를 읽고 `eret`한다.
- 리눅스는 context_id로 0을 넘기고 x0을 보지 않는다. 그래서 안드로이드와 우분투 터치에서는 드러나지 않았다.
- Windows는 새 코어가 x0 = 0으로 들어와 시작 블록을 0번지에서 읽고 죽는다.
- CPU_ON을 고쳐도, "A55 core off" 절전에서 깨어나는 순간 같은 이유로 코어가 죽는다.

## ACPI만으로 피할 수 없는 이유 (Windows 커널에서 확인)

| ACPI로 고를 수 있는 길 | Windows에서의 결과 |
|---|---|
| 주차 방식 (MADT ParkedAddress에서 펌웨어가 코어를 기다리게 함) | PSCI가 실패하면 `HalpInterruptStartProcessor`가 인터럽트 장치 함수표 +0x80(코어 깨우기)을 부른다. GICv2(`HalpGicRegisterIoUnit`)에는 `HalpGicStartProcessor`가 있다. GICv3(`HalpGic3RegisterIoUnit`)는 이 칸에 0을 넣는다. 그래서 문제 0xd로 끝난다. |
| 펌웨어가 코어를 미리 켜 둠 | CPU_ON이 ALREADY_ON(-4)·ON_PENDING(-5)을 돌려준다. `HalpInterruptStartProcessorPsci`는 둘 다 0xC0000001(실패)로 바꾼다. 이어서 위의 0칸 때문에 실패한다. |
| FADT에서 HVC로 부름 | GenieZone HVC 처리(EC 0x16, 0x48e5c)는 서비스 소유자 표로 간다. 기본값은 NOT_SUPPORTED(0x36480)이고, 등록된 것은 0x3b·6 등이다. PSCI(소유자 4)는 없다. |

ACPI 표는 PSCI 규약을 약속할 뿐이고, 그 약속을 어기는 곳은 GenieZone이다.

## 고친 방식: GenieZone이 규약을 지키게 함 (`Tools/gz-psci-context.py`)

- 순정 gz.img의 해시를 확인한다. 고칠 자리와 주변 명령 13개가 순정 값인지, 빈자리가 비었는지도 확인한다.
- memset 호출 두 곳을 작은 루틴 두 개로 돌린다.
- 루틴은 실행 영역 [0, 0x70000)(시작 코드가 읽기 전용·실행 가능으로 매핑) 끝의 빈자리 0x6e600·0x6e620에 둔다.
- 각 루틴은 같은 memset을 부른 뒤, 지운 틀의 x0 칸에 호출자의 context_id를 넣는다.
  - CPU_ON: `ldr x1, [x21, #24]`, `str x1, [x20, #0x1000]`
  - 절전: `str x27, [x21, #0x1000]`
- 바뀌는 바이트는 54개다. GenieZone이 하던 일(지우기, ELR·SPSR 설정, 모니터 호출 인자, 복귀 처리)은 그대로다.
- 절전 호출이 돌아오면(대기 상태이거나 거절) 원래처럼 저장해 둔 틀을 되돌리고 x0에 결과를 넣는다.
- 머리말, 인증서, `unmap2` 이미지는 바꾸지 않는다.

## 적용 방식: gz 파티션은 순정 그대로, `bl2_ext`가 적재 직후 고쳐 넘김 (2026-12-01 사용자 결정)

gz 파티션에 고친 이미지를 쓰면 활성 슬롯이 B일 때만 효과가 있다. 그 대신 gz를 메모리에 올리는 `bl2_ext`(lk 파티션 안의 단계)가 적재 직후 위 54바이트를 고쳐 넘긴다.

- **UEFI나 LK에서는 할 수 없다.** gz는 `bl2_ext`가 적재하고, ATF가 EL2로 띄운다.
  - LK는 이미 GenieZone 위의 EL1에서 돈다. LK에 `hvc #0xb08b`가 있고, `[GZ_INIT][UNMAP2]` 설정으로 gz 메모리는 손님 주소 공간에서 빠진다.
- **슬롯:** `bl2_ext`의 `get_suffix`(0xee0c)는 적재할 때마다 `misc` 부트 제어 기록을 읽는다.
  - A·B 우선순위를 비교해 `_a`/`_b`를 고르고(표 0x8e300), "gz" + 접미사 파티션을 읽는다(0x614f4, `"%s%s"`).
  - 어느 슬롯이든 같은 고침이 적용되므로 슬롯 의존이 없다.
- **안드로이드·우분투 터치:** 리눅스는 문맥값 0을 넘긴다. 이때 결과가 순정과 같음을 시험으로 확인했다.

### LK 쪽 구현 (t70pro-lkmenu `bl2/gz_psci.S`, `tools/bl2_patch.py`, `make gztest`; 순정 G3D1 V1.08 `lk.img`의 `bl2_ext`, 머리말 0x200 뒤 0번지 기준, VA 0xffff000062f00000)

- 구현: 0x15a98의 `bl load_partition`을 0x380의 루틴으로 바꿨다. 루틴은 원래 적재를 부르고, 아래 조건이 맞을 때만 고친다(그 밖에는 적재된 그대로, 결과값 그대로). 루틴은 560바이트이고 0x370~0x800 빈자리에 들어간다. 실행 영역은 [0, 0x77000)으로, 시작 코드 매핑 속성 0x...788이다. `bl2_ext` 본체에서 바뀐 바이트는 505개다.
- 시험(`make gztest`, Unicorn, 18개): 순정 gz를 적재하면 버퍼가 `gz-psci-context.py`로 고친 본체(sha256 6198f19a…)와 바이트 단위로 같다. 다른 이미지(`mkp_service`·`unmap2`), 적재 실패(결과 -5 유지), 작은 버퍼, 확인 단어가 다르거나 빈자리가 찬 gz는 그대로 둔다. 호출 측 보존 레지스터와 스택도 유지된다.
- lk.img(빌드 b600f532…)는 LK 메뉴 52da80a와 `lk` 본체가 같고 `bl2_ext`만 다르다.

- **`gz_part_load_image`(0x158cc)**
  - 적재표 0x95db8을 쓴다. 항목 0x30바이트: +0 mblock id, +8 오프셋, +16 파티션 이름, +24 이미지 이름, +32 적재 전 콜백, +40 적재 뒤 콜백.
  - 항목 0이 ("gz", "gz"), mblock 0, 오프셋 0이고, 콜백은 둘 다 0이다.
  - 항목 1은 `mkp_service`, 항목 2는 `unmap2`(적재 뒤 콜백 0x158a0)다.
- **적재 과정**
  - mblock을 `vmm_alloc_physical`(0x15a00)로 매핑하고, 그 VA를 `[sp+8]`에 둔다.
  - 0x15a98 `bl load_partition(파티션, 이미지, [sp+8]+오프셋, 크기)`로 적재한다. 성공하면 0x15aa0으로 간다.
  - 0x15ad8 `bl 0x59bb8`에서 매핑을 푼다. 버퍼 첫 바이트는 gz 이미지의 0번지(머리말 제외)다.
- **고침 자리:** 항목 0 적재가 성공한 뒤, 매핑을 풀기 전이다.
  - 적재 뒤 콜백은 버퍼 VA를 받지 못한다. 그래서 0x15a98 호출 지점에 거는 것이 맞다.
  - 버퍼 = `[sp+8]` + 항목 오프셋.
- **고치는 내용:** `Tools/gz-psci-context.py`의 `EXPECTED`·`CODE`·`CALLS`를 그대로 쓴다.
  1. 13개 순정 명령 단어와 빈자리 0x6e5e4~0x6f000이 0인지 확인한다.
  2. 맞으면 0x6e600·0x6e620의 루틴 두 개와, 0x49728·0x47588의 `bl` 두 개를 쓴다.
  3. 하나라도 다르면 고치지 않는다(다른 판의 gz).
  4. 결과를 로그에 남긴다("t70: gz psci patched" / "t70: gz psci left (version)").
- **캐시:** 고친 범위를 `dc civac`로 PoC까지 내보낸 뒤 `dsb sy`, `ic iallu`, `dsb sy`, `isb`.
  - GenieZone 시작 코드는 MMU가 꺼진 채 이 메모리에서 명령을 가져온다.
- **확인 필요:** 바뀐 `bl2_ext`를 프리로더가 받는지.
  - 지금 LK 메뉴는 `lk` 이미지만 바꾸고 `bl2_ext`는 순정 그대로 묶는다. `lk`는 `bl2_ext`가 검사한다(잠금 해제 시 우회).
  - `bl2_ext`를 검사하는 것은 프리로더다. 프리로더에도 `[SEC_POLICY] lock_state`·`img_auth_required` 경로가 있지만, 정책값을 아직 정적으로 확정하지 못했다.
  - 그래서 처음에는 `lk_b`에만 쓰고, 활성 B로 부팅해 프리로더 로그의 `[SEC] bypass` 줄과 위 "t70: gz psci" 줄을 확인한다. 안 되면 A로 돌아온다.

## 폐기한 방식 (2026-12-01)

펌웨어 드라이버 `CpuStartDxe`가 있었다. Windows가 첫 코어를 켜는 순간 도우미 코어가 Windows 시작 썽크의 점프 칸을 펌웨어 중계 코드로 바꾸는 방식이었다. 또 MADT ParkedAddress를 주차 방식 없이(버전 0) 채웠다.

- Windows 메모리를 고쳐 쓰고 ACPI 필드를 정의와 다르게 쓴 땜질이었다.
- 사용자 결정으로 걷어냈다. 펌웨어 트리, 시험, 가상 PC 스크립트, 기록 문자열 `T70CPU2`가 모두 빠졌다.
- 그때 가상 PC에서 확인한 사실은 원인 쪽 근거로만 남긴다.
  - 시작 코드가 x0 = 0을 받으면 코어는 1개가 되고, 설치 화면이 기기 사진과 똑같이 막힌다.
  - x0이 블록이면 코어 6개(-smp 6)가 다 켜지고 설치 유형 선택까지 막힘 없이 간다.

## 확인

- `Tests/verify-gz-psci-context.py STOCK_GZ_IMG` (Unicorn, 41개 검사):
  - 순정 바이트와 고친 바이트로 GenieZone의 CPU_ON 처리와 CPU_SUSPEND·SYSTEM_SUSPEND 처리를 그대로 실행한다.
  - 하위 함수는 출력, 코어 번호, AArch64 여부, 바이트 단위 memset·memcpy, 주소 변환, 보안 모니터 호출로 바꿨다. 모니터 호출은 인자와 그 순간의 틀을 기록한다.
  - Unicorn에는 EL2가 없다. 그래서 절전 처리의 `mrs xN, tpidr_el2` 2개만 같은 값을 넣는 `movz`로 바꿨다.
  - 결과:
    - CPU_ON(블록): 순정 x0 = 0, 고친 판 x0 = 블록.
    - CPU_ON(0, 리눅스): 둘 다 0.
    - 전원 끔 CPU_SUSPEND와 SYSTEM_SUSPEND: 순정 0, 고친 판 문맥값. 모니터가 돌아오면 둘 다 원래 틀과 결과값으로 복귀.
    - 나머지 틀(ELR = 진입, SPSR = 0x3c5, 다른 레지스터 0), 모니터 인자, 호출자 결과는 둘이 같다.
    - 바뀐 바이트는 호출 두 곳과 빈자리뿐이다.

## 실기에서 볼 것

- `bl2_ext` 고침이 들어간 lk와 새 UEFI(boot_b)로 설치 메모리를 부팅하면 `T70-setup.log`에 `Processors running: 8`이 나와야 한다. LK 로그에는 "t70: gz psci patched"가 남아야 한다.
- 설치 프로그램이 코어 수 검사를 지나가야 한다.
- 깊은 절전("A55 core off")을 오가는 동안 멈춤이나 블루스크린(코어가 응답하지 않을 때의 0x101 등)이 없어야 한다. 설치 화면에서 몇 분 둔 뒤에도 장치 기록(`T70-devices-after.txt`)까지 남는지 본다.
- 안드로이드(슬롯 A)는 바뀌지 않는다.
