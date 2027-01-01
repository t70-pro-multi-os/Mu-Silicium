# SPDX-License-Identifier: BSD-2-Clause-Patent
[Defines]
  PLATFORM_NAME = t70pro
  PLATFORM_GUID = A16813B1-6789-4B71-90DF-D68D15D18156
  PLATFORM_VERSION = 0.1
  DSC_SPECIFICATION = 0x00010005
!ifndef T70_BUILD_OUTPUT_DIRECTORY
  DEFINE T70_BUILD_OUTPUT_DIRECTORY = Build/t70proPkg
!endif
  OUTPUT_DIRECTORY = $(T70_BUILD_OUTPUT_DIRECTORY)
  SUPPORTED_ARCHITECTURES = AARCH64
  BUILD_TARGETS = RELEASE
  SKUID_IDENTIFIER = DEFAULT
  FLASH_DEFINITION = t70proPkg/t70pro.fdf
  DEFINE ENABLE_SECUREBOOT = 0
  DEFINE USE_PHYSICAL_TIMER = 1
  DEFINE USE_CUSTOM_DISPLAY_DRIVER = 1
!ifndef T70_GPU_POWER_ON
  DEFINE T70_GPU_POWER_ON = TRUE
!endif
  DEFINE FD_BASE = 0x44000000
  DEFINE FD_SIZE = 0x00400000
  DEFINE FD_BLOCKS = 0x400
  # Measure boot images through the emulated TPM (SiliciumPkg.dsc.inc).
  DEFINE TPM_MEASURE_BOOT = TRUE

  DEFINE SILICIUM_RESET_MONITOR_LIB = t70proPkg/Library/T70ResetMonitorLib/T70ResetMonitorLib.inf

!include SiliciumPkg/SiliciumPkg.dsc.inc

[BuildOptions]
!ifdef T70_CAMERA_MAIN_ISP
  *_*_*_ASLPP_FLAGS = -DT70_CAMERA_MAIN_ISP=1
!endif
  *_CLANGPDB_AARCH64_CC_FLAGS = -DT70_PLATFORM_SETUP
!ifdef T70_DEVICE_CHECK
  *_CLANGPDB_AARCH64_CC_FLAGS = -DT70_DEVICE_CHECK
!endif
!ifdef T70_WINDOWS_SD
  *_CLANGPDB_AARCH64_CC_FLAGS = -DT70_GPU_MEMORY_MENU=1
!endif
!ifdef T70_DISABLE_MODEM
  *_*_*_ASLPP_FLAGS = -DT70_DISABLE_MODEM=1
  *_CLANGPDB_AARCH64_CC_FLAGS = -DT70_DISABLE_MODEM=1
!endif
!ifdef T70_WINDOWS_URS_AUTO
  *_CLANGPDB_AARCH64_CC_FLAGS = -DT70_WINDOWS_URS_AUTO=1
!endif
  *_CLANGPDB_AARCH64_CC_FLAGS = -DT70PRO_RAM_DIAGNOSTICS
  *_CLANGPDB_AARCH64_CC_FLAGS = -march=armv8.2-a+crypto+rcpc
  # Firmware and XNU module builds share these objects on both hosts.
  # Keep one COFF format for the linker and final-PE CodeView verification.
  *_CLANGPDB_AARCH64_CC_FLAGS = -fno-lto

[PcdsFixedAtBuild]
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0x43F80000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x80000
  gArmPlatformTokenSpaceGuid.PcdCoreCount|8
  gArmPlatformTokenSpaceGuid.PcdClusterCount|2
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x0C000000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x0C040000
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|29
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|30
  gArmTokenSpaceGuid.PcdArmArchTimerVirtIntrNum|27
  gArmTokenSpaceGuid.PcdArmArchTimerHypIntrNum|26
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemTableId|0x202039383736544D
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemRevision|0x6789
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiTableStorageFile|{0xAB,0xE1,0x48,0xDC,0x92,0xED,0xB3,0x4C,0xA1,0x2F,0x81,0x49,0x61,0x91,0x87,0xEF}

  # Pages reserved per firmware-owned memory type. Windows resumes from S4 only
  # if these ranges match the boot that hibernated (oem-uefi, "Hibernation State
  # (S4) transition requirements"), and only a bin above real use keeps them in
  # place. Used today: 72 (62 are LK's DTB), 8 (TCG2 final events), 0 and 1008;
  # runtime data uses 47 without I2C and up to 143 on the tablet (32 for each of
  # its three I2C buses) of the common 300. Tests/verify-s4-memory-map.py checks.
  gEmbeddedTokenSpaceGuid.PcdMemoryTypeEfiACPIReclaimMemory|128
  gEmbeddedTokenSpaceGuid.PcdMemoryTypeEfiACPIMemoryNVS|16
  gEmbeddedTokenSpaceGuid.PcdMemoryTypeEfiReservedMemoryType|16
  gEmbeddedTokenSpaceGuid.PcdMemoryTypeEfiRuntimeServicesCode|1280

  # Internal LU2 BlockIo is read-only; board dependencies are included in FV.
  gMediaTekPkgTokenSpaceGuid.PcdStorageIsEMMC|FALSE
  gMediaTekPkgTokenSpaceGuid.PcdMsdcHostMask|2
!ifdef T70_WINDOWS_SD
  # The ESP and the Windows volume share MSDC1. Let Windows boot applications
  # update their state via Block I/O. SdDxe still checks card write protection.
  gMediaTekPkgTokenSpaceGuid.PcdMsdcReadOnly|FALSE
  gEfiMdeModulePkgTokenSpaceGuid.PcdSdDxeReadOnly|FALSE
!else
  gMediaTekPkgTokenSpaceGuid.PcdMsdcReadOnly|TRUE
  gEfiMdeModulePkgTokenSpaceGuid.PcdSdDxeReadOnly|TRUE
!endif
  gEfiMdeModulePkgTokenSpaceGuid.PcdSdDxeSynchronousPassThru|TRUE
  gMediaTekPkgTokenSpaceGuid.PcdMsdcMaxClockHz|25000000
  gMediaTekPkgTokenSpaceGuid.PcdSdDetectPin|7
  gMediaTekPkgTokenSpaceGuid.PcdSdDetectActiveLow|FALSE
  gMediaTekPkgTokenSpaceGuid.PcdSdVmchEint|1
  gMediaTekPkgTokenSpaceGuid.PcdMt6358GaugeSnapshot|TRUE

  # SMBIOS identity (SmbiosDxe and SmBiosTableDxe come from SiliciumPkg.dsc.inc).
  # MT6789: two Cortex-A76 at 2.2 GHz and six Cortex-A55, 26 MHz reference clock.
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorManufacturer|"MediaTek"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorModel|"MediaTek Helio G100 (MT6789)"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorPartNumber|"MT6789"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorMaxSpeed|2200
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorCurrentSpeed|2200
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorExternalClock|26
  # Manufacturer, retail model and SKU are the stock ro.product.manufacturer,
  # ro.product.device and ro.product.name.
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Teclast"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"T70 Pro"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"T70Pro"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"T70Pro_ROW"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"T70 Pro"
  # SMBIOS Type 3: tablet with a physically detachable pogo-pin keyboard.
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemEnclosureType|0x20

  # Emulated TPM 2.0 (t70proPkg/EmuTpmPkg), reported to Tcg2Dxe as TPM 2.0.
  gEfiSecurityPkgTokenSpaceGuid.PcdTpmInstanceGuid|{GUID("286bf25a-c2c3-408c-b3b4-25e6758b7317")}

[PcdsDynamicDefault]
  # Use the panel's native 2x text mode for Setup only. UiApp keeps the
  # boot console if the requested mode is unavailable.
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|2240
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|1400
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|140
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|36
  # The SHA-1 and SHA-256 banks the emulated TPM's engine starts with.
  gEfiSecurityPkgTokenSpaceGuid.PcdTpm2HashMask|0x00000003

[LibraryClasses]
  RealTimeClockLib|t70proPkg/Library/UnavailableRealTimeClockLib/UnavailableRealTimeClockLib.inf
  DeviceStateLib|MdeModulePkg/Library/DeviceStateLib/DeviceStateLib.inf
  FileHandleLib|MdePkg/Library/UefiFileHandleLib/UefiFileHandleLib.inf
  GptLib|MdeModulePkg/Library/GptLib/GptLib.inf
  ShellLib|ShellPkg/Library/UefiShellLib/UefiShellLib.inf
  ShellCommandLib|ShellPkg/Library/UefiShellCommandLib/UefiShellCommandLib.inf
  HandleParsingLib|ShellPkg/Library/UefiHandleParsingLib/UefiHandleParsingLib.inf
  PrmContextBufferLib|PrmPkg/Library/DxePrmContextBufferLib/DxePrmContextBufferLib.inf
  PrmModuleDiscoveryLib|PrmPkg/Library/DxePrmModuleDiscoveryLib/DxePrmModuleDiscoveryLib.inf
  PrmPeCoffLib|PrmPkg/Library/DxePrmPeCoffLib/DxePrmPeCoffLib.inf
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf
  BootLogoLib|MdeModulePkg/Library/BootLogoLib/BootLogoLib.inf
  KeypadDeviceLib|t70proPkg/Library/KeypadDeviceLib/KeypadDeviceLib.inf
  MtkDisplayCoreLib|MediaTekPkg/Library/FramebufferCoreLib/FramebufferCoreLib.inf
  MusbHostCoreLib|MediaTekPkg/Library/MusbHostCoreLib/MusbHostCoreLib.inf
  MtkUsbPhyPlatformLib|t70proPkg/Library/MtkUsbPhyPlatformLib/MtkUsbPhyPlatformLib.inf
  MtkUfsCoreLib|MediaTekPkg/Library/UfsCoreLib/MtkUfsCoreLib.inf
  MtkUfsPowerCoreLib|MediaTekPkg/Library/UfsPowerLib/MtkUfsPowerCoreLib.inf
  StockPowerCoreLib|MediaTekPkg/Library/StockPowerCoreLib/StockPowerCoreLib.inf
  HimaxCoreLib|MediaTekPkg/Library/HimaxCoreLib/HimaxCoreLib.inf
  MtkI2cCoreLib|MediaTekPkg/Library/MtkI2cCoreLib/MtkI2cCoreLib.inf
  GpioImplLib|MT6789Pkg/Library/GpioImplLib/GpioImplLib.inf
  ClockImplLib|MT6789Pkg/Library/ClockImplLib/ClockImplLib.inf
  PmicWrapperImplLib|MT6789Pkg/Library/PmicWrapperImplLib/PmicWrapperImplLib.inf
  MsdcImplLib|MT6789Pkg/Library/MsdcImplLib/MsdcImplLib.inf
  MemoryMapLib|t70proPkg/Library/MemoryMapLib/MemoryMapLib.inf

[LibraryClasses.AARCH64.SEC]
  PlatformSecLib|t70proPkg/Library/PlatformSecLib/PlatformSecLib.inf
  PlatformPeiLib|t70proPkg/Library/PlatformPeiLib/PlatformPeiLib.inf

[LibraryClasses.AARCH64.DXE_DRIVER]
  DeviceBootManagerLib|t70proPkg/Library/DeviceBootManagerLib/DeviceBootManagerLib.inf
  PlatformBootOptionsLib|t70proPkg/Library/DeviceBootManagerLib/PlatformBootOptionsLib.inf

[LibraryClasses.AARCH64.DXE_RUNTIME_DRIVER]
  # No qualified MT6358 RTC provider: never report uptime as wall-clock time.
  RealTimeClockLib|t70proPkg/Library/UnavailableRealTimeClockLib/UnavailableRealTimeClockLib.inf

[Components]
  MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  ArmPkg/Drivers/ArmPsciMpServicesDxe/ArmPsciMpServicesDxe.inf
  t70proPkg/Drivers/T70PlatformLogoDxe/T70PlatformLogoDxe.inf
!ifdef T70_DEVICE_CHECK
  t70proPkg/Applications/DeviceCheck/T70DeviceCheck.inf
!endif
  MdeModulePkg/Universal/DisplayEngineDxe/DisplayEngineDxe.inf {
    <LibraryClasses>
      CustomizedDisplayLib|MdeModulePkg/Library/CustomizedDisplayLib/CustomizedDisplayLib.inf
  }
  MdeModulePkg/Application/UiApp/UiApp.inf {
    <LibraryClasses>
      NULL|MdeModulePkg/Library/DeviceManagerUiLib/DeviceManagerUiLib.inf
      NULL|t70proPkg/Library/T70DeviceSettingsLib/T70DeviceSettingsLib.inf
      NULL|MdeModulePkg/Library/BootManagerUiLib/BootManagerUiLib.inf
      NULL|MdeModulePkg/Library/BootMaintenanceManagerUiLib/BootMaintenanceManagerUiLib.inf
      FileExplorerLib|MdeModulePkg/Library/FileExplorerLib/FileExplorerLib.inf
  }
  ShellPkg/Application/Shell/Shell.inf {
    <PcdsFixedAtBuild>
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
      # Drivers1 (drivers, devices, dh, connect) and Debug1 (dmem, mm, ...):
      # the firmware's on-device records are read with dmem, e.g. the USB-C
      # decision record "dmem 43F7F400 C0" (Tools/decode-usb-diag.py).
      gEfiShellPkgTokenSpaceGuid.PcdShellProfileMask|0x03
    <LibraryClasses>
      BcfgCommandLib|ShellPkg/Library/UefiShellBcfgCommandLib/UefiShellBcfgCommandLib.inf
      NULL|ShellPkg/Library/UefiShellLevel1CommandsLib/UefiShellLevel1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel2CommandsLib/UefiShellLevel2CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel3CommandsLib/UefiShellLevel3CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDriver1CommandsLib/UefiShellDriver1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDebug1CommandsLib/UefiShellDebug1CommandsLib.inf
  }
!ifdef T70_XNU_BOOT
  # Standalone modules only; no firmware auto-boot or persistent boot entry.
  t70proPkg/Applications/XnuBoot/XnuBoot.inf
  DarwinBootPkg/Driver/DarwinBoot.inf
!ifdef T70_XNU_QEMU_TEST
  t70proPkg/Tests/QemuXnu/QemuXnu.inf
!endif
!endif
  # ARM64 runtime UFS supplier; Windows invokes the fixed PRM handler.
  PrmPkg/PrmConfigDxe/PrmConfigDxe.inf
  PrmPkg/PrmLoaderDxe/PrmLoaderDxe.inf
  MediaTekPkg/Drivers/MtkUfsPrm/MtkUfsPrm.inf
  MediaTekPkg/Drivers/MtkMdPrm/MtkMdPrm.inf
  # Emulated TPM 2.0 in non-secure firmware (not isolated from the OS):
  # engine and PRM handlers, stored-image loader, and the TCG2 protocol.
  t70proPkg/EmuTpmPkg/Drivers/EmuTpmRuntimeDxe/EmuTpmRuntimeDxe.inf {
    <LibraryClasses>
      TpmRefLib|t70proPkg/EmuTpmPkg/Library/TpmRefLib/TpmRefLib.inf
      EmuTpmNvLib|t70proPkg/EmuTpmPkg/Library/EmuTpmNvLib/EmuTpmNvLib.inf
      OpensslLib|OpensslPkg/Library/OpensslLib/OpensslLibCrypto.inf
      IntrinsicLib|CryptoPkg/Library/IntrinsicLib/IntrinsicLib.inf
      RngLib|MdePkg/Library/BaseRngLibNull/BaseRngLibNull.inf
  }
  t70proPkg/EmuTpmPkg/Drivers/EmuTpmStoreDxe/EmuTpmStoreDxe.inf {
    <LibraryClasses>
      EmuTpmNvLib|t70proPkg/EmuTpmPkg/Library/EmuTpmNvLib/EmuTpmNvLib.inf
      Tpm2CommandLib|SecurityPkg/Library/Tpm2CommandLib/Tpm2CommandLib.inf
      Tpm2DeviceLib|t70proPkg/EmuTpmPkg/Library/Tpm2DeviceLibEmu/Tpm2DeviceLibEmuNoDepex.inf
      Tpm2HelpLib|SecurityPkg/Library/Tpm2HelpLib/Tpm2HelpLib.inf
  }
  SecurityPkg/Tcg/Tcg2Dxe/Tcg2Dxe.inf {
    <LibraryClasses>
      Tpm2DeviceLib|t70proPkg/EmuTpmPkg/Library/Tpm2DeviceLibEmu/Tpm2DeviceLibEmu.inf
      Tpm2CommandLib|SecurityPkg/Library/Tpm2CommandLib/Tpm2CommandLib.inf
      Tpm2HelpLib|SecurityPkg/Library/Tpm2HelpLib/Tpm2HelpLib.inf
      OemTpm2InitLib|SecurityPkg/Library/OemTpm2InitLibNull/OemTpm2InitLib.inf
      Tcg2PhysicalPresenceLib|SecurityPkg/Library/DxeTcg2PhysicalPresenceMinimumLib/DxeTcg2PhysicalPresenceMinimumLib.inf
      PanicLib|MdePkg/Library/BasePanicLibNull/BasePanicLibNull.inf
      HashLib|SecurityPkg/Library/HashLibBaseCryptoRouter/HashLibBaseCryptoRouterDxe.inf
      NULL|SecurityPkg/Library/HashInstanceLibSha1/HashInstanceLibSha1.inf
      NULL|SecurityPkg/Library/HashInstanceLibSha256/HashInstanceLibSha256.inf
      # BaseCryptLib only hashes here; its X.509 clock is never consulted.
      BaseCryptLib|OpensslPkg/Library/BaseCryptLib/BaseCryptLib.inf
      OpensslLib|OpensslPkg/Library/OpensslLib/OpensslLibCrypto.inf
      IntrinsicLib|CryptoPkg/Library/IntrinsicLib/IntrinsicLib.inf
      RngLib|MdePkg/Library/BaseRngLibNull/BaseRngLibNull.inf
      RealTimeClockLib|SiliciumNullPkg/Library/RealTimeClockLibNull/RealTimeClockLibNull.inf
  }
  # UFS transport and SCSI bus feed only the board read-only BlockIo adapter.
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  # Physical buttons feed the same UEFI console as the USB keyboard.
  SiliciumPkg/Drivers/KeypadDeviceDxe/KeypadDeviceDxe.inf
  SiliciumPkg/Drivers/KeypadDxe/KeypadDxe.inf
  # Standard USB pointer driver; bus/keyboard are in SiliciumPkg.dsc.inc.
  MdeModulePkg/Bus/Usb/UsbMouseDxe/UsbMouseDxe.inf
  MediaTekPkg/Drivers/FramebufferGopDxe/FramebufferGopDxe.inf
  MediaTekPkg/Drivers/MusbHostDxe/MusbHostDxe.inf
  t70proPkg/Drivers/MusbHandoffDxe/MusbHandoffDxe.inf
  # Power on Mali-G57 at ReadyToBoot by default and publish the result.
  t70proPkg/Drivers/GpuPowerDxe/GpuPowerDxe.inf {
    <BuildOptions>
!if $(T70_GPU_POWER_ON) == TRUE
      *_*_*_CC_FLAGS = -DT70_GPU_POWER_ON=1
!endif
  }
  # Audio MTCMOS, clocks, APLL2 and I2S3 pins at ReadyToBoot (stock sequence).
  t70proPkg/Drivers/AudioPowerDxe/AudioPowerDxe.inf
  # SCP sensor hub start-up (stock scp.ko AP sequence); record for ACPI SNS0.
  t70proPkg/Drivers/ScpBootDxe/ScpBootDxe.inf
  t70proPkg/Drivers/I2cPlatformDxe/I2cPlatformDxe.inf
  t70proPkg/Drivers/GpioPlatformDxe/GpioPlatformDxe.inf
  t70proPkg/Drivers/DsiPlatformDxe/DsiPlatformDxe.inf
  MediaTekPkg/Drivers/MtkUfsHandoffDxe/MtkUfsHandoffDxe.inf
  MediaTekPkg/Drivers/MtkUfsReadOnlyBlockIoDxe/MtkUfsReadOnlyBlockIoDxe.inf
!ifdef T70_FIRMWARE_UPDATE
  t70proPkg/Applications/FirmwareUpdate/T70FirmwareUpdate.inf {
    <LibraryClasses>
      BaseCryptLib|OpensslPkg/Library/BaseCryptLib/BaseCryptLib.inf
      OpensslLib|OpensslPkg/Library/OpensslLib/OpensslLibCrypto.inf
      IntrinsicLib|CryptoPkg/Library/IntrinsicLib/IntrinsicLib.inf
      RngLib|MdePkg/Library/BaseRngLibNull/BaseRngLibNull.inf
  }
!endif
  t70proPkg/Applications/LinuxBoot/LinuxBoot.inf {
    <LibraryClasses>
      BaseCryptLib|OpensslPkg/Library/BaseCryptLib/BaseCryptLib.inf
      OpensslLib|OpensslPkg/Library/OpensslLib/OpensslLibCrypto.inf
      IntrinsicLib|CryptoPkg/Library/IntrinsicLib/IntrinsicLib.inf
      RngLib|MdePkg/Library/BaseRngLibNull/BaseRngLibNull.inf
  }
!ifdef T70_WINDOWS_URS
  t70pro/AcpiTables.inf {
    <BuildOptions>
      *_*_*_ASLPP_FLAGS = -DT70_WINDOWS_URS=1
  }
!else
!ifdef T70_WINDOWS_URS_AUTO
  t70pro/AcpiTables.inf {
    <BuildOptions>
      *_*_*_ASLPP_FLAGS = -DT70_WINDOWS_URS_AUTO=1
  }
!else
  t70pro/AcpiTables.inf
!endif
!endif
  t70proPkg/Drivers/T70SecureRngDxe/T70SecureRngDxe.inf
  t70proPkg/Drivers/BootStatusDxe/BootStatusDxe.inf
  t70proPkg/Drivers/IdleRecordDxe/IdleRecordDxe.inf
  t70proPkg/Drivers/DriverDiskDxe/DriverDiskDxe.inf
  # LK's /chosen atag,devinfo as \_SB.DVIF (VCU0 and GPU0 DVIN) at EndOfDxe.
  t70proPkg/Drivers/DevinfoAcpiDxe/DevinfoAcpiDxe.inf
  # Reserve and publish the camera DMA pool before ExitBootServices.
  t70proPkg/Drivers/CameraDmaAcpiDxe/CameraDmaAcpiDxe.inf
  # LK's boot reason and TOPRGU NONRST_REG as SMBIOS OEM strings.
  t70proPkg/Drivers/ResetReasonDxe/ResetReasonDxe.inf
  MediaTekPkg/Drivers/HimaxTouchDxe/HimaxTouchDxe.inf
  MediaTekPkg/Drivers/StockPowerReadOnlyDxe/StockPowerReadOnlyDxe.inf
  # Board dependencies below are dispatched; internal storage stays read-only.
  MediaTekPkg/Drivers/GpioDxe/GpioDxe.inf
  MediaTekPkg/Drivers/ClockDxe/ClockDxe.inf
  MediaTekPkg/Drivers/PmicWrapperDxe/PmicWrapperDxe.inf
  MediaTekPkg/Drivers/MT6358PmicDxe/MT6358PmicDxe.inf
  MediaTekPkg/Drivers/MsdcDxe/MsdcDxe.inf
  MediaTekPkg/Drivers/I2cDxe/I2cDxe.inf {
    <LibraryClasses>
      DmaLib|EmbeddedPkg/Library/NonCoherentDmaLib/NonCoherentDmaLib.inf
      # DT-validated I2C APDMA routes are physical; no IOMMU producer exists.
      IoMmuLib|MdeModulePkg/Library/IoMmuLibNull/IoMmuLibNull.inf
  }
