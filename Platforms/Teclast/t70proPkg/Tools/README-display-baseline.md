# T70 Pro 실기 화면 확인 기준: 2026-12-18

## 고정점

- **Git 태그:** `t70pro-display-known-good-20261218`
- **소스:** `8cc82ae625c0376bf2489dd95069f8625b10459a` (`woa/prm-stability-eb9ba3a`)
- **하위 모듈:** `Silicium-ACPI c74de7284ae8f168eb1f829180b406b2b6d63c07`,
  `Mu_Basecore 9ee0862c4906fdbcd51775ea117ed904e215efc0`. 다른 하위 모듈도 태그가 가리키는 gitlink를 그대로 사용한다.
- **실기 확인:** 2026-12-18 09:11 KST, 사용자가 `T70Pro-8cc82ae-boot_b.img`에서 화면 출력을 확인했다.
  Windows 전체 부팅, 절전, USB, 배터리 및 무선 동작까지 확인한 것은 아니다.

이 기준은 LK가 초기화한 패널을 이어받는다. EFI 로고 그리기가 성공하고 GPIO 모드·방향,
패널 전원 및 eDP 리셋 상태가 일치할 때만 백라이트를 복원한다. 정상 EFI 부팅에 별도
충전 대기, 노란 표시, 패널 전원 재초기화를 붙이지 않는다. EFI PMIC는 MT6789 AP SWINF2의
준비 상태를 확인하고 응답이 정리된 뒤에만 읽은 값을 공개한다. 배터리 전압을 못 읽는 것과
패널 출력 복원 여부를 결합하지 않는다.

## 빌드: Linux builder, ARM64 RELEASE_CLANGPDB

기존 작업 트리와 빌드 환경을 사용한다. 아래는 저장소 루트에서 실행하는 명령이다.
다른 변경을 작업 중이라면 작업 내용을 먼저 보존하고 아래 태그를 선택한다.
문서 추가 커밋이나 브랜치 최신 커밋이 아니라 **태그 대상**으로 재현한다.

```bash
git switch --detach t70pro-display-known-good-20261218
test "$(git rev-parse HEAD)" = 8cc82ae625c0376bf2489dd95069f8625b10459a
git submodule status --recursive
source /home/builder/teclast-t70pro/env.sh
p=Platforms/Teclast/t70proPkg
python3 -I -B "$p/verify-mediatek.py" --tests DeviceBootManagerTest PmicWrapperTest MtkPmicBrokerTest
T70_WINDOWS_URS=0 T70_WINDOWS_URS_AUTO=1 T70_BUILD_OUTPUT=Build/t70-lk-display-auto \
  bash "$p/build.sh" firmware
```

하위 모듈 상태에 `-`, `+`, `U`가 있으면 중단하고 태그의 고정 버전을 준비한다.
공용 빌드 락은 `build.sh`가 잡는다. 시험용 `firmware-trial`이나 `URS_AUTO`를 생략한
기본 빌드는 이 기준이 아니다. 재현 결과가 아래 해시와 다르면 같은 이름으로 배포하지 않는다.

## 64MiB boot_b 패키지 만들기

빌드의 `T70Pro-UEFI-boot.img`는 포장 전 원본이다. `boot_b`로 그대로 전달하지 않는다.
기존 개발용 `boot_b-powerpath.img` (64MiB, SHA-256
`8adac1bd46a72f84c69de0b55362830973d6c127a106a1f03e2e986fa3e2c691`)를 템플릿으로 사용한다.
`BOOT_B_TEMPLATE`와 `AVBTOOL`에 검증된 로컬 파일의 경로를 지정한다. `AVBTOOL`은
builder의 기존 `tools/avbtool/avbtool.py`이며 이 기준에서 확인한 SHA-256은
`e5a664a38db623da00f080219bc0ee60a640a9dc4a872803616fae4938ac749b`이다.

```bash
: "${BOOT_B_TEMPLATE:?Set the verified boot_b-powerpath.img path}"
: "${AVBTOOL:?Set the pinned avbtool.py path}"
printf '%s  %s\n' 8adac1bd46a72f84c69de0b55362830973d6c127a106a1f03e2e986fa3e2c691 "$BOOT_B_TEMPLATE" | sha256sum -c -
printf '%s  %s\n' e5a664a38db623da00f080219bc0ee60a640a9dc4a872803616fae4938ac749b "$AVBTOOL" | sha256sum -c -
b=Build/t70-lk-display-auto/RELEASE_CLANGPDB
printf '%s  %s\n' c44c3b5a18143d309cde32ba56f920769369ef9c0947169886dbb45fd770f367 "$b/T70Pro-UEFI-boot.img" | sha256sum -c -
tmp=$(mktemp -d)
python3 -I -B - "$b/T70Pro-UEFI-boot.img" "$tmp/kernel.lz4" <<'PY'
from pathlib import Path
import struct
import sys
src, out = map(Path, sys.argv[1:])
d = src.read_bytes()
assert d[:8] == b"ANDROID!" and struct.unpack_from("<I", d, 40)[0] == 4
n = struct.unpack_from("<I", d, 8)[0]
assert 0 < n <= len(d) - 4096
out.write_bytes(d[4096:4096+n])
PY
lz4 -dc "$tmp/kernel.lz4" | cmp - "$b/T70Pro-UEFI.Image"
python3 -I -B Platforms/Teclast/t70proPkg/Tools/package-boot.py \
  --boot-b-template "$BOOT_B_TEMPLATE" --kernel "$tmp/kernel.lz4" \
  --raw-image "$b/T70Pro-UEFI.Image" --avbtool "$AVBTOOL" \
  --out "$HOME/.tmp/T70Pro-8cc82ae-boot_b.img"
printf '%s  %s\n' ab63c3d3b2d24abd1746890ae37ee0e31da1129b8f52f01b9bf736981899c306 "$HOME/.tmp/T70Pro-8cc82ae-boot_b.img" | sha256sum -c -
```

포장기는 템플릿과 최종 이미지의 무결성 및 AVB 푸터를 확인한다. 제조사 서명이 아니며,
기존 잠금 해제 개발 장비용이다. 이 절차는 파일만 만들며 플래싱하지 않는다.

## 기준 파일과 검증 범위

| 파일 | SHA-256 |
| --- | --- |
| `FV/SILICIUM_UEFI.fd` | `24702e3076a1fb7d85a507403d6774ceb96b6bc2166bf638187776fc54295bf9` |
| `T70Pro-UEFI.Image` | `1682e2e6cff7e4a01e24068b62ad6865e289f6d8246fe676ea759d0b1e04c86a` |
| 포장 전 `T70Pro-UEFI-boot.img` | `c44c3b5a18143d309cde32ba56f920769369ef9c0947169886dbb45fd770f367` |
| iCloud에 올린 `T70Pro-8cc82ae-boot_b.img` | `ab63c3d3b2d24abd1746890ae37ee0e31da1129b8f52f01b9bf736981899c306` |
| SSH로 보낸 `T70Pro-4c67a9e-drivers-test-signed.zip` | `938bde66e46848347b3fe5000e6d76b85a591eff3ccee2fa639234725bb81047` |

정확한 릴리스 ARM64 Image에서 QEMU의 LK 일반 부팅과 SD EFI 셸을 확인했다.
`4c67a9e`와 새 EFI의 ACPI 테이블 19개 및 `MtkUfsPrm.efi` 바이너리는 동일하다.
그래서 파일명의 커밋이 다른 위 개발서명 드라이버 묶음이 이 EFI에 대응한다.
이전 포장 전 `T70Pro-4c67a9e-boot.img`는 이 기준의 대체 파일이 아니다.
