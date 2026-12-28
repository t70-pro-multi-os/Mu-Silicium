# T70 Pro XNU 빌드와 복구

## 어느 단계까지 동작하는가

| 대상 | 확인한 동작 | 남은 문제 |
| --- | --- | --- |
| 공통 | T70 Pro 순정 DTB와 오버레이를 재합성하고 CPU 8개, GICv3, PSCI SMC, 타이머 13 MHz를 확인했다. | 실기기의 런타임 예약 메모리, GOP, GIC와 타이머를 검증해야 한다. |
| iPadOS 17 계열과 macOS 14 기본 커널 | ARM64 커널 두 개를 링크했다. QEMU에서 Cortex-A55와 A76을 각각 한 개씩 사용해 4 KiB MMU, POST와 PRNG 준비를 확인했다. | 두 기본 커널은 Image4 공급자가 없어 BSD 진입 전에 멈춘다. |
| iPadOS 17.7.11 (21H461) 모듈 시험 | 가상 디스크에서 HFS+를 읽기 전용으로 연결했다. PID 1이 /sbin/launchd를 실행하려다 빈 볼륨에서 ENOENT로 중단됐다. | 사용자 프로그램을 실행하지 못했다. 빈 루트에는 /dev 마운트 지점도 없다. |
| macOS 27.2.1 (26B131) 참조 | 보관한 원본의 제품 식별자, BuildManifest, 구성 파일 해시와 arm64e 커널 버전을 대조했다. | 일반 arm64의 Darwin 23 커널과 원본의 ABI가 다르다. 해당 macOS를 부팅하지 않았다. |

`verify-offline.py`는 현재 빌드 결과와 같은 해시의 VM 기록을 대조하고 UFS 호스트 검사 다섯 가지를 실행한다.
`--expect-missing-init`은 빈 루트에 대한 음성 시험이다. 통과하려면 실제 HFS+ 루트와 PID 1을 확인하고
execve 경로와 결과, 커널 중단 사유와 errno가 모두 일치해야 한다. 사용자 공간 성공과 구분한다.
모든 실행은 빌더 내부에서 이루어진다. 기기 파티션, Windows 부팅 이미지와 EFI 부팅 순서를 변경하지 않는다.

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

## 후속 단계와 통과 조건

1. 추후 시험 볼륨에는 /dev와 /sbin을 마련한다. 호환되는 원본 시스템 볼륨과 인증 입력을 확보한 후
   dyld와 캐시 적합성을 검사하고 PID 1이 사용자 모드에서 명령을 실행하는지 확인한다.
2. 물리 기기는 별도 승인과 복귀 계획이 있는 회차에만 외장 EFI로 시험한다.
   화면 로그, 한 코어, 실시간 메모리 예약, 13 MHz와 GIC를 확인한 뒤 외장 장치의 읽기 전용 루트를 시험한다.
   내장 UFS는 handoff, 전원과 DMA 정지 확인을 별도로 거친다.
3. 화면 방향과 터치 네 모서리, 다중 CPU 기동과 인터럽트, 충전과 온도, 절전 복귀를 차례대로 시험한다.
4. macOS 경로에서는 같은 XNU 세대와 호환되는 구성 요소, 사용자 주소 범위와 CPU 기능을 먼저 검증한다.
   원본 ABI가 일치하고 정식 로딩이 가능한 경우에만 동일한 단계로 진행한다.


## PAC/RETAB QEMU 검사

EFI 시험기는 ID_AA64ISAR1_EL1에서 주소 PAC 지원을 확인한 뒤
PACIBSP로 LR을 서명하고 RETAB으로 되돌아오는지 검사한다.
현재 QEMU에서는 A710 모델과 pauth=on을 사용한다.

python3 "$x/qemu-check.py" --prelink security-t70-ufs-apfs --checkpoint root-auth --cpu cortex-a710 --firmware-el 2 --pauth --view

PAC-RETAB=ok는 QEMU 가상 CPU의 서명된 복귀 경로가 동작했음을 뜻한다.
이 결과는 T70 실기 CPU 지원을 의미하지 않는다. XNU는 이어서 기존 APFS 루트 인증 지점까지 진행한다.
