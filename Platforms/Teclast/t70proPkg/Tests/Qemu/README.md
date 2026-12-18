# T70Pro QEMU 구현 실행

현재 제품 UEFI Image를 CPU가 실제 실행하고, 독립 QEMU USB HID/SCSI/SD 카드가 제품 드라이버에 응답한다. 커스텀 t70-test 보드는 CPU/GIC/타이머와 T70 컨트롤러 주소를 연결한다. 제품 펌웨어의 함수나 성공값을 대체하지 않는다.

## 실행 경로

- ARM64 Image → SEC → DXE → UiApp. EL1/EL2, 실제 MMU/캐시 및 타이머 IRQ를 확인한다.
- USB HID → QEMU MUSB → MusbHostDxe → UsbBus/UsbKb → 콘솔/메뉴.
- USB SCSI → MUSB PIO → USBMassStorage/BOT → BlockIO/FAT → 외장 EFI.
- QEMU SDState → MSDC PIO 어댑터 → MsdcDxe/SdDxe/DiskIo/FAT → SD EFI.
- SD 제거/재삽입, SDSC 2MiB/SDHC 4GiB, 끝 섹터/범위 초과, 쓰기 거부와 매체 해시 보존을 확인한다.

## 실행 명령

builder 안에서 기존 작업 잠금을 잡은 상태로 실행한다. 동일 잠금 안에 다시 with-build-lock을 넣지 않는다. 실제 기기 명령은 없다. 기존 결과가 있는 출력 폴더는 덮어쓰지 않는다.

다음은 builder에서 프로젝트 잠금을 이미 잡은 상태의 명령이다. 출력 폴더 이름은 실행마다 새로 지정한다.

```sh
T70_ROOT=/home/builder/teclast-t70pro
T70_PKG="$T70_ROOT/Mu-Silicium/Platforms/Teclast/t70proPkg"
"$T70_ROOT/.venv/bin/python" "$T70_PKG/Tests/Qemu/prepare-qemu.py"
bash "$T70_PKG/build.sh" --locked firmware-trial
"$T70_ROOT/.venv/bin/python" "$T70_PKG/Tests/Qemu/verify-qemu.py" --output "$T70_ROOT/analysis/QEMU-new-sd" --el 2 --seconds 6 --sd
"$T70_ROOT/.venv/bin/python" "$T70_PKG/Tests/Qemu/verify-qemu.py" --output "$T70_ROOT/analysis/QEMU-new-sdhc" --el 1 --seconds 6 --sdhc
"$T70_ROOT/.venv/bin/python" "$T70_PKG/Tests/Qemu/verify-qemu.py" --output "$T70_ROOT/analysis/QEMU-new-keyboard" --el 2 --seconds 6 --usb keyboard
"$T70_ROOT/.venv/bin/python" "$T70_PKG/Tests/Qemu/verify-qemu.py" --output "$T70_ROOT/analysis/QEMU-new-storage" --el 1 --seconds 6 --usb storage
```

맥에서 잠금을 잡고 SD 실행 한 회를 호출하는 예:

```sh
T70_HOST=/Users/you/OrbStack/builder/home/builder/teclast-t70pro
T70_ROOT=/home/builder/teclast-t70pro
"$T70_HOST/Mu-Silicium/Resources/Scripts/with-build-lock" T70Pro "QEMU SD 검사" -- /opt/homebrew/bin/orb run -m builder -u builder "$T70_ROOT/.venv/bin/python" "$T70_ROOT/Mu-Silicium/Platforms/Teclast/t70proPkg/Tests/Qemu/verify-qemu.py" --output "$T70_ROOT/analysis/QEMU-new-sd" --el 2 --seconds 6 --sd
```

prepare-qemu.py는 sources.json의 다운로드 해시, musb-v8.2.0.patch를 확인하고 프로젝트 안의 QEMU를 빌드한다. 시스템 패키지를 설치하지 않는다. 최초 다운로드/설정이 필요하면 해당 스크립트의 --help 옵션을 따른다. 일반 빌드 명령은 전용 프로젝트 잠금과 builder 사용자로 실행한다.

## 구성표 대조와 빈 UFS 시험

가상 보드 코드를 바꾼 뒤에는 같은 작업 폴더에서 `prepare-qemu.py`를 다시 실행한다.
`--build-dir`은 그 폴더의 구성표 소스와 짝이 맞는 시험판의 `RELEASE_CLANGPDB` 경로다.
실행기는 소스 `AcpiTables.inf`와 EDK II가 만든 `T70ProAcpiTables.inf`의 파일 목록을
하위 폴더까지 대조한다. 실제 파일의 길이, 체크섬, 서명과 부팅 후 설치된 표 전체를 비교한다.
부팅 중 생성되는 PRMT는 저장 장치 및 TPM 모듈의 식별자와 실제 함수 주소를 검사한다.

다음 예에서 `B`는 시험판 빌드 경로, `O`는 새 결과 경로다. 두 번째 명령은 첫 실행의
메모리 기록을 읽어 누락, 중복, 추가, 체크섬 및 내용 변경이 거부되는지 확인한다.

```sh
Q="$T70_PKG/Tests/Qemu"
"$T70_ROOT/.venv/bin/python" "$Q/verify-qemu.py" --build-dir "$B" --output "$O" --ufs-no-lu --usb keyboard
"$T70_ROOT/.venv/bin/python" "$Q/test-acpi-probe.py" --build-dir "$B" --run "$O"
```

기본 시험판은 빈 UFS에서 디스크가 나타나지 않는지, 키보드를 분리했다가 다시 연결할 수 있는지 검사한다.
`Tests/Ufs/test-app-ufs-unbound.py` 등 진단 앱 시험에는 별도의 가상 시험판이 필요하다.
기본 펌웨어에 메뉴 항목이 있어도 앱 자체는 빠질 수 있다.

진단판을 만들 때는 전용 작업 폴더에서만 `t70pro.fdf`를 바탕으로 임시 시험용 FDF를 생성한다.
`UiApp.inf` 행 다음에 `INF t70proPkg/Applications/DeviceCheck/T70DeviceCheck.inf` 한 행만 추가한다.
기본 `firmware-trial`과 같은 빌드 환경에서 다음처럼 EDK II에 시험용 FDF를 지정한다.

```sh
build -p Platforms/Teclast/t70proPkg/t70pro.dsc -f Build/acpi-probe-test.fdf \
    -a AARCH64 -t CLANGPDB -b RELEASE -n 6 -D T70_DEVICE_CHECK=TRUE \
    -D T70_BUILD_OUTPUT_DIRECTORY=Build/acpi-probe-diag all
```

`build.sh`의 구성표 길이·체크섬 마무리와 시험판 조립(`T70_RAM_TRIAL=1`)을 해당 출력 경로에 적용한다.
`AARCH64/T70DeviceCheck.efi`가 생성되고 구성표 파일들이 기본 시험판과 같은지 확인한다.
진단 앱 실행은 `--ufs-no-lu --usb keyboard`를 그대로 사용하고 별도 결과 경로를 지정한다.
진단판은 가상 시험 전용이다.

## 대체 응답과 한계

가상 보드는 SMC를 QEMU의 PSCI에 전달한다. 칩 전용 난수 호출에는 미지원 응답이 돌아오고,
펌웨어가 자체 대체 경로를 사용한다. 실제 칩 난수의 안전성이나 품질은 검사하지 않는다.
`--usb-board-active`는 USB 인터럽트 허용 비트가 계속 유지되는 상황을 모의한다.
펌웨어가 실제로 해제를 시도했는지, 허용 비트가 남아 있을 때 호스트 시작을 거부했는지 확인한다.
일반 모드에서는 인터럽트 설정을 정상적으로 변경할 수 있다.

전원·클록·PWRAP/PMIC·DTB는 명시된 대체 응답이다. CPU/MMU/GIC/타이머는 QEMU 구현이며 USB HID/SCSI와 SDState는 독립 원본 장치 모델이다. MSDC 어댑터는 PIO와 표준 응답을 구현하며 전기적 지연·CRC/튜닝·DMA·물리 접점은 재현하지 않는다.

외장 EFI는 GDB로 실제 CoreLoadImage(전체 장치 경로, SourceBuffer=NULL)와 CoreStartImage를 실행한다. BDS 메뉴에서 파일을 고르는 경로는 확인하지 않는다. Shell 진입을 OS 커널·ExitBootServices·WinPE/Linux 사용자 공간 성공으로 표시하지 않는다.

공유 트레이의 SIM은 별도 모뎀 EINT 경로다. 현재 QEMU에는 모뎀/SIM 모델이 없으므로 SD 결과로 SIM 분리·재삽입을 통과 처리하지 않는다. SD는 Media.ReadOnly=true를 표시하고 실제 쓰기 호출도 거부한다. QEMU 저장장치 자체는 쓰기 가능한 SD로 설정한 뒤 제품 UEFI의 거부와 전체 디스크 해시 보존을 확인한다.

현재 새 Image의 실행 로그와 장치 모델 근거는 analysis/Hardware-core8-20261116T022237Z 에 있다. 사용자에게 제출하는 [전체 체크리스트](/Users/you/.tmp/teclast-t70pro/docs/CHECKLIST.md), [검수 보고서](/Users/you/.tmp/teclast-t70pro/docs/HARDWARE-REVIEW.md), [설치 매뉴얼](/Users/you/.tmp/teclast-t70pro/docs/INSTALLATION-MANUAL.md)은 맥의 /Users/you/.tmp/teclast-t70pro/docs 에 둔다. 이전 8회 QEMU 결과는 당시 Image의 기록으로 analysis/QEMU-implementation-20261116T002244Z 에 보존한다.

## SIM 설정 소비자 실행

순정 CCCI의 실제 ARM64 함수만 Unicorn에서 실행한다. OF·문자열·로그 응답은 대체하며 모뎀 기동·SIM 이벤트·IMEI 조회는 실행하지 않는다. 동일 프로젝트 잠금 아래 builder에서 Tests/verify-sim-eint-binary.py --output <새 결과 파일>을 프로젝트 Python으로 실행한다. 원본 모듈과 유효 DTB의 해시가 고정되어 있다.

### MT6789 wireless control-plane fixture

The `t70-test,conn-board=on` option adds the CONN aperture at `0x18000000`,
the keyed CONN reset, SPM dual power status, INFRACFG AXI protection and
clock-gate aliases, BTIF at `0x1100c000`, and the two APDMA control
windows at `0x10217b00` and `0x10217b80`. It reuses the board's
existing GPIO digital/alias behavior. The GIC exposes the six original
GSIV lines (439, 441, 442, 222, 216, 217); the default board is unchanged.
The test-only stimulus at `0x1f000000` is outside the device declarations
and is not a MediaTek register interface.

`test-conn-board.py --qemu /path/to/qemu-system-aarch64` compiles the production
`MtkConnPower.c` and `MtkBtifCore.c` and connects them to the model over
synchronous qtest. It exercises start/stop, powered-off reads, the reset
key, GPIO SET/CLR and readback, BTIF byte transfers, TX/RX status and all
six interrupt assertions and acknowledgements. The BTIF RX stimulus is
a single byte and APDMA does not transfer data. There is no RF, real
rom patch execution, WLAN DMA, Windows provider driver or Windows PRM
emulation in this test.

For firmware-level testing, pass `--conn-board` to `verify-qemu.py` and use
a trial build that includes `WirelessReady.aml`. The unchanged EDK2 build
publishes the original wireless SSDTs (T70WCON, T70WLAN, T70BTIF, T70WRDY)
and PRMT. This is not a Windows driver-load or PRM service test.
