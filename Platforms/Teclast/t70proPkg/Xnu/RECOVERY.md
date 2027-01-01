# T70 Pro XNU 빌드와 복구

## 어느 단계까지 동작하는가

| 대상 | 확인한 동작 | 남은 문제 |
| --- | --- | --- |
| 공통 | T70 Pro 순정 DTB와 오버레이를 재합성하고 CPU 8개, GICv3, PSCI SMC, 타이머 13 MHz를 확인했다. | 실기기의 런타임 예약 메모리, GOP, GIC와 타이머를 검증해야 한다. |
| iPadOS 17 계열과 macOS 14 기본 커널 | ARM64 커널 두 개를 링크했다. QEMU에서 Cortex-A55와 A76을 각각 한 개씩 사용해 4 KiB MMU, POST와 PRNG 준비를 확인했다. | 두 기본 커널은 Image4 공급자가 없어 BSD 진입 전에 멈춘다. |
| iPadOS 17.7.11 (21H461) 모듈 시험 | 가상 디스크에서 HFS+를 읽기 전용으로 연결했다. PID 1이 /sbin/launchd를 실행하려다 빈 볼륨에서 ENOENT로 중단됐다. | 사용자 프로그램을 실행하지 못했다. 빈 루트에는 /dev 마운트 지점도 없다. |
| T70 가상 보드와 21H461 외장 이미지 | USB에서 MUSB 인계, RAM Data seed, trust cache와 원본 208바이트 SystemVolume payload를 확인했다. | APFS OS superblock은 sealed=false, snapshots=0이다. root-snapshot-name이 없어 APFS가 EAUTH (80)으로 중단하고 launchd에는 도달하지 않는다. |
| macOS 14.6.1 (23G93) 설치본, arm64e Cocoa QEMU | USB에서 APFS 스냅샷 XID 43의 루트 해시를 검증했다. 원본 trust cache 세 개를 로드했고 PID 1 launchd가 실제 Preboot 볼륨과 그룹 디렉터리를 열었다. | Cryptex 초기화에서 apticket.mediatek,mt6789.im4m을 찾지 못한 뒤 PID 1이 SIGSEGV로 종료한다. Data 마운트와 로그인 화면에 도달하지 않았다. |
| T70BOOT 실기기 USB | EFI에 여섯 부트 파일과 208바이트 원본 SystemVolume payload를 기록하고 SHA-256을 확인했다. 두 APFS 파티션은 보존했다. | EFI GPT 유형은 Microsoft Basic Data로 남아 UEFI 탐색은 미확인이다. MUSB 단계 진단을 포함한 최신 파일의 실기기 재시험이 남아 있다. 21H461 OS는 unsealed, snapshots=0이다. |
| macOS 14.6.1 (23G93) 복원 DMG | T70 가상 보드의 iOS ABI 커널이 USB·SD에서 Macintosh HD를 APFS 루트로 마운트했다. | 루트 인증에서 오류 80으로 중단됐다. macOS 사용자 공간과 실기기는 미검증이다. |
| macOS 27.2.1 (26B131) 참조 | 보관한 원본의 제품 식별자, BuildManifest, 구성 파일 해시와 arm64e 커널 버전을 대조했다. | 일반 arm64의 Darwin 23 커널과 원본의 ABI가 다르다. 해당 macOS를 부팅하지 않았다. |

`verify-offline.py`는 현재 빌드 결과와 같은 해시의 VM 기록을 대조하고 UFS 호스트 검사 다섯 가지를 실행한다.
`--expect-missing-init`은 빈 루트에 대한 음성 시험이다. 통과하려면 실제 HFS+ 루트와 PID 1을 확인하고
execve 경로와 결과, 커널 중단 사유와 errno가 모두 일치해야 한다. 사용자 공간 성공과 구분한다.
컴파일과 정적 검사는 빌더에서 실행하고, T70 외장 보드의 그래픽 시험은 맥에서 실행한다. 기기 파티션, Windows 부팅 이미지와 EFI 부팅 순서를 변경하지 않는다.

## 참고한 프로젝트와 선택 근거

* [Darwin on ARM](https://github.com/darwin-on-arm/xnu)은 보드마다 별도의 머신 설정을 선택한다.
  T70PRO용 CPU 번호, 기기 헤더와 두 OS의 MASTER 설정을 한 커널 브랜치에서 관리한다.
* [Redmi Pad yunluo](https://github.com/woaphone/UniXNU-yunluo)는 같은 MT6789와 XNU 기반을 사용한다.
  프로젝트가 보고한 iPadOS 17 설정 화면과 PID 1 장애를 참고해 프로세스 실행을 별도 관찰점으로 삼았다.
  메모리 창과 패널 방향, 터치, UFS handoff 값은 T70 Pro 자료로 검증한다.
* [UniXNU](https://unixnu.com/porting/bring-up)는 UEFI, DarwinBoot, 커널, 루트 장치, 사용자 공간을 단계별로 검증한다.
  [Xiaomi Pad 6S Pro](https://github.com/UniXNU/UniXNU-sheng)의 SM8550용 장치 드라이버와 T70 Pro용 드라이버는 따로 관리한다.
* [macOS 프로필](https://unixnu.com/porting/macos)은 [arm64e의 하드웨어 요구 사항](https://unixnu.com/porting/arm64e)을 전제로 한다.
  일반 arm64에서 실행한 커널의 결과를 최신 macOS 호환성으로 확대하지 않는다.

## 입력과 경로

1. 상위 [빌더 복구 안내](../RECOVERY-WOA.md)의 Mu-Silicium, 하위 모듈과 Linux BaseTools를 준비한다.
   별도 빌드 환경에서 Ubuntu arm64의 clang, llvm, gcc, g++, make, cmake, ninja, unifdef, device-tree-compiler,
   unrar, qemu-system-arm, qemu-efi-aarch64, gdb-multiarch와 Python 3.11 이상을 사용한다.
   커널 설정 시험에는 프로젝트 가상환경의 Unicorn이 필요하다.
2. `~/src/xnu-mtk`는 T70PRO 변경이 있는 `t70pro` 브랜치의 유일한 체크아웃이다. 원본 기준은
   [yunluo 53bc420](https://github.com/woaphone/xnu-mtk/commit/53bc420e5acda41c1689f6690a85841393a347cf)이다.
   기준 커밋과의 공통 이력이 필요하다. 이 공개 펌웨어 저장소에는 커널 포크나 Apple 모듈을 포함하지 않는다.
3. `~/teclast-t70pro/xnu-sources`의 [고정 리비전](sources.json)을 쓴다.
   UniXNU에는 package, scripts, patches/libpthread와 profiles/os/ipados-17.7.11-21H461이 필요하다.
   소스가 없다면 Mu-Silicium에서 `python3 -B Platforms/Teclast/t70proPkg/Xnu/prepare-sources.py`로 준비한다.
   도구 모음은 고정 UniXNU의 scripts/linux/setup-toolchain.py로 `~/teclast-t70pro/tools/unixnu-linux`에 설치한다.
   이 도구는 빌더의 시스템 경로에 xcrun 등도 설치한다. 기존 설치가 있으면 재사용한다.
4. 출력 기본값은 `~/out/t70pro-xnu`다. 모든 명령에서 같은 값을 쓴다.
   아래의 tools, analysis, stock-fdt와 RELEASE_CLANGPDB는 이 출력 폴더 기준이다.
   logs는 `~/logs/t70pro-xnu`에서 확인한 뒤 지운다. 각 명령은 공용 빌드 잠금을 잡는다.
5. 원본 RAR는 운영체제 파일과 분리해 보관한다. `--archive`는 vendor_boot.img와 dtbo.img만 메모리에서 열어
   SHA-256이 일치한 DTB 세 개를 보관한다. 압축 파일 없이 다시 검사하려면 옵션을 생략한다.
6. iPadOS용 고정 입력이 있다면 `tools/xnu-os-ios/ipsw/21H461/kernelcache.decompressed`를 그대로 사용한다.
   해시는 고정 프로필과 일치해야 한다. 이 경우 BuildManifest는 다시 조회하지 않는다.
   macOS 참조 검사는 `tools/xnu-os-neo/BuildManifest.plist`와 `tools/xnu-os-neo/ipsw/26B131`의 원본 구성 요소가 있는 경우
   `prepare-neo.py --offline`으로 수행한다. 태그 조회는 온라인 실행에만 포함된다.

## 빌드와 시험

아래는 빌더에서 실행한다. `T70_STOCK_RAR`는 보관한 G3D1 순정 Android 16 V1.08 압축 파일의 경로다.

```sh
cd ~/teclast-t70pro/Mu-Silicium
export T70_BUILD_OUTPUT="$HOME/out/t70pro-xnu"
export PYTHONDONTWRITEBYTECODE=1
pkg=Platforms/Teclast/t70proPkg
x=$pkg/Xnu
python3 "$x/prepare-sources.py" --check
python3 "$x/analyze-stock.py" --archive "$T70_STOCK_RAR"
Resources/Scripts/with-build-lock T70Pro "Verify XNU profile" -- \
  ../.venv/bin/python ~/src/xnu-mtk/tests/t70pro/verify-profile.py \
  --report "$T70_BUILD_OUTPUT/analysis/profile.json"
bash "$pkg/build.sh" xnuqemu
bash "$pkg/build.sh" xnuboot
bash "$pkg/build.sh" xnuboot-macos
python3 "$x/test-el2-handoff.py"
python3 "$x/qemu-check.py" --os ios --firmware-el 2
python3 "$x/qemu-check.py" --os ios --firmware-el 2 --t70-interrupts
for os in ios macos; do
  python3 "$x/qemu-check.py" --os "$os" --cpu cortex-a55
  python3 "$x/qemu-check.py" --os "$os" --cpu cortex-a76
  python3 "$x/qemu-check.py" --os "$os" --negative-post
  if python3 "$x/qemu-check.py" --os "$os" --checkpoint bsd; then
    echo "BSD boundary changed. Inspect the new result."
  fi
  python3 "$x/verify-kernel.py" --os "$os"
done
```

위 A55 시험의 `--view`는 `analysis/qemu-view/index.html`에 QEMU 화면과 직렬 로그를 표시한다.
시험 중에는 페이지를 갱신하며, 종료 뒤에는 마지막 화면과 실제 정지 지점을 보관한다.
이 명령의 정지 지점은 `bsd_init`이고 시스템 볼륨과 사용자 공간 시험은 별도다.

원본 모듈을 연결한 별도 iPadOS 시험에서만 아래 명령을 쓴다.
비어 있는 시험 디스크 두 개는 처음 한 번만 생성한다. 이후에는 기록된 해시로 재검증한다.
hfsprogs는 Ubuntu 26.04 arm64 패키지와 해시를 대조해 출력 폴더 안에만 푼다.

```sh
python3 "$x/prelink-ios.py" --kind security
python3 "$x/qemu-check.py" --prelink security --checkpoint bsd --t70-interrupts --firmware-el 2 --cpu cortex-a55 --view
python3 "$x/qemu-check.py" --prelink security --checkpoint bsd --t70-interrupts --firmware-el 2 --cpu cortex-a76
python3 "$x/qualify-storage-abi.py"
python3 "$x/prepare-qemu-root-fixture.py"
mkdir -p "$T70_BUILD_OUTPUT/tools/xnu-hfs-root-fixture/packages"
(cd "$T70_BUILD_OUTPUT/tools/xnu-hfs-root-fixture/packages" && apt-get download hfsprogs=540.1.linux3-6build1)
python3 "$x/prepare-hfs-root-fixture.py"
python3 "$x/build-kernel.py" --t70-ufs
python3 "$x/prelink-ios.py" --kind security-t70-ufs-hfs
python3 "$x/qemu-check.py" --prelink security-t70-ufs-hfs --checkpoint root-auth --cpu cortex-a55 --firmware-el 2 --view
python3 "$x/prelink-ios.py" --kind security-t70-ufs-apfs
python3 "$x/qemu-check.py" --prelink security-t70-ufs-apfs --checkpoint root-auth --cpu cortex-a55 --firmware-el 2 --view
python3 "$x/verify-offline.py"
```

APFS 시험은 기존 17.7.11 복원 이미지의 해시를 대조하고 읽기 전용으로 연결한다.
루트 인증 반환값을 사용자 공간 진입 직전에 기록한다. HFS+ 대조군은 EOPNOTSUPP(102)로 거부됐다.
원본 APFS에서는 Apple 루트 인증이 EAUTH(80)를 반환했다. 화면과 로그는 `analysis/qemu-view/index.html`에서 자동으로 갱신된다.

마지막 명령이 `analysis/xnu-offline.json`을 쓴다. 초기화 결과는 `analysis/xnu-qemu*-execution.json`에 있다.
`verify-storage.py`는 예전 종합 검사용으로 별도 VirtIO 빌드와 당시의 추가 보고서를 요구한다.

## 21H461 외장 부팅 이미지 준비와 검증

커널은 `4e554c1` 이상, RAM 드라이버는 고정 UniXNU 구성의 `RamBlock`
`4be2d7eb05ef5a98126c91e0302c149140c0e3e1`을 사용한다. 빌더의 `~/src/RamBlock`을
`~/teclast-t70pro/xnu-sources/RamBlock`에 연결한다. 기존 트리의 소스를 복제하지 않는다.
[UniXNU 빌드 순서](https://unixnu.com/building)와
[원본 시스템 볼륨 구성](https://unixnu.com/guide/userdata)을 사용한다.
[TB128FU](https://github.com/xVanTuring/UniXNU-tb128fu#stage-4-and-5-kernel-entry-and-the-root-image)의
내장 UFS, 키와 정책, 저장소 크기 설정은 사용하지 않는다.
[가상 장치](https://github.com/xVanTuring/UniXNU-qemu#ipados-userland)와 같은 1 GiB 휘발성
Data를 사용한다. 이 버전의 RamBlock은 2 GiB를 넘는 디스크의 쓰기에 별도 저장소가 필요하다.
초기 설정 상태는 유지한다. 전원이 꺼지면 RAM에 쓴 내용은 사라진다.

앞 절의 외장 커널, 프리링크와 EFI를 준비한다. G3D1 기본 UEFI 빌드의
`T70Pro-UEFI-boot.img`, `T70Pro-UEFI.Image`, `FV/SILICIUM_UEFI.fd`가
`~/out/t70pro-firmware/RELEASE_CLANGPDB` 아래 있어야 한다.
Mac에서는 처음 한 번 기존 21H461 OS DMG를 읽기 전용으로 열고 초기 Data를 만든다.
기존 Data가 있으면 UUID가 바뀌지 않게 재사용한다.

```sh
b="$HOME/OrbStack/builder/home/builder"
x="$b/teclast-t70pro/Mu-Silicium/Platforms/Teclast/t70proPkg/Xnu"
python3 -B "$x/prepare-data-seed.py" --output-root "$b/out/t70pro-xnu"
```

아래의 준비 명령은 빌더에서 실행한다. 이후의 `qemu-board-check.py` 명령은 맥에서 아래 그래픽 보드 실행 절의 경로 변수를 사용해 실행한다. `--fetch`는 고정 복원 원본에서 누락된 작은 파일을 준비한다.
이미 있으면 옵션 없이 재검증한다. Erase 및 Update의 BuildManifest와 원본 신뢰 캐시 두 개의
해시를 확인한다. 복원용 IM4P를 기기 개인화가 끝난 인증 자료로 취급하지 않는다.
이 명령은 Android 기기에 접근하지 않는다.

```sh
cd ~/teclast-t70pro/Mu-Silicium
export T70_BUILD_OUTPUT="$HOME/out/t70pro-xnu"
pkg=Platforms/Teclast/t70proPkg
x=$pkg/Xnu
os=04769D26-2CA0-4825-B443-E2E5F88300F2
python3 -B "$x/restore_inputs.py" --fetch
python3 -B "$x/stage-external-boot.py" --whole-disks --root-volume-uuid "$os"
python3 -B "$x/verify-restore-inputs.py"
python3 -B "$x/prepare-boot-bundle.py"
```

`--whole-disks`는 전용 `external-restore`를 사용한다. 외부 GPT에는 EFI와 userdata만 있다.
기존 `userdata/userdata-root.img`를 사용하거나 원본 DMG에서 SHNGROOT를 재구성한다.
외장 이미지의 두 번째 파티션과 별도 루트 이미지의 SHA-256은 같아야 한다.
기존 이미지의 EFI만 바뀌면 새 이미지 생성 명령 대신
`python3 -B "$x/stage-external-boot.py" --whole-disks --boot-update`를 실행한 뒤 다시 조립한다.
`preflight`에는 다음 파일을 함께 보관한다.

| 경로 | 용도 |
| --- | --- |
| `boot/boot.img`, `boot/boot.json` | G3D1의 Android v4 헤더, legacy LZ4 BootShim과 4 MiB FD, 56 MiB FAT initrd |
| `payload/payload.img`, `payload/payload.json` | UniXNU FAT32, 설정, DarwinBoot, 커널, ADT, 원본 신뢰 캐시와 초기 Data |
| `esp/EFI/BOOT/BOOTAA64.EFI` | USB 또는 SD의 실제 컨트롤러 정보를 구성하는 런처 |
| `userdata/userdata-root.img`, `userdata/userdata-root.json` | 원본 OS·SystemOS 두 디스크가 담긴 외장 전용 SHNGROOT |

일반 G3D1 부트 헤더는 DTB를 뒤에 붙이지 않는다. LK가 x0에 원래의 보드 FDT를 넘긴다.
기존 EFI 런처는 이 FDT의 initrd 구간을 확인하고 소유할 수 있는 페이지에서만
UniXNU의 읽기 전용 BlockIo를 연결한다. 커널 인자는 MT6789 런처가 실행 시 실제 매체
정보를 추가한다. `unixnu.toml`의 기본 항목과 같은 커널 경로를 사용한다.
`boot.img`만으로는 외장 런처와 루트 디스크가 준비되지 않는다.

```sh
python3 -B "$x/qemu-board-check.py" --medium usb --boot-bundle --view --touch --sensors g3d1
python3 -B "$x/qemu-board-check.py" --medium sd  --boot-bundle --view --touch --sensors g3d1
```

이 시험은 커널이 없는 임시 ESP를 사용한다. QEMU의 LK 모형이 해당 boot.img에서
꺼낸 FAT를 0x60000000에 적재한다. 실제 LK의 배치 주소를 단정하지 않는다.
`analysis/t70-native-{usb,sd}-touch-g3d1-restore-boot/index.html`과 `state.json`에
실행 화면, 드라이버, 두 디스크와 RAM Data 상태, APFS 반환값이 남는다.
이미지의 바이트 검사가 끝나도 커널 패닉이 발생한 실행은 실패다.
기기 전송, 내부 파티션 변경, 실기기 부팅은 이 절의 범위에 포함하지 않는다.

### 외장 이미지 자체의 루트 마운트 확인

`external-restore/t70pro-usb.img`에 포함된 EFI를 시험하려면 아래 명령을 사용한다.
기본 실행은 `boot-update`가 있으면 시험용 ESP에 최신 파일을 덮어쓴다.
`--image-efi`는 이미지의 ESP에서 파일을 읽어 `boot-media.json`의 SHA-256과 대조하고
해당 ESP를 그대로 사용한다. 원본 이미지의 EFI와 커널을 검증하므로
`--boot-bundle`과 함께 쓸 수 없다. T70 보드용 UEFI와 일치하는 커널 심볼이 필요하다.

```sh
python3 -B "$pkg/Tests/XnuRootMountTest.py"
python3 -B "$x/qemu-board-check.py" --medium usb --whole-disks --image-efi --view --touch --sensors g3d1
python3 -B "$x/qemu-board-check.py" --medium sd  --whole-disks --image-efi --view --touch --sensors g3d1
```

USB와 SD 시험은 각각 실행한다. USB는 이미지의 원래 용량을 사용한다. SD는 임시 qcow2에서
용량과 양쪽 GPT만 16 GiB에 맞춘다. 실제 USB·SD와 내장 UFS에는 접근하지 않는다.
결과는 `analysis/t70-native-{usb,sd}-touch-g3d1-restore-image/`의 `state.json`과
`index.html`에 기록된다. `efi_source`가 `image`이고 `image_sha256`이 검사하려는
이미지와 같은지 확인한다.

* `storage_match`는 컨트롤러 종류, 펌웨어가 읽은 EFI 섹터, 매체 크기와 블록 크기를 대조한다.
* `mount_observed`는 인계 이후 OS의 장치 경로, BSD 루트 장치, APFS 볼륨 UUID와
  같은 볼륨의 마운트 완료를 순서대로 확인한다. `root_device`의 디스크 번호는 실행마다 바뀔 수 있다.
* 21H461 시험에서 두 경로 모두 OS를 마운트한 뒤 루트 인증이 `EAUTH (80)`을 반환했다.
  이때 `mount_observed`는 참이고 `status`는 `panic`으로 기록되며 명령은 실패로 종료한다.
  SystemOS와 Data 마운트, 사용자 공간 실행, 실기기 부팅은 별도로 검증해야 한다.

### macOS 14.6.1 시스템 볼륨을 외장 루트로 시험하기

이 시험은 앞에서 빌드한 T70용 Darwin 23.6.0 커널과 iPadOS 21H461의 APFS 모듈로
macOS 14.6.1의 원본 시스템 볼륨을 읽는다. 커널은 iOS ABI로 빌드했다.
macOS용 커널 실행, 사용자 공간 진입과 MacBook Neo 목표 검증은 별도 단계다.

기존 `UniversalMac_14.6.1_23G93_Restore.ipsw` 파일과 빌더의 `lzfse`가 필요하다.
최초 생성 시 빌더의 `~/out`에 임시 DMG와 최종 이미지를 합해 약 20 GiB의 여유 공간을 둔다.
`ipsw` 변수에는 빌더에서 보이는 로컬 원본 경로를 지정한다. 첫 생성 때만 첫 명령을 실행한다.
이미 `external-macos-23G93`이 있으면 기존 결과를 보존하고 `--check-inputs`부터 실행한다.

```sh
python3 -B "$x/stage-external-boot.py" --macos-ipsw "$ipsw"
python3 -B "$x/stage-external-boot.py" --macos-ipsw "$ipsw" --check-inputs
python3 -B "$x/qemu-board-check.py" --medium usb --macos-volume --view --touch --sensors g3d1
python3 -B "$x/qemu-board-check.py" --medium sd  --macos-volume --view --touch --sensors g3d1
```

`macos_volume.py`는 고정한 BuildManifest와 `vma2macosap`의 Erase·Update 항목을 대조한다.
`090-91706-091.dmg`의 SHA-256과 매니페스트의 SHA-384를 검사하고 임시 DMG를 작업 후 지운다.
GPT에서 찾은 Apple_APFS 영역 10,687,086,592바이트를 원본 그대로 사용한다.
완성된 `external-macos-23G93/t70pro-usb.img`에는 256 MiB의 T70용 EFI와 OS 파티션이 있다.
`boot-media.json`에 파티션별 SHA-256, 시스템 볼륨 UUID와 APFS 슈퍼블록 검사 결과를 남긴다.
매번 달라지는 ADT 난수와 FAT 시각을 포함하는 전체 이미지 해시는 해당 실행의 기록과 대조한다.

`--macos-volume`은 이미지 안의 EFI를 직접 사용한다. 결과는
`analysis/t70-native-{usb,sd}-touch-g3d1-macos-23G93-image/`에 남는다.
이 구성에는 SHNGROOT, iPadOS Data와 신뢰 캐시, VM의 사용자 데이터가 없다.
RAM 디스크에 제공할 Data가 없어 `NativeRamBlock start fail`이 기록될 수 있다.
USB·SD 모두 `Macintosh HD`의 UUID `63E8D68F-1310-4609-8FD8-CA9501AAFAD4`와
APFS 루트 마운트 완료를 확인했다. 바로 뒤에 iOS ABI 커널이 루트 인증 실패
`EAUTH (80)`으로 중단됐다. 패닉 문구의 `iPadOS`는 실행한 커널의 진단 문자열이다.
마운트한 시스템은 장치 경로, 볼륨 UUID와 이름으로 구분한다. 각 시험 명령은 패닉을 실패로 반환한다.

위의 USB·SD 시험 네 건을 모두 마치면 다음 명령으로 현재 이미지의 마운트 기록을 다시 검사한다.
두 이미지, T70용 UEFI, QEMU 실행 파일과 EFI 구성의 해시를 대조하고
저장한 커널 로그에서 USB·SD 인계와 루트 마운트를 다시 검사한다.
이 명령은 마운트 여부를 검사한다. 전체 부팅 결과는 출력의 `status`, `root authenticated`, `errno`로 확인한다.

```sh
Resources/Scripts/with-build-lock T70Pro "Check recorded APFS root mounts" -- \
  python3 -B "$pkg/Tests/XnuRootMountTest.py" --recorded
```

## 23G93 설치본으로 루트 인증과 PID 1 진입 확인

이 절은 설치가 끝난 macOS 14.6.1 VM을 이용한다. 앞 절의 복원 DMG와 구분한다.
[Apple의 SSV 설명](https://support.apple.com/guide/security/signed-system-volume-security-secd698747c9/web)에
따라 설치본의 봉인된 System과 실제 스냅샷을 사용한다. [Elden 포트의 장치 기록](https://unixnu.com/devices/elden-tay0123)은
원본 `SystemVolume`의 IM4P에서 해시 자료를 꺼내 기기 트리로 인계한 사례다.
[UniXNU macOS 절차](https://unixnu.com/porting/macos)에서 System·App cryptex 배치와
`/System/Volumes/Data` 마운트 위치를 참고했다.

### 실험 결과와 범위

| 입력 | 가상 USB와 SD의 공통 결과 |
| --- | --- |
| 21H461 또는 23G93 복원본 | APFS 마운트 뒤 `EAUTH (80)`으로 중단됐다. 원본 SystemVolume을 추가해도 해당 OS 볼륨에는 봉인된 루트 스냅샷이 없다. |
| 설치한 23G93의 System과 일치하는 스냅샷·해시 | XID 43으로 루트를 선택하고 디스크 해시와 APFS 루트 인증을 통과했다. |
| 같은 스냅샷에 Preboot·SystemOS·App·RAM Data 및 압축 모듈 적용 | 다섯 볼륨을 연결했다. `/sbin/launchd`를 읽은 뒤 실행 파일의 CPU 형식 검사에서 `EBADARCH (86)`으로 중단됐다. |

커널은 T70용 Darwin 23.6.0의 iOS ABI와 4 KiB 페이지를 사용한다. 로그의 CPU 형식은
`0x100000c`, 서브타입은 `1`(`ARM64_V8`)이다. 검사한 설치본에서 `launchd`의 실행 형식은
`x86_64`와 `arm64e`, `dyld`의 형식은 `i386`, `x86_64`, `arm64e`다.
둘 다 일반 arm64 실행 형식이 없다. [arm64e 요구 사항](https://unixnu.com/porting/arm64e)도 확인한다.
CPU·코드 서명·APFS 루트 검사는 유지했다. 부팅 체인 전체의 Apple 기기 인증이나
사용자 공간 진입, 실기기 부팅이 입증된 상태는 아니다.

### 빌더에서 준비할 파일

1. 위의 커널·저장장치 ABI·펌웨어 준비를 마친다. XNU `t70pro`의 `3171327` 이상과 이 저장소의
   외장 드라이버를 함께 사용한다. `build-kernel.py --t70-external`과
   `prelink-ios.py --kind security-t70-external-apfs`를 다시 실행한다.
   프리링크에는 고정한 21H461 커널 캐시의 AppleFSCompressionTypeZlib가 필요하다.
   이 모듈을 불러오기 전에는 압축 형식 8의 해제기가 없어 `launchd` 읽기가 오류 45로 끝났다.
2. 앞 절의 `external-macos-23G93/t70pro-usb.img`로 EFI와 ADT를 준비한다.
   macOS 복원 파일에서 SystemOS와 App을 직접 읽으므로 전체 IPSW는 맥의 원래 위치에 둔다.
3. Mac의 QEMU 실행 파일은 아래 절차로 한 번 준비한다. 실험에는 동일한 T70 전용 보드,
   13 MHz 타이머, TCG CPU 모형과 4 GiB RAM을 사용한다. 사용자 인터페이스는 Cocoa다.

### 맥에서 그래픽 보드 실행

빌더가 실행 중이고 macOS VM은 꺼져 있어야 한다. VM의 설치 원본과 IPSW가 이 예시의 위치에
있을 때 맥 터미널에서 실행한다. 기존 VM 디스크의 경로가 다르면 두 입력 변수만 바꾼다.

```sh
b="$HOME/OrbStack/builder/home/builder"
mu="$b/teclast-t70pro/Mu-Silicium"
pkg="$mu/Platforms/Teclast/t70proPkg"
x="$pkg/Xnu"
out="$b/out/t70pro-xnu"
ipsw="$HOME/.tmp/macosvm/UniversalMac_14.6.1_23G93_Restore.ipsw"
vm="$HOME/.tmp/macosvm/vm23G93/disk.img"
python3.13 -B "$x/prepare-cocoa.py"
python3.13 -B "$x/qemu-board-check.py" --medium both --view --touch --sensors g3d1 \
  --hold-seconds 16 --macos-volume --system-volume --macos-ipsw "$ipsw" \
  --vm-image "$vm" --cryptexes --macos-data
```

`--medium usb`나 `--medium sd`를 쓰면 한 번만 실행한다. `--view`는 현재 화면과 로그를
HTML에도 남긴다. 보드 창은 QEMU의 그래픽 출력에서 직접 나오며, QMP로 표시 방식을 다시 확인한다.
명령은 패닉 발생 시 실패로 종료한다. `--medium both`에서는 두 매체의 정상적인 시험 종료를
각각 기다린 뒤 전체 결과를 반환한다. 준비 중 입력 오류가 나면 즉시 멈춘다.

### 저장장치와 검증

* `installed_system.py`는 호스트에서 원본 디스크를 읽기 전용으로 연결한다. System만 마운트해
  빌드, 봉인, 스냅샷과 실행 형식을 점검하고 즉시 분리한다. Preboot UUID는 동반 볼륨 목록에서 확인한다.
  64 GiB 디스크의 두 번째 APFS 파티션, 파일 크기와 수정 시각, GPT 및 컨테이너 헤더를 다시 대조한다.
* `volume_handoff.py`는 고정된 BuildManifest의 각 복원 항목과 OS 입력을 대조한다.
  실제 스냅샷 이름이 원본 SystemVolume의 값과 일치할 때만 `root-snapshot-name`을 전달한다.
  원본의 208바이트 자료와 세 신뢰 캐시를 그대로 쓴다. 복원용 IM4P를 개인화된 IM4M으로 간주하지 않는다.
* `external-macos-23G93/installed/t70pro-23G93.qcow2`는 로컬 차등 디스크다. 원본 VM 파일을
  이동하거나 변경하면 다시 쓸 수 없다. 원래 APFS 저장소의 블록은 VM에서만 읽고 EFI와 두
  cryptex는 차등 디스크에 둔다. 구동할 때 상위에 일회용 쓰기 계층을 둔다.
  이 파일은 VM의 APFS 컨테이너에 연결되므로 공유하거나 실물 매체에 기록하지 않는다.
  OrbStack 공유 폴더의 파일 잠금 제약 때문에 실행용 파일은 맥 임시 공간에 검증 후 복사하고 종료하면 지운다.
* Preboot는 같은 원본 저장소에서 읽기 전용으로 마운트한다. macOS용 SystemOS와 App은
  각각 GPT 3번과 4번에 두고, UUID와 공급 장치, 이름과 크기를 대조한 뒤
  `/System/Volumes/Preboot/Cryptexes/OS`와 `/System/Volumes/Preboot/Cryptexes/App`에서
  원래의 APFS 인증을 요청한다. iPadOS는 기존 SHNGROOT와 SystemOS union 경로를 유지한다.
* 맥의 최초 실행에서 1 GiB의 별도 APFS Data를 만들고 `data/23G93/data.dbr`에 저장한다.
  디렉터리만 만든 시험 볼륨이다. 사용자 계정, 개인 파일이나 완전한 설치 템플릿은 포함하지 않는다.
  커널은 RAM에만 쓰고 종료하면 변경분이 사라진다.

### 현재 이미지와 기록 대조

다음은 빌더의 Mu-Silicium 루트에서 실행한다. `ipsw`에는 빌더에서도 보이는 로컬 IPSW 경로를 지정한다.

```sh
Resources/Scripts/with-build-lock T70Pro "Check graphical APFS runs" -- \
  python3 -B Platforms/Teclast/t70proPkg/Tests/XnuSystemVolumeTest.py \
  --macos-ipsw "$ipsw" --current-kernel --local-image
```

`analysis/t70-native-{usb,sd}-touch-g3d1-macos-23G93-sealed-system-volume-cryptexes-data/`에
`state.json`, `screen.png`, `index.html`이 있다. `snapshot_verified`는 동일한 BSD 장치의
스냅샷 선택, 디스크 해시 확인, UUID와 마운트 완료 및 커널 루트 인증을 순서대로 확인한다.
`launchd_errno`와 `panic`은 별도로 기록한다. 과거의 복원본 대조 시험을 재현하려면
맥에서 `qemu-board-check.py`에 `--medium both --whole-disks --system-volume --view`를 쓴다.
이 대조 시험은 실제 스냅샷이 없는 21H461에 임의의 이름을 넣지 않는다.

## 실기기 USB OTG와 SD

첫 실기기 회차의 외장 루트는 USB OTG 저장장치다. UEFI가 부팅 볼륨의 MUSB 경로를 확인하고
같은 디스크의 용량과 부트 섹터 CRC를 넘긴다. XNU는 펌웨어의 호스트 인계 기록을 확인한 뒤
USB를 다시 열고, 용량과 부트 섹터를 대조한 후 읽기 전용 디스크로 등록한다. USB 2.0 BOT
저장장치의 LUN 0을 직접 연결하거나 고속 허브 하나를 거쳐 연결할 수 있다. SD의 후속 경로는
기존 UEFI BlockIo에서 인계받은 MSDC1 카드를 같은 방식으로 대조한다.

21H461의 원본 `044-76040-038.dmg`와 `044-76034-038.dmg`를
`$T70_BUILD_OUTPUT/tools/xnu-os-ios/ipsw/21H461`에 둔다. 입력 해시는 UniXNU의 21H461
프로필과 대조한다. 이미 준비한 ABI 검사 결과와 순정 커널 캐시를 재사용한다.
별도 `t70-pro-multi-os/t70pro-himax-touch` 저장소의 `t70pro` 브랜치를
`~/src/t70pro-himax-touch`에 둔다. iPadOS용 `xnu/T70HimaxDevice.cpp`와
공통 터치 소스의 검증 버전은 `0ae976a`다. 빌더에는 `llvm-objcopy`가 필요하다.

```sh
bash "$pkg/build.sh" xnuboot
python3 "$x/prelink-ios.py" --kind security
python3 "$x/qemu-check.py" --prelink security --checkpoint root-entry
python3 "$x/qualify-storage-abi.py"
python3 "$x/build-kernel.py" --t70-external
python3 "$x/prelink-ios.py" --kind security-t70-external-apfs
python3 "$x/stage-external-boot.py" --root-volume-uuid 04769D26-2CA0-4825-B443-E2E5F88300F2
python3 "$x/stage-external-boot.py" --root-volume-uuid 04769D26-2CA0-4825-B443-E2E5F88300F2 --check-inputs
```

빌더에 `sfdisk`, `mkfs.fat`, `mcopy`, `mmd`가 필요하다. 출력
`external-usb/t70pro-usb.img`의 GPT에는 FAT EFI, 원본 OS APFS 컨테이너와 원본 SystemOS
Cryptex 컨테이너가 들어간다. `boot-files/`의 네 파일과 파티션별 해시는
`external-usb/boot-media.json`에 기록한다. 생성한 이미지보다 큰 512바이트 섹터 USB에는
보조 GPT 헤더를 실제 마지막 섹터에 배치해야 한다. `stage-external-boot.py --layout-bytes <장치의 정확한 바이트 수>`는
실제 장치에 접근하지 않고 그 용량에 맞춘 GPT 배치와 복사할 범위를 생성한다.

Mac에서는 `diskutil list external physical`과 `diskutil info -plist <볼륨 경로>`로 USB 장치
번호, 전체 장치 용량과 섹터 크기를 대조한다. `write-external-usb.py`에 `--volume`,
`--disk`, `--bytes`, `--package`를 넘기면 대상과 이미지 해시를 확인한다. 쓰기 회차에는
같은 인자를 관리자 권한으로 실행하고 `--write`를 붙인다. 이 동작은 해당 USB의 파티션
구성을 덮어쓰고 EFI와 두 APFS 파티션을 다시 읽어 검증한 뒤 USB를 꺼낸다.

이미 이 레이아웃으로 준비한 USB의 부팅 파일을 갱신하려면 빌더에서
`python3 "$x/stage-external-boot.py" --boot-update`를 실행한다. 이 명령은
`boot-media.json`과 외장 ADT의 APFS 루트 UUID를 대조하고 `external-usb/boot-update/`에
`EFI/BOOT/BOOTAA64.EFI`, `EFI/Teclast/DarwinBoot.efi`, `xnu/kernel.macho`,
`xnu/kernel.macho.adt`를 준비한다. 외장 ADT를 다시 만들려면 위와 같은 루트 UUID로
`prepare-adt.py --external-stage --root-volume-uuid`를 실행한다.

Mac에서 `write-external-usb.py --boot-update --disk <장치 번호> --bytes <전체 바이트 수>
--package <external-usb 경로>`를 실행해 파티션 UUID와 파일 해시를 확인한다. 같은 명령에
`--write`를 붙이면 FAT EFI의 네 부트 파일을 갱신하고 다시 읽어 확인한다. Data seed를 포함하면 data.dbr와 trust cache까지 여섯 파일을 기록한다. macOS가 EFI 마운트에
관리자 권한을 요구할 수 있다. 이 갱신은 기존 GPT와 두 APFS 파티션을 보존한다.

손상된 FAT를 diskutil로 다시 만들며 EFI GPT 유형이 Microsoft Basic Data로 바뀐 경우에만
--recover-basic-data-efi를 함께 쓴다. 이 복구 경로는 EFI 파티션 GUID·크기와 두 APFS 파티션을
다시 대조한 뒤 FAT 파일만 바꾼다. GPT 유형은 복원하지 않으므로 UEFI가 부트 파티션으로
검색하지 못할 수 있다. 실제 T70에서 부팅 항목이 보이는지 확인해야 한다.

화면에 `MT6789 MUSB: matched UEFI sector`가 나타나면 XNU의 USB 블록 읽기가 시작된 것이다.
그 다음에 지정한 APFS 볼륨 발견, 루트 인증, Data 볼륨 연결, `launchd` 실행을 순서대로 확인한다.
21H461 base image에는 영구 Data 파티션이 없다. boot-update에는 1 GiB RAM Data seed와 원본 trust cache를 넣었다.
원본 21H461 SystemVolume IM4P의 208바이트 payload는 ADT의 /chosen과 /chosen/secure-boot-hashes에 둔다.
OS superblock은 sealed=false, snapshots=0이므로 실제 root-snapshot-name이 없다. 이 상태에서는
APFS가 EAUTH (80)을 반환한다. 임의의 snapshot 이름을 만들어 인증을 우회하지 않는다.

### MT6789 컨트롤러와 외장 부팅 재현

XNU `f8ebdcf`와 함께 사용한다. `prepare-adt.py`는 순정 오버레이를 적용한
`stock-fdt/effective.dtb`에서 장치 주소와 I²C 별칭을 읽고 24개 컨트롤러의 물리 주소를
변환 후 대조한다. 인터럽트 경로는 26개다. USB는 `usb0`, SD는 `msdc1`의
IOPlatformDevice에 연결한다. IORegistry에서 USB 저장장치는 `MT6789 MUSB`,
SD는 `MT6789 MSDC1`, 시계는 `MT6366 RTC`, 디지타이저는 `Himax HX83132`로 표시한다.
컨트롤러가 없는 구형 ADT만 기존 IOResources 경로를 쓴다.

실기기 로그의 boot disk enumeration failed (2)는 MusbUnsupported다. 최신 드라이버는 실패 단계, UEFI root port, hub port와 interface를 기록하고 USB 2.0 hub protocol 0, 1, 2를 허용한다. stage 6 detail 상위 바이트는 hub descriptor, power, reset, port status, change clear 또는 timeout 단계를 구분한다. QEMU에서는 USB UEFI sector 2048 인계가 계속 통과한다. MUSB 단계 진단 버전은 T70BOOT에 기록했고, 실기기 재시험을 기다린다.

빌더에서 위의 외장 커널 및 `--boot-update` 준비를 마친 후 실행한다. 테스트에는
기존 제품 펌웨어, LK 입력, qemu-utils, mtools와 T70 전용 QEMU가 필요하다.
공용 빌드 잠금은 각 실행기가 잡는다.

```sh
board="$T70_BUILD_OUTPUT/tools/t70-board"
Resources/Scripts/with-build-lock T70Pro "Build T70 QEMU" -- python3 -B \
  "$pkg/Tests/Qemu/prepare-qemu.py" --work-dir "$board" --downloads ../tools/t70-qemu
python3 -B "$x/qemu-board-check.py" --medium usb
python3 -B "$x/qemu-board-check.py" --medium sd
python3 -B "$x/qemu-board-check.py" --medium usb --touch
python3 -B "$x/qemu-board-check.py" --medium sd --touch
```

두 실행은 각자 임시 qcow2 디스크에서 EFI 네 파일을 교체해 다시 읽는다. SD 시험은
16 GiB SDHC 용량에 맞춘 GPT를 사용한다. `--firmware` 기본값은
`~/out/t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img`다.
`analysis/t70-native-{usb,sd}/state.json`의 `storage_match`는 부팅 매체 인계,
`mount_observed`는 장치 경로와 UUID, 마운트 완료 로그의 일치를 뜻한다.
`panic`에는 커널 패닉의 형식 문자열이 들어간다. 실제 오류 번호는 같은 폴더의
`screen.ppm`에서 읽을 수 있다. 패닉이 있으면 시험은 실패로 종료한다.

두 매체에서 SCPSYS 상태, GPIO 188개, 볼륨 키, 2240×1400 콘솔, I²C6의
HUSB311과 SC89890H, MT6366의 UTC 달력 읽기를 확인했다. 시계가 게시되기 전에는
XNU가 IORTC를 30초 기다린 뒤 UTC 0을 사용했다. 이번 시험에서 ApplePMGR의 시작 상태는
1이고 ApplePMGRNub의 조회 결과는 0이다. 가상 패널을 연결하지 않은 경우 Himax 인계는 0이다.
화면 모드 조회, GPIO 읽기, 전원 도메인 상태 조회의 검증 범위는 부팅 시점이다.

`--touch`는 가상 HX83132를 I²C0의 0x48에 연결한다. 펌웨어에서 칩과 실행 상태를
확인하고 GPIO·I²C·패널 인계를 모두 완료한 뒤 가상 패널의 두 접점을 누르고 뗀다.
XNU 드라이버는 GPIO9를 주기적으로 읽고 APDMA로 받은 68바이트 보고서를 검사한다.
`analysis/t70-native-{usb,sd}-touch/state.json`에서 `touch_verified`와
`touch_reports`를 확인한다. 원본 IOHIDFamily가 받은 활성 접점 수는 1, 2, 1, 0이다.
실물 패널과 사용자 공간 제스처 검증이 남았다.

### MT6789 센서 허브와 MH248

`Windows/MtkSensors/ScpHub.c`와 `ScpHub.h`는 `Windows/`에 받은 별도
`windows-t70pro` 저장소에서 가져온다. 정수 기반 통신 코드를 공유하고 XNU에서 측정값을 백만분의 일 단위로 변환한다.
SCP 펌웨어와 메일박스 2는 ScpBootDxe의 시작 완료 기록, 메모리 범위, READY를 확인한
뒤 사용한다. 새 하드웨어의 칩 이름은 실행 중인 허브가 보내는 목록에서 결정한다.
`MT6789 SCP Sensor Hub`의 센서별 항목에서 `Model`, `Vendor`, `SensorType`, `Gain`을
확인한다. `LatestSample`에는 `SCPTimestampNs`, `Accuracy`, 부호 있는 64비트 정수
6개로 구성된 `ValuesMicroUnits`가 있다. 커널 클라이언트는 `MT6789SetSensorPeriodNs`에
유형 번호와 주기 포인터를 넘기며 주기 0으로 끈다. 허브가 다시 시작되면 이전 측정값을
폐기하고 다음 부팅 때 목록과 구독을 다시 설정한다.

기존 Windows 실기 기록에는 18개 유형이 있고 조도와 근접은 빠져 있다. 아래 가상
보드 시험은 그 유형 목록과 합성 측정값을 쓴다. QMI8658, QMC6308, STK3x1x는
시험 모델의 부품명이다. 가속도, 자이로, 지자기, 중력, 회전 벡터, 기기 방향과 걸음 수를
기본으로 읽고 조도·근접은 허브가 제공할 때만 읽는다. MH248은 GPIO0 입력을 직접
읽어 덮개 상태를 게시한다. 보드와 LTE 전력 증폭기 온도는 AUXADC 채널 0과 1을 쓴다.
LVTS는 기기 트리에 레지스터와 인터럽트를 전달하는 단계다.

```sh
python3 -B "$x/qemu-board-check.py" --medium usb --sensors g3d1
python3 -B "$x/qemu-board-check.py" --medium sd --touch --sensors g3d1
python3 -B "$x/qemu-board-check.py" --medium usb --sensors optical
python3 -B "$x/qemu-board-check.py" --medium usb --sensors bad-list
```

`state.json`의 `sensors_verified`는 센서 목록, 첫 측정값, MH248 상태와 보드·LTE 온도의
대조 결과다. `optical`은 조도와 근접을 추가하고 덮개를 닫은 경우다. `bad-list`는
손상된 CRC가 있는 목록을 보낼 때 센서가 등록되지 않는지 확인한다.

센서 인계와 패킷 변환의 호스트 검사는 빌더에서 아래처럼 실행한다.

```sh
wire=Windows/MtkSensors
inc=Silicon/MediaTek/MediaTekPkg/Include
flags=(-O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all)
gcc -std=c11 "${flags[@]}" -c "$wire/ScpHub.c" -o "$T70_BUILD_OUTPUT/ScpHub.o"
g++ -std=c++17 "${flags[@]}" -I"$inc" -I"$wire" "$pkg/Tests/MT6789SensorTest.cpp" \
  "$T70_BUILD_OUTPUT/ScpHub.o" -o "$T70_BUILD_OUTPUT/test-scp"
"$T70_BUILD_OUTPUT/test-scp"
rm "$T70_BUILD_OUTPUT/ScpHub.o" "$T70_BUILD_OUTPUT/test-scp"
```

### APFS 루트 인증

루트 볼륨 UUID는 `04769D26-2CA0-4825-B443-E2E5F88300F2`다. APFS에서
`system-volume-auth-blob`과 `root-snapshot-name` 조회 실패 후 마운트를 완료했다.
VirtIO 대조 시험은 실제 루트 vnode의 `FSIOC_KERNEL_ROOTAUTH` 호출과 반환을 관찰해
`EAUTH (80)`을 확인했다. 21H461 BuildManifest의 SystemVolume 항목은
`Firmware/044-76040-038.dmg.root_hash`이며 Personalize가 참인 IM4P다.
실제 USB의 OS 컨테이너에서 이 UUID의 볼륨이 System 역할이며 `Sealed: No`,
스냅샷 0개임을 확인했다. 재검사할 때 Mac에서 `diskutil apfs list`로 외장 물리
파티션과 연결된 System 볼륨을 찾고 `diskutil info -plist <볼륨>`의 VolumeUUID와
Sealed, `diskutil apfs listSnapshots <볼륨>`의 스냅샷 목록을 확인한다.
EFI 파일 갱신은 시스템 볼륨의 봉인이나 스냅샷 생성 절차를 수행하지 않는다.

장치 상태와 날짜 변환 회귀 검사는 빌더에서 실행한다.

```sh
g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined \
  "$pkg/Tests/XnuBoardStateTest.cpp" -o "$T70_BUILD_OUTPUT/test-xnu-board"
"$T70_BUILD_OUTPUT/test-xnu-board"
rm "$T70_BUILD_OUTPUT/test-xnu-board"
```

### 2026-12-29 USB OTG 실기기 결과

Mac에서 EFI, OS, SystemOS와 두 GPT의 쓰기 후 읽기 검증이 완료됐다. T70 Pro는 USB EFI에서
XNU에 진입해 AppleImage4와 AMFI 초기화 및 BSD 초기화 일부까지 진행했다. 화면에서 확인한
중단 원인은 `AMFI: No PMGR?`다. 같은 문구가 USB 커널
`8a919c38bec378718abb479897b59c4f961b85e91018327d12005b27b58cbc84`의 원본 AMFI에 있다.
빌드에는 ApplePMGR 모듈이 들어갔지만, 실기기에서 AMFI가 필요한 PMGR 서비스는 게시되지 않았다.
사진에는 XNU의 USB 섹터 일치나 루트 마운트 성공이 기록되지 않았다.

패닉 출력에서 화면과 직렬 출력 대체 경로가 같은 콘솔을 쓸 때 한 글자가 두 번 나오는 문제는
XNU 소스에서 수정했다. 패닉 경로와 로그 저장은 유지한다.

### 펌웨어 종료 뒤 USB 읽기 검사

기존 USB의 FAT EFI 볼륨에서 `EFI/BOOT/BOOTAA64.EFI` 한 파일을
빌더의 `external-usb/usb-read-test/BOOTAA64.EFI`로 교체한다. 같은 런처는
`build.sh xnuboot`의 `XnuStage/EFI/Teclast/T70XnuBoot.efi`에서 만들 수 있다.
부트 메뉴의 볼륨 위 또는 U로 읽기 검사를 시작한다.

UEFI에서 부팅 USB의 GPT CRC 및 두 APFS 컨테이너 헤더를 확인한다. ExitBootServices 뒤에는
커널과 동일한 MUSB 호스트 인계 검사와 USB BOT 전송 코드로 장치를 다시 열고, EFI·OS·SystemOS
섹터의 CRC를 앞서 읽은 값과 비교한다. 화면 아래 여섯 칸은 차례로 펌웨어 종료, 호스트 인계,
USB 디스크 재연결, EFI, OS, SystemOS다. 통과는 초록색이고 실패는 X로 표시된다.
결과를 찍은 뒤 전원 버튼을 길게 눌러 재시작하면 된다. 이 검사는 실제 APFS 마운트나
iPadOS의 서명 검증 결과를 판정하지 않는다.

### 이전 패닉과 2026-12-29 재검증

- 12월 27일 사진에는 주소 0을 읽다가 난 `Kernel data abort`가 있다
  (`ESR=0x96000005`, `FAR=0`). 같은 날의 `937efba8` 기록에서 당시 T70 ADT의 GIC
  노드에 `AAPL,phandle`이 빠졌던 사실을 확인했다. 원래 XNU는 이 인터럽트 공급자를 찾지
  못하면 NULL을 통해 셀 수를 읽었다. 당시 바이너리 해시가 없어 사진의 명령어 주소까지
  확정할 수는 없다. ADT의 참조를 고친 데 이어 XNU `3ca5eb0`에서 공급자 누락과 잘린
  인터럽트 경로를 커널에서 직접 거부하도록 수정했다. 올바른 직결 및 매핑 경로와 오류
  반환을 모의 입력으로 확인했다.
- `failed to get manifest properties`가 보였던 초기 빌드에는 Image4에 필요한 ADT 노드가
  빠져 있었다. 현재 장비용 ADT에서 Image4와 AMFI 초기화까지 진행되는 것을 확인했다.
- `IOCPUInterruptController: not registry member at registerService()`는 컨트롤러가
  플랫폼 공급자에 연결되기 전에 등록을 시도해서 발생했다. XNU `554b898`에서 등록 순서와
  인터럽트 벡터 범위 검사를 수정했다. 새 QEMU 기록에서 등록 오류 없이 GIC 및 타이머 초기화와 루트 선택을 확인했다.
- 실기기의 `AMFI: No PMGR?`는 여전히 남아 있다. 순정 MT6789 장치 트리에서는
  PSCI와 SCPSYS가 확인되지만, 원본 AMFI가 요구하는 동작을 제공하는 공급자는 확인되지 않았다.

외장 USB에 기록했던 동일한 GPT 이미지 파일을 QEMU의 VirtIO 디스크에 읽기 전용으로 연결하면,
APFS 시스템 볼륨 UUID와 읽기 전용 마운트가 확인된다. 원본 Apple APFS 루트 인증 결과는
`EAUTH (80)`이며, 이 단계에서 사용자 공간에 진입하지 않았다. 이미지의 앞뒤 해시는 같다.
이 결과는 QEMU의 저장장치·인증 검증이며 실기기의 MUSB 읽기나 AMFI 통과는 별도다.

T70 ADT의 인터럽트 참조를 옮긴 QEMU 시험에서 타이머 인터럽트와 루트 선택을 확인했다.
캡처한 콘솔에 인터럽트 매핑 오류나 패닉은 없었다. 가상 GIC를 사용하므로 이 결과는
T70 실기기 재시험과 구분한다.

```sh
python3 "$x/qemu-check.py" --prelink security --checkpoint root-entry --cpu cortex-a55 --firmware-el 2 --t70-interrupts
python3 "$x/qemu-check.py" --prelink security-t70-external-apfs --checkpoint root-auth --cpu cortex-a55 --firmware-el 2
```

결과는 `analysis/xnu-qemu-prelink-security-t70-external-apfs-root-auth-a55-el2-execution.json`에 있다.

## 후속 단계와 통과 조건

1. 추후 시험 볼륨에는 /dev와 /sbin을 마련한다. 호환되는 원본 시스템 볼륨과 인증 입력을 확보한 후
   dyld와 캐시 적합성을 검사하고 PID 1이 사용자 모드에서 명령을 실행하는지 확인한다.
2. 물리 기기는 별도 승인과 복귀 계획이 있는 회차에만 외장 EFI로 시험한다.
   화면 로그, 한 코어, 실시간 메모리 예약, 13 MHz와 GIC를 확인한 뒤 외장 장치의 읽기 전용 루트를 시험한다.
   내장 UFS는 handoff, 전원과 DMA 정지 확인을 별도로 거친다.
3. 화면 방향과 터치 네 모서리, 다중 CPU 기동과 인터럽트, 충전과 온도, 절전 복귀를 차례대로 시험한다.
4. macOS 경로에서는 같은 XNU 세대와 호환되는 구성 요소, 사용자 주소 범위와 CPU 기능을 먼저 검증한다.
   원본 ABI가 일치하고 정식 로딩이 가능한 경우에만 동일한 단계로 진행한다.


## 가상 보드의 arm64e 실행

T70 Pro의 Cortex-A55·A76은 Armv8.2-A다. 기기용 커널은 기존 arm64 타깃을 사용한다.
가상 보드의 `pauth=on` 옵션은 Cortex-A710에서 포인터 인증 명령을 실행한다.
QEMU 서비스는 커널 키와 태스크 키를 분리해서 적용한다.
[Arm CPU 비교표](https://developer.arm.com/-/media/Arm%20Developer%20Community/PDF/Cortex-A%20R%20M%20datasheets/Arm%20Cortex-A%20Comparison%20Table_v4.pdf)
[Apple arm64e 문서](https://developer.apple.com/documentation/security/preparing-your-app-to-work-with-pointer-authentication)

### 빌드와 Cocoa 검사

맥의 Apple Clang은 Darwin 23에서 사용하는 포인터 인증 한정자를 처리한다.
`--qemu-arm64e`는 별도 커널과 ADT를 `RELEASE_CLANGPDB/XnuStage-macos-qemu-arm64e`에 만든다.
Cocoa용 QEMU를 최신 보드 소스로 갱신한 뒤 다음 두 검사를 실행한다.

```sh
mu="$HOME/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium"
x="$mu/Platforms/Teclast/t70proPkg/Xnu"
python3.13 -B "$x/prepare-cocoa.py"
python3.13 -B "$x/build-kernel.py" --os macos --qemu-arm64e
orb -m builder bash -c 'cd ~/teclast-t70pro/Mu-Silicium && bash Platforms/Teclast/t70proPkg/build.sh xnuqemu'
python3.13 -B "$x/test-qemu-pauth.py"
python3.13 -B "$x/qemu-arm64e-check.py"
```

기존 Cocoa 실행 파일의 소스 해시가 달라졌으면 `prepare-cocoa.py --refresh`로 갱신한다.
PAC 검사는 사용자 모드의 서명된 복귀와 태스크 전환 뒤에도 커널 키가 유지되는지 확인한다.
커널 검사는 실제 XNU의 CPU 정보를 읽어 `CPU_SUBTYPE_ARM64E (2)`를 확인한다.
XNU는 초기 부팅에서 독립 실행형 Mach-O의 체인 재배치를 처리하고 원래의 키와 한정자로 포인터를 서명한다.

결과는 `analysis/t70-qemu-arm64e/`의 `pauth.json`, `state.json`, `screen.png`에 저장한다.
현재 검증 범위는 CPU 형식 판별과 XNU 초기화까지다.
독립 커널은 일치하는 AppleImage4 모듈이 필요한 지점에서 중단되며, 이 시험에서는 `launchd`까지 실행되지 않았다.

### macOS 14.6.1 (23G93) 커널 컬렉션

`darwin-vm`과 같은 Apple 커널 컬렉션 경로를 사용한다. 이 저장소의 빌드는
`KernelCollectionBuilder`에 T70 XNU와 Apple 서명을 검사한 KDK 번들을 전달한다.
`vma2` 복원 커널 컬렉션에서 23G93 의존성 목록을 대조한다.
[darwin-vm의 개발 커널 빌드](https://github.com/jprx/darwin-vm#4-build-your-new-kc)

Apple의 23G93 KDK 패키지를 받아 `pkgutil --check-signature`으로 서명을 확인한다.
설치한 KDK 또는 패키지에서 풀어낸 같은 경로를 사용한다.
[Kernel Debug Kit 14.6.1 (23G93)](https://github.com/dortania/KdkSupportPkg/releases/tag/23G93)

```sh
kdk=/path/to/KDK_14.6.1_23G93.kdk
ipsw=/path/to/UniversalMac_14.6.1_23G93_Restore.ipsw
python3.13 -B "$x/macos_collection.py" --kdk "$kdk" --ipsw "$ipsw"
python3.13 -B "$x/qemu-arm64e-check.py" --collection
```

컬렉션은 `tools/xnu-prelink-macos/23G93/kernel.macho`에, 입력과 결과 해시는
`analysis/xnu-macos-qemu-arm64e-prelink-build.json`에 저장한다.
Cocoa 화면과 XNU 상태는 `analysis/t70-qemu-arm64e-23G93/`에 저장한다.
`--collection` 검사는 AppleImage4·AMFI 등록과 FIPS POST를 확인한다.
23G93의 Sandbox는 부팅 중 같은 컬렉션의 AMFI 등록 함수를 호출한다.
Cocoa에서 AppleImage4 6.3.0·AMFI·Sandbox 등록과 corecrypto FIPS POST를 확인했다.
봉인된 로컬 23G93 VM의 System 스냅샷은 별도의 USB·SD 부팅 명령으로 검사한다.
검사는 VM 디스크를 읽기 전용으로 확인하고 QEMU에서 임시 오버레이를 사용한다.

```sh
vm=/path/to/vm23G93/disk.img
python3.13 -B "$x/qemu-board-check.py" --macos-volume --system-volume \
    --macos-arm64e --macos-ipsw "$ipsw" --vm-image "$vm" --medium both
```

volume_handoff.py는 arm64e ADT에 16바이트 TrustCache 자리표시자를 넣는다.
DarwinBoot가 그 자리에 원본 세 캐시를 배치하고 XNU가 세 모듈을 모두 읽는다.
재현에는 qemu-board-check.py를 --medium usb --macos-volume --system-volume
--macos-arm64e --macos-ipsw, --vm-image, --cryptexes, --hold-seconds 20과 함께 실행한다.

관찰 기록은 analysis/t70-native-usb-macos-23G93-sealed-arm64e-system-volume-cryptexes/에 저장한다.
System 스냅샷 선택, root hash 성공, 동일 BSD 장치의 UUID와 mount-complete,
SecureDT 상태 1 및 208바이트 입력을 snapshot_verified로 대조한다.
macOS 사용자 공간을 확인하려면 arm64e 컬렉션을 T70 외장 저장장치 모듈과 함께 링크한 뒤
Cocoa에서 설치본을 부팅한다.

```sh
python3.13 -B "$x/macos_collection.py" --kdk "$kdk" --ipsw "$ipsw" --t70-external
python3.13 -B "$x/qemu-board-check.py" --medium usb --macos-volume --system-volume \
    --macos-arm64e --macos-userspace --macos-ipsw "$ipsw" --vm-image "$vm"
```

QEMU는 원본 VM을 backing으로 열고, 게스트 쓰기는 실행 후 제거되는 qcow2에 기록한다.
arm64e 저장장치 드라이버는 확인된 APFS 파티션에만 쓰기를 허용한다. System은 봉인된
스냅샷에서 마운트하고, Preboot의 그룹 디렉터리에는 해당 설치본의 실제 볼륨 그룹 UUID를
사용한다. 화면과 상태는
`analysis/t70-native-usb-macos-23G93-sealed-arm64e-system-volume-userspace/`에 저장한다.

launchd가 Preboot를 마운트하고 `cryptex1/current`를 열었다. 다음으로
`apticket.mediatek,mt6789.im4m`을 찾았고, 파일이 없는 상태에서 SIGSEGV로 종료했다.
설치본 Preboot의 티켓은 원래 가상 Mac의 vma2macosap용이다. 패닉 뒤 APFS 동기화에서도
MUSB 쓰기 I/O 오류가 한 건 관찰됐다.

## PAC/RETAB QEMU 검사

EFI 시험기는 ID_AA64ISAR1_EL1에서 주소 PAC 지원을 확인한 뒤
PACIBSP로 LR을 서명하고 RETAB으로 되돌아오는지 검사한다.
현재 QEMU에서는 A710 모델과 pauth=on을 사용한다.

python3 "$x/qemu-check.py" --prelink security-t70-ufs-apfs --checkpoint root-auth --cpu cortex-a710 --firmware-el 2 --pauth --view

PAC-RETAB=ok는 QEMU 가상 CPU의 서명된 복귀 경로가 동작했음을 뜻한다.
이 결과는 T70 실기 CPU 지원을 의미하지 않는다. XNU는 이어서 기존 APFS 루트 인증 지점까지 진행한다.
