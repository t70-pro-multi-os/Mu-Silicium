// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_RTC_ALARM_H
#define MTK_RTC_ALARM_H

#include <Library/MtkRtcCalendar.h>

// MT6366 uses the MT6358 alarm and power-on date layout.
#define MTK_RTC_IRQ_STATUS        0x58AU
#define MTK_RTC_IRQ_ENABLE        0x58CU
#define MTK_RTC_ALARM_MASK        0x590U
#define MTK_RTC_ALARM_SECONDS     0x5A0U
#define MTK_RTC_POWERON_FLAGS     0x5B4U
#define MTK_RTC_POWERON_YEAR_MONTH 0x5B6U
#define MTK_RTC_POWERON_SECONDS   0x5B8U
#define MTK_RTC_POWERON_DAY_TIME  0x5BAU
#define MTK_RTC_SCK_IRQ_ENABLE    0x52EU
#define MTK_RTC_SCK_IRQ_STATUS    0x53AU

#define MTK_RTC_ALARM_STATUS      BIT0
#define MTK_RTC_ALARM_ENABLE      BIT0
#define MTK_RTC_ALARM_ONESHOT     (BIT0 | BIT2)
#define MTK_RTC_ALARM_IGNORE_DOW  BIT4
#define MTK_RTC_POWERON_VALID     BIT7
#define MTK_RTC_POWERON_PENDING   BIT4
#define MTK_RTC_POWERON_DATE_MASK 0x7F0FU
#define MTK_RTC_SCK_ALARM         BIT0
// RTC_BBPU_KEY | RTC_BBPU_CLR | RTC_BBPU_PWREN
#define MTK_RTC_BBPU_ALARM_CLEAR  0x4303U

typedef struct {
  EFI_TIME Time;
  BOOLEAN Enabled;
  BOOLEAN Pending;
} MTK_RTC_WAKE_ALARM;

static const UINT16 mMtkRtcAlarmMasks[MTK_RTC_FIELDS] = {
  0x003F, 0x003F, 0x001F, 0x001F, 0, 0x000F, 0x007F
};

static inline EFI_STATUS MtkRtcReadComparator(const MTK_RTC_IO *Io,EFI_TIME *Time) {
  UINT16 Fields[MTK_RTC_FIELDS];
  EFI_STATUS Status;

  for (UINTN Index=0;Index<MTK_RTC_FIELDS;Index++) {
    Status=Io->Read(Io->Context,MTK_RTC_ALARM_SECONDS+2*Index,&Fields[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  return MtkRtcDecodeCalendar(Fields,Time);
}

static inline EFI_STATUS MtkRtcReadWakeState(const MTK_RTC_IO *Io,BOOLEAN *Enabled,BOOLEAN *Pending) {
  UINT16 Enable, PowerOn, Sck;
  EFI_STATUS Status;

  Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&Enable);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&PowerOn);
  if (EFI_ERROR(Status)) return Status;
  // The parent latch and power-on marker survive a query. RTC_IRQ_STATUS
  // clears on read and is reserved for acknowledging a disabled comparator.
  Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_STATUS,&Sck);
  if (EFI_ERROR(Status)) return Status;
  *Enabled=(Enable&MTK_RTC_ALARM_ENABLE)!=0;
  *Pending=(PowerOn&MTK_RTC_POWERON_PENDING)!=0 ||
           (!(Enable&~MTK_RTC_ALARM_ONESHOT) && (Sck&MTK_RTC_SCK_ALARM));
  return EFI_SUCCESS;
}

static inline EFI_STATUS MtkRtcReadWakeAlarm(const MTK_RTC_IO *Io,MTK_RTC_WAKE_ALARM *Alarm) {
  MTK_RTC_WAKE_ALARM Snapshot={0};
  EFI_STATUS Status=MtkRtcReadWakeState(Io,&Snapshot.Enabled,&Snapshot.Pending);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcReadComparator(Io,&Snapshot.Time);
  if (EFI_ERROR(Status)) return Status;
  *Alarm=Snapshot;
  return EFI_SUCCESS;
}

static inline EFI_STATUS MtkRtcDisableComparator(const MTK_RTC_IO *Io,
  UINT16 IrqEnable,UINT16 Flags,UINT16 PowerOn,BOOLEAN *WriteFault) {
  EFI_STATUS Status;
  UINT16 Verify;

  if ((IrqEnable&MTK_RTC_ALARM_ONESHOT) || (Flags&MTK_RTC_POWERON_VALID) ||
      (PowerOn&MTK_RTC_POWERON_PENDING)) {
    *WriteFault=TRUE;
    Status=Io->Write(Io->Context,MTK_RTC_IRQ_ENABLE,IrqEnable&~MTK_RTC_ALARM_ONESHOT);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Write(Io->Context,MTK_RTC_POWERON_FLAGS,Flags&~MTK_RTC_POWERON_VALID);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Write(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,PowerOn&~MTK_RTC_POWERON_PENDING);
    if (EFI_ERROR(Status)) return Status;
    Status=MtkRtcCommit(Io,WriteFault);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&Verify);
    if (EFI_ERROR(Status)) return Status;
    if (Verify&MTK_RTC_ALARM_ONESHOT) return EFI_DEVICE_ERROR;
    Status=Io->Read(Io->Context,MTK_RTC_POWERON_FLAGS,&Verify);
    if (EFI_ERROR(Status)) return Status;
    if (Verify&MTK_RTC_POWERON_VALID) return EFI_DEVICE_ERROR;
    Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&Verify);
    if (EFI_ERROR(Status)) return Status;
    if (Verify&MTK_RTC_POWERON_PENDING) return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

static inline EFI_STATUS MtkRtcAckSck(const MTK_RTC_IO *Io) {
  // The SCK status is W1C. A write of only the RTC bit keeps any peers.
  UINT16 Verify;
  EFI_STATUS Status=Io->Write(Io->Context,MTK_RTC_SCK_IRQ_STATUS,MTK_RTC_SCK_ALARM);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_STATUS,&Verify);
  if (EFI_ERROR(Status)) return Status;
  return (Verify&MTK_RTC_SCK_ALARM)?EFI_DEVICE_ERROR:EFI_SUCCESS;
}

// An alarm that fired also latches in BBPU. Stock clears it there after each
// alarm interrupt when the RTC node has skip-lpsd-solution, as on the T70
// (rtc-mt6397.c mtk_rtc_reset_bbpu_alarm_status, mt6358 RTC_BBPU_CLR).
static inline EFI_STATUS MtkRtcClearAlarmLatch(const MTK_RTC_IO *Io,BOOLEAN *WriteFault) {
  EFI_STATUS Status=Io->Write(Io->Context,MTK_RTC_BBPU,MTK_RTC_BBPU_ALARM_CLEAR);
  return EFI_ERROR(Status)?Status:MtkRtcCommit(Io,WriteFault);
}

// Only the alarm bits of RTC_IRQ_EN are ours. As in stock mtk_rtc_set_alarm,
// LP or TC enables that LK or another OS left on stay as they are.
static inline EFI_STATUS MtkRtcDisarmWakeAlarm(const MTK_RTC_IO *Io,
  UINT16 IrqEnable,UINT16 Flags,UINT16 PowerOn,BOOLEAN *WriteFault) {
  EFI_STATUS Status;
  UINT16 Before, After;

  Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_STATUS,&Before);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcDisableComparator(Io,IrqEnable,Flags,PowerOn,WriteFault);
  if (EFI_ERROR(Status)) return Status;

  Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_STATUS,&After);
  if (EFI_ERROR(Status) || !((Before|After)&MTK_RTC_SCK_ALARM)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_IRQ_STATUS,&After);
  if (EFI_ERROR(Status)) return Status;
  if (After&MTK_RTC_ALARM_STATUS) {
    Status=MtkRtcClearAlarmLatch(Io,WriteFault);
    if (EFI_ERROR(Status)) return Status;
  }
  return MtkRtcAckSck(Io);
}

static inline INT64 MtkRtcCalendarSeconds(const EFI_TIME *Time) {
  return MtkRtcDaysFromCivil(Time->Year,Time->Month,Time->Day)*86400 +
         (INT64)Time->Hour*3600 + Time->Minute*60 + Time->Second;
}

static inline EFI_STATUS MtkRtcVerifyAlarmDate(const MTK_RTC_IO *Io,INT64 Deadline,
  BOOLEAN PowerOnWake,UINT16 DateBits,UINT16 DayTime,UINT16 Seconds) {
  EFI_TIME Comparator={0};
  UINT16 Value;
  EFI_STATUS Status=MtkRtcReadComparator(Io,&Comparator);
  if (EFI_ERROR(Status)) return Status;
  if (MtkRtcCalendarSeconds(&Comparator)!=Deadline) return EFI_DEVICE_ERROR;
  Status=Io->Read(Io->Context,MTK_RTC_ALARM_MASK,&Value);
  if (EFI_ERROR(Status)) return Status;
  if (Value!=MTK_RTC_ALARM_IGNORE_DOW) return EFI_DEVICE_ERROR;
  if (!PowerOnWake) return EFI_SUCCESS;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&Value);
  if (EFI_ERROR(Status)) return Status;
  if ((Value&MTK_RTC_POWERON_DATE_MASK)!=DateBits) return EFI_DEVICE_ERROR;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_DAY_TIME,&Value);
  if (EFI_ERROR(Status)) return Status;
  if (Value!=DayTime) return EFI_DEVICE_ERROR;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_SECONDS,&Value);
  if (EFI_ERROR(Status)) return Status;
  return ((Value&0x3F)==Seconds)?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

// The runtime ACPI timer uses the comparator without the LK power-on date.
static inline EFI_STATUS MtkRtcProgramWakeAlarm(const MTK_RTC_IO *Io,BOOLEAN Enable,
  BOOLEAN PowerOnWake,const EFI_TIME *Time,BOOLEAN *WriteFault) {
  EFI_TIME Current={0};
  UINT16 Date[MTK_RTC_FIELDS], Old[MTK_RTC_FIELDS],IrqEnable,Flags,PowerOn;
  UINT16 Seconds=0,DayTime=0,DateBits=0;
  EFI_STATUS Status;
  INT64 Deadline=0;

  if (Enable) {
    Status=MtkRtcEncodeCalendar(Time,Date);
    if (EFI_ERROR(Status)) return Status;
    Deadline=MtkRtcCalendarSeconds(Time);
    Status=MtkRtcReadCalendar(Io,&Current);
    if (EFI_ERROR(Status)) return Status;
    if (Deadline<=MtkRtcCalendarSeconds(&Current)) return EFI_INVALID_PARAMETER;
  }
  Status=MtkRtcWriteReady(Io);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&IrqEnable);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_FLAGS,&Flags);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&PowerOn);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcDisarmWakeAlarm(Io,IrqEnable,Flags,PowerOn,WriteFault);
  if (EFI_ERROR(Status) || !Enable) return Status;

  // Prepare both the hardware comparator and the date LK reads during
  // power-on. Finish reads before staging any shadow writes.
  for (UINTN Index=0;Index<MTK_RTC_FIELDS;Index++) {
    Status=Io->Read(Io->Context,MTK_RTC_ALARM_SECONDS+2*Index,&Old[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  if (PowerOnWake) {
    Status=Io->Read(Io->Context,MTK_RTC_POWERON_SECONDS,&Seconds);
    if (EFI_ERROR(Status)) return Status;
  }
  Status=MtkRtcWriteReady(Io);
  if (EFI_ERROR(Status)) return Status;

  *WriteFault=TRUE;
  for (UINTN Index=0;Index<MTK_RTC_FIELDS;Index++) {
    UINT16 Mask=mMtkRtcAlarmMasks[Index];
    if (!Mask) continue; // Day of week is masked out of the alarm match.
    Status=Io->Write(Io->Context,MTK_RTC_ALARM_SECONDS+2*Index,(Old[Index]&~Mask)|(Date[Index]&Mask));
    if (EFI_ERROR(Status)) return Status;
  }
  Status=Io->Write(Io->Context,MTK_RTC_ALARM_MASK,MTK_RTC_ALARM_IGNORE_DOW);
  if (EFI_ERROR(Status)) return Status;
  if (PowerOnWake) {
    Status=Io->Write(Io->Context,MTK_RTC_POWERON_SECONDS,(Seconds&~0x3FU)|Date[0]);
    if (EFI_ERROR(Status)) return Status;
    DayTime=Date[1]|(Date[2]<<6)|(Date[3]<<11);
    DateBits=(Date[6]<<8)|Date[5];
    Status=Io->Write(Io->Context,MTK_RTC_POWERON_DAY_TIME,DayTime);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Write(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,
                     (PowerOn&~(MTK_RTC_POWERON_DATE_MASK|MTK_RTC_POWERON_PENDING))|DateBits);
    if (EFI_ERROR(Status)) return Status;
  }
  Status=MtkRtcCommit(Io,WriteFault);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcVerifyAlarmDate(Io,Deadline,PowerOnWake,DateBits,DayTime,Date[0]);
  if (EFI_ERROR(Status)) return Status;

  // Arm only after both copies of the date are verified. A failed date
  // write therefore leaves the hardware comparator disabled.
  Status=MtkRtcReadCalendar(Io,&Current);
  if (EFI_ERROR(Status)) return Status;
  if (Deadline<=MtkRtcCalendarSeconds(&Current)) return EFI_INVALID_PARAMETER;
  Status=MtkRtcWriteReady(Io);
  if (EFI_ERROR(Status)) return Status;

  *WriteFault=TRUE;
  if (PowerOnWake) {
    Status=Io->Write(Io->Context,MTK_RTC_POWERON_FLAGS,Flags|MTK_RTC_POWERON_VALID);
    if (EFI_ERROR(Status)) return Status;
  }
  Status=Io->Write(Io->Context,MTK_RTC_IRQ_ENABLE,IrqEnable|MTK_RTC_ALARM_ONESHOT);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcCommit(Io,WriteFault);
  if (EFI_ERROR(Status)) return Status;

  Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&IrqEnable);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_FLAGS,&Flags);
  if (EFI_ERROR(Status)) return Status;
  BOOLEAN PowerOnModeMatches=((Flags&MTK_RTC_POWERON_VALID)!=0)==(PowerOnWake!=FALSE);
  if ((IrqEnable&MTK_RTC_ALARM_ONESHOT)==MTK_RTC_ALARM_ONESHOT &&
      PowerOnModeMatches) return EFI_SUCCESS;

  Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&PowerOn);
  if (EFI_ERROR(Status)) return Status;
  if (PowerOnModeMatches) {
    UINT16 Pending;
    Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_STATUS,&Pending);
    if (EFI_ERROR(Status)) return Status;
    // The one-shot can expire while the hardware state is being read back.
    if ((Pending&MTK_RTC_SCK_ALARM) ||
        (PowerOnWake && (PowerOn&MTK_RTC_POWERON_PENDING))) return EFI_SUCCESS;
  }
  Status=MtkRtcDisarmWakeAlarm(Io,IrqEnable,Flags,PowerOn,WriteFault);
  return EFI_ERROR(Status)?Status:EFI_DEVICE_ERROR;
}

static inline EFI_STATUS MtkRtcSetWakeAlarm(const MTK_RTC_IO *Io,BOOLEAN Enable,
  const EFI_TIME *Time,BOOLEAN *WriteFault) {
  return MtkRtcProgramWakeAlarm(Io,Enable,TRUE,Time,WriteFault);
}

// RTC registers a write stages besides the calendar. The read-to-clear IRQ
// status is not among them.
static const UINT16 mMtkRtcStagedRegisters[]={
  MTK_RTC_IRQ_ENABLE, MTK_RTC_ALARM_MASK, MTK_RTC_POWERON_FLAGS,
  MTK_RTC_POWERON_YEAR_MONTH, MTK_RTC_POWERON_SECONDS, MTK_RTC_POWERON_DAY_TIME
};

// A failed RTC write can leave values in the RTC write buffer that the next
// write trigger would apply. While *WriteFault is set, stage the live
// calendar, alarm and wake registers over them and commit that once, so the
// caller's own write that follows applies only its own values. Stock
// rtc-mt6397 has no guard at all. The calendar is copied from a
// second-stable read; a tick between that read and the trigger sets the
// clock back by at most one second, once per failed write. Reads never need
// this repair. Boot and runtime share it.
static inline EFI_STATUS MtkRtcRestage(const MTK_RTC_IO *Io,BOOLEAN *WriteFault) {
  UINT16 Calendar[MTK_RTC_FIELDS],Alarm[MTK_RTC_FIELDS],Second;
  UINT16 Staged[sizeof(mMtkRtcStagedRegisters)/sizeof(mMtkRtcStagedRegisters[0])];
  UINTN Index,Attempt;
  EFI_STATUS Status;

  if (!*WriteFault) return EFI_SUCCESS;
  Status=MtkRtcWriteReady(Io);
  if (EFI_ERROR(Status)) return Status;
  for (Attempt=0;Attempt<3;Attempt++) {
    for (Index=0;Index<MTK_RTC_FIELDS;Index++) {
      Status=Io->Read(Io->Context,(UINT16)(MTK_RTC_SECONDS+2*Index),&Calendar[Index]);
      if (EFI_ERROR(Status)) return Status;
    }
    Status=Io->Read(Io->Context,MTK_RTC_SECONDS,&Second);
    if (EFI_ERROR(Status)) return Status;
    if (Second==Calendar[0]) break;
  }
  if (Attempt==3) return EFI_NOT_READY;
  for (Index=0;Index<MTK_RTC_FIELDS;Index++) {
    Status=Io->Read(Io->Context,(UINT16)(MTK_RTC_ALARM_SECONDS+2*Index),&Alarm[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  for (Index=0;Index<sizeof(Staged)/sizeof(Staged[0]);Index++) {
    Status=Io->Read(Io->Context,mMtkRtcStagedRegisters[Index],&Staged[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  for (Index=0;Index<MTK_RTC_FIELDS;Index++) {
    Status=Io->Write(Io->Context,(UINT16)(MTK_RTC_ALARM_SECONDS+2*Index),Alarm[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  for (Index=0;Index<sizeof(Staged)/sizeof(Staged[0]);Index++) {
    Status=Io->Write(Io->Context,mMtkRtcStagedRegisters[Index],Staged[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  for (Index=0;Index<MTK_RTC_FIELDS;Index++) {
    Status=Io->Write(Io->Context,(UINT16)(MTK_RTC_SECONDS+2*Index),Calendar[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  return MtkRtcCommit(Io,WriteFault);
}

#endif
