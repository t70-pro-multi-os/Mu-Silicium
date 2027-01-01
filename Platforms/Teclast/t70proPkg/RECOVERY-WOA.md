# T70 Pro Windows(WOA) 작업 복구 안내

맥의 `~/.tmp`와 OrbStack 가상머신(`builder`)이 통째로 지워져도 다시 만들 수 있게,
무엇이 어디에 있고 무엇을 새로 갖춰야 하는지 적는다.

## 저장소

| 저장소 | 원격 | 내용 |
|---|---|---|
| Mu-Silicium | `https://github.com/t70-pro-multi-os/Mu-Silicium` 갈래 `t70pro` | UEFI 펌웨어, ACPI(하위 모듈 Silicium-ACPI), 이 안내 |
| windows-t70pro-driver | `https://github.com/t70-pro-multi-os/windows-t70pro-driver` 갈래 `main` | Windows 드라이버, 설치 키트, 서명·시험 스크립트 (Mu-Silicium 안의 `Windows/`에 따로 받는다, 2026-12-20에 이력째로 분리) |
| wddm-mali-g52 | `https://github.com/t70-pro-multi-os/wddm-mali-g52` 갈래 `t70pro` | Mali-G57 화면·GPU 드라이버와 mtkvcu, 진단 기록 해석기 (windows-t70pro-driver 하위 모듈 `Windows/wddm-mali-g52/`) |
| mu_basecore | `https://github.com/t70-pro-multi-os/mu_basecore` 갈래 `t70pro` | UiApp 펌웨어 설정 화면 (하위 모듈 `Mu_Basecore/`) |
| Silicium-ACPI | `https://github.com/t70-pro-multi-os/Silicium-ACPI` | T70 DSDT 등 (Mu-Silicium 하위 모듈) |
| Device-Binaries | `https://github.com/Project-Silicium/Device-Binaries` | 기기별 UEFI EFI 바이너리 및 패치 (하위 모듈 `Binaries/`) |
| t70pro-boot-switch | `git@git.hanast.dev:lexia/t70pro-boot-switch.git` (비공개) | 부팅 선택·ESP·GPT·DSDT 오프라인 검사 도구 |

Mu-Silicium은 `git push` 하지 않는다. 로컬에서 커밋한 뒤
`Platforms/Teclast/t70proPkg/Tools/publish-mu-silicium.sh --push`가 맥 홈 폴더 이름을
지운 커밋 하나로 공개 갈래에 올린다(로컬 이력은 맥 밖으로 나가지 않음).
Windows 드라이버는 별도 `windows-t70pro-driver` 저장소의 `main`에 둔다.

## 장비에서 Windows 소스 대조

WinPE와 드라이버 빌드 도구는 Mu-Silicium 작업 폴더의 `Windows/` 경로를 사용한다.
해당 위치에 기존 작업 폴더가 없을 때 한 번만 받아 둔다.

```sh
git clone --recurse-submodules https://github.com/t70-pro-multi-os/windows-t70pro-driver.git Windows
git submodule sync -- Silicium-ACPI Mu_Basecore
git submodule update --init -- Silicium-ACPI Mu_Basecore
```

설치 세트의 `Set.txt`에 적힌 Windows 커밋으로 드라이버 소스를 확인한다.

GPU는 위 표의 별도 저장소에 있다. 설치 세트의 `Set.txt`에 적힌 GPU 커밋과 실제로 로드된
`maliwddm` 버전을 먼저 대조한다. 빌드 96의 GPU 소스는 `121cbf6`, 빌드 97은
`0ac9761`이다. `tools/mt6789-record.py`로 두 버전의 기록을 해석할 수 있다.
빌드 97부터 `SCAN_VISIBILITY`와 `SCAN_PAINT`로 화면 표시 요청과 표시되지 않는 버퍼의 갱신을 구분한다.

## 1. builder 가상머신

OrbStack에서 Ubuntu arm64 가상머신 `builder`를 만들고(맥은 `/mnt/mac`으로 보임),

```sh
git clone --recursive -b t70pro https://github.com/t70-pro-multi-os/Mu-Silicium ~/teclast-t70pro/Mu-Silicium
python3 -m venv ~/teclast-t70pro/.venv
~/teclast-t70pro/.venv/bin/pip install -r ~/teclast-t70pro/Mu-Silicium/Platforms/Teclast/t70proPkg/requirements-test.txt
```

펌웨어 빌드 도구(clang/lld/llvm, GNU AArch64 도구, iasl 등)는
`Platforms/Teclast/t70proPkg/README.md`의 빌드 절. Windows 시험·키트용으로 더:
`qemu-system-arm qemu-efi-aarch64 wimtools mtools dosfstools fdisk`.

## 2. 펌웨어

```sh
cd ~/teclast-t70pro/Mu-Silicium
T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware" bash Platforms/Teclast/t70proPkg/build.sh firmware
T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware" bash Platforms/Teclast/t70proPkg/build.sh firmware-trial   # QEMU 시험판
~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/verify-mediatek.py            # 펌웨어 단위 시험
~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/Tests/Qemu/verify-qemu.py --output O --build-dir B --ufs
~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/Tests/verify-s4-memory-map.py --output O --build-dir B   # 시험판 빌드로 여덟 번 부팅
~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/Tests/verify-ufs-binary.py --tee-firmware <순정 RAR 또는 tee.img>
```

`verify-s4-memory-map.py`는 펌웨어가 가진 메모리 구간이 부팅마다 같은 자리에 있는지 본다.
OS 물리 메모리와 EFI_MEMORY_RUNTIME 구간도 함께 비교한다. 최종 펌웨어를 만든 뒤
다시 돌린다. 다른 드라이버가 예약한 양을 넘기면 여기서 실패한다.
[Microsoft S4 요구사항](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/uefi-firmware?view=windows-11)

Windows가 microSD에서 부팅할 때 상태를 갱신할 수 있도록 하려면
`T70_WINDOWS_SD=1`로 `firmware-trial`과 `firmware`를 모두 빌드한다. 이 프로필은
MSDC1에서 512바이트 섹터 쓰기(CMD24·25)를 허용한다. 기본 프로필과
`firmware-no-modem`은 읽기 전용이다. 카드 자체 쓰기 보호는 모든 프로필에서 적용된다.

```sh
export T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware"
pkg=Platforms/Teclast/t70proPkg
python3 "$pkg/Tests/Qemu/prepare-qemu.py" --work-dir "$T70_BUILD_OUTPUT/qemu"
T70_WINDOWS_SD=1 bash "$pkg/build.sh" firmware-trial
T70_WINDOWS_SD=1 bash "$pkg/build.sh" firmware
../.venv/bin/python -B "$pkg/Tests/verify-s4-memory-map.py" --sd-write-test \
  --build-dir "$T70_BUILD_OUTPUT/RELEASE_CLANGPDB" --qemu "$T70_BUILD_OUTPUT/qemu/build/qemu-system-aarch64" \
  --output "$T70_BUILD_OUTPUT/s4-tests"
```

### 순정 Android 충전 그림

기존 G3D1 Android 16 V1.08 펌웨어 RAR을 `T70_CHARGER_STOCK_RAR`로 지정해 펌웨어를 빌드한다. 빌더에서 `unrar`로 아카이브의 `Firmware/logo.bin`을 읽고 고정 SHA-256을 확인한다. 필요한 그림과 숫자 리소스는 선택한 빌드 출력 폴더에서 포장한다.

~~~sh
T70_CHARGER_STOCK_RAR="/path/to/T70Pro-G3D1-V1.08.rar" \
T70_WINDOWS_SD=1 T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware" \
  bash Platforms/Teclast/t70proPkg/build.sh firmware
~~~

LK 충전 모드에서 순정 그림을 표시하며 9 V PD 계약과 적용된 입력 한도를 확인하면 고속 충전 그림을 선택한다. 순정 리소스가 없는 빌드는 기본 배터리 막대를 표시한다.

### microSD 쓰기와 절전 검증

가상 카드에서 쓰기, 재읽기, 원상 복구와 전체 해시를 검사한다. 실기에서는 같은
펌웨어로 Windows를 시작하고 최대 절전에 들어갔다가 이전 세션이 이어지는지 확인한다.
`AttemptResume`을 지우면 저장된 세션을 건너뛰므로 복귀 성공을 검증할 수 없다.

### Windows 카메라 DMA 예약

카메라 시험 펌웨어는 초기 플랫폼 메모리 지도에서 4 GiB 아래의
16 MiB를 예약하고, CAMS의 CDMA 메서드로 같은 영역을 알린다.
허브 0.1.3.14의 이벤트 15에서 매핑 결과를, 이벤트 10에서
스트림 버퍼 수를 확인한다. 기존 UEFI를 사용하면 Windows의
연속 메모리 할당 경로가 사용된다.

카메라 시험본의 메모리 지도를 만들 때는 위 가상 부팅 시험에
`--camera-dma`를 추가한다. 여덟 부팅 모두에서 ACPI가 반환한
구간이 EFI 예약 영역과 동일하고 재부팅 조건 간 주소가 일치해야
한다. 부팅 시험과 실제 센서 출력 검증은 각각 기록한다.

### UEFI 설정과 Device Manager

로고가 보일 때 키보드의 **Del**을 누르면 `UEFI Setup`으로 바로 들어간다.
태블릿에서는 **음량 올리기**로 일회성 부팅 메뉴를 열고 `UEFI Setup`을 선택한다.
첫 화면의 `Device Manager`에 장치별 현재 값이 표시된다. 방향키나 음량 키로 이동하고
Enter 또는 전원 키를 짧게 눌러 선택 목록을 연다. 목록에서 다시 선택하면 즉시 적용한다.
Esc 또는 전원 키 길게 누르기는 열린 목록을 취소한다. 메뉴에서는 한 단계 돌아간다.

- `LTE Radio`는 모뎀을 포함한 펌웨어에서 `Enabled`와 `Disabled`를 제공한다.
  기존 한 바이트 EFI 변수 `T70ModemRadioOn`을 사용한다. 이 보드의 변수 저장소는 RAM에 있다.
  Windows의 `MtkWwan`은 `MtkMdmRadioOff` 레지스트리 값을 별도로 읽는다.
  펌웨어에 표시되는 값만으로 Windows 무선 상태를 판단할 수 없다.
- `GPU Memory`는 `T70_WINDOWS_SD=1` 빌드에서 제공한다. Windows SD 카드의 EFI 시스템
  파티션이나 GPU 인계 정보가 없으면 `Unavailable`로 표시한다. 기본 부팅 경로에서는 쓰지 않는다.

| 선택 | Windows Mali 드라이버 동작 |
|---|---|
| `Driver Default` | 최초 상태. 기존 `GpuSegmentMB` 값을 유지한다. 값이 없다면 자동이다. |
| `Automatic` | Android처럼 필요한 만큼 공유 RAM을 사용한다. MT6789에서 RAM 용량에 따라 최대 2048 MiB까지 허용한다. |
| `1024 / 1536 / 2048 MiB` | 모든 프로세스가 동시에 사용할 수 있는 GPU 상주 메모리의 상한이다. 부팅할 때 그 크기만큼 RAM을 예약하지 않는다. |

Windows 비디오 메모리 관리자가 실제 상한을 더 낮출 수 있다.
[Microsoft의 그래픽 메모리 계산](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/calculating-graphics-memory)

GPU 설정은 SD 카드의 Windows 부팅 파일이 있는 GPT EFI 시스템 파티션에만 저장된다.
`\EFI\T70GPU.CFG`의 16바이트를 쓰고 플러시한 뒤 다시 읽어 확인한다. 파일이 없거나 손상되거나
대상 ESP를 하나로 정할 수 없으면 Windows 설정을 따른다. UFS와 RPMB는 사용하지 않는다.
기존 Windows 레지스트리 값 `0`은 1024 MiB를 뜻한다. 메뉴에서 자동을 명시하면 이 값보다 우선한다.

`wddm-mali-g52`의 `5ea4bd7` 이상이 필요하다. `GPU0.GPHD`의 마지막 16바이트는 리틀 엔디언
DWORD 4개로 `0x4D473754`, 버전 1, 선택값(자동 1 또는 MiB), 선택값의 32비트 보수다.
선택을 해제하면 4개가 모두 0이다. Windows에서 `FwGpuSegment`와 `SegmentMb`로 전달값과 적용값을
확인한다. 이 설정은 DirectDraw 가속 여부와 별개다.

맥에서 `virtual-tablet.py`로 만든 `board.json`과 `t70-test`용 QEMU를 지정한다.
첫 부팅은 USB 키보드의 Del로 진입한다. 세 관리 메뉴에서 Esc 한 번으로 원래 선택 위치로 돌아오는지,
LTE 변경과 취소가 구분되는지, GPU 2048 MiB를 저장할 수 있는지 검사한다. 두 번째 부팅은
태블릿 키만 사용해 설정 복원과 취소를 검사한다. 가상 SD의 수정 시각과 전체 해시도 비교한다.

```sh
python3 -B "$pkg/Tests/Qemu/test-gpu-memory-menu.py" --qemu QEMU --board DIR/board.json \
  --firmware "$T70_BUILD_OUTPUT/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img"
```

### Windows TPM

에뮬레이션 TPM 엔진 원본(ms-tpm-20-ref)은 저장소에 없다.
`build.sh`가 `EmuTpmPkg/Library/TpmRefLib/prepare-source.py --locked`로 고정 커밋을
저장소 옆 `tpm-sources/`에 받고 sha256을 확인한다. 처음 빌드할 때는 네트워크가 필요하다.
호스트 시험은 `python3 -B Platforms/Teclast/t70proPkg/EmuTpmPkg/Tests/run-host-tests.py`이다.
꾸러미 tpm2-tools, libtss2-tcti-mssim0t64, acpica-tools, libssl-dev가 필요하다.
Windows 쪽 저장 도우미는 `python3 Windows/build.py --tpm-nv [--test]`로 빌드한다.
설계는 `Docs/emulated-tpm.md`.

### 통합 개발용 boot_b 만들기

기존 개발용 64 MiB 이미지 경로를 `BOOT_B_TEMPLATE`에 지정한다. `NEXT`에는 아직 존재하지
않는 새 출력 파일 경로를 지정한다. 같은 Windows SD 프로필의 직전 개발 이미지가 필요하다.
아래 작업은 빌더의 출력 폴더 안에서만 이뤄진다.

```sh
pkg=Platforms/Teclast/t70proPkg
b="$HOME/out/t70pro-firmware/RELEASE_CLANGPDB"
../.venv/bin/python -B "$pkg/Tools/package-boot.py" \
  --boot-b-template "$BOOT_B_TEMPLATE" --uefi-boot-image "$b/T70Pro-UEFI-boot.img" \
  --raw-image "$b/T70Pro-UEFI.Image" --uefi-fd "$b/FV/SILICIUM_UEFI.fd" \
  --avbtool ../tools/avbtool/avbtool.py --out "$NEXT"
```

이 모드는 부팅 원본의 4096바이트 빈 서명 공간을 포함해 전체 바이트를 유지한다. 패키징 전에
ARM64 Image와 FV를 비교하고, 완성 후 해시와 롤백 메타데이터를 검증한다. 제조사 서명은 없다.
기기에는 기록하지 않는다. 기기 쓰기는 매번 소유자의 별도 승인이 필요하다.

이전 64 MiB 템플릿이 없으면 기존 잠금 해제 개발 프로필에서
`--new-development-boot-b "$STOCK_BOOT"`으로 새 64 MiB 설치본을 만든다.
`STOCK_BOOT`은 G3D1 V1.08 순정 아카이브의 검증된 `Firmware/boot.img`다.
포장기는 이 입력의 SHA-256과 AVB 해시를 확인한 뒤 공개 빌드 속성과 롤백 값을 새 UEFI 이미지에 적용한다.
Windows 설치 ZIP은 [FirmwareUpdate 안내](Applications/FirmwareUpdate/README.md)의 전체 이미지 절차로 만든다.

### 2026-12-30 충전 펌웨어와 내장 설치 상태

- `06e44f86`의 64 MiB 개발용 배포 절차를 `a43d2f35`에서 보완해 Android v4 부팅 원본과 서명 공간을 보존하도록 했다. 64 MiB 설치본은 위 포장 절차의 산출물이다.
- 충전 그림은 `3d1a4687`에서 내장했고 `eb71515a`에서 LK 화면 인계를 고쳤다. Windows SD 프로필로 다시 빌드한 3,371,008바이트 원본의 SHA-256은 `eeb9a98f1c46fd41ff8c48d163afdd9422e522ce64bf919054dc4a474bacda4d`이다. QEMU에서 충전 입력 분류 전후 화면과 일반 EFI 부팅을 검사했다.
- 실기 Windows에서 UFS LU2의 `boot_b`를 읽었다. 시작 주소는 `0x4CA00000`이고 64 MiB 전체의 SHA-256은 `5ac6a1703e2a05539b553166b9da750bcf9280e62c1be202ac0c7e83e4753c09`이다. 이 슬롯의 AVB 푸터가 가리키는 위치에는 유효한 VBMeta 헤더가 없었다.
- `T70-Firmware-Update-20261230-eb71515a.zip`은 `3d1a4687` 원시 이미지가 이미 설치된 장치를 대상으로 만든 시험 배포본이다. 실기 슬롯의 해시는 이 배포본의 갱신 전·후 이미지와 다르다. 후속 `T70-Firmware-Update-20261230-eb71515a-full.zip`은 64 MiB 설치본을 포함한다. 이미지 SHA-256은 `bc662c272aae2804f34fb5b600ad927c11c930056447362466649425aee9cea5`이다. 복구 시 기존 슬롯의 전체 해시를 위 실기 해시와 대조하고, `boot_b` 전체를 SD에 백업한 뒤 블록 단위로 쓰고 검증한다.

Windows가 코어를 모두 켜려면 슬롯 B의 하이퍼바이저도 PSCI 규약을 지켜야 한다
(`Docs/gz-psci-context.md`). 순정 V1.08 묶음의 `Firmware/gz.img`로
`Tools/gz-psci-context.py`가 고칠 자리(순정 명령 확인·54바이트)를 정의하고,
`Tests/verify-gz-psci-context.py STOCK`(builder venv의 Unicorn)이 순정과 고친 처리를 실행해 비교한다.
gz 파티션은 순정 그대로 두고, lk 파티션의 `bl2_ext`가 gz를 적재한 직후 이 고침을 적용한다
(LK 쪽 명세는 문서의 "LK 쪽 구현 명세").

### 센서 허브와 화면 회전

SCP 시작 코드는 `Drivers/ScpBootDxe`에 있다. 순정 DT의
`/soc/scp-dvfs`는 `pmic-sshub-support`와 `no-pmic-rg-access`를 함께 지정한다.
Linux `drivers/misc/mediatek/scp/rv/scp_dvfs.c`의 `scp_get_vcore_table`과
`mt_pmic_sshub_init` 순서대로 보정 전압과 OPP 0의 SRAM 전압을 선택하고
전용 레귤레이터 두 개를 켠 뒤 ULPOSC2를 보정한다. 선택자와 활성 비트는
`mt6358-regulator.c`의 `MT6358_SSHUB` 및 `include/linux/mfd/mt6358/registers.h`에 따른다.

`Windows/Tools/Collect-T70Display.cmd`는 Windows의
[GetSystemFirmwareTable](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsystemfirmwaretable)
로 ACPI `T7SC`를 읽는다. 36바이트 헤더 뒤에는 단계, 상태, 완료 비트,
READY 소요 시간(ms), SMC 결과가 32비트씩 있다. 상태만 부호가 있다.
단계 13은 전원 설정, 4는 클럭 보정, 8은 READY 대기, 12는 완료다.
실패한 경우 SNS0을 노출하지 않는다. `stage=ready status=-11 flags=0x0000000F`는
허브의 READY 수신 시간 초과다. 이때 `HANA67A0`과 회전·가속도·조도 센서가
함께 사라질 수 있다. G3D1 V1.08의 RV55_A는 IPI 22(메일박스 3, 슬롯 15)로
TCM 크기 `0xC0000`을 보낸다. 순정 커널은 IPI 9(메일박스 1, 슬롯 15)에도
같은 수신 함수를 등록한다. 어느 쪽에서 받든 보정과 절전 제어는 메일박스 1의
IPI 5를 사용한다. 아래 첫 시험은 순정 업데이트에서 꺼낸 원본 `scp.img` 경로를
`SCP_IMG`로 지정한다. 순정 펌웨어 안의 송수신 채널 30개와 유효 DTB의
메일박스 번호·슬롯·메시지 길이를 비교한다. 주파수 250·330·400MHz와 서로 다른
시험용 보정 코드를 한 단어에 넣어 수신 코드가 두 값을 구분하는지도 검사한다.
이 시험은 RTOS의 응답 시간이나 실제 클록 전환을 측정하지 않는다.

2026-12-26의 686ce7a2 실기 기록은 READY 772ms, 9단계(보정값 전달),
상태 -11, 플래그 0x1F였다. 순정 RV55_A는 READY를 먼저 보내고 보정 응답은
별도 작업 `slp_ipi_debug`에서 보낸다. 첫 응답은 최대 5초, 다음 응답은
각각 최대 500ms 기다린다. 응답이 도착하면 바로 다음 단계로 간다.
9단계 실패 시 `(flags >> 8) & 3`이 1·2·3이면 각각 250·330·400MHz에서
중단됐고 0이면 세부 기록이 없는 버전이다. 상태 -11일 때 비트 10이 1이면
송신 요청이 아직 남아 있었다. 실기에서 지연 시간을 확인하기 전에는 기존
시간 초과 원인을 응답 지연으로 단정할 수 없다.

실기에서는 `stage=done status=0 flags=0x000000FF`와 `HANA67A0` 시작을 확인한 뒤
태블릿의 로컬 세션에서 화면을 돌려 센서 1·27의 등록과 방향 변화를 확인한다.
회전 잠금 설정과 허브 시작 상태는 따로 확인한다. QEMU 표준 시험은 SCP 공유 영역이
없어 2단계에서 -3을 기록한다. PMIC와 SCP의 성공 경로는 아래 모의 시험으로 검사한다.

```sh
pkg=Platforms/Teclast/t70proPkg
../.venv/bin/python -B "$pkg/Tests/test-stock-scp-ready.py" "$SCP_IMG" ../analysis/stock-fdt/effective.dtb
T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware" python3 -B "$pkg/verify-mediatek.py" \
  --tests ScpBootDxeTest PmicTest --output "$HOME/out/t70pro-firmware/hub-tests.json"
```

### 키보드 덮개 잠금

덮개의 MH248은 SCP와 독립된 GPIO0 스위치다. 순정 DT와 부팅 시 핀 설정이
맞아야 `GPO0.HLRD`가 참이 된다. `GPO0._AEI`에서 양쪽 에지에 대한 깨우기
인터럽트를 GpioClx에 맡긴다. `GPO0.HLEV`는 GPIO 방향과 기능을 확인한 뒤
`0x10005200`의 최하위 비트를 읽는다. 0이면 열림, 1이면 닫힘이다.
읽을 수 없거나 출력 핀인 경우에는 닫힘을 통지하지 않는다.
`LID0._LID`의 반환값은 열림 1, 닫힘 0이다.

2026-12-26 수정 전 Windows에서 덮개를 여닫았을 때 GPIO0 인터럽트가
42회 들어오고 입력도 변했으나 Windows의 닫힘 알림은 0회였다. 기존 AML은
GPIO OpRegion의 `_REG` 연결이 없으면 항상 열림을 반환했다. 이 조건을
AcpiExec에서 재현했다. 변경한 AML은 별도 GPIO 연결 없이 입력을 읽고
두 에지에서 `Notify (LID0, 0x80)`로 상태 재조회를 요청한다.

2026-12-26 실기에서 686ce7a2와 20261226e 조합으로 GPIO0 인터럽트와 극성
전환이 각각 2회 기록됐다. 덮개 닫힘에서 화면 꺼짐 알림까지 106ms, 열림에서
화면 켜짐 알림까지 559ms였다. Kernel-Power 506과 507은 원인이 모두 `Lid`였다.
maliwddm 104의 0x95 완료 기록은 패널 상태 0→1→0(백라이트 끄기와 켜기),
두 요청의 상태는 0이었다. 대기 복귀 시 암호 요구 설정은 전원과 배터리에서 모두
켜져 있었다. 실제 로그인 화면 표시나 최대 절전 모드에서의 복귀는 확인하지 않았다.

실기 확인 때는 아래 항목을 함께 본다.

1. `MtkGpioDiag`를 `Tools/decode-input-diag.py`로 읽어 GPIO0의 `Hits`,
   `Reconfigures`, `DIN` 표본을 비교한다. 표본은 화면이 켜져 있을 때만 쌓이며
   레지스트리 반영에 최대 30초가 걸릴 수 있다.
2. [Windows 덮개 알림](https://learn.microsoft.com/en-us/windows/win32/power/power-setting-guids#guid_lidswitch_state_change)
   `GUID_LIDSWITCH_STATE_CHANGE`에서 닫힘 0과 열림 1이 전달되는지 확인한다.
3. `powercfg /qh SCHEME_CURRENT SUB_BUTTONS LIDACTION`으로 전원 연결·배터리
   각각의 동작을 확인한다. 닫았을 때의 절전과 깨어난 후의 로그인 요구는
   Windows 정책을 따른다. 모의 시험은 실기 화면 잠금과 복귀를 검증하지 않는다.

## 3. Windows 드라이버

```sh
python3 Windows/prepare-toolchain.py            # WDK/SDK NuGet 10.0.26100.6584 → Windows/Toolchain (manifest.json의 해시 확인)
python3 Windows/build.py --ufs --test           # --sd, --usb, ... 각 드라이버 빌드+모의 시험
```

MtkUfs 0.3.4.13은 Android의 UFSHCI legacy 큐 방식을 따른다.
컨트롤러의 CAP.NUTRS와 LU2의 bLUQueueDepth를 읽어 일반 블록 I/O를 최대 4개까지
동시에 낸다. 각각 독립된 DMA 버퍼와 태그를 사용한다. 같은 영역의 읽기·쓰기나
쓰기·쓰기는 순서대로 처리하고, GPT·TRIM·캐시 플러시·전원 전환은 진행 중인
I/O가 끝난 뒤 실행한다. 덤프·최대 절전 파일 기록에는 한 슬롯을 사용한다.

2027-01-01 설치 USB의 WinPE는 MtkUfs 0.3.4.14를 적재했다. 내장 UFS는
쓰기 가능으로 열렸고, LU2 큐 깊이는 4였다. 사용자 데이터 포맷에 앞서 드라이브 문자를
설정할 때 주 GPT의 LBA 1부터 3블록을 쓰려는 요청이 거부됐다. Setup에는
`0x8007045d`가 남았고 재조회한 파일시스템은 RAW였다. 당시 MtkInit은 주소와 길이만
기록했다. 같은 WinPE의 4 KiB 가상 디스크에서 캡처한 GPT 쓰기는 0.3.4.14의 검사를 통과했다.

0.3.4.15부터 `super`와 `userdata`는 원래 속성 그대로 Windows에 보인다.
짧은 순정 GPT는 기존 표가 차지하는 블록 안에서 쓰지 않는 항목을 0으로 반환한다.
MtkInit의 첫 GPT 쓰기 거부에는 `MtkUfs/GptView.h`의 이유와 해당 위치가 기록된다.
0.3.4.15 실기에서는 userdata의 NTFS 포맷이 완료됐다. super 삭제 시 Setup이
마지막 사용 가능 LBA를 `0x01DCAFFC`로 바꾼 주 GPT 쓰기(LBA 1부터 3블록)는
`MtkGptWriteLastUsable`로 거부됐고 Setup에는 `0x8007045d`가 남았다.
0.3.4.16은 Windows가 보조 GPT 배열 바로 앞까지 다시 계산한 경계로 쓰면, 주 GPT와
보조 GPT 모두에 기기에서 읽은 원래 경계를 써서 CRC를 갱신한다. 새 파티션의 시작과
끝은 원래 경계 안에 있어야 한다. 기기별 파티션과 예약 영역의 보호는 유지된다.
같은 WinPE의 4 KiB 가상 디스크에 끝쪽 예약 공간을 두고 재현한 요청은 .15에서
거부됐다. .16은 두 GPT의 원래 경계와 체크섬을 복원하고 보호 항목 59개를
바이트 단위로 유지한 채 Windows 파티션 4개를 반영했다. .16의 실기 삭제 확인은 남았다.

## 4. 시험 서명

`Windows/Tools/signing/README.md`. 저장소에 없는 Microsoft 파일(`inputs/`: WinPE
boot.wim, 부팅 파일, WDK 서명 도구)은 그 안내대로 ISO·NuGet·apt에서 갖춘다.
시험 CA 개인 키는 실행마다 새로 만들고 어디에도 올리지 않는다.

## 5. 설치 키트와 메모리

```sh
python3 Windows/Setup/make-kit.py --drivers <작업 폴더>/signed-drivers --out ~/.tmp/teclast-t70pro/install-kit-<날짜>
python3 ~/.tmp/teclast-t70pro/install-kit-<날짜>/make-usb.py --iso <Windows 11 ARM64 ISO> --disk /dev/diskN --yes
python3 Windows/Setup/test-start-t70-setup.py   # 런처·키트 검사
```

공식 ISO: Microsoft 배포 `Windows11_Client_arm64_ko-kr_26300_9457.iso`(맥 `~/Downloads`).
런처 `Windows/Setup/WoaSetup.cmd`가 실기 기록(WOA-progress.txt, WOA-devices*.txt,
WOA-setup.log)을 메모리에 남긴다.

## 6. 가상 PC 시험

`Windows/Tests/VirtualPc/`. builder에서 `make-stick*.sh`로 가상 메모리, `make-many-parts.sh`로
안드로이드식 파티션 60개 디스크를 만들고 `run-virt-tcg.py NAME stick.img target.img`
(화면은 NAME/ 아래 PNG, 키 입력은 NAME/cmd 에 `key ret` 등). 시험 폴더는 8 GB 안팎이라
확인 즉시 지운다. `woatest/`의 devcon.exe·infverif.exe 는 WDK NuGet의 arm64 도구,
`tool/woadevnode.exe`는 `tool/build.py`로 빌드.

### SD 설치의 Android 보호와 TPM

`Windows/Setup/build-signed-update.py`에 `--sd-protection`을 추가하면 기존 microSD 설치용으로
MtkUfs와 EmuTpmNv만 빌드한다. `Windows/Tools/signing/README.md`의 Mac 명령과 같은 입력을 쓴다.
이 꾸러미에는 펌웨어가 없다. TPM 시작에는 시스템 버스의 `_OSC`에서 PRM을 승인하는 DSDT가
필요하다. TPM 상태는 SD 카드의 ESP에 둔다. 메인 UFS의 GPT, Android 키 저장소와 RPMB는
이 절차에서 변경하지 않는다.

`Windows/Tests/VirtualPc/make-base.py`가 만든 `BASE/winpe.img`와 빌더의 QEMU·AAVMF,
gcc, sfdisk, mtools, dosfstools를 사용한다. 빌더에서 저장소 루트를 기준으로 실행한다.
시험 폴더는 기존 빌드 출력 아래에 새 이름으로 지정한다.

```sh
python3 -B Windows/Tests/VirtualPc/gpt-view-winpe.py --winpe BASE/winpe.img --work ~/out/t70-tpm/pe-check --trace
```

WinPE 시험은 합성 디스크에서 순정 배치의 61개 이름을 사용한다. 전부 숨김·필수로 표시한 뒤
`diskpart`에서 `nvram`과 `super` 삭제를 시도한다. 빈 공간에 시험 파티션을 하나 더 만들고
드라이버의 GPT 복원 함수를 거친 뒤, 원래 항목과 두 GPT의 CRC를 확인한다. `--plain`은
속성 변경과 삭제 요청을 생략하고 Windows가 기록한 원본을 관찰한다. 결과 확인 후 시험 폴더를 지운다.

이 시험은 Windows 설치 환경의 GPT 처리만 확인한다. MtkUfs 0.3.4.13은 유효한 GPT에서
`super`와 `userdata`를 전환 가능 영역으로 취급한다. 다른 검증된 Android/펌웨어 파티션은
GUID와 범위를 유지해야 하며, 새 GPT 항목이 해당 범위와 겹치면 거부한다. 손상되거나 검증할
수 없는 GPT는 계속 읽기 전용이다. 실제 기기에서의 전환 쓰기·부팅은 아직 확인하지 않았다.
`Windows/build.py --ufs --test`로 초기화·기본 입출력·TRIM·덤프 경로의 보호를,
`--tpm-nv --test`로 저장 도우미를 검사한다. 실제 부팅에서의 UFS 전환 쓰기와 재부팅·Android 복구는
아직 확인하지 않았으며 디스크 번호는 고정하지 않는다.

### 20261228e 센서 코드 10 수정

`~/out/t70-woaupdate-20261228e/T70-Update-20261228e.zip`은
`MtkSensors 0.2.4.15`와 `MtkSpm 0.1.2.22`를 포함한다.
실기에서 20261228c의 센서 드라이버는 코드 10과 `0x80070005`를 기록했다.
깨움 성공과 D0 진입 횟수는 0이었다. 실기의 SPM 장치 ACL에 UMDF 쓰기 권한이 등록돼 있음을 확인했다.

새 SPM은 센서 인터페이스의 파일 열기와 종료를 직접 처리한다. 센서 드라이버는 장치 ACL 아래에서
해당 연결을 열고, 진단 버전 4에 연결 열기 상태와 깨움 IOCTL 요청 횟수를 구분해 기록한다.
로그 정리본 20261228d의 버전을 바탕으로 패키징했다. 센서의 실제 READY 응답과 회전은 기기 확인이 남았다.

### 20261228c 센서 허브 READY 복구

`~/out/t70-woaupdate-20261228c/T70-Update-20261228c.zip`에는
`MtkSensors 0.2.4.14`와 `MtkSpm 0.1.2.21`이 들어 있다.
UEFI의 SCP 기동이 완료된 실기에서 Windows가 READY를 보내고 5초 동안 응답을 받지 못했다.
새 드라이버는 순정 Android의 송신 경로에 맞춰 SPM0에 SCP A 깨움 요청을 하고
메일박스 송신 뒤 해제한다. 기존 펌웨어에 있는 SPM0 리소스를 사용한다.
`Collect-T70Display.cmd`에서 센서 허브 기동 상태, READY, 깨움·해제 상태와 방향 센서 등록을 확인한다.

그래픽은 실기에서 사용 중이던 `maliwddm`·`mtkvcu` 1.0.112.0,
모뎀은 `MtkMdm`·`MtkMdmNet` 0.1.5.44다.
ARM64 센서·SPM 모의 시험과 가상 Windows의 새 설치·20261228b에서의 갱신을 통과했다.
실기에서 새 센서 드라이버의 READY 응답과 자동 회전은 확인이 남았다.

### 20261228b 그래픽과 모뎀 갱신

`~/out/t70-woaupdate-20261228b/T70-Update-20261228b.zip`은 20261228a를 바탕으로
`maliwddm`·`mtkvcu` 1.0.111.0(`wddm-mali-g52`의 `134cb42`)과
`MtkMdm`·`MtkMdmNet` 0.1.5.43(Windows `c81545f`)을 합친 28개 패키지다.
가상 Windows ARM64에서 새 설치와 20261228a에서의 갱신을 시험했다.
다시 시작한 뒤 그래픽과 모뎀 버전, 커널 바이너리와 카탈로그 8개 서명을 확인했다.
카메라 보정용 UEFI 빌드는 20261228a 출력의 `Firmware/`에 있다.

### 20261228a 카메라 CSI 보정과 상시 타이머

빌더의 `~/out/t70-woaupdate-20261228a/T70-Update-20261228a.zip`은
20261227h의 그래픽 109 세트에 MtkCameraHub 0.1.3.7과 MtkSystTimer 0.1.0.1을 합친
시험 서명 통합본이다. Windows 변경은 `fa79402`, 카메라 ACPI는 `0fcb694`다.
가상 Windows에서 28개 패키지를 설치하고 재시작 뒤 새 두 버전을 드라이버 저장소에서 확인했다.
ZIP 135개 파일의 해시를 확인했다.
다음 통합 소스 빌드에는 `build-signed-update.py --with-systimer`와 HAL 확장 시험 인증서를 지정한다.

후면 OV13855는 CSI1에 붙는다. 기존 기기의 기록에서 CAMSV2 `IMGO_ERR`와 첫 프레임
시간 초과가 발생했고 Windows 카메라가 전면 OV08D10을 열었다. 순정 MT6789 카메라 HAL의
`getCsiEfuseData`에 맞춰 `CAMS.CTRM`이 LK devinfo의 `0x1A8`부터 세 보정 워드를 내준다.
새 펌웨어와 허브가 함께 있어야 보정값을 적용한다. 허브 진단 이벤트 14로 적용한 CSI 포트를 확인한다.

`ACPI\HANA67D0`은 MT6789 상시 깨우기 타이머의 설치 장치다. 패키지가 `HalExtMtkSyst.dll`과
CSRT의 MTKS 그룹에 맞는 등록 정보를 설치한다. 카탈로그 및 DLL 시험 서명을 검증했다.
가상 T70의 UEFI 부팅 선택까지 확인했다. 전후면 첫 프레임과 Windows 부팅 후 타이머 등록은
기기 확인이 남았다. 가상 부팅용 UEFI 빌드는 같은 출력의 `Firmware/`에 있다.
설치용 `boot_b`를 만들려면 직전 개발용 64 MiB 이미지가 필요하다.

### 20261227g 자동 회전과 후면 카메라 선택

`T70-Update-20261227g.zip`은 f의 드라이버 26개에 `MtkSensors` 0.2.4.13을 합쳤다. 그래픽은 f와 같은 108이고, SD 보호 0.2.15.15와 카메라 색 보정 0.1.0.5를 포함한다. Windows 소스는 `8a152ca`이다. 기준 `boot_b`는 `82df7aaf`이고 ZIP에는 Windows 업데이트만 들어 있다.

```sh
out="$HOME/out/t70-woaupdate-20261227g"
python3 -B Windows/MtkSensors/build.py --output-dir "$out/build/MtkSensors"
python3 -B Windows/Tools/build-checks.py --only T70CameraPreference.c --output-dir "$out/build/camera"
```

센서 INF와 DLL은 기존 시험 인증서로 서명한다. f의 `AllFiles.sha256`과 인증서를 확인하고 `Drivers/MtkSensors`를 교체한다. `Diagnostics`에 `T70CameraPreference.exe`와 `Set-T70RearCamera.cmd`를 추가한다. `Checks.sha256`과 `Files.sha256`, `AllFiles.sha256`을 다시 만든다. f의 원본 ZIP SHA-256은 `edfcbb23a5c8382b99c776b5029891295b93e98a95bda06236e9052588a73096`이다. g의 ZIP SHA-256은 `2be18237c47195982f98eef4705a724b7454ab3910d88e1c551904755887f096`이다.

가상 Windows ARM64에서 새 설치와 e·f에서 직접 갱신한 뒤 INF 27개와 주요 SYS·DLL 8개를 확인했다. 회전 실기 점검에는 `Diagnostics\Collect-T70Display.cmd`를 사용한다. 후면을 기본값으로 정하려면 `Diagnostics\Set-T70RearCamera.cmd`를 관리자 권한으로 실행한다. 이 도구는 Windows SetupAPI로 시스템의 비디오 카메라 인터페이스 기본값을 설정한다. 카메라를 직접 선택하는 앱에서는 해당 앱의 카메라 선택을 사용한다.

### 20261227e SD 쓰기 복구와 카메라 통합본

`T70-Update-20261227e.zip`은 [Windows 소스 b5de7f5](https://github.com/t70-pro-multi-os/windows-t70pro-driver/commit/b5de7f595ccd178b8b8507b027da7de30b961b3e)에 대응한다. 20261227b·c·d의 SD 드라이버에는 쓰기가 끝나기 전에 카드 초기화를 시도할 수 있는 경로가 있다. 아래 이전 세트의 설명은 이력 확인용이다.

| 항목 | 버전 |
|---|---|
| SD 호스트 | MtkSd 0.2.15.15 |
| 카메라와 허브 | MtkCamera 0.1.0.5, MtkCameraHub 0.1.3.6 |
| 모뎀 | MtkMdm과 MtkMdmNet 0.1.5.41 |
| 그래픽과 영상 | maliwddm과 mtkvcu 1.0.107.0 |
| 전력과 보안 장치 | MtkCpu 0.1.5.12, MtkThermal 0.1.6.9, EmuTpmNv 0.1.0.2 |

기준 부팅 이미지는 `t70pro-boot_b-20261226-82df7aaf.img`다. 드라이버 ZIP에는 부팅 이미지가 없다. 설치 전 손상된 원본 카드의 데이터가 필요하면 먼저 보존한다. 새 설치에는 정상 매체를 사용한다.

```sh
out="$HOME/out/t70-woaupdate-20261227e"
python3 -B Windows/build.py --sd --test --output-dir "$out/build/tests"
python3 -B Windows/build.py --sd --output-dir "$out/build/sd"
python3 -B Windows/Setup/test-index-update.py
python3 -B Windows/Setup/test-build-set.py
```

[서명 절차](../../../Windows/Tools/signing/README.md)를 사용한다. d에서 변경된 패키지는 MtkSd 하나다. d의 압축 파일이 없으면 c의 다른 25개 패키지에 캡처 0.1.0.5와 SD 0.2.15.15를 같은 시험 인증서로 서명해 합친다. 이전 세트에서 파일을 가져올 때는 해당 세트의 `AllFiles.sha256`, 인증서, [드라이버별 실행 코드 해시](../../../Windows/Setup/shipped-versions.json)를 대조한다. d와 같은 방식으로 세트 설명과 색인을 작성하고 아래 검사를 실행한다.

```sh
python3 -B Windows/Setup/index-update.py "$out/WoaUpdate" --check
(cd "$out/WoaUpdate" && sha256sum --check --strict --quiet AllFiles.sha256)
```

최초 ZIP은 121264459바이트이며 SHA-256은 `9e415de6278c02f6db6f5e9ce15243d5c5280cc6dbe55e89460afca4400cd68e`이다. 128개 파일이 있는 시험 서명본이다. 격리한 Windows ARM64에서 새 설치와 20261227a·b·c·d 각 세트에서 직접 갱신한 뒤 모든 경우에 INF 27개와 주요 SYS 7개가 일치했다.

`MtkSlot`의 값 `0x535800FD`는 쓰기 또는 지우기 완료가 확인되지 않아 카드 재초기화를 중단한 경우다. [진행 기록 해석기](../../../Windows/Tools/records/decode-progress.py)와 [슬롯 기록 해석기](../../../Windows/Tools/records/decode-woaslot.py)가 구분한다. 이 값만으로 매체의 물리 손상이나 파일 시스템 손상을 진단할 수 없다.

### 20261227b 카메라 및 모뎀 업데이트

같은 Windows 소스 `6f5c375`에서 아래처럼 빌더 회귀 검사를 실행한다. 태블릿에서 카메라를 열거나 모뎀을 재기동하지 않는다. 실행할 때마다 `--output-dir`에는 새 빌드 경로를 사용한다.

```sh
python3 -B Windows/MtkCamera/build.py
python3 -B Windows/MtkWwan/build-mdm.py --test-cooling --output-dir ~/out/t70-mdm-check
python3 -B Windows/MtkWwan/test-ring.py
python3 -B Windows/Setup/test-index-update.py
python3 -B Windows/Setup/test-build-set.py
```

`Windows/Setup/build-signed-update.py`의 통합 경로는 MtkCameraHub 0.1.3.6, MtkMdm·MtkMdmNet 0.1.5.41과 MtkSd 0.2.15.14를 포함한다. `MtkMdmNet`은 MtkMdm 빌드 폴더의 동명 하위 디렉터리에서 가져온다. 시험 서명 절차는 [Windows 서명 문서](../../../Windows/Tools/signing/README.md)를 따른다. GPU 106은 `--gpu-drivers`로 106의 maliwddm·mtkvcu 쌍을 지정한다. 이전 세트에서 나머지 파일을 재사용할 때는 `AllFiles.sha256`과 대조하고 인증서가 동일한지 먼저 확인한다.

기준 `boot_b`의 SHA-256은 `30343bd8e06cf3206c735121664aece4b40f236f3bc27c581a02f3d9248c4b15`이며 20261227a와 같다. 업데이트 ZIP에는 펌웨어나 덤프가 없다. `Install.cmd`가 드라이버를 예약하고 Windows 다시 시작 시 적용한다. `Cellular.msix`는 별도 설치하는 선택 항목이다. 최종 폴더에서 [색인 검사](../../../Windows/Setup/index-update.py)의 `--check`와 `AllFiles.sha256` 전체 검증을 실행한다.

카메라의 `MtkCameraHubDiag`는 장치 `HANA67AF`의 Device Parameters에서 읽는다. [해석기](Tools/decode-camera-diag.py)의 이벤트 13은 CAMSV 오류 비트와 발생 시점을 기록하며, detail 0은 종료, 1은 첫 프레임 재시도, 2는 촬영 중 복구다. 이전 부팅 오류는 현재 레코드와 구분한다. [덤프 해석기](../../../Windows/Tests/VirtualPc/verify/read-dump.py)는 당시 드라이버 세트와 같은 커널 심볼을 사용한다. 원본 덤프와 물리 주소는 저장소에 넣지 않는다.

### 20261227d 전면 카메라 조명 색 보정

`Windows`의 `384680e`에서 `MtkCamera` 0.1.0.5와 호스트 검사를 함께 빌드한다. `MtkCameraHub` 0.1.3.6을 포함한 20261227c의 나머지 26개 패키지는 그대로 사용한다. 그래픽은 `wddm-mali-g52`의 `a08222697a08`에서 만든 maliwddm·mtkvcu 107 쌍이다. 기준 펌웨어는 20261227b와 동일한 `82df7aaf`다.

```sh
out="$HOME/out/t70-woaupdate-20261227d"
python3 -B Windows/MtkCamera/build.py --output-dir "$out/build/MtkCamera"
```

새로 만든 `build/MtkCamera/MtkCamera`의 INF와 SYS를 [기존 절차](../../../Windows/Tools/signing/README.md)로 시험 서명한다. [배포 이력](../../../Windows/Setup/shipped-versions.json)과 실행 코드 해시가 일치해야 한다. 기준 c의 ZIP SHA-256은 `4867666e162673c637a2967c10b38d33541e99f1a3bdf63b4dde6d9f6abcd49c`이다. 기준의 파일별 해시와 서명 인증서를 확인하고 `Drivers/MtkCamera`만 교체한다. [색인 생성기](../../../Windows/Setup/index-update.py)의 `write_update_files`로 설치 프로그램과 세트 설명, 색인을 만들고 `AllFiles.sha256`을 다시 작성한다. 각 줄에는 SHA-256, 공백 두 칸, 루트 기준 경로를 쓴다. 목록 자체는 제외한다.

```sh
python3 -B Windows/Setup/index-update.py "$out/WoaUpdate" --check
(cd "$out/WoaUpdate" && sha256sum --check --strict --quiet AllFiles.sha256)
```

최초 배포 ZIP의 SHA-256은 `846d1cf1b153e17f08f9f8321c059a5822f09b81caae9e0dcda68bbf5f45a087`이다. ZIP 최상위에 `Install.cmd`가 있으며 128개 파일 중 c와 달라진 것은 캡처 INF·SYS·CAT와 `Files.sha256`, `AllFiles.sha256`, `Set.txt`다. 격리한 Windows ARM64에서 새 설치와 b·c 각각에서 d로 갱신한 뒤 재부팅했다. 세 경우 모두 드라이버 저장소에서 INF 27개와 캡처·허브·모뎀 두 개·SD·그래픽 두 개의 SYS 7개가 배포 파일과 일치했다. 이 검사는 실물의 카메라 동작을 판정하지 않는다.

## 7. 실기 기록 읽기

`Windows` 저장소에서 `python3 -B Tools/build-checks.py --output-dir "$HOME/out/t70-tpm" --emulated`로
진단 묶음을 만든다. `Checks.sha256`에 적힌 파일 11개가 진단 도구다. `WoaUpdate`는 별도 설치 세트다.
[Windows 진단 안내](../../../Windows/Tools/README-diagnostic-coverage.md)에 판정 기준이 있다.

- 태블릿의 로컬 Windows 데스크톱에서 `Check-T70.cmd`를 실행한다. TPM, 내장 디스크 보호,
  ARM64·x64·x86 앱별 DirectDraw와 D3D9, Direct2D 결과가 파일로 남는다.
  `IsReadyInformation`은 로컬 관리자 권한이 필요하므로 권한 부족과 장치 오류를 구분한다.
- CPU 요청과 칩·보드 온도는 `Collect-T70Cpu.cmd`에서, Mali 메모리 상한, 화면 전원 전환과
  센서 기록은 `Collect-T70Display.cmd`에서 따로 확인한다. 두 도구는 기본 진단과 별개다.
- 가상 Windows에서 소프트웨어 렌더링도 BLT, HAL 생성과 픽셀 비교가 성공했다.
  그 결과만으로 실기 Mali 가속이라고 판단하지 않는다. `Tools/T70GraphicsCheck.cpp`가
  검사한 해당 아키텍처용 Mali DLL과 진입점까지 대조한다.

`Windows/Tools/records/`:
`decode-progress.py WOA-progress.txt <그 판 MtkUfs Driver.c>`,
`decode-woainit.py WOA-devices.txt <MtkUfs Driver.c>`,
`decode-woaslot.py WOA-devices.txt <MtkSd Driver.c>`(줄 번호는 그 판 소스와만 맞으니
시험한 판의 Driver.c 사본을 함께 둔다).
`decode-smbios.py WOA-devices.txt`는 펌웨어가 넘긴 SMBIOS 표(시스템·프로세서 문자열)를 푼다.
`sdcmd.py`는 sdport.sys 명령 틀 해석,
`pdbinfo.py`·`symva.py`는 Microsoft 기호(PDB)로 주소 이름 붙이기.

한 회차 기록을 한 번에 모아 푸는 도구는 `Platforms/Teclast/t70proPkg/Tools/woa-records.py`이다.
`python3 -m venv ~/teclast-t70pro/.venv && ~/teclast-t70pro/.venv/bin/pip install regipy python-evtx`로
만든 venv 하나로 맥과 빌더 어디서든 돌린다(타인에게서 받은 기록을 볼 때는 `python -I`로 실행).

    ~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/Tools/woa-records.py <Windows 파티션 루트> --out <출력 폴더> [--since YYYY-MM-DDTHH:MM]

입력 폴더는 읽기만 하고, SYSTEM 거래 기록(LOG1/LOG2)을 적용한 하이브, decode-*-diag.py 전부의
풀이, Enum\ACPI\HANA*·Enum\USB 장치 목록, System/Application 이벤트 기록(한 줄 한 이벤트,
마지막 부팅 구간과 종료·절전·충돌 요약), WoaUpdate pnputil 기록(UTF-8로 바꾸고 "devices with
problems" 부분)을 출력 폴더의 report.txt 하나로 모은다. 이벤트 한 줄 풀이만 따로 볼 때는 같은
폴더의 `evtx2txt.py`(python-evtx)를 쓴다.

## 8. 저장소 밖 입력 (환경)

- 순정 펌웨어: Teclast T70 Pro V1.08 공식 RAR. 소유자가 보관하며 도구에는 `--rar <경로>`로
  넘긴다. 순정 DT 대조용 `merged.dts`는 그 안 dtb/dtbo를 `dtc`로 풀어 만든다.
- 순정 vendor 이미지: `Windows/Setup/build-signed-update.py`가 GNSS 꾸러미에 넣을 `libmnl.so`와
  `MNL_Config.xml`을 순정 vendor_a의 erofs 이미지에서 꺼낸다. 기본값은 Halium 트리의
  `~/work/halium-16/vendor/teclast/t70pro/images/vendor.img`이고, 다른 곳에 있으면
  `--stock-vendor <경로>`로 넘긴다. 두 파일은 SHA-256으로 확인한다(`stage-gnss-package.py`).
  이미지가 없으면 같은 RAR의 super에서 vendor_a를 다시 꺼낸다.
- 순정 LK 본문 `~/teclast-t70pro/analysis/lk/lk.bin`: `verify-boot.py`의 마지막 경우와
  `Tests/verify-display-binary.py`, `Tools/prepare-ram-boot.py`가 읽는다. 같은 RAR의 lk 이미지에서
  첫 부분(lk)만 꺼낸 것으로 805888바이트, SHA-256
  `05e0155f32c46109cad92b46e65d4943852b91c84d19c99d2e52d49443cf33b4`이다. t70pro-lk 저장소가
  순정 이미지를 풀어 만드는 `out/stock/00-lk.bin`과 같은 파일이므로 그 파일을 가리키는 링크로 둔다.
- 순정 모듈·펌웨어 모음(`analysis/stock-binaries`)도 같은 공식 RAR에서 만든다.
  `prepare-stock-binaries.py --rar <RAR 경로>`가 RAR 안의 super/vendor_boot/boot를
  임시 작업 폴더에 풀고(simg2img), super의 LP 표를 검증한 뒤 vendor_a의 /firmware,
  vendor_dlkm_a·system_dlkm_a·odm_dlkm_a·vendor_boot 램디스크의 모듈을
  `dump.erofs`와 CPIO 읽기로 꺼내 매니페스트 두 개와 함께 쓴다. 검증을 통과한
  순정 Image는 `analysis/stock-kernel-image`로 남기고, GNSS 사용자 공간 일곱
  파일(`mnld`, MT6789 `libmnl.so`, 서비스·구현 라이브러리)은 `vendor_a_gnss/`에
  정규 파일만 기록해 `gnss-userspace.json`에 출처를 남긴다. 스파스 이미지 사본은
  작업 폴더와 함께 지우고, 출력에는 논리 파티션 사본을 두지 않는다. 기기 백업
  폴더는 열지 않는다. `inspect-stock-kernel.py`는 `analysis/stock-kernel-image`
  사본을 먼저 해시로 검증하고, `platform-modules.py --stock-source <RAR 경로>`는
  같은 RAR에서 원본 모듈 목록 전체를 다시 검사한다. 두 경로 모두 기존 검증 규칙과
  해시 고정을 그대로 유지한다.
- 문서: `Platforms/Teclast/t70proPkg/Docs/` (드라이버 감사 driver-audit-20261129.md 등).
- mtkclient: 프리로더/DA를 쓰는 도구(`preloader-ram-probe.py`, `preloader-stock-return.py`,
  `run-lk-ram-boot.py`, `fastboot-ram-boot.py`)는 bkerler/mtkclient
  `118a000a83ea31c4f427fe5225abfe964546e05e`에 `Tools/mtkclient-118a000-portconfig.patch`를
  얹어 쓴다. 이 커밋의 `Mtk.setup()`은 `default_ids`를 목록처럼 돌지만 실제로는
  `{vid:{pid:iface}}` 사전이라, vid/pid(0x0e8d/0x2000)를 지정하면 TypeError가 난다.
  ```sh
  git clone https://github.com/bkerler/mtkclient && cd mtkclient
  git checkout 118a000a83ea31c4f427fe5225abfe964546e05e
  git apply <Mu-Silicium>/Platforms/Teclast/t70proPkg/Tools/mtkclient-118a000-portconfig.patch
  ```
  도구에는 `--vendor` 또는 `T70_MTKCLIENT_VENDOR`로 이 폴더를 넘긴다.
- 기기 원본 덤프는 소유자가 저장소 밖에 보관한다. README, `GkiHandoff/prepare.py`,
  `Linux/platform-modules.py`, `FastbootRamBootTest.py`는 아직 옛 경로
  `~/.tmp/teclast-t70pro/device-backup/`을 기본값으로 쓰므로, 덤프 경로를 인자로 넘긴다.

### Weston 빌드 기록과 초기 사용자 공간 복구

맥에서 OrbStack의 builder 루트를 열고 그 아래 `home/builder/teclast-t70pro`에서
실행한다. `desktop.py`는 프로젝트에서 세 단계 위를 Linux 시스템 루트로 쓴다.
`MTK_MALI_ZIG`는 맥용 Zig 실행 파일의 절대 경로로 지정한다. Apple Clang,
Homebrew의 Meson·Ninja·pkg-config·glslc, `tools/native-macos/ld.lld`,
`tools/wayland/build/src/wayland-scanner` 1.24.0과 Weston 소스가 필요하다.

```sh
pkg=Mu-Silicium/Platforms/Teclast/t70proPkg
lock=Mu-Silicium/Resources/Scripts/with-build-lock
python3 -I -B "$pkg/Linux/desktop.py" plan
"$lock" T70Pro 'Stage Weston dependencies' -- python3 -I -B "$pkg/Linux/desktop.py" deps
"$lock" T70Pro 'Cross-build and qualify Weston' -- python3 -I -B "$pkg/Linux/desktop.py" build
```

- 패키지 버전이 바뀌어 파일이 충돌하면 이전 폴더를 보존하고 빈 폴더에 다시 푼다.
  Weston은 `tools/linux-desktop-deps`, BlueZ와 Wi-Fi는 `tools/linux-radio-deps`를 쓴다.
- builder에 설치된 패키지를 재사용할 때도 `runtime_catalog()`는
  `usr/bin/fc-cache`와 `usr/lib/aarch64-linux-gnu/gbm/dri_gbm.so`를
  `tools/linux-desktop-deps` 아래에서 찾는다. 빠진 파일만 builder의 같은 경로에서
  가져와 SHA-256을 대조한다. PanVK는 `mesa/build-woa-panvk/src/panfrost/vulkan/libvulkan_panfrost.so`에서 찾는다.
- `build`는 마지막에 `qualify`를 호출한다. 컴파일이 끝난 뒤 실행 파일 확인 단계만
  다시 할 때는 마지막 명령의 `build`를 `qualify`로 바꾼다.
  `analysis/linux-desktop-build.json`과 함께 `Build/t70proPkg/LinuxDesktop`,
  두 `linux-desktop-*.ini`, 의존 파일과 해당 소스를 보존한다.

builder에서는 `Linux/README.md`에 따라 `linux-platform-modules.json`의
`payload_extra_roots`를 모두 넘겨 모듈 CPIO를 만든다. `Linux/Tests/test_desktop_startup.py`를
실행한 뒤 `Linux/build-early-userspace.py`와 `Tests/test-early-userspace.py`를 차례로 실행한다.
빌드가 `Applications/LinuxBoot/BootPayload.h`의 크기와 해시를 바꾸므로 별도 작업 공간에서
해당 헤더와 이미지, 모듈 CPIO 및 감사 보고서를 한 세트로 검사한다.
