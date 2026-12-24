#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/MsdcImplLib.h>

#include <Protocol/MtkGpio.h>
#include <Protocol/MtkClock.h>
#include <Protocol/MtkPmic.h>

MSDC_PLATFORM_INFO gPlatformInfo = {
  .HostMask = FixedPcdGet32 (PcdMsdcHostMask),
  .ReadOnly = FixedPcdGetBool (PcdMsdcReadOnly),
  .MaxClockHz = FixedPcdGet32 (PcdMsdcMaxClockHz),
  .UseTop = TRUE,
  .MsdcPadTuneReg = 0xf0,
  .TuningStep = {32, 64},
  .AsyncFifo = TRUE,
  .BusyCheck = TRUE,
  .StopClkFix = TRUE,
  .EnhanceRx = TRUE,
  .Sd18V = TRUE,
  .SdBlockWritesOnly = TRUE
};

STATIC MTK_GPIO_PROTOCOL *mGpio = NULL;
STATIC MTK_CLOCK_PROTOCOL *mClock = NULL;
STATIC MTK_PMIC_PROTOCOL *mPmic = NULL;
STATIC BOOLEAN mSdDetectConfigured;
STATIC UINT64 mSdPadLeaseToken;
STATIC BOOLEAN mSdPadLeaseUnsafe;
STATIC BOOLEAN mSdPadsConfigured;

STATIC CONST UINT32 mSdPadPins[] = {71, 72, 73, 74, 75, 76};

EFI_STATUS
GetSourceClockRate (
  UINT32 Index,
  UINTN *Hz)
{
  if ((Index > 1) || ((gPlatformInfo.HostMask & (1U << Index)) == 0) ||
      ((Index == 0) && !FixedPcdGetBool (PcdStorageIsEMMC))) {
    return EFI_UNSUPPORTED;
  }

  EFI_STATUS Status;
  UINT32 ClockId;

  if (Hz == NULL) { return EFI_INVALID_PARAMETER; }

  // Get Clock Id
  Status = mClock->GetId(Index == 0 ? "TOP_MSDC50_0" : "TOP_MSDC30_1", &ClockId);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Get Clock Id! Status = %r\n", Status));
    return Status;
  }

  // Get Clock Frequency
  Status = mClock->GetFrequency(ClockId, Hz);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Get Clock Frequency! Status = %r\n", Status));
    return Status;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
SourceClockControl (
  UINT32 Index,
  BOOLEAN Enable)
{
  if ((Index > 1) || ((gPlatformInfo.HostMask & (1U << Index)) == 0) ||
      ((Index == 0) && !FixedPcdGetBool (PcdStorageIsEMMC))) {
    return EFI_UNSUPPORTED;
  }

  EFI_STATUS Status;
  UINT32 ClockId;

  // Get Clock Id
  Status = mClock->GetId(Index == 0 ? "IFRAO_MSDC0_SRC" : "IFRAO_MSDC1_SRC", &ClockId);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Get Clock Id! Status = %r\n", Status));
    return Status;
  }

  // Enable Clock
  Status = mClock->SetEnable(ClockId, Enable);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Enable Clock! Status = %r\n", Status));
    return Status;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
ClockControl (
  UINT32 Index,
  BOOLEAN Enable)
{
  if ((Index > 1) || ((gPlatformInfo.HostMask & (1U << Index)) == 0) ||
      ((Index == 0) && !FixedPcdGetBool (PcdStorageIsEMMC))) {
    return EFI_UNSUPPORTED;
  }

  EFI_STATUS Status;
  UINT32 Parent, Child, First, Second;
  BOOLEAN FirstWasEnabled;

  // Operate on the mux gate itself. The 1:1 factor has no hardware gate.
  Status = mClock->GetId (Index == 0 ? "TOP_MSDC50_0_SEL" : "TOP_MSDC30_1_SEL", &Parent);
  if (EFI_ERROR (Status)) return Status;
  Status = mClock->GetId (Index == 0 ? "IFRAO_MSDC0" : "IFRAO_MSDC1", &Child);
  if (EFI_ERROR (Status)) return Status;
  First = Enable ? Parent : Child;
  Second = Enable ? Child : Parent;
  Status = mClock->IsEnabled (First, &FirstWasEnabled);
  if (EFI_ERROR (Status)) return Status;
  Status = mClock->SetEnable (First, Enable);
  if (EFI_ERROR (Status)) return Status;
  Status = mClock->SetEnable (Second, Enable);
  if (EFI_ERROR (Status) && FirstWasEnabled != Enable &&
      EFI_ERROR (mClock->SetEnable (First, FirstWasEnabled))) {
    return EFI_DEVICE_ERROR;
  }
  return Status;
}

// Card supply first, then the I/O supply: mtk-mmc.c:2797-2810 (MMC_POWER_OFF).
STATIC
EFI_STATUS
SdPowerOff (
  CONST CHAR8 *Vmch)
{
  EFI_STATUS VmchStatus = mPmic->RegulatorSetEnable (Vmch, FALSE);
  EFI_STATUS VmcStatus = mPmic->RegulatorSetEnable ("ldo_vmc", FALSE);
  return EFI_ERROR (VmchStatus) ? VmchStatus : VmcStatus;
}

EFI_STATUS
PowerControl (
  UINT32 Index,
  BOOLEAN Enable)
{
  if ((Index > 1) || ((gPlatformInfo.HostMask & (1U << Index)) == 0) ||
      ((Index == 0) && !FixedPcdGetBool (PcdStorageIsEMMC))) {
    return EFI_UNSUPPORTED;
  }

  EFI_STATUS Status;

  if (Index == 0 && FixedPcdGetBool(PcdStorageIsEMMC)) {
    // Enable VEMC LDO
    Status = mPmic->RegulatorSetEnable("ldo_vemc", Enable);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Failed to Enable LDO VEMC! Status = %r\n", Status));
      return Status;
    }
  } else {
    CONST CHAR8 *Vmch = FixedPcdGet32 (PcdSdVmchEint) == 1 ? "vmch_eint_low" :
                       FixedPcdGet32 (PcdSdVmchEint) == 2 ? "vmch_eint_high" : "ldo_vmch";
    if (FixedPcdGet32 (PcdSdVmchEint) > 2) { return EFI_INVALID_PARAMETER; }
    // LK or the last system may have left the card on, signalling at 1.8 V. It
    // returns to 3.3 V only when it loses power, so a power-on is always a power
    // cycle, and VMC rises only while VMCH is off. If a later step fails, both
    // rails stay off. Waits: mmc_power_off, mmc_power_cycle and mmc_power_up in
    // drivers/mmc/core/core.c:1332-1394.
    Status = SdPowerOff (Vmch);
    if (!Enable || EFI_ERROR (Status)) { return Status; }
    MicroSecondDelay (2000);
    Status = mPmic->RegulatorSetVoltage (Vmch, 3300000);
    if (!EFI_ERROR (Status)) { Status = mPmic->RegulatorSetVoltage ("ldo_vmc", 3300000); }
    if (!EFI_ERROR (Status)) { Status = mPmic->RegulatorSetEnable (Vmch, TRUE); }
    if (!EFI_ERROR (Status)) {
      MicroSecondDelay (10000);
      Status = mPmic->RegulatorSetEnable ("ldo_vmc", TRUE);
    }
    if (EFI_ERROR (Status)) { SdPowerOff (Vmch); }
    return Status;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
SetIoVoltage (
  UINT32 Index,
  UINT32 Uv)
{
  EFI_STATUS Status;
  UINT32 ActualUv;

  if ((Index != 1) || ((gPlatformInfo.HostMask & BIT1) == 0)) { return EFI_UNSUPPORTED; }
  // 3.3 V belongs to the power cycle in PowerControl.
  if (Uv != 1800000) { return EFI_INVALID_PARAMETER; }
  Status = mPmic->RegulatorSetVoltage ("ldo_vmc", Uv);
  if (!EFI_ERROR (Status)) { Status = mPmic->RegulatorGetVoltage ("ldo_vmc", &ActualUv); }
  if (!EFI_ERROR (Status) && (ActualUv != Uv)) { Status = EFI_DEVICE_ERROR; }
  return Status;
}

EFI_STATUS
InitGpio (
  UINT32 Index)
{
  EFI_STATUS Status;
  if ((Index > 1) || ((gPlatformInfo.HostMask & (1U << Index)) == 0) ||
      ((Index == 0) && !FixedPcdGetBool (PcdStorageIsEMMC))) {
    return EFI_UNSUPPORTED;
  }

  if (Index == 0 && FixedPcdGetBool(PcdStorageIsEMMC)) {
    // Setup EMMC GPIO
    Status = mGpio->SetMode (58, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (59, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (60, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (61, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (62, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (63, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (64, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (65, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (56, 1);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetMode (55, 1);
    if (EFI_ERROR (Status)) { return Status; }
  }
  else {
    UINT64 PadToken;
    BOOLEAN CanReleaseLease;
    EFI_STATUS ReleaseStatus;

    if ((mGpio->AcquirePins == NULL) || (mGpio->ReleasePins == NULL) ||
        (mGpio->ConfigureMsdc1PadsWithLease == NULL)) {
      return EFI_UNSUPPORTED;
    }

    // A failed release is retried before any new lease.  A lease retained
    // after an unverifiable rollback permanently quarantines this pin group
    // for the current boot rather than allowing another driver to reuse it.
    if (mSdPadLeaseToken != 0) {
      if (mSdPadLeaseUnsafe) {
        return EFI_DEVICE_ERROR;
      }
      ReleaseStatus = mGpio->ReleasePins (mSdPadLeaseToken);
      if (EFI_ERROR (ReleaseStatus)) {
        return ReleaseStatus;
      }
      mSdPadLeaseToken = 0;
      if (mSdPadsConfigured) {
        return EFI_SUCCESS;
      }
    }

    if (mSdPadsConfigured) {
      return EFI_SUCCESS;
    }

    PadToken = 0;
    Status = mGpio->AcquirePins (mSdPadPins, ARRAY_SIZE (mSdPadPins), &PadToken);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    CanReleaseLease = TRUE;
    Status = mGpio->ConfigureMsdc1PadsWithLease (PadToken, &CanReleaseLease);
    if (EFI_ERROR (Status) || !CanReleaseLease) {
      if (!CanReleaseLease) {
        mSdPadLeaseToken = PadToken;
        mSdPadLeaseUnsafe = TRUE;
        return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
      }
      ReleaseStatus = mGpio->ReleasePins (PadToken);
      if (EFI_ERROR (ReleaseStatus)) {
        mSdPadLeaseToken = PadToken;
        mSdPadLeaseUnsafe = FALSE;
        return ReleaseStatus;
      }
      return Status;
    }

    mSdPadsConfigured = TRUE;
    ReleaseStatus = mGpio->ReleasePins (PadToken);
    if (EFI_ERROR (ReleaseStatus)) {
      mSdPadLeaseToken = PadToken;
      mSdPadLeaseUnsafe = FALSE;
      return ReleaseStatus;
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MsdcLibConstructor (VOID)
{
  EFI_STATUS Status;

  // Locate Gpio Protocol
  Status = gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&mGpio);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Locate GPIO Protocol! Status = %r\n", Status));
    return Status;
  }

  // Locate Clock Protocol
  Status = gBS->LocateProtocol (&gMediaTekClockProtocolGuid, NULL, (VOID **)&mClock);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Locate Clock Protocol! Status = %r\n", Status));
    return Status;
  }

  // Locate PMIC Protocol
  Status = gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&mPmic);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Failed to Locate PMIC Protocol! Status = %r\n", Status));
    return Status;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
GetCardPresent (UINT32 Index, BOOLEAN *Present)
{
  EFI_STATUS Status;
  UINT32 Pin;
  BOOLEAN State;

  if ((Present == NULL) || (Index > 1)) { return EFI_INVALID_PARAMETER; }
  *Present = FALSE;
  if ((gPlatformInfo.HostMask & (1U << Index)) == 0) { return EFI_UNSUPPORTED; }
  *Present = TRUE;
  if (Index == 0) { return FixedPcdGetBool (PcdStorageIsEMMC) ? EFI_SUCCESS : EFI_UNSUPPORTED; }
  Pin = FixedPcdGet32 (PcdSdDetectPin);
  if (Pin == MAX_UINT32) { return EFI_SUCCESS; }
  *Present = FALSE;
  if (!mSdDetectConfigured) {
    Status = mGpio->SetMode (Pin, 0);
    if (EFI_ERROR (Status)) { return Status; }
    Status = mGpio->SetDir (Pin, FALSE);
    if (EFI_ERROR (Status)) { return Status; }
    mSdDetectConfigured = TRUE;
  }
  // Timer/transfer sampling must not repeatedly reprogram the detect pin.
  Status = mGpio->GetDir (Pin, &State);
  if (EFI_ERROR (Status)) { return Status; }
  if (State) { return EFI_ACCESS_DENIED; }
  Status = mGpio->GetState (Pin, &State);
  if (EFI_ERROR (Status)) { return Status; }
  *Present = FixedPcdGetBool (PcdSdDetectActiveLow) ? !State : State;
  return EFI_SUCCESS;
}
