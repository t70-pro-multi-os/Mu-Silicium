# 펌웨어 에뮬레이션 TPM 2.0 설계

Windows가 기본 드라이버(`tpm.sys`)만으로 TPM 2.0을 찾아 쓰게 한다.
TPM 엔진은 보안 영역이 아닌 일반 펌웨어(UEFI 실행 중 드라이버) 안에서 돈다.

## 0. 먼저 밝혀 둘 한계

**현재 TPM 엔진은 일반 UEFI 메모리에서 실행된다. 커널 권한으로 그 상태에 접근할 수 있다.**

- 엔진 상태(시드, 키, 사전 공격 잠금 횟수)는 OS가 읽고 쓸 수 있는 메모리에 있다.
- NV 사본은 ESP의 `\EFI\EmuTpm\nv-a.bin`·`nv-b.bin`에 평문으로 있다.
  디스크를 읽을 수 있는 사람은 이 TPM을 통째로 복제할 수 있다.
  사건 기록으로 PCR 값을 다시 만들 수 있으므로, 디스크만으로 BitLocker 키도 풀 수 있다.
  이 TPM의 BitLocker 보호는 디스크 도난을 막지 못한다.
- 옛 NV 파일로 되돌리면 TPM 상태(사전 공격 잠금 횟수 포함)도 되돌아간다.
  보안 저장소(RPMB 등)를 쓰지 않으므로 되돌림을 막을 방법이 없다.
  PIN 반복 시도 제한도 디스크에 접근할 수 있는 사람에게는 효과가 없다.
- PCR0의 측정자는 펌웨어 자신이다. 하드웨어 신뢰 뿌리가 없으므로, PCR 값은 펌웨어가 정직한 만큼만 의미가 있다.
- EK 인증서가 없다. 제조사 인증 기관이 없으므로 원격 증명(attestation)은 되지 않는다.

실기에서 확인할 목표는 다음과 같다.
- Windows 11 설치 조건을 통과한다.
- `tpm.msc`에서 준비된 TPM으로 보인다.
- Windows Hello PIN과 BitLocker가 TPM을 쓴다.
- 측정 부팅 PCR이 실제로 쌓인다.

## 1. 손대지 않는 것

- `tee_a`/`tee_b`, `gz`, `lk`, `preloader`, RPMB와 그 밖의 펌웨어 파티션은 읽지도 쓰지도 않는다.
- Windows 코드나 메모리를 펌웨어가 고쳐 쓰지 않는다.
  Windows는 공개 규약만으로 TPM을 찾는다: ACPI `TPM2` 표, `MSFT0101` 장치, TCG `_DSM`, PRM.
- 보안 RNG는 MediaTek SiP 호출(`0x8200026A`)로 값을 받기만 한다. 보안 영역 코드는 바꾸지 않는다.

## 2. 구성

```
Windows tpm.sys ── CRB 영역(명령·응답 버퍼) ── _DSM(시작) ── AML ──┐
                                                                 │ PlatformRtMechanism OpRegion
                                                                 ▼
                                   acpi.sys PRM 처리 ── EmuTpmRuntimeDxe(START·SYNC 처리기, 엔진)
                                                                 │ 커밋마다
                                                                 ▼
                          예약 RAM의 NV 슬롯 2개 ── Notify 0x80 ── EmuTpmNv.sys(Windows 도우미)
                                                                 │
                                                                 ▼
                                               ESP \EFI\EmuTpm\nv-a.bin, nv-b.bin
부팅 때: EmuTpmStoreDxe가 ESP 파일·RAM 슬롯 중 하나로 엔진 시작 → Tcg2Dxe → 측정 부팅
```

| 부분 | 위치 |
|---|---|
| 엔진(ms-tpm-20-ref) + 플랫폼 층 | `EmuTpmPkg/Library/TpmRefLib` |
| 실행 중 드라이버, PRM 처리기 | `EmuTpmPkg/Drivers/EmuTpmRuntimeDxe` |
| 부팅 때 시작·PPI·MOR·PCR0 | `EmuTpmPkg/Drivers/EmuTpmStoreDxe` |
| Tcg2Dxe용 장치 라이브러리 | `EmuTpmPkg/Library/Tpm2DeviceLibEmu` |
| NV 이미지 형식과 두 칸 저장 | `EmuTpmPkg/Library/EmuTpmNvLib`, `Include/EmuTpm/NvImage.h` |
| 공유 영역 배치 | `Include/EmuTpm/Layout.h` |
| ACPI | Silicium-ACPI `Platforms/Teclast/t70pro/TPM2.aslc`, `Tpm.asl` |
| Windows 도우미 | `Windows/EmuTpmNv` |
| 시험 | `EmuTpmPkg/Tests`, `Windows/EmuTpmNv/test-core.py` |

## 3. 엔진

- Microsoft `ms-tpm-20-ref`, 커밋 `ee21db0a941decd3cac67925ea3310873af60ab3`(TPM 2.0 사양 1.83)에 고정한다.
- `TpmRefLib/prepare-source.py`가 필요한 경로만 받아 sha256(`source.json`)을 확인한다.
  - 원본은 저장소 밖 `<저장소>/../tpm-sources/ms-tpm-20-ref`에 둔다.
  - 라이브러리는 무시된 링크 `TpmRefLib/ms-tpm-20-ref`로 그 원본을 쓴다.
  - 저장소에는 원본 코드도, 미리 빌드한 파일도 넣지 않는다.
- `build.sh`는 `t70pro.dsc`를 빌드할 때마다 `prepare-source.py --locked`를 부른다.
  없으면 받고, 있으면 확인만 한다.
- 설정 변경은 `Config/TpmConfiguration/*.h` 머리 주석에 적었다.
  - 시뮬레이터 훅과 강제 실패, 시험용 벤더 명령을 끈다.
  - RSA 3072/4096, SM2, Camellia, 쓰지 않는 곡선을 끈다.
  - NV는 32 KiB다.
  - RSA 2048, P-256/P-384, AES, SHA-1/256/384는 남긴다.
- 암호는 CryptoPkg의 OpenSSL(`OpensslLibCrypto`) 중 상태 없는 부분만 쓴다(큰 수, AES, SHA).
  - OpenSSL 스레드 함수는 `OsslThreadStub.c`로 막는다.
  - 그래서 공급자·라이브러리 문맥 같은 전역 상태가 실행 중 드라이버에 들어오지 않는다.
  - `Tests/check-firmware-build.py`가 빌드마다 링크된 OpenSSL 객체 목록(현재 23개)과 PRM 내보내기 3개를 확인한다.
- 엔진 힙은 실행 중 드라이버의 정적 256 KiB 영역이다. 부팅 서비스가 끝난 뒤에도 메모리를 할당하지 않는다.

## 4. Windows가 TPM을 찾고 부르는 길

### 4.1 표와 장치

- `TPM2` 표(개정 4, 52바이트)의 내용:
  - 플랫폼 종류는 클라이언트다.
  - 제어 영역은 `0x43F5F000`이다.
  - 시작 방식은 2, 즉 ACPI 시작이다.
  - 사건 기록 위치(LAML/LASA)는 넣지 않는다. Windows는 UEFI에서 `EFI_TCG2_PROTOCOL`로 기록을 받는다.
- `\_SB.TPM`의 객체:
  - `_HID`/`_CID`는 `MSFT0101`이다.
  - `_CRS`는 CRB 제어 영역과 명령·응답 버퍼(`0x43F5F000`, 12 KiB)다.
  - `_STA`는 펌웨어가 메일박스에 "준비" 또는 "엔진 실패"를 적었을 때만 장치를 보인다.
    엔진이 없거나 멈췄으면 TPM이 없는 것으로 보인다.
- 실행 순서:
  1. `tpm.sys`가 명령을 명령 버퍼에 쓰고 CRB `Start`를 1로 둔다.
  2. 시작 `_DSM`(`6bbf6cab-5463-4714-b7cd-f0203c0368d4`) 함수 1을 부른다.
  3. AML이 PRM START 처리기를 부른다.
  4. 처리기가 명령을 실행하고 응답을 쓴 뒤 `Start`를 0으로 돌린다.

### 4.2 PRM 경로

- AML은 `PlatformRtMechanism` OpRegion에 26바이트 버퍼를 쓴다(ACPI 6.4 PRM 규약).
  - 0: 상태 바이트
  - 1–8: 처리기 반환 `EFI_STATUS`
  - 9: 명령(0 = 실행)
  - 10–25: 처리기 GUID
- 처리기는 두 개다.
  - START(`1503a67c-…`): 명령 하나를 실행한다.
  - SYNC(`9488426a-…`): PPI 요청과 MOR 값을 NV에 반영한다.
- 공유 영역은 PRM 문맥의 실행 중 MMIO 범위로 넘어간다.
  - OS가 바꾼 가상 주소를 처리기가 받는다.
  - 처리기는 고정 물리 주소·길이와 맞는 범위 하나만 받아들인다.
  - 공유 영역은 캐시하지 않고, 정렬된 32비트 접근만 한다.
- Windows는 시스템 버스 `\_SB._OSC`가 PRM 지원을 승인한 뒤 AML의 PRM 호출을 허용한다.
  DSDT는 운영체제가 요청한 기능 중 DWORD 2의 비트 21만 승인하고 나머지는 마스킹한다.
  `verify-acpi.py`가 조회와 확정, 잘못된 UUID·개정·크기를 검사한다.
  [ACPI 6.6 시스템 버스 기능 협상](https://uefi.org/specs/ACPI/6.6/06_Device_Configuration.html)
- 첫 TPM 이벤트에서 `0xC0140018`이 나오면 ACPI 영역 접근 실패다. 그 뒤 `Start=1`이 남으면
  후속 명령은 `0xC0000708`로 거부된다. 두 번째 오류만으로 메모리 자원 충돌을 단정할 수 없다.
- 커밋이 일어나면 처리기가 메일박스 `NOTIFY`를 세운다.
  AML은 이를 지우고 저장 장치(`\_SB.TPMS`)에 `Notify(0x80)`를 보낸다.

### 4.3 다른 구현 방식

| 방법 | 판단 |
|---|---|
| TrustKernel T6 안의 fTPM | 기기가 허용하는 서명으로 배포되는 TPM 앱, 부팅 전 호출 경로와 독립 저장소가 필요하다(4.4절). |
| ATF/SMC 처리기 | 보안 펌웨어 변경. 금지. |
| 시작 방식 7(CRB만, 하드웨어 트랩) | `Start` 쓰기를 가로챌 하드웨어가 없다. 하이퍼바이저(`gz`)는 MTK 것이라 바꿀 수 없다. |
| AML만으로 TPM 구현 | AML로 RSA·ECC를 할 수 없다. |
| Windows 드라이버가 TPM 행세(가상 TPM 드라이버) | 기본 드라이버 `tpm.sys`를 대체해야 한다. 설치 환경(WinPE)에는 드라이버가 없어 설치 검사도 통과하지 못한다. Windows 구성 요소를 바꾸는 셈이다. |
| 엔진을 Windows 도우미에 두고 ACPI가 도우미를 깨움 | 도우미가 뜨기 전(부팅 관리자, WinPE)에는 TPM이 없다. 시드가 OS 쪽 파일 하나뿐이다. |
| **ACPI 시작 + `_DSM` → PRM(선택)** | 엔진이 펌웨어에 있어 첫 명령부터 쓸 수 있다. Windows 쪽은 기본 드라이버뿐이다. 도우미는 저장만 맡는다. |

### 4.4 T70 Pro에서 AP 보안 영역을 쓰는 조건

순정 DT의 TEE는 TrustKernel이다. 순정 vendor의 VINTF에는 KeyMint·Gatekeeper·SecureClock·SharedSecret 서비스가 있다. `/vendor/app/t6`의 앱 목록과 DT에서 표준 OP-TEE fTPM을 확인할 수 없었다. T6는 서명을 확인한 뒤 보안 앱(TA)을 동적으로 불러올 수 있다. 이 기기가 허용하는 서명과 TPM 서비스의 제공 여부는 제조사 확인이 필요하다. [TrustKernel T6](https://www.trustkernel.com/en/products/device/tee/t6.html)

- Windows용 TA가 TPM 명령을 받아 PCR, 봉인 정책, 잠금 횟수와 영구 키를 관리해야 한다. UEFI의 TCG2 경로와 Windows의 ACPI 시작 경로가 같은 인스턴스를 사용해야 한다. [Microsoft의 fTPM 구현](https://github.com/microsoft/MSRSec/blob/master/TAs/optee_ta/fTPM/README.md)
- 순정 `/vendor/etc/init/trustkernel.rc`는 `teed`를 통해 T6 파일 저장소와 RPMB에 접근한다. Ubuntu Touch의 `t70pro.config`도 TrustKernel RPMB 경로를 켠다. Windows 부팅 전부터 쓸 수 있는 저장 경로와 TA별 접근 권한, 이전 상태로 되돌리는 것을 막는 기능이 필요하다. TPM 초기화와 키 교체의 범위는 Windows용 TA로 한정한다.
- Android KeyMint는 부팅 검증 키와 잠금 상태에 키를 결속한다. 같은 칩을 쓰는 세 OS의 독립성을 확인하려면 OS를 오가며 Android 잠금 해제와 기존 키 사용, Ubuntu Touch의 TEE 서비스, Windows 재부팅 뒤의 TPM 영구 객체와 측정 기록을 각각 검사한다. [Android 키 결속 규칙](https://source.android.com/docs/security/features/keystore/features#root-of-trust-binding)

## 5. 측정 부팅과 사건 기록

- PEI가 없으므로 SecurityPkg `Tcg2Dxe`를 DXE에서 바로 쓴다.
  - 장치 라이브러리는 `Tpm2DeviceLibEmu`다.
    `EmuTpmStoreDxe`가 엔진을 시작했다는 프로토콜을 기다린다.
  - 해시는 `HashLibBaseCryptoRouterDxe`에 SHA-1·SHA-256 인스턴스를 붙인다.
    `PcdTpm2HashMask = 3`이다.
  - 사건 기록은 crypto-agile 형식(SHA-1+SHA-256)이다.
- `SecurityStubDxe`에 `DxeTpm2MeasureBootLib`를 붙인다(`TPM_MEASURE_BOOT`).
  - 불러오는 EFI 이미지는 PCR 2/4에, GPT는 PCR 5에 쌓인다.
  - `Tcg2Dxe` 자체가 쌓는 것: PCR 7(보안 부팅 변수), 0–7 구분자, PCR 4/5 동작 사건.
- PCR0은 `EmuTpmStoreDxe`가 쌓는다.
  - `EV_S_CRTM_VERSION`: `PcdFirmwareVersionString`.
  - `EV_EFI_PLATFORM_FIRMWARE_BLOB2`: SEC가 압축을 푼 주 볼륨(FVMAIN)이다.
    - 설명은 `Fv(2C099D7D-0E0A-4EA0-877A-3690F2CF52C7)`(edk2 Tcg2Pei와 같은 형식)이다.
    - 이 바이트는 빌드로만 정해진다.
  - 불러온 FD 전체는 측정하지 않는다. SEC가 그 안에서 바로 실행되므로, FD 바이트가 빌드만으로 정해진다고 보장할 수 없다.
  - 주 볼륨을 찾지 못하면 펌웨어 덩어리를 쌓지 않는다.
    PCR0이 정상 부팅과 달라지므로 BitLocker가 복구를 요구한다(조용히 틀린 값을 쌓지 않는다).
- Windows 부팅 관리자는 PCR 11–14를 쌓는다.
- PPI 대기 요청은 Tcg2Dxe가 시작되기 전에 처리된다(9절).
- 제약
  - 펌웨어가 바뀌면 PCR0이 바뀐다. 펌웨어 갱신 전에 BitLocker를 일시 중지해야 한다.
  - 이 펌웨어는 `ENABLE_SECUREBOOT=0`이다. PCR 7 결속을 쓸 수 없으니 자동 장치 암호화는 켜지지 않는다.
    수동 BitLocker(TPM 보호기, PCR 0·2·4·11 프로필)는 쓸 수 있다.
  - UEFI 변수는 RAM 에뮬레이션(`PcdEmuVariableNvModeEnable`)이라 재부팅하면 사라진다.
    Tcg2 프로토콜의 `SetActivePcrBanks` 요청은 변수로만 남고 처리되지 않는다.
    은행 변경은 PPI 작업 23으로 한다.

## 6. 실행 중 연속성

- 메모리 맵 항목 "Emulated TPM"은 `0x43F5F000`부터 128 KiB다.
  예약 메모리이고 캐시하지 않는다. "Bootstrap RAM"을 그만큼 줄였다.
  - 0x0000: CRB 제어 영역
  - 0x1000: 명령 버퍼
  - 0x2000: 응답 버퍼
  - 0x3000: 메일박스(상태, PPI, MOR, 알림, 진단 값)
  - 0x4000, 0xD000: NV 슬롯 2개(각 36 KiB)
- 실행 중 드라이버가 이 영역에 `EFI_MEMORY_RUNTIME`을 붙인다. OS가 매핑하고 주소를 바꿔 준다.
- 엔진 상태(힙 256 KiB, 버퍼, 플랫폼 상태)는 실행 중 드라이버의 데이터 구역에 있다.
  OS가 실행 중 서비스 메모리로 보존한다.
- 따뜻한 재시작 뒤에도 RAM 슬롯이 남아 있으면, 도우미가 아직 저장하지 못한 커밋까지 이어 쓴다(7절 선택 규칙).

## 7. NV 저장(전원이 끊겨도 깨지지 않게)

### 7.1 이미지

| 구간 | 크기 | 내용 |
|---|---|---|
| 머리 | 64 B | 매직 `ETNV`, 판, 크기, CRC-32, 순번(커밋마다 +1), 인스턴스 id(16 B, 제조 때 무작위) |
| 플랫폼 구간 | 4032 B | PPI 요청·인자·마지막 결과, MOR 값, 제조 횟수 |
| 엔진 NV | 32 KiB | ms-tpm-20-ref NV |

매직·크기·CRC가 모두 맞아야 유효하다.

### 7.2 두 칸 쓰기

RAM 슬롯과 ESP 파일은 모두 두 칸이다. 새 이미지는 가장 새 유효 이미지가 없는 칸에 쓴다.

1. 그 칸의 매직을 지운다. 비운다(flush).
2. 몸체를 쓴다. 비운다.
3. 매직을 쓴다. 비운다.

어느 지점에서 끊겨도 직전 이미지가 가장 새 유효 이미지로 남는다.
`Tests/Host/NvCrashTest.c`는 쓰기·비우기 하나하나 뒤에서 끊어 본다.

### 7.3 누가 어디에 쓰나

- 엔진 커밋: 실행 중 드라이버가 RAM 슬롯에 쓴다.
- SD 카드의 GPT EFI 시스템 파티션(ESP)만 쓴다. 펌웨어는 SD 장치 경로와 ESP 유형을 확인한 뒤 NV 파일을 읽는다. Windows 도우미가 파일 저장을 맡는다.
- 부팅 때 선택(`EmuTpmNvChoose`):
  - 디스크 이미지가 기준이다.
  - RAM 사본은 같은 인스턴스의 더 큰 순번일 때(저장 전 따뜻한 재시작)만 쓴다. 디스크 이미지가 없을 때도 쓴다.
  - 둘 다 없으면 새 TPM을 제조한다.
- 도우미의 덮어쓰기 규칙(`EmuTpmNvMayReplace`):
  - 같은 인스턴스의 더 큰 순번만 저장한다.
  - 다른 인스턴스나 더 새 파일은 거절하고 기록한다.
  - 예: 펌웨어가 파일을 못 읽어 새 TPM을 제조한 경우, 원래 TPM 파일을 지우지 않는다.

### 7.4 끊김별 결과

| 상황 | 결과 |
|---|---|
| RAM 슬롯 쓰기 중 끊김 | 이전 RAM 슬롯이 유효하다. 디스크 기준 선택은 그대로다. |
| 도우미 파일 쓰기 중 끊김 | 다른 파일이 유효하다. 다음 저장에서 마저 쓴다. |
| 도우미가 저장하기 전 전원 끊김 | 마지막으로 저장된 파일로 시작한다. 잃는 것은 그 사이 커밋이다. 커밋마다 Notify가 오므로 창은 작업 항목 하나만큼이다. |
| 최대 절전(전원 끊김) 직전 커밋 | 위와 같다. 절전 전환 중에는 디스크가 꺼지고 있을 수 있어 도우미가 파일을 쓰지 않는다. |
| 파일 손상 | CRC가 걸러 낸다. 다른 파일, 그다음 RAM 사본, 마지막으로 새 제조 순이다. |

다른 인스턴스가 검출되면 `\EFI\EmuTpm\nv-*.bin`을 보존하고 부팅한 SD와 저장 결과를 확인한다.
NV 파일 삭제나 TPM 초기화로 기존 키에 접근할 수 없게 될 수 있다. 장치 경고를 해소하기 위해 초기화하지 않는다.

## 8. 기기마다 다른 시드

- 저장된 이미지가 없으면 엔진이 제조한다.
  EPS·SPS·PPS 시드와 인스턴스 id는 엔진의 무작위 수 생성기에서 나온다.
- 엔트로피는 MediaTek 보안 RNG(SiP `0x8200026A`)에서 받는다.
  응답이 없으면 타이머 흔들림으로 대신하고, 메일박스 `ENTROPY` 비트 1에 그 사실을 남긴다.
- 같은 펌웨어를 올린 기기라도 시드가 모두 다르다. 이미지에 고정 시드는 없다.
- 제조사 값은 `EMU `이다(`TPM_PT_MANUFACTURER`).

## 9. PPI, 지우기, 잠금, MOR

- PPI `_DSM`(`3dddfaa6-…`)은 판 1.3이고 함수 0–8을 지원한다.
  - 받는 작업: 0, 5(지우기), 14·21·22(지우기 조합), 23(PCR 은행; SHA-1/SHA-256 안에서만), 24(EPS 바꾸기).
  - 요청은 SYNC로 NV 플랫폼 구간에 남는다. 다음 부팅 때 `EmuTpmStoreDxe`가 플랫폼 계층으로 실행하고 결과를 남긴다.
  - 결과는 함수 5로 읽는다.
- 확인 화면이 없다. 함수 8은 지원 작업마다 "허용, 물리 확인 필요 없음"(4)을 답한다.
  OS 관리자는 사용자 확인 없이 TPM을 지울 수 있다. 정직하게 그렇게 보고한다.
- ReadyToBoot에서 플랫폼 계층 권한을 무작위 값으로 바꾼다. OS가 플랫폼 계층을 쓸 수 없다.
- 사전 공격 잠금은 엔진 규칙 그대로다. 횟수는 NV에 남는다.
  잠금 해제는 Windows가 가진 잠금 권한(`DictionaryAttackLockReset`)이나 지우기로 한다.
- MOR `_DSM`(`376054ed-…`) 함수 1:
  - 값을 메일박스에 쓰고 SYNC로 NV에 남긴다.
  - 다음 부팅에 비트 0이 서 있으면 `EmuTpmStoreDxe`가 빈 메모리를 지운다.
  - UEFI 변수 `MemoryOverwriteRequestControl` 경로는 없다(변수가 저장되지 않는다).

## 10. Windows 도우미 `EmuTpmNv.sys`

- 맡는 장치는 `ACPI\HANA67C0`(`\_SB.TPMS`)다. `_CRS`는 NV 슬롯 두 개(읽기 전용)다.
- KMDF 1.33이다. `/DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33`로 빌드하고, `kmdf_bind.py`로 결속을 확인한다.
- 가져다 쓰는 것은 `ntoskrnl.exe`와 `WDFLDR.SYS`뿐이다.
- 저장 시점은 다음과 같다.
  - Notify 0x80
  - D0 진입
  - 시스템이 계속 도는 동안의 D0 이탈(비활성화·제거)
  - 종료 IRP(파일 시스템이 내려가기 전)
- 알림 콜백은 작업 항목을 넣기만 한다. 파일 작업은 모두 PASSIVE 수준이다.
- 저장 순서
  1. 맵된 슬롯을 정렬된 32비트 읽기로 복사한다.
  2. 가장 새 유효 이미지를 고른다.
  3. ESP의 두 파일과 비교한다.
  4. 7.3의 규칙대로 쓴다. 파일은 `FILE_WRITE_THROUGH`로 열고, 쓰기마다 비운다.
- `HKLM\SYSTEM\Setup\SystemPartition`에 기록된 볼륨의 버스가 SD이고 GPT 유형이 ESP인지 파일 생성 전에 확인한다. 대상이 다르면 저장을 중단하고 상태를 기록한다.
- RAM 슬롯에는 쓰지 않는다. 펌웨어의 RAM 슬롯과 엔진은 건드리지 않는다.
- 기록: 장치 하드웨어 키의 `Device Parameters`에 남는다. 결과가 바뀔 때와 저장할 때만 쓴다.
  - `Result`: 1 저장, 2 이미 같음, 3 이미지 없음, 4 거절, 5 입출력 오류
  - `Status`, `RamSequence`, `FileSequence`, `WrittenFile`, `Saves`, `Refusals`, `Errors`, `Time`
  - 저장 직후의 `FileSequence`는 쓰기 전에 확인한 파일 순번이다. 다른 인스턴스 또는 더 최신 파일을 발견하면 기존 파일을 보존하며 후속 알림에도 거절 상태를 유지한다.
- 설치 환경(WinPE)에서는 도우미가 없다. TPM은 동작하고, 그 사이 커밋은 RAM 슬롯에 남는다.
  설치된 Windows에 키트가 도우미를 넣은 뒤부터 ESP에 저장된다.

## 11. Windows 요구 사항별 정리

| 요구 | 충족 방법 | 남은 확인 |
|---|---|---|
| Windows 11 설치 TPM 검사(LabConfig 없이) | `TPM2` 표 + `MSFT0101` + ACPI 시작으로 기본 드라이버 `tpm.sys`가 TPM 2.0을 보고한다. 도우미 없이 동작한다. | 설치 매체 `boot.wim`에 `tpm.inf`·`tpm.sys`·`tbs.sys`가 있는 것은 목록으로 확인했다. 실제로 붙는지는 실기. |
| `tpm.msc` 준비됨 | 엔진이 Windows 준비 과정의 명령(소유 계층 권한, 영구 SRK `0x81000001`, 사전 공격 매개변수, NV 색인)을 지원한다. NV가 재부팅 뒤에도 남는다. | 실제 준비 작업 완료. EK 인증서가 없어 증명은 "지원 안 됨"일 수 있다. |
| Windows Hello PIN | PCP 공급자의 RSA 2048 키 생성·서명, PIN 실패 때 사전 공격 잠금 | 기기에서 RSA 키 생성 시간 |
| BitLocker / 장치 암호화 | 측정 부팅 PCR 0·2·4·7·11, 사건 기록, 봉인·해제 | 자동 장치 암호화는 보안 부팅이 꺼져 있어 불가. 수동 BitLocker 복구 없는 재부팅 확인(실기). |
| 실제 측정 부팅 PCR | Tcg2Dxe + DxeTpm2MeasureBootLib + PCR0(버전·FVMAIN) | Windows가 읽은 기록과 PCR 재계산 일치(실기) |

## 12. 시험

모두 builder에서 돌린다. 기기 결과는 없다.

| 시험 | 명령 | 내용 |
|---|---|---|
| 엔진 왕복 | `python3 -B EmuTpmPkg/Tests/run-host-tests.py` | 엔진을 호스트로 빌드해 mssim으로 띄운다. tpm2-tools로 시동, 능력, RSA 2048·P-256 키와 서명(openssl 검증), ECDH, NV, PCR 확장, 난수, 영구 키·NV가 전원 끊김 뒤 남는지, 사전 공격 잠금·해제, 지우기(잠금·플랫폼)를 본다. 스택·힙 최대값과 가장 느린 명령도 잰다. |
| NV 끊김 | 위 묶음 안 `NvCrashTest.c` | 쓰기·비우기 하나하나 뒤에서 끊고, 선택·거절 규칙을 확인한다. |
| ACPI `_DSM`/PRM | 위 묶음 안 `acpitest.py` | iasl(경고 0)과 acpiexec로 `_STA` 상태별 동작, 시작 `_DSM`, 알림 1회, PPI 함수 0–9, MOR, 모르는 UUID를 본다. |
| 사건 기록 | 위 묶음 안 `EventLogTest.c` | 펌웨어와 같은 바이트로 crypto-agile 기록을 만든다. `tpm2_eventlog` 해석과 재계산이 엔진의 PCR0과 두 은행 모두 같은지 본다. |
| 배치 대조 | `EmuTpmPkg/Tests/check-layout.py` | `Layout.h`와 ASL `_CRS`·필드·GUID, `TPM2.aslc`, 메모리 맵, `Measurements.h`와 `t70pro.fdf`를 대조한다. |
| 펌웨어 빌드 | `build.sh firmware` 안 `check-firmware-build.py` | OpenSSL 객체 허용 목록, PRM 내보내기를 본다. |
| 도우미 코어 | `python3 Windows/build.py --tpm-nv --test` | 저장·번갈아 쓰기·같음·찢긴 RAM 슬롯·거절 2종·쓰기 실패·저장 중 끊김 7곳을 본다. |
| 도우미 빌드 | `python3 Windows/build.py --tpm-nv` | ARM64 SYS 링크, `kmdf_bind.py`(맵 포함) |

**acpiexec 결함**: acpiexec(20251212, 20260930)는 `PlatformRtMechanism` 쓰기에서 죽는다.
`aeregion.c`가 37바이트 UUID 문자열을 27바이트 배열에 넣기 때문이다.
그래서 시험은 전송 문장 하나(`PRMF = Local0`)만 시험용 메서드(`TPRM`)로 바꾸어 나머지 AML을 그대로 돌린다.

### Windows ARM64 가상 태블릿 시험

2026-12-26 `t70-test`에서 Windows ARM64와 제품 펌웨어를 함께 부팅해 `acpi.sys`의 PRM 경로를 시험했다.
시스템 버스 `_OSC`를 추가하기 전에는 첫 명령이 `0xC0140018`로 실패하고 장치가 Code 10으로 멈췄다.
변경 뒤에는 `MSFT0101`과 `HANA67C0` 모두 문제 코드 0, TBS 제조사 조회 결과 `TPM_RC=0`과
`0x454D5520`을 확인했다.

EmuTpmNv 0.1.0.2를 사용해 새 SD의 첫 부팅에서 저장 1회, 오류·거절 0회를 확인했다.
Windows 종료 뒤 같은 가상 SD로 새 QEMU 프로세스를 시작했다. `LOAD_SOURCE=2`로 ESP에서
복원했고 두 번째 Windows에서 `RamSequence`와 `FileSequence`가 모두 31이었다.
TPM 본체의 NV 데이터는 읽지 않았다. 이 시험으로 실기기의 영구 키 유지나 장치 암호화 동작을 판정하지 않는다.

### 2026-12-26 통합 이미지 대조

`boot_b`의 64 MiB 개발 이미지 `686ce7a2`는 SHA-256
`520ee29d1d849fb3c349b0636f992eea89ce84edb0a903bfdc37f4c9c1c513eb`이다.
패키징 전후에 같은 978944바이트 부팅 원본을 사용했다.

| 환경 | 확인한 결과 |
|---|---|
| 가상 Windows ARM64 | EmuTpmNv 0.1.0.2, MtkUfs 0.3.4.9로 부팅했다. 첫 판정과 전원을 끊은 다음 시작 모두 `IsReady=True`였고, 두 번째 시작 때 `LOAD_SOURCE=2`였다. Android 파티션 61개의 UFS는 두 번 모두 읽기 전용이었다. QEMU가 받은 쓰기·UNMAP은 각각 0건이었다. |
| 실기 12:42 부팅, Windows 드라이버 갱신 전 | `MSFT0101`의 시작 실패가 사라져 본체와 도우미가 모두 `CM_PROB_NONE`이었다. `tpmtool getdeviceinformation`은 TPM 2.0, EMU, 사양 1.83을 반환했다. 도우미 0.1.0.1은 `Result=2`, `Status=0`, 저장 5회, 거절·오류 0건이었다. UFS 0.3.4.8은 아직 쓰기 가능했다. |
| 실기에서 남은 확인 | 권한 제한으로 WMI 준비 상태는 확인하지 못했다. 새 드라이버 적용 후 실제 UFS 쓰기 보호, SD 상태 복원, 영구 키 보존을 확인해야 한다. |

재부팅한 가상 Windows의 `Information=0x00040000`과 실기 `tpmtool`의
`INFORMATION_EK_CERTIFICATE`는 제조사 EK 인증서를 읽어 등록하지 못했다는 뜻이다.
이 소프트웨어 TPM에는 제조사 인증서를 제공하지 않는다. 이 표시는 장치 시작 오류와 구분한다.
`IsReadyInformation` 조회는 로컬 관리자 권한이 필요하다.
[Microsoft의 상태 비트 정의](https://learn.microsoft.com/en-us/windows/win32/secprov/win32-tpm-isreadyinformation)

## 13. 실기 검증 절차

Windows의 `Tools/T70TpmCheck.c`를 ARM64로 빌드해 실행하면 실행 파일 옆에 `T70TpmCheck.txt`가 생긴다.
`MSFT0101`은 TPM 본체, `HANA67C0`은 저장 도우미다. 각 장치의 문제 코드와 상태, TPM2 시작 방식, PRMT의 START·SYNC 등록 수와 TBS 제조사 조회 결과를 함께 본다. 이 엔진의 제조사 응답은 `0x454D5520`이다. 응답 성공 뒤에도 재부팅 후 영구 키가 유지되는지 확인해야 한다.

1. 펌웨어 변경 뒤 Windows의 MSFT0101 문제 코드가 0이고 TBS의 제조사 조회가 성공하는지.
2. PRM 문맥으로 넘어오는 공유 영역 가상 주소.
3. 기기에서 RSA 2048 키 생성 시간. `tpm.sys` 명령 시간 제한 안에 드는지.
4. 처리기 스택 사용량(호스트 측정 최대 약 14 KiB)이 PRM 실행 스택 안에 드는지.
5. 따뜻한 재시작 뒤 예약 RAM 내용이 남는지(남지 않으면 도우미 저장 전 커밋을 잃는다).
6. `_CRS`의 예약 메모리 범위를 Windows 자원 관리가 받아들이는지(Code 12 여부).
7. 도우미가 ESP에 실제로 쓰고, 다음 부팅이 그 파일로 시작하는지(메일박스 `LOAD_SOURCE`).
8. 보안 RNG SiP 호출이 응답하는지(메일박스 `ENTROPY` 비트 0).
9. WinPE 설치 검사, `tpm.msc` 준비, Hello PIN, BitLocker 재부팅.
10. Windows가 MOR을 ACPI로 쓰는지, UEFI 변수만 찾는지.

## 14. 다른 작업과 겹치는 곳

- `t70pro.dsc`
  - `TPM_MEASURE_BOOT`, `PcdTpmInstanceGuid`
  - 새 `[PcdsDynamicDefault]`(`PcdTpm2HashMask`)
  - 구성 요소 3개(EmuTpmRuntimeDxe, EmuTpmStoreDxe, Tcg2Dxe)
- `t70pro.fdf`: MtkUfsPrm 다음 INF 3줄
- `SiliciumPkg.dsc.inc`: `SecurityStubDxe`에 `TPM_MEASURE_BOOT`일 때만 `DxeTpm2MeasureBootLib`
- `MemoryMapLib.c`: "Emulated TPM" 항목, "Bootstrap RAM" 128 KiB 축소. 전원 작업도 메모리 맵을 고친다.
- `build.sh`
  - EmuTpmPkg 모듈 빌드 허용
  - `prepare-source.py --locked`
  - `.acpi` 개수를 `AcpiTables.inf`에서 셈
  - `check-firmware-build.py`
- Silicium-ACPI `AcpiTables.inf`: `TPM2.aslc`, `Tpm.asl`
- `HANA67C0`: 새 하드웨어 id(다른 가지에서 쓰지 않음을 확인)
- `Windows/build.py`: `--tpm-nv` 대상
- 플랫폼 `_OSC`는 시스템 버스에 하나만 둔다. 기능을 추가할 때 PRM 지원과 마스크 응답을 함께 검사한다.

## 15. 다시 만들기

```sh
python3 Platforms/Teclast/t70proPkg/EmuTpmPkg/Library/TpmRefLib/prepare-source.py   # build.sh도 부른다
python3 -B Platforms/Teclast/t70proPkg/EmuTpmPkg/Tests/run-host-tests.py
T70_BUILD_OUTPUT=Build/<이름> bash Platforms/Teclast/t70proPkg/build.sh firmware
python3 Windows/build.py --tpm-nv --test && python3 Windows/build.py --tpm-nv
```

호스트 시험에 필요한 꾸러미: `cc`, `ar`, `libssl-dev`(정적 libcrypto), `tpm2-tools`, `libtss2-tcti-mssim0t64`, `acpica-tools`.
