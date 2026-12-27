# T70Pro QEMU 구현 실행

현재 제품 UEFI Image를 CPU가 실제 실행하고, 독립 QEMU USB HID/SCSI/SD 카드가 제품 드라이버에 응답한다. 커스텀 t70-test 보드는 CPU/GIC/타이머와 T70 컨트롤러 주소를 연결한다. 제품 펌웨어의 함수나 성공값을 대체하지 않는다.

## 가상 태블릿

`-kernel`을 주면 보드는 태블릿이 된다. 제품 빌드가 만든 `T70Pro-UEFI-boot.img`를 LK가 하는 대로 올린다: 안드로이드 부트 이미지(헤더 v4)의 LZ4 커널을 0x40000000에 풀고, LK가 넘기는 장치 트리를 0x47c80000에 두고, CPU 0이 EL1에서 x0에 그 주소를 받아 시작한다. 펌웨어는 제품 그대로이고 구성표도 제품 빌드가 만든 전부다. 시험용 구성표, 시험판 펌웨어, 드라이버가 더 나아가도록 미리 채운 레지스터는 쓰지 않는다. 구성표나 펌웨어가 여기서 Windows와 맞지 않으면 구성표·펌웨어의 결함으로 보고하고, 사본을 고쳐 쓰지 않는다.

맥에서 지금 작업 트리로 한 번에 만들고 띄운다. HVF를 쓰며 손님 CPU는 8개, 메모리는 4GiB가 기본이다. Windows는 MADT의 프로세서 8개 가운데 하나라도 켜지 못하면 0xA0으로 멈추므로 Windows를 띄울 때는 CPU 수를 줄이지 않는다(`--cpus`는 펌웨어만 볼 때 쓴다).

```sh
Q=<Mu-Silicium>/Platforms/Teclast/t70proPkg/Tests/Qemu
python3 $Q/prepare-qemu.py --work-dir <작업 폴더>/q
python3 $Q/virtual-tablet.py --build --scratch <이름> --run <결과 폴더> \
    --qemu <작업 폴더>/q/build/qemu-system-aarch64 [--sd <카드.qcow2>] [--seconds 120]
```

- `prepare-qemu.py`: sources.json에 고정한 QEMU 10.2.0과 패치(`ufs-v10.2.1.patch`, `board-v10.2.0.patch`)로 빌드한다. 맥에서는 Homebrew의 glib, pixman, libpng, dtc를 쓰고 QEMU 빌드가 하이퍼바이저 권한으로 서명한다. builder에서는 `--work-dir` 없이 `tools/t70-qemu`에 TCG로 빌드한다(화면 저장은 PPM). 보드 소스나 설정 옵션이 바뀌었으면 같은 명령이 필요한 만큼만 다시 빌드한다.
- `board-v10.2.0.patch`가 QEMU에 넣는 것: SiP 호출을 보드로 넘기는 훅, 그리고 HVF에서 태블릿처럼 보이게 하는 변경(호스트 카운터 주파수, EL1 물리 타이머, 명령 정보 없는 장치 접근의 처리, 답하는 장치가 없는 주소의 외부 중단, GICv3 표시). HVF에서는 CPU가 하나만 켜져 있는 동안 장치 접근 한 번에 QEMU가 쓴 시간을 손님 카운터에서 뺀다. 펌웨어의 MsdcDxe는 FIFO를 레지스터 읽기로 비우고 SdDxe는 읽기 한 번에 (크기 / 2MiB + 1)초만 주는데, 레지스터 읽기마다 수 µs가 드는 가상 기계에서는 그 시간 안에 부트 로더(3.1MB)를 다 읽지 못하기 때문이다. 두 번째 CPU가 켜진 뒤로는 보정하지 않는다. 타이머를 기다리는 CPU는 남은 시간이 2ms보다 짧아도 재운다. 원래 QEMU는 그때 바로 돌려보내서, 1ms 타이머를 받는 CPU가 한 번도 자지 못한다. Windows는 그 CPU를 35~47% 바쁜 것으로 세고, 할 일이 없어도 CPU 클럭을 최고에 두었다.
- `--build`: 작업 트리를 builder의 `~/scratch/<이름>`에 복사해 거기서 `build.sh --locked firmware`를 돌린다(작업 4개, 두 번째부터 약 45초). 저장소의 Build 폴더와 `~/out/t70pro-firmware`는 건드리지 않는다. `--build`가 없으면 결과 폴더에 이미 있는 이미지나 `--firmware`의 이미지를 쓴다.
- 결과 폴더: `T70Pro-UEFI-boot.img`, `built/`(그 빌드의 구성표), `lk.dtb`, `lk-48410000.bin`(LK가 채우는 모뎀 태그 블록, `test-modem-board.py`의 `handoff()`가 만든다), `board.json`(다른 실행기가 쓰는 QEMU 인자). `--seconds`를 주면 부팅하고 10초마다 `screen-N.png`, 끝에 `unmodelled.txt`, `tables/`, `tables.txt`를 남긴다.
- `tables.txt`: 펌웨어가 메모리에 설치한 구성표를 `built/`와 바이트 단위로 비교한 결과다. Windows가 받은 구성표는 Windows에서 `reg export HKLM\HARDWARE\ACPI acpi.reg /y`로 뽑아 `virtual-tablet.py --run <결과 폴더> --windows-tables acpi.reg`로 같은 비교를 한다.
- Windows 부팅과 장치·문제 코드 수집은 `Windows/Tests/VirtualPc/run-t70.py`가 결과 폴더의 이미지, `lk.dtb`, `lk-48410000.bin`을 받아서 한다.

### 기계 옵션

`-M t70-test[,이름=on|off,...] -smp 1..8 -m 4G -accel hvf|tcg`. CPU는 MPIDR 0x000..0x700, GICv3 0x0c000000(재분배기 0x0c040000, INTID 640개), 타이머 PPI 29/30/27/26, PMU PPI 23, PSCI는 SMC로 받는다. HVF에서는 호스트 CPU, TCG에서는 A55 6개와 A76 2개(13MHz 카운터)다.

- `tablet`: LK가 남기는 레지스터 상태, 순정 BL31의 SiP 응답, 아래 모델 전체. `-kernel`이 있으면 켜지고 없으면 꺼진다. 꺼진 보드는 아래 절들의 펌웨어 탐침(`verify-qemu.py`)과 모델 시험이 쓰는 빈 보드다.
- `platform-board`, `conn-board`, `wifi-board`, `modem-board`: 하드웨어 모델 `t70-<이름>.inc`. 파일이 있으면 함께 빌드되고 `tablet`을 따라 켜진다. `usb-board`(I2C·TCPC·충전기), `ufs`도 같다.
- `virtualization=on`: EL2에서 시작한다(TCG).
- 어느 모델도 답하지 않는 레지스터는 단순 저장소다. QMP `qom-get /machine unmodelled`가 손님이 쓴 그런 4KiB 쪽마다 주소, 읽기 수, 쓰기 수를 돌려준다.
- 화면은 DISP_OVL0 레지스터가 가리키는 손님 메모리다(LK가 남긴 2240x1400, 0xfe648000). QMP `screendump`로 읽는다.
- 전원·음량 키: platform 모델이 있으면 QMP `qom-set /machine power-key|volume-up|volume-down true|false`.
- SD 카드: `-drive if=none,id=sdmedium,file=<카드>,format=qcow2 -device sd-card,drive=sdmedium,bus=sd-bus`.

### LK 인계

`lk.dtb`는 순정 장치 트리(`analysis/stock-fdt/effective.dtb`)에 순정 LK의 고침을 적용한 것이다(`00-lk.bin` 0x15928, 0x44050): `/memory`, 예약마다 `/reserved-memory/mblock-<n>-<이름>`, consys와 Wi-Fi의 `emi-addr`와 `memory-region`, SCP의 `scp-dram-size`(0x33a70, 0x745b4), `/chosen`의 화면·부팅 모드·efuse·모뎀 정보. 예약 주소는 태블릿에서 Windows가 받은 메모리 맵의 구멍 그대로다(`virtual-tablet.py`의 RESERVED). 리셋 때 쓰는 LK 레지스터 상태는 `t70-test.c`의 `t70_lk_registers`에 근거와 함께 있다.

태블릿의 인계 트리를 기록한 적이 없어서 다음은 실제 값이 아니다: efuse 220워드 중 LVTS 보정 12워드(태블릿 커널이 출력한 값)를 뺀 나머지(0), `vramSize`(예약 크기), 이름을 모르는 예약들의 이름, 모뎀 태그 블록 주소와 모뎀 영역 주소(크기로 추정), `/memory`의 `mblock_info`, `lcmname`, kaslr-seed, bootargs 추가분. LK가 SCP 이미지를 올려 둔 메모리와 SCP SRAM도 채우지 않는다. 태블릿을 Linux로 띄웠을 때의 `/sys/firmware/fdt` 한 파일이면 모두 정확해진다.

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
진단 전용 빌드에서 `-D T70_DEVICE_CHECK=TRUE`를 지정하면 메뉴와 실행 파일이 함께 들어간다.
일반 빌드에서는 둘 다 제외된다. 같은 EDK II 빌드 환경에서 아래 명령을 사용한다.

```sh
build -p Platforms/Teclast/t70proPkg/t70pro.dsc \
    -a AARCH64 -t CLANGPDB -b RELEASE -n 6 -D T70_DEVICE_CHECK=TRUE \
    -D T70_BUILD_OUTPUT_DIRECTORY="$HOME/out/t70pro-firmware" all
```

`build.sh`의 구성표 길이와 체크섬 마무리, 시험판 조립(`T70_RAM_TRIAL=1`)을 같은 출력 경로에 적용한다.
`AARCH64/T70DeviceCheck.efi`와 FV 내부 모듈을 확인한다. 진단판은 가상 시험에만 쓴다.
일반 설정 화면과 키 입력은 `RECOVERY-WOA.md`의 `test-gpu-memory-menu.py` 명령으로 검사한다.

## 대체 응답과 한계

가상 보드는 SMC를 QEMU의 PSCI에 전달한다. 칩 전용 난수 호출에는 미지원 응답이 돌아오고,
펌웨어가 자체 대체 경로를 사용한다. 실제 칩 난수의 안전성이나 품질은 검사하지 않는다.
`--usb-board-active`는 USB 인터럽트 허용 비트가 계속 유지되는 상황을 모의한다.
펌웨어가 실제로 해제를 시도했는지, 허용 비트가 남아 있을 때 호스트 시작을 거부했는지 확인한다.
일반 모드에서는 인터럽트 설정을 정상적으로 변경할 수 있다.

전원·클록·PWRAP/PMIC·DTB는 명시된 대체 응답이다. CPU/MMU/GIC/타이머는 QEMU 구현이며 USB HID/SCSI와 SDState는 독립 원본 장치 모델이다. MSDC 어댑터는 PIO와 표준 응답을 구현하며 전기적 지연·CRC/튜닝·DMA·물리 접점은 재현하지 않는다.

외장 EFI는 GDB로 실제 CoreLoadImage(전체 장치 경로, SourceBuffer=NULL)와 CoreStartImage를 실행한다. BDS 메뉴에서 파일을 고르는 경로는 확인하지 않는다. Shell 진입을 OS 커널·ExitBootServices·WinPE/Linux 사용자 공간 성공으로 표시하지 않는다.

공유 트레이의 SIM은 별도 모뎀 EINT 경로다. 모뎀 모델의 카드는 지어낸 것이고 트레이를 빼고 끼우는 동작은 모델에 없으므로 SD 결과로 SIM 분리·재삽입을 통과 처리하지 않는다. SD는 Media.ReadOnly=true를 표시하고 실제 쓰기 호출도 거부한다. QEMU 저장장치 자체는 쓰기 가능한 SD로 설정한 뒤 제품 UEFI의 거부와 전체 디스크 해시 보존을 확인한다.

현재 새 Image의 실행 로그와 장치 모델 근거는 analysis/Hardware-core8-20261116T022237Z 에 있다. 사용자에게 제출하는 [전체 체크리스트](/Users/you/.tmp/teclast-t70pro/docs/CHECKLIST.md), [검수 보고서](/Users/you/.tmp/teclast-t70pro/docs/HARDWARE-REVIEW.md), [설치 매뉴얼](/Users/you/.tmp/teclast-t70pro/docs/INSTALLATION-MANUAL.md)은 맥의 /Users/you/.tmp/teclast-t70pro/docs 에 둔다. 이전 8회 QEMU 결과는 당시 Image의 기록으로 analysis/QEMU-implementation-20261116T002244Z 에 보존한다.

## SIM 설정 소비자 실행

순정 CCCI의 실제 ARM64 함수만 Unicorn에서 실행한다. OF·문자열·로그 응답은 대체하며 모뎀 기동·SIM 이벤트·IMEI 조회는 실행하지 않는다. 동일 프로젝트 잠금 아래 builder에서 Tests/verify-sim-eint-binary.py --output <새 결과 파일>을 프로젝트 Python으로 실행한다. 원본 모듈과 유효 DTB의 해시가 고정되어 있다.

## 하드웨어 모델 시험

모델마다 주인의 시험이 있다. 제품 드라이버의 C 코어를 호스트용으로 컴파일해 qtest로 보드에 붙이거나, 순정 드라이버의 레지스터 순서를 그대로 보낸다. 손님 CPU는 돌지 않는다. 근거(순정 커널 모듈, 순정 장치 트리, 부품 규격서)는 각 `.inc` 파일의 주석에 있다.

```sh
python3 $Q/test-platform-board.py <qemu-system-aarch64> [작업 폴더]
python3 $Q/test-conn-board.py --qemu <qemu-system-aarch64>
python3 $Q/test-modem-board.py --qemu <qemu-system-aarch64>
```

- `t70-platform-board.inc`: PWRAP 뒤의 MT6366, 감시 타이머, GPIO와 EINT, 키패드, I2C와 그 칩들, 클록·전원 영역, AUXADC. SD 전원은 PMIC 모델을 거친다. 자극과 고장은 QMP `qom-set /machine`의 `power-key`, `lid-closed`, `vbus-mv`, `pmic-fault` 등이다. `vbus-source`는 읽기용이다. 태블릿이 Type-C로 5V를 내보내는 동안 1이므로, 전원이 있을 때만 응답하는 USB 장치를 흉내 낼 때 쓴다.
  - `board-dc`는 보드 온도를 0.1°C 단위로 받는다. 가상 태블릿은 LK 기기 트리의 `/thermal-ntc1` 온도표를 거꾸로 적용해 두 보드 채널의 ADC 값을 만든다. 기기 트리 없이 실행하는 시험에서는 25°C에서 900mV가 되는 근사 곡선을 쓴다. 1.5V 이상은 12비트 최댓값으로 제한된다. 칩 온도는 `soc-dc`로 따로 지정한다.
- `t70-conn-board.inc`: CONN 섬과 0x18000000 창, A-die, BTIF와 APDMA, STP·WMT 대화, 블루투스 컨트롤러. 자극용 레지스터는 없다. 고장은 `conn-fault`로 넣고, 칩이 드라이버에게서 거부한 것은 `conn-report`와 `conn-errors`로 읽는다.
- `t70-modem-board.inc`: 모뎀 전원과 BL31의 CCCI 서비스, CCIF, 핸드셰이크, 파일·RPC 요청, 지어낸 카드와 망의 AT 포트, 예외 흐름. 상태는 `modem-state`, 고장은 `modem-fault`다.

펌웨어 탐침은 `verify-qemu.py`에 `--conn-board`를 주고 `WirelessReady.aml`이 든 시험판으로 돌린다. 이것은 Windows 드라이버 적재나 PRM 서비스 시험이 아니다.

## Windows 덮개 알림

`test-platform-board.py`는 MT6789의 IOCFG 뱅크 6개에서 SET과 CLR로 값을 바꾸고
기본 레지스터를 다시 읽는다. GPIO0의 슈미트 입력 설정이 반영되지 않으면 Windows
`MtkGpio`가 0xC0000185를 반환한다. 이 경우 DIN에서 덮개 신호가 변해도
Windows에 인터럽트가 전달되지 않는다.

Windows가 설치된 가상 SD는 [VirtualPc](../../../../../Windows/Tests/VirtualPc/README.md)에서 만든다.
`MtkGpio`를 설치하고 배터리에서도 시험 에이전트가 실행되는 카드를 종료한 뒤 사용한다.
`--board`는 저장 장치가 없는 LK 인계 정보, `--firmware`는 확인할 부팅 이미지다.

```sh
python3 -B "$Q/test-windows-lid.py" --board "$BOARD/board.json" --qemu "$QEMU" \
    --card "$INSTALLED_CARD" --firmware "$BOOT" --sha256 "$BOOT_SHA256"
```

호스트는 일회용 qcow2 위에서만 실행한다. 가상 Windows가 알림을 받는 동안에는
덮개로 절전하지 않도록 이 가상 디스크에서만 설정한다. 호스트는 각 알림 뒤
GPIO0 입력, 인터럽트 마스크와 다음 극성을 확인하고 덮개 상태를 바꾼다.
[Windows 덮개 알림](https://learn.microsoft.com/en-us/windows/win32/power/power-setting-guids#guid_lidswitch_state_change)이
초기 열림, 닫힘, 열림, 닫힘, 열림(`10101`) 순서로 들어와야 통과한다.
실제 대기·복귀와 백라이트 동작은 [기기 기록](../../RECOVERY-WOA.md#키보드-덮개-잠금)에서 구분한다.
