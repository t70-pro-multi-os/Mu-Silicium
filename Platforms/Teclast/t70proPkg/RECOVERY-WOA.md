# T70 Pro Windows(WOA) 작업 복구 안내

맥의 `~/.tmp`와 OrbStack 가상머신(`builder`)이 통째로 지워져도 다시 만들 수 있게,
무엇이 어디에 있고 무엇을 새로 갖춰야 하는지 적는다.

## 저장소

| 저장소 | 원격 | 내용 |
|---|---|---|
| Mu-Silicium | `https://github.com/t70-pro-multi-os/Mu-Silicium` 갈래 `t70pro` | UEFI 펌웨어, ACPI(하위 모듈 Silicium-ACPI), Windows 드라이버, 설치 키트, 서명·시험 스크립트, 이 안내 |
| Silicium-ACPI | `https://github.com/t70-pro-multi-os/Silicium-ACPI` | T70 DSDT 등 (Mu-Silicium 하위 모듈) |
| t70pro-boot-switch | `git@git.hanast.dev:lexia/t70pro-boot-switch.git` (비공개) | 부팅 선택·ESP·GPT·DSDT 오프라인 검사 도구 |

Mu-Silicium은 `git push` 하지 않는다. 로컬에서 커밋한 뒤
`Platforms/Teclast/t70proPkg/Tools/publish-mu-silicium.sh --push`가 맥 홈 폴더 이름을
지운 커밋 하나로 공개 갈래에 올린다(로컬 이력은 맥 밖으로 나가지 않음).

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
T70_BUILD_OUTPUT=Build/<이름> bash Platforms/Teclast/t70proPkg/build.sh firmware
T70_BUILD_OUTPUT=Build/<이름> bash Platforms/Teclast/t70proPkg/build.sh firmware-trial   # QEMU 시험판
~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/verify-mediatek.py            # 펌웨어 단위 시험
~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/Tests/Qemu/verify-qemu.py --output O --build-dir B --ufs
```

boot_b 이미지(64 MiB, AVB 서명 없음 꼬리말)와 기기 쓰기:
`Platforms/Teclast/t70proPkg/Tools/flash-boot-b.sh` (기기 쓰기는 매번 주인 승인).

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
런처 `Windows/Setup/StartT70Setup.cmd`가 실기 기록(T70-progress.txt, T70-devices*.txt,
T70-setup.log)을 메모리에 남긴다.

## 6. 가상 PC 시험

`Windows/Tests/VirtualPc/`. builder에서 `make-stick*.sh`로 가상 메모리, `make-many-parts.sh`로
안드로이드식 파티션 60개 디스크를 만들고 `run-virt-tcg.py NAME stick.img target.img`
(화면은 NAME/ 아래 PNG, 키 입력은 NAME/cmd 에 `key ret` 등). 시험 폴더는 8 GB 안팎이라
확인 즉시 지운다. `t70test/`의 devcon.exe·infverif.exe 는 WDK NuGet의 arm64 도구,
`tool/t70devnode.exe`는 `tool/build.py`로 빌드.

## 7. 실기 기록 읽기

`Windows/Tools/records/`:
`decode-progress.py T70-progress.txt <그 판 MtkUfs Driver.c>`,
`decode-t70init.py T70-devices.txt <MtkUfs Driver.c>`,
`decode-t70slot.py T70-devices.txt <MtkSd Driver.c>`(줄 번호는 그 판 소스와만 맞으니
시험한 판의 Driver.c 사본을 함께 둔다). `sdcmd.py`는 sdport.sys 명령 틀 해석,
`pdbinfo.py`·`symva.py`는 Microsoft 기호(PDB)로 주소 이름 붙이기.

## 8. 저장소 밖 입력 (환경)

- 순정 펌웨어: 맥 `~/Downloads`의 Teclast T70 Pro V1.08 RAR. 순정 DT 대조용
  `merged.dts`는 그 안 dtb/dtbo를 `dtc`로 풀어 만든다.
- 문서: `Platforms/Teclast/t70proPkg/Docs/` (드라이버 감사 driver-audit-20261129.md 등).
