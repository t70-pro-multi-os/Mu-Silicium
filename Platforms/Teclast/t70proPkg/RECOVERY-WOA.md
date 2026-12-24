# T70 Pro Windows(WOA) 작업 복구 안내

맥의 `~/.tmp`와 OrbStack 가상머신(`builder`)이 통째로 지워져도 다시 만들 수 있게,
무엇이 어디에 있고 무엇을 새로 갖춰야 하는지 적는다.

## 저장소

| 저장소 | 원격 | 내용 |
|---|---|---|
| Mu-Silicium | `https://github.com/t70-pro-multi-os/Mu-Silicium` 갈래 `t70pro` | UEFI 펌웨어, ACPI(하위 모듈 Silicium-ACPI), Windows 드라이버(하위 모듈 `Windows/`), 이 안내 |
| windows-t70pro | `https://github.com/t70-pro-multi-os/windows-t70pro` 갈래 `main` | Windows 드라이버, 설치 키트, 서명·시험 스크립트 (Mu-Silicium 하위 모듈 `Windows/`, 2026-12-20에 이력째로 분리) |
| wddm-mali-g52 | `https://github.com/t70-pro-multi-os/wddm-mali-g52` 갈래 `t70pro` | Mali-G57 화면·GPU 드라이버와 mtkvcu, 진단 기록 해석기 |
| mu_basecore | `https://github.com/t70-pro-multi-os/mu_basecore` 갈래 `t70pro` | UiApp 펌웨어 설정 화면 (하위 모듈 `Mu_Basecore/`) |
| Silicium-ACPI | `https://github.com/t70-pro-multi-os/Silicium-ACPI` | T70 DSDT 등 (Mu-Silicium 하위 모듈) |
| t70pro-boot-switch | `git@git.hanast.dev:lexia/t70pro-boot-switch.git` (비공개) | 부팅 선택·ESP·GPT·DSDT 오프라인 검사 도구 |

Mu-Silicium은 `git push` 하지 않는다. 로컬에서 커밋한 뒤
`Platforms/Teclast/t70proPkg/Tools/publish-mu-silicium.sh --push`가 맥 홈 폴더 이름을
지운 커밋 하나로 공개 갈래에 올린다(로컬 이력은 맥 밖으로 나가지 않음).
Windows 드라이버는 `Windows/`(windows-t70pro)에 커밋해 맥에서 그 저장소의 `main`에 바로
`git push`한 뒤, Mu-Silicium에서 `Windows`가 가리키는 커밋을 커밋하고 위 스크립트로 올린다.
스크립트는 그 커밋이 원격에 있는지, 그 트리에 맥 홈 폴더 이름이 없는지 확인한다.

## 장비에서 Windows 소스 대조

기존 Mu-Silicium 작업 폴더에서 `t70pro`를 갱신한 뒤 다음 명령으로 공개 커밋에 고정된 소스를 받는다.

```sh
git submodule sync -- Windows Silicium-ACPI Mu_Basecore
git submodule update --init -- Windows Silicium-ACPI Mu_Basecore
```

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

가상 카드에서 쓰기, 재읽기, 원상 복구와 전체 해시를 검사한다. 실기에서는 같은
펌웨어로 Windows를 시작하고 최대 절전에 들어갔다가 이전 세션이 이어지는지 확인한다.
`AttemptResume`을 지우면 저장된 세션을 건너뛰므로 복귀 성공을 검증할 수 없다.

에뮬레이션 TPM 엔진 원본(ms-tpm-20-ref)은 저장소에 없다.
`build.sh`가 `EmuTpmPkg/Library/TpmRefLib/prepare-source.py --locked`로 고정 커밋을
저장소 옆 `tpm-sources/`에 받고 sha256을 확인한다. 처음 빌드할 때는 네트워크가 필요하다.
호스트 시험은 `python3 -B Platforms/Teclast/t70proPkg/EmuTpmPkg/Tests/run-host-tests.py`이다.
꾸러미 tpm2-tools, libtss2-tcti-mssim0t64, acpica-tools, libssl-dev가 필요하다.
Windows 쪽 저장 도우미는 `python3 Windows/build.py --tpm-nv [--test]`로 빌드한다.
설계는 `Docs/emulated-tpm.md`.

boot_b 이미지(64 MiB, AVB 서명 없음 꼬리말)와 기기 쓰기:
`Platforms/Teclast/t70proPkg/Tools/flash-boot-b.sh` (기기 쓰기는 매번 주인 승인).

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
실패한 경우 SNS0을 노출하지 않는다. QEMU 표준 시험은 SCP 공유 영역이
없어 2단계에서 -3을 기록한다. PMIC와 SCP의 성공 경로는 아래 모의 시험으로 검사한다.

```sh
pkg=Platforms/Teclast/t70proPkg
T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware" python3 -B "$pkg/verify-mediatek.py" \
  --tests ScpBootDxeTest PmicTest --output "$HOME/out/t70pro-firmware/hub-tests.json"
```

## 3. Windows 드라이버

```sh
python3 Windows/prepare-toolchain.py            # WDK/SDK NuGet 10.0.26100.6584 → Windows/Toolchain (manifest.json의 해시 확인)
python3 Windows/build.py --ufs --test           # --sd, --usb, ... 각 드라이버 빌드+모의 시험
```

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

`gpt-view-winpe.py --sign-dir <서명 작업 폴더> --work <빈 폴더> [--trace]`: MtkUfs가 안드로이드
파티션을 숨김·펌웨어는 필수로 보여 주는 방식(`Windows/MtkUfs/GptView.h`)을 격리 WinPE로
확인한다. 순정 배치 61개 파티션으로 WinPE가 문자를 주지 않는지, diskpart가 nvram 삭제를
거부하고 super는 지우는지, 파티션 표를 다시 쓴 뒤 드라이버가 되돌린 결과(머리말 바로잡기
포함)가 유효하고 남은 항목이 바이트 단위로 같은지 본다. `--trace`는 QEMU 쓰기 기록으로
Windows의 파티션 표 쓰기 모양을 보여 준다. `--plain`은 드라이버 없이 같은 디스크.

## 7. 실기 기록 읽기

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
