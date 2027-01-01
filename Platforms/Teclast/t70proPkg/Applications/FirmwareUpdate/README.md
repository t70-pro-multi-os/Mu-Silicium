# T70 Pro Windows 펌웨어 자체 업데이트

이 배포는 기존 잠금 해제 개발 환경의 T70 Pro와 microSD Windows용이다. Windows에서 준비하고 같은 태블릿의 UEFI에서 적용한다. 64 MiB 설치본은 검증된 G3D1 순정 이미지의 공개 AVB 메타데이터를 사용해 개발용 프로필로 포장했다.

1. Windows에서 ZIP을 모두 풀고 `Install-T70Firmware.exe`를 실행한다. 관리자 권한을 승인하면 현재 Windows와 같은 디스크의 EFI 시스템 파티션에 파일을 복사하고 SHA-256을 확인한다.
2. 충전기를 연결한 상태에서 재시작한다. UEFI 설정에서 **Boot Maintenance Manager → Boot From File**을 열고 Windows microSD의 `\EFI\T70BootB\T70FirmwareUpdate.efi`를 선택한다. EFI 셸에서도 해당 파일을 직접 실행할 수 있다.
3. 기존 펌웨어와 새 파일 검사가 끝나면 Enter 또는 전원 버튼을 짧게 눌러 승인한다. 화면에 `Writing boot_b` 진행률과 재읽기 검증 결과가 나온다. 성공이 표시되면 재시작한다.

기존 이미지와 배포본의 SHA-256, 슬롯 A/B의 GPT 위치와 크기, 충전기 연결, 배터리 전압을 확인한다. AVB 푸터가 손상된 슬롯의 복구는 실기에서 확인한 기존 64 MiB 개발 이미지와 전체 해시가 일치할 때만 진행한다. 정상적인 기존 슬롯은 같은 개발용 이미지 형식을 확인한다.

쓰기 전 이전 이미지의 원래 바이트를 `\EFI\T70BootB\BootB.previous.img`에 저장하고 디스크에서 재확인한다. 쓰기나 읽기 검증 중 오류가 나면 이전 바이트로 복구를 시도하고 결과를 표시한다. 전원이 끊겨 자체 복구를 못 한 경우 SD에 남은 백업과 기존 장비 복구 경로를 사용한다. 다음 업데이트를 준비하려면 이전 폴더에서 백업을 보존하고 폴더를 옮긴다.

## 빌드

빌더의 기존 SDK와 펌웨어 출력 폴더를 사용한다. `FULL_BOOT_B`에는 [복구 안내](../../RECOVERY-WOA.md)의 포장 절차를 거친 64 MiB 개발용 이미지를 지정한다.

```sh
T70_BUILD_OUTPUT="$HOME/out/t70pro-firmware" T70_WINDOWS_SD=1 \
  bash Platforms/Teclast/t70proPkg/build.sh firmware-update

python3 -B Platforms/Teclast/t70proPkg/Tools/package-firmware-update.py \
  --efi "$HOME/out/t70pro-firmware/RELEASE_CLANGPDB/AARCH64/T70FirmwareUpdate.efi" \
  --image "$FULL_BOOT_B" \
  --previous-sha256 <previous-raw-image-sha256> \
  --image-sha256 <new-raw-image-sha256> \
  --out "$HOME/out/t70pro-firmware/T70-Firmware-Update.zip"
```

Windows의 EFI 마운트에는 [Mountvol](https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/mountvol)을 사용한다.
