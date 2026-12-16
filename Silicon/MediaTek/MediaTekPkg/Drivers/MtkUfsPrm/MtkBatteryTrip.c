// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MtkBatteryTrip.h"

/* MT6366 BAT1 thresholds and the shared BM bank. BAT0, NCAR and other
 * comparators have independent state in this bank. */
#define BM_ENABLE        0x0C32U
#define BM_STATUS        0x0C4AU
/* MT6366_TOP_GEN(BM) shares the MT6358 BM register bank. Use the raw
 * latch across enable changes and acknowledge via the regular status. */
#define BM_RAW_STATUS    0x0C4EU
#define BAT1_LOW         0x0040U
#define BAT1_HIGH        0x0020U
#define BAT1_MASK        (BAT1_LOW | BAT1_HIGH)
#define FG_CTRL          0x0D0AU
#define CAR_LOW          0x0D14U
#define CAR_HIGH         0x0D16U
#define FG_READ          0x0001U
#define FG_CLEAR         0x0008U
#define FG_LATCHED       0x8000U
#define FG_LATCH_POLLS   1000U

static const UINT16 mThresholdRegister[] = {0x0D20U, 0x0D22U, 0x0D24U, 0x0D26U};

static EFI_STATUS ReadSummary(const MTK_RTC_IO *Io, UINT16 *Summary)
{
  return Io->Read(Io->Context, PMIC_IRQ_SUMMARY, Summary);
}

static VOID ReturnEvent(const MTK_PMIC_BATTERY_TRIP_CORE *Core,
                        MTK_PMIC_BATTERY_TRIP *Data, UINT16 Summary)
{
  Data->Event.Token = Core->Token;
  Data->Event.Generation = Core->Generation;
  Data->Event.Causes = ((Core->Captured & BAT1_LOW) ? MTK_BATTERY_TRIP_LOW : 0U) |
                       ((Core->Captured & BAT1_HIGH) ? MTK_BATTERY_TRIP_HIGH : 0U);
  Data->Event.Summary = Summary;
}

static EFI_STATUS SetEnable(const MTK_RTC_IO *Io, UINT16 Mask, UINT16 Bits)
{
  UINT16 Value;
  EFI_STATUS Status;

  if (!Mask) return EFI_SUCCESS;
  Status = Io->Read(Io->Context, BM_ENABLE, &Value);
  if (EFI_ERROR(Status) || (Value & Mask) == Bits) return Status;
  Status = Io->Write(Io->Context, BM_ENABLE, (UINT16)((Value & ~Mask) | Bits));
  if (EFI_ERROR(Status)) return Status;
  Status = Io->Read(Io->Context, BM_ENABLE, &Value);
  if (EFI_ERROR(Status)) return Status;
  return (Value & Mask) == Bits ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

static EFI_STATUS WaitLatch(const MTK_RTC_IO *Io, BOOLEAN Set)
{
  UINT16 Value;
  EFI_STATUS Status;

  for (UINTN Index = 0; Index < FG_LATCH_POLLS; ++Index) {
    Status = Io->Read(Io->Context, FG_CTRL, &Value);
    if (EFI_ERROR(Status)) return Status;
    if (((Value & FG_LATCHED) != 0) == Set) return EFI_SUCCESS;
  }

  return EFI_TIMEOUT;
}

/* Always attempt to drop FG_SW_CLEAR, even if the clear command or its
 * poll failed. A failed WACS write can still have reached the PMIC. */
static EFI_STATUS ClearLatch(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io)
{
  UINT16 Value;
  EFI_STATUS Status, Reset, ReadBack;

  Status = Io->Write(Io->Context, FG_CTRL, FG_CLEAR);
  if (!EFI_ERROR(Status)) Status = WaitLatch(Io, FALSE);
  Reset = Io->Write(Io->Context, FG_CTRL, 0);
  ReadBack = Io->Read(Io->Context, FG_CTRL, &Value);
  if (!EFI_ERROR(ReadBack) && Value == 0) Core->LatchOwned = FALSE;
  if (EFI_ERROR(Status)) return Status;
  if (EFI_ERROR(Reset)) return Reset;
  if (EFI_ERROR(ReadBack)) return ReadBack;
  return Core->LatchOwned ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static EFI_STATUS ReadCar(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io, INT64 *Value)
{
  UINT16 Ctrl, Low = 0, High = 0;
  UINT32 Raw;
  EFI_STATUS Status, Cleanup;

  Status = Io->Read(Io->Context, FG_CTRL, &Ctrl);
  if (EFI_ERROR(Status)) return Status;
  if (Ctrl != 0) return EFI_NOT_READY;

  Core->LatchOwned = TRUE;
  Status = Io->Write(Io->Context, FG_CTRL, FG_READ);
  if (!EFI_ERROR(Status)) Status = WaitLatch(Io, TRUE);
  if (!EFI_ERROR(Status)) Status = Io->Read(Io->Context, CAR_LOW, &Low);
  if (!EFI_ERROR(Status)) Status = Io->Read(Io->Context, CAR_HIGH, &High);
  Cleanup = ClearLatch(Core, Io);
  if (EFI_ERROR(Status)) return Status;
  if (EFI_ERROR(Cleanup)) return Cleanup;

  /* The comparator uses the full signed register value. The stock
   * displayed CAR conversion discards its low 11 bits. */
  Raw = ((UINT32)High << 16) | Low;
  *Value = (Raw & 0x80000000U) ? (INT64)Raw - 0x100000000LL : (INT64)Raw;
  return EFI_SUCCESS;
}

static INT64 DeltaCounts(UINT32 MahTenth)
{
  /* The stock driver truncates at each division. Effective DT r-fg-value
   * and car-tune-value are scaled by ten to 50 and 1010. */
  UINT64 Counts = ((UINT64)MahTenth * 0x49BAU) / 10U;
  Counts = (Counts * 50U) / 100U;
  return (INT64)((Counts * 1000U) / 1010U);
}

static EFI_STATUS WriteThresholds(const MTK_RTC_IO *Io, UINT16 Mask,
                                  const UINT16 Words[4], VOID (*DelayMillisecond)(VOID))
{
  UINT16 Value;
  EFI_STATUS Status;

  if (!Mask) return EFI_SUCCESS;
  for (UINTN Index = 0; Index < ARRAY_SIZE(mThresholdRegister); ++Index) {
    if (!(Mask & (Index < 2 ? BAT1_LOW : BAT1_HIGH))) continue;
    Status = Io->Write(Io->Context, mThresholdRegister[Index], Words[Index]);
    if (EFI_ERROR(Status)) return Status;
  }

  DelayMillisecond();
  for (UINTN Index = 0; Index < ARRAY_SIZE(mThresholdRegister); ++Index) {
    if (!(Mask & (Index < 2 ? BAT1_LOW : BAT1_HIGH))) continue;
    Status = Io->Read(Io->Context, mThresholdRegister[Index], &Value);
    if (EFI_ERROR(Status)) return Status;
    if (Value != Words[Index]) return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

static EFI_STATUS Capture(MTK_PMIC_BATTERY_TRIP_CORE *Core, UINT16 Pending)
{
  UINT16 Owned = Pending & Core->Armed;

  if (!Owned || Core->Generation) return EFI_SUCCESS;
  if (Core->EventEpoch == MAX_UINT32) return EFI_OUT_OF_RESOURCES;
  Core->Generation = ++Core->EventEpoch;
  Core->Captured = Owned;
  Core->EventNeedsService = TRUE;
  return EFI_SUCCESS;
}

static EFI_STATUS SamplePending(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io,
                                UINT16 Changing)
{
  UINT16 Pending;
  EFI_STATUS Status = Io->Read(Io->Context, BM_RAW_STATUS, &Pending);

  if (EFI_ERROR(Status)) return Status;
  Status = Capture(Core, Pending);
  if (EFI_ERROR(Status)) return Status;
  if (Core->Generation) return EFI_NOT_READY;
  return (Pending & Changing) ? EFI_ACCESS_DENIED : EFI_SUCCESS;
}

/* Leave any already-latched event for Service. Check again after disabling
 * to catch a crossing during the enable RMW. Armed stays valid until then. */
static EFI_STATUS StopForChange(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io,
                                UINT16 Changing, BOOLEAN RequireQuiet)
{
  UINT16 Enable;
  EFI_STATUS Status;

  Changing |= Core->Armed;
  if (!Changing) return EFI_SUCCESS;
  Status = Io->Read(Io->Context, BM_ENABLE, &Enable);
  if (EFI_ERROR(Status)) return Status;
  if (Enable & Changing & ~Core->Armed) return EFI_ACCESS_DENIED;
  Status = SamplePending(Core, Io, RequireQuiet ? Changing : 0);
  if (EFI_ERROR(Status)) return Status;
  Status = SetEnable(Io, Changing, 0);
  if (EFI_ERROR(Status)) return Status;
  Status = SamplePending(Core, Io, RequireQuiet ? Changing : 0);
  if (EFI_ERROR(Status)) return Status;
  Core->Armed = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS RestoreBaseline(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io,
                                  VOID (*DelayMillisecond)(VOID))
{
  EFI_STATUS Status;

  if (Core->Generation) return EFI_NOT_READY;
  Core->RestorePending = TRUE;
  Core->ProgramCurrent = FALSE;
  if (Core->LatchOwned) {
    Status = ClearLatch(Core, Io);
    if (EFI_ERROR(Status)) return Status;
  }
  Status = StopForChange(Core, Io, Core->Touched, FALSE);
  if (EFI_ERROR(Status)) return Status;
  Status = WriteThresholds(Io, Core->Touched, Core->OriginalThreshold, DelayMillisecond);
  if (EFI_ERROR(Status)) return Status;
  Core->Touched = 0;
  Core->RestorePending = FALSE;
  return EFI_SUCCESS;
}

static VOID ForgetLease(MTK_PMIC_BATTERY_TRIP_CORE *Core)
{
  Core->LastReleasedToken = Core->Token;
  Core->Token = 0;
  Core->LastAcknowledged = 0;
  Core->LowMahTenth = 0;
  Core->HighMahTenth = 0;
  Core->Queued = 0;
  Core->ProgramPublished = FALSE;
  Core->ProgramCurrent = FALSE;
}

static EFI_STATUS RequireUnowned(const MTK_RTC_IO *Io)
{
  UINT16 Enable, Pending;
  EFI_STATUS Status = Io->Read(Io->Context, BM_ENABLE, &Enable);

  if (EFI_ERROR(Status)) return Status;
  Status = Io->Read(Io->Context, BM_RAW_STATUS, &Pending);
  if (EFI_ERROR(Status)) return Status;
  return ((Enable | Pending) & BAT1_MASK) ? EFI_ACCESS_DENIED : EFI_SUCCESS;
}

static EFI_STATUS Acquire(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io,
                          const MTK_PMIC_BATTERY_TRIP *Data)
{
  EFI_STATUS Status;

  if (Core->TokenEpoch == MAX_UINT32) return EFI_OUT_OF_RESOURCES;
  Status = RequireUnowned(Io);
  if (EFI_ERROR(Status)) return Status;
  for (UINTN Index = 0; Index < ARRAY_SIZE(mThresholdRegister); ++Index) {
    Status = Io->Read(Io->Context, mThresholdRegister[Index], &Core->OriginalThreshold[Index]);
    if (EFI_ERROR(Status)) return Status;
  }

  Status = RequireUnowned(Io);
  if (EFI_ERROR(Status)) return Status;
  Core->Token = ++Core->TokenEpoch;
  Core->LowMahTenth = Data->Program.LowMahTenth;
  Core->HighMahTenth = Data->Program.HighMahTenth;
  return EFI_SUCCESS;
}

static EFI_STATUS Program(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io,
                          MTK_PMIC_BATTERY_TRIP *Data, VOID (*DelayMillisecond)(VOID))
{
  UINT16 Wanted = 0, Words[4] = {0}, Pending, Crossed = 0;
  INT64 Sample, Low = 0, High = 0;
  EFI_STATUS Status;

  if (Data->Program.Reserved ||
      (!Data->Program.LowMahTenth && !Data->Program.HighMahTenth) ||
      Data->Program.LowMahTenth > MTK_BATTERY_TRIP_MAX_MAH_TENTH ||
      Data->Program.HighMahTenth > MTK_BATTERY_TRIP_MAX_MAH_TENTH)
    return EFI_INVALID_PARAMETER;

  if (Data->Program.Token) {
    if (Data->Program.Token != Core->Token) return EFI_NOT_FOUND;
  } else if (Core->Token) {
    if (Data->Program.LowMahTenth != Core->LowMahTenth ||
        Data->Program.HighMahTenth != Core->HighMahTenth) return EFI_ACCESS_DENIED;
    if (Core->ProgramPublished) {
      if (!Core->ProgramCurrent) return EFI_NOT_READY;
      Data->Program.Token = Core->Token;
      return EFI_SUCCESS;
    }
  } else {
    Status = Acquire(Core, Io, Data);
    if (EFI_ERROR(Status)) return Status;
  }

  if (Core->Generation) return EFI_NOT_READY;
  if (Core->RestorePending) {
    Status = RestoreBaseline(Core, Io, DelayMillisecond);
    if (EFI_ERROR(Status)) return Status;
  }
  if (Data->Program.LowMahTenth) Wanted |= BAT1_LOW;
  if (Data->Program.HighMahTenth) Wanted |= BAT1_HIGH;
  Core->ProgramCurrent = FALSE;
  Status = StopForChange(Core, Io, Wanted, TRUE);
  if (EFI_ERROR(Status)) goto Failed;

  if (Wanted) {
    Status = ReadCar(Core, Io, &Sample);
    if (EFI_ERROR(Status)) goto Failed;
    if (Wanted & BAT1_LOW) {
      Low = Sample - DeltaCounts(Data->Program.LowMahTenth);
      if (Low < (-2147483647LL - 1)) {
        Status = EFI_NOT_READY;
        goto Failed;
      }
      Words[0] = (UINT16)(UINT32)Low;
      Words[1] = (UINT16)((UINT32)Low >> 16);
    }
    if (Wanted & BAT1_HIGH) {
      High = Sample + DeltaCounts(Data->Program.HighMahTenth);
      if (High > 2147483647LL) {
        Status = EFI_NOT_READY;
        goto Failed;
      }
      Words[2] = (UINT16)(UINT32)High;
      Words[3] = (UINT16)((UINT32)High >> 16);
    }

    Core->Touched |= Wanted;
    Status = WriteThresholds(Io, Wanted, Words, DelayMillisecond);
    if (EFI_ERROR(Status)) goto Failed;
    Status = SamplePending(Core, Io, Wanted);
    if (EFI_ERROR(Status)) goto Failed;

    /* A timed-out enable may still have taken effect. Keep those bits
     * attributable to this lease for rollback and only then for W1C. */
    Core->Armed = Wanted;
    Status = SetEnable(Io, Wanted, Wanted);
    if (EFI_ERROR(Status)) goto Failed;

    Status = ReadCar(Core, Io, &Sample);
    if (EFI_ERROR(Status)) goto Failed;
    if ((Wanted & BAT1_LOW) && Sample <= Low) Crossed |= BAT1_LOW;
    if ((Wanted & BAT1_HIGH) && Sample >= High) Crossed |= BAT1_HIGH;
    if (Crossed) {
      Status = Io->Read(Io->Context, BM_RAW_STATUS, &Pending);
      if (EFI_ERROR(Status)) goto Failed;
      if ((Pending & Crossed) != Crossed) {
        /* A crossing during setup without a visible interrupt is not a
         * usable arm. The caller can sample capacity and reevaluate it. */
        Status = EFI_NOT_READY;
        goto Failed;
      }
    }
  }

  Core->LowMahTenth = Data->Program.LowMahTenth;
  Core->HighMahTenth = Data->Program.HighMahTenth;
  Core->ProgramPublished = TRUE;
  Core->ProgramCurrent = TRUE;
  Data->Program.Token = Core->Token;
  return EFI_SUCCESS;

Failed:
  Core->RestorePending = TRUE;
  if (!EFI_ERROR(RestoreBaseline(Core, Io, DelayMillisecond)) && !Core->ProgramPublished)
    ForgetLease(Core);
  return Status;
}

static EFI_STATUS Service(MTK_PMIC_BATTERY_TRIP_CORE *Core, const MTK_RTC_IO *Io)
{
  UINT16 Pending, Outstanding, Retire;
  EFI_STATUS Status;

  Outstanding = Core->Armed & (UINT16)~Core->Captured;
  if (Outstanding) {
    Status = Io->Read(Io->Context, BM_RAW_STATUS, &Pending);
    if (EFI_ERROR(Status)) return Status;
    if (!Core->Generation) {
      Status = Capture(Core, Pending);
      if (EFI_ERROR(Status)) return Status;
    } else {
      /* Keep the published causes stable through acknowledgement. Latch
       * later trips before W1C, since a failed write may have cleared them. */
      Core->Queued |= Pending & Outstanding;
    }
  }
  Retire = Core->Queued & Core->Armed;
  if (Core->EventNeedsService) Retire |= Core->Captured;
  if (!Retire) return EFI_SUCCESS;

  Status = SetEnable(Io, Retire, 0);
  if (EFI_ERROR(Status)) return Status;
  /* Send the saved mask literally even on retry, with those comparators
   * confirmed off. A masked status read cannot verify this write. */
  Status = Io->Write(Io->Context, BM_STATUS, Retire);
  if (EFI_ERROR(Status)) return Status;
  Status = Io->Read(Io->Context, BM_RAW_STATUS, &Pending);
  if (EFI_ERROR(Status)) return Status;
  if (Pending & Retire) return EFI_NOT_READY;

  Core->Armed &= (UINT16)~Retire;
  Core->EventNeedsService = FALSE;
  return EFI_SUCCESS;
}

EFI_STATUS
MtkPmicBatteryTripControl (
  MTK_PMIC_BATTERY_TRIP_CORE *Core,
  const MTK_RTC_IO          *Io,
  UINT32                    Command,
  MTK_PMIC_BATTERY_TRIP     *Data,
  VOID                      (*DelayMillisecond)(VOID)
  )
{
  UINT32 Token, Generation;
  UINT16 Summary;
  EFI_STATUS Status;

  if (!Core || !Io || !Io->Read || !Data) return EFI_INVALID_PARAMETER;
  if (Command == MtkPmicBatteryTripProgram) {
    if (!Io->Write || !DelayMillisecond) return EFI_INVALID_PARAMETER;
    return Program(Core, Io, Data, DelayMillisecond);
  }

  Token = Data->Event.Token;
  Generation = Data->Event.Generation;
  if (Command == MtkPmicBatteryTripRead) {
    if (Token && Token != Core->Token) return EFI_NOT_FOUND;
  } else if (Command == MtkPmicBatteryTripRelease) {
    if (!Token || !Io->Write || !DelayMillisecond) return EFI_INVALID_PARAMETER;
    if (Token == Core->Token) {
      Status = RestoreBaseline(Core, Io, DelayMillisecond);
      if (EFI_ERROR(Status)) return Status;
    } else if (Core->Token || Token != Core->LastReleasedToken) {
      return EFI_NOT_FOUND;
    }
  } else if (Command == MtkPmicBatteryTripService) {
    if (!Io->Write) return EFI_INVALID_PARAMETER;
    if (Token && Token != Core->Token) return EFI_NOT_FOUND;
    Status = Service(Core, Io);
    if (EFI_ERROR(Status)) return Status;
  } else if (Command == MtkPmicBatteryTripAcknowledge) {
    if (!Token || !Generation) return EFI_INVALID_PARAMETER;
    if (Token != Core->Token) return EFI_NOT_FOUND;
    if (Generation != Core->Generation && Generation != Core->LastAcknowledged)
      return EFI_NOT_FOUND;
    if (Generation == Core->Generation) {
      if (Core->EventNeedsService) return EFI_NOT_READY;
      if (Core->Queued && Core->EventEpoch == MAX_UINT32) return EFI_OUT_OF_RESOURCES;
    }
  } else {
    return EFI_INVALID_PARAMETER;
  }

  Status = ReadSummary(Io, &Summary);
  if (EFI_ERROR(Status)) return Status;
  if (Command == MtkPmicBatteryTripRelease && Core->Token) {
    ForgetLease(Core);
  } else if (Command == MtkPmicBatteryTripAcknowledge && Generation == Core->Generation) {
    Core->LastAcknowledged = Generation;
    Core->Captured = Core->Queued;
    Core->Queued = 0;
    Core->Generation = Core->Captured ? ++Core->EventEpoch : 0;
    Core->EventNeedsService = (Core->Captured & Core->Armed) != 0;
  }
  ReturnEvent(Core, Data, Summary);
  return EFI_SUCCESS;
}
