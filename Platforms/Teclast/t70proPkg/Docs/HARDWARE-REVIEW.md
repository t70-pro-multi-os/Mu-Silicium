# T70Pro 8개 장비군 검수 결과

2026년 11월 17일 · 현재 trial129 후보의 전체 재검사. 로컬 범위 통과 26개·남은 항목79개·제외2개, 총107개다. 새 OS 실기기 확인 완료 기능은0개다. 수치는 기능 완성률이 아니다.

제품 C 52개와 Windows 10종, QEMU 4회는 통과했다. Linux 순정 모듈 검사20개 중2개는 실패했다. 실물 USB 부팅·ESC 실패는 미해결이다. [전수 검수 보고서](DRIVER-AUDIT.md)와 [전체 체크리스트](CHECKLIST.md)에 검사 범위·실패·다음 확인을 기록했다.

UEFI 화면은 실물 사진으로 확인했으며, 전원/PHY·실제 OS 드라이버와 장치별 기능은 별도로 검증해야 한다. 현재 QEMU는 CPU·MMU·GIC·타이머·USB/SD/FAT·EFI 셸 경로를 실행했고 MT6789 전체와 GPU/모뎀/센서/오디오 실물은 재현하지 않는다.

## 1. CPU와 APU

Cortex-A55 6개·A76 2개. 현재 유효 트리에서 APUSYS·MDLA·APU 가속기를 명시하는 노드는 미확인. SCP를 APU로 취급하지 않음.

구현: UEFI CPU·GIC·타이머·메모리 초기화와 Linux/Windows 자원 선언. APU 전용 구현/존재는 별도 확정 필요.

실행: 클록·메모리 제품 C·실제 AML과 현재 Image QEMU 4회에서 CPU·MMU·GIC·타이머 실행 통과. QEMU는 A76 단일 CPU.

남은 항목:

- [ ] 8코어 SMP·실제 주파수 전환·발열·절전·복귀
- [ ] APU 실장 여부와 명시된 드라이버·펌웨어 연결 확정

근거: [driver-audit-20261116T145221Z-mediatek.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-mediatek.json) · [acpi-resources.log](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/acpi-resources.log) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/execution.json)

## 2. GPU

원본 트리에 Mali Valhall 노드와 전원·주파수 자원 선언. 활성 노드가 실제 가속 화면 출력을 입증하지는 않음.

구현: Windows/MtkMali 공용 JM/MMU·WDDM·UMD 코드와 Linux PanVK/kbase 연결·ARM64 라이브러리 존재.

실행: 이번 Mali 전체 빌드·ARM64 실제 처리 함수·ASan/UBSan 실행 통과. 실제 GPU/Windows 실행과 QEMU GPU 모델은 없음.

남은 항목:

- [ ] Windows 렌더링 미니포트 INF·등록·실제 보드 전원 제공자·물리 IRQ 연결
- [ ] 사용 가능한 UMD·일반 Present·실제 Vulkan/D3D 픽셀 출력·절전 복귀

근거: [mali-verification.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/windows-gpu/mali-verification.json)

## 3. 셀룰러 통신

모뎀·CCIF·DPMAIF 노드와 예약 메모리 선언. Linux 모듈 공급 계획은 68개 시작 모듈을 포함.

구현: 원본 커널/모듈 공급 계획은 존재. 새 OS의 모뎀 기동·사용자 공간 통신·회선 관리와 IMEI 조회는 완료되지 않음.

실행: 전체 셀룰러/모듈 공급 계획과 순정 CCCI SIM 설정 ARM64 35가지 재실행 통과. 모뎀 펌웨어·CCCI 전송·RIL·IP·두 IMEI 조회는 미실행.

남은 항목:

- [ ] 모뎀 기동과 CCCI/RPC·사용자 공간 서비스 연결
- [ ] 두 IMEI를 모뎀에서 각각 읽고 논리 회선에 안정적으로 연결
- [ ] SIM 등록·음성·SMS·데이터·재시작/재삽입 후 상태 복귀

근거: [module-populations.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/module-populations.json) · [current-feature-module-audit.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/current-feature-module-audit.json) · [linux-early-userspace.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/linux-early-userspace.json) · [sim-tray-arm64.log](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/sim-tray-arm64.log)

## 4. 화면과 터치

DSI와 패널 후보 2개, Himax I2C 0x48·IRQ GPIO9·리셋 GPIO152. 실제 채택 패널은 미확인.

구현: UEFI GOP·패널·DSI·Himax 코드와 Windows 화면/터치 코드. 원본 LK 표시 설정을 소비하는 경로 포함.

실행: Himax·패널·DSI·GOP 제품 C와 Windows 화면/터치 처리 재실행 통과. 원본 LK 표시 함수 대조 포함. 현재 QEMU 4회 유휴 1초 메모리 쓰기 0페이지. 실기기 UEFI 화면만 관찰.

남은 항목:

- [ ] 실제 패널 확정·전원 꺼짐 뒤 초기화·밝기·절전/복귀
- [ ] 새 OS 터치 좌표·다중 접점·회전·화면 표시
- [ ] 사용자가 보고한 실물 깜빡임 재검증

근거: [driver-audit-20261116T145221Z-mediatek.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-mediatek.json) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/execution.json) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/execution.json) · [USB-TRIAL129-physical-feedback.json](/Users/you/.tmp/teclast-t70pro/docs/USB-TRIAL129-physical-feedback.json)

## 5. USB

MUSB USB2 호스트, PHY, HUSB311 Type-C, SC89890H 충전/OTG 구성.

구현: 제품 MUSB·키보드·저장장치와 전원/역할 제어 코드. Windows USB 코드 존재.

실행: 현재 Image의 QEMU 허브·키보드·저장장치·개별 재연결·FAT·쓰기 거부·EFI 셸과 빈 탐색기 ESC 2회 통과. 실물 trial129 USB 부팅·키보드 ESC 실패는 미해결.

남은 항목:

- [ ] trial129 실물 USB 파일 목록·부팅·키보드 ESC 실패 원인 재현/수정
- [ ] 실제 입력 지연·허브 호환·전기적 전원과 역할 전환·PD
- [ ] 새 OS USB 적재·디바이스 모드·충전 동시 사용

근거: [driver-audit-20261116T145221Z-mediatek.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-mediatek.json) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/execution.json) · [USB-TRIAL129-physical-feedback.json](/Users/you/.tmp/teclast-t70pro/docs/USB-TRIAL129-physical-feedback.json)

## 6. 근접 밝기와 기타 센서

SCP·sensorhub 공급 계획과 덮개 Hall 설정 존재. 근접·밝기 센서의 실제 부품/등록 정보는 미확인. 보이는 트리 노드만으로 미실장이라 단정하지 않음.

구현: Linux 센서 공급 계획 19개 시작 모듈, 네이티브 SW_LID 변환. Windows 다른 센서의 버스 연결/노출은 미완료.

실행: 전체 센서/공급 계획 및 Hall·GPIO·Linux 덮개 제품 C 재실행. 센서허브·거리/조도/가속도 실제 표본과 OS 서비스는 미실행.

남은 항목:

- [ ] SCP 펌웨어·sensorhub 기동과 실제 센서 목록 확보
- [ ] 근접·조도·가속도 등 샘플 단위/시간·보정·전원 확인
- [ ] OS 센서 인터페이스와 자동 밝기·덮개 동작

근거: [driver-audit-20261116T145221Z-mediatek.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-mediatek.json) · [driver-inventory.json](/Users/you/.tmp/teclast-t70pro/docs/driver-inventory.json) · [module-populations.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/module-populations.json) · [current-feature-module-audit.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/current-feature-module-audit.json) · [linux-early-userspace.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/linux-early-userspace.json)

## 7. 스피커 마이크 이어폰

AFE·MT6366 오디오·이어폰 감지·AW882xx 0x34/0x35가 트리에 활성 선언. 실제 앰프 부품/채널 선택은 별도 확인.

구현: Linux 오디오 공급 계획 88개 시작 모듈. Windows 오디오 장치·endpoint·경로 제어 연결은 미완료.

실행: 전체 오디오 모듈/공급 관계·초기 실행 포함 파일 대조. PCM·녹음·스피커·이어폰 감지·통화 오디오는 미실행. Windows 오디오 드라이버 없음.

남은 항목:

- [ ] I2S/AFE·샘플 클록·DMA·인터럽트와 믹서 경로 연결
- [ ] 좌우 스피커·마이크·이어폰 감지/전환·음량·잡음·통화 오디오
- [ ] Windows 오디오 endpoint와 전원/재시작 동작

근거: [driver-inventory.json](/Users/you/.tmp/teclast-t70pro/docs/driver-inventory.json) · [module-populations.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/module-populations.json) · [current-feature-module-audit.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-followup/current-feature-module-audit.json) · [linux-early-userspace.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/linux-early-userspace.json)

## 8. SIM 트레이와 SD

SD는 GPIO7 active-high 감지·20ms 주기 확인. SIM1/2는 별도 모뎀 EINT 번호0/1·10ms 안정화·src_pin1/2. 독립 tray 명명 노드는 미확인.

구현: SD 제품 드라이버·FAT 경로 구현, 제거 후 정리 오류와 읽기 전용 표시 오류 수정. UEFI에 SIM 분리 처리 구현은 없음.

실행: 현재 Image의 SDSC 2MiB EL2·SDHC 4GiB EL1 두 실행에서 파일·끝 섹터·범위 초과·제거/재삽입·쓰기 거부·매체 해시 보존·EFI 셸 통과. 순정 SIM 설정 ARM64 35가지 재실행. 물리 공유 트레이와 모뎀 이벤트는 미실행.

남은 항목:

- [ ] 물리 공유 트레이 제거 시 SD와 양쪽 SIM 이벤트 각각 확인
- [ ] 새 OS SD 파일 쓰기·지속 저장·트레이 재삽입
- [ ] SIM 모뎀 이벤트 전달·두 IMEI 조회·독립 부팅
- [ ] Windows SD 호스트 드라이버 구현/실제 적재

근거: [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/sdsc/execution.json) · [execution.json](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-qemu/sdhc/execution.json) · [sim-tray-arm64.log](/Users/you/OrbStack/builder/home/builder/teclast-t70pro/analysis/driver-audit-20261116T145221Z-platforms/sim-tray-arm64.log)

