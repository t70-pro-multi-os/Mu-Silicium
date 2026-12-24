// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_RTC_CALENDAR_H
#define MTK_RTC_CALENDAR_H

#include <Library/BaseMemoryLib.h>
#include <Library/TimerLib.h>

#define MTK_RTC_BBPU       0x588U
#define MTK_RTC_SECONDS    0x592U
#define MTK_RTC_TRIGGER    0x5C2U
#define MTK_RTC_BUSY       0x40U
#define MTK_RTC_FIELDS     7U

typedef struct {
  VOID       *Context;
  EFI_STATUS (*Read)(VOID *, UINT16, UINT16 *);
  EFI_STATUS (*Write)(VOID *, UINT16, UINT16);
  // Interval between BBPU.CBUSY polls after a write trigger. Zero keeps the
  // boot-time 1 ms. Runtime callers hold the PMIC lock shared with Windows
  // PRM clients while polling and use the stock rtc-mt6397 10 us interval.
  UINT32     PollUs;
  // MtkRtcPoll and MtkRtcDelay of a caller that waits across calls. NULL
  // waits in place.
  EFI_STATUS (*Poll)(VOID *, UINT16 Address, UINT16 Mask, UINT16 Wanted, UINT32 Polls, UINT32 IntervalUs);
  EFI_STATUS (*Delay)(VOID *, UINT32 Us);
} MTK_RTC_IO;

#define MTK_RTC_STOCK_POLL_US    10U
#define MTK_RTC_COMMIT_TIMEOUT_US 1000000U

static const UINT8 mMtkRtcMonthDays[] = {31,28,31,30,31,30,31,31,30,31,30,31};

static inline BOOLEAN MtkRtcLeapYear(UINT16 Year) {
  return Year%4==0 && (Year%100!=0 || Year%400==0);
}

static inline UINT8 MtkRtcDaysInMonth(UINT16 Year,UINT8 Month) {
  return mMtkRtcMonthDays[Month-1] + (Month==2 && MtkRtcLeapYear(Year));
}

static inline EFI_STATUS MtkRtcDecodeCalendar(const UINT16 Values[MTK_RTC_FIELDS],EFI_TIME *Time) {
  EFI_TIME T;

  ZeroMem(&T,sizeof(T));
  T.Second=Values[0]&63; T.Minute=Values[1]&63;
  T.Hour=Values[2]&31; T.Day=Values[3]&31;
  T.Month=Values[5]&15; T.Year=1968+(Values[6]&127);
  if (T.Second>59 || T.Minute>59 || T.Hour>23 || !T.Month ||
      T.Month>12 || !T.Day || T.Day>MtkRtcDaysInMonth(T.Year,T.Month)) return EFI_DEVICE_ERROR;
  // RealTimeClockRuntimeDxe keeps timezone and daylight in its own variable.
  T.TimeZone=Time->TimeZone; T.Daylight=Time->Daylight; *Time=T;
  return EFI_SUCCESS;
}

// MT6366 uses the MT6358 calendar layout in rtc-mt6397.
static inline EFI_STATUS MtkRtcReadCalendar(const MTK_RTC_IO *Io,EFI_TIME *Time) {
  EFI_STATUS Status;
  UINT16 Values[MTK_RTC_FIELDS],Seconds;
  UINTN Attempt,Index;

  for (Attempt=0;Attempt<3;Attempt++) {
    for (Index=0;Index<MTK_RTC_FIELDS;Index++) {
      Status=Io->Read(Io->Context,(UINT16)(MTK_RTC_SECONDS+2*Index),&Values[Index]);
      if (EFI_ERROR(Status)) return Status;
    }
    Status=Io->Read(Io->Context,MTK_RTC_SECONDS,&Seconds);
    if (EFI_ERROR(Status)) return Status;
    if ((Seconds&63)==(Values[0]&63)) break;
  }
  if (Attempt==3) return EFI_NOT_READY;
  return MtkRtcDecodeCalendar(Values,Time);
}

static inline EFI_STATUS MtkRtcEncodeCalendar(const EFI_TIME *Time,UINT16 Values[MTK_RTC_FIELDS]) {
  UINT32 PriorYears,Ordinal;
  UINTN Index;
  if (!Time || Time->Year<1968 || Time->Year>2095 || !Time->Month || Time->Month>12 ||
      !Time->Day || Time->Day>MtkRtcDaysInMonth(Time->Year,Time->Month) ||
      Time->Hour>23 || Time->Minute>59 || Time->Second>59 ||
      Time->Nanosecond>999999999 || (Time->Daylight&~3U) ||
      (Time->TimeZone!=EFI_UNSPECIFIED_TIMEZONE && (Time->TimeZone<-1440 || Time->TimeZone>1440))) {
    return EFI_INVALID_PARAMETER;
  }
  Values[0]=Time->Second; Values[1]=Time->Minute; Values[2]=Time->Hour; Values[3]=Time->Day;
  // 0001-01-01 was Monday. Stock uses tm_wday + 1 (Sunday=1).
  PriorYears=Time->Year-1;
  Ordinal=365*PriorYears+PriorYears/4-PriorYears/100+PriorYears/400+Time->Day;
  for (Index=1;Index<Time->Month;Index++) Ordinal+=MtkRtcDaysInMonth(Time->Year,(UINT8)Index);
  Values[4]=(UINT16)(Ordinal%7+1); Values[5]=Time->Month; Values[6]=(UINT16)(Time->Year-1968);
  return EFI_SUCCESS;
}

static inline EFI_STATUS MtkRtcWriteReady(const MTK_RTC_IO *Io) {
  UINT16 Busy;
  EFI_STATUS Status=Io->Read(Io->Context,MTK_RTC_BBPU,&Busy);
  if (EFI_ERROR(Status)) return Status;
  return (Busy&MTK_RTC_BUSY)?EFI_NOT_READY:EFI_SUCCESS;
}

// Read until the Mask bits equal Wanted, at most Polls times. With an interval
// between the reads, the time they span is the limit too.
static inline EFI_STATUS MtkRtcPoll(const MTK_RTC_IO *Io,UINT16 Address,UINT16 Mask,UINT16 Wanted,
  UINT32 Polls,UINT32 IntervalUs) {
  UINT64 Start,Now,Low,High;
  UINT16 Value;
  EFI_STATUS Status;

  if (Io->Poll) return Io->Poll(Io->Context,Address,Mask,Wanted,Polls,IntervalUs);
  (VOID)GetPerformanceCounterProperties(&Low,&High);
  Start=GetPerformanceCounter();
  for (UINT32 Index=1;;Index++) {
    Status=Io->Read(Io->Context,Address,&Value);
    if (EFI_ERROR(Status)) return Status;
    if ((Value&Mask)==Wanted) return EFI_SUCCESS;
    if (Index==Polls) return EFI_TIMEOUT;
    if (!IntervalUs) continue;
    Now=GetPerformanceCounter();
    if (GetTimeInNanoSecond(High>Low?Now-Start:Start-Now)>=(UINT64)(Polls-1U)*IntervalUs*1000U) return EFI_TIMEOUT;
    MicroSecondDelay(IntervalUs);
  }
}

static inline EFI_STATUS MtkRtcDelay(const MTK_RTC_IO *Io,UINT32 Us) {
  if (Io->Delay) return Io->Delay(Io->Context,Us);
  MicroSecondDelay(Us);
  return EFI_SUCCESS;
}

static inline EFI_STATUS MtkRtcCommit(const MTK_RTC_IO *Io,BOOLEAN *WriteFault) {
  UINT32 PollUs=Io->PollUs?Io->PollUs:1000U;
  // Stock mtk_rtc_write_trigger: poll CBUSY every 10 us for up to one second.
  EFI_STATUS Status=Io->Write(Io->Context,MTK_RTC_TRIGGER,1);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcPoll(Io,MTK_RTC_BBPU,MTK_RTC_BUSY,0,MTK_RTC_COMMIT_TIMEOUT_US/PollUs+1U,PollUs);
  if (!EFI_ERROR(Status)) *WriteFault=FALSE;
  return Status;
}

static inline EFI_STATUS MtkRtcWriteCalendar(const MTK_RTC_IO *Io,
  const UINT16 Values[MTK_RTC_FIELDS],BOOLEAN *WriteFault) {
  EFI_STATUS Status=MtkRtcWriteReady(Io);
  if (EFI_ERROR(Status)) return Status;
  // A later commit could apply shadow writes from a failed transaction.
  *WriteFault=TRUE;
  for (UINTN Index=0;Index<MTK_RTC_FIELDS;Index++) {
    Status=Io->Write(Io->Context,(UINT16)(MTK_RTC_SECONDS+2*Index),Values[Index]);
    if (EFI_ERROR(Status)) return Status;
  }
  return MtkRtcCommit(Io,WriteFault);
}

// Shift a validated civil time across day and year boundaries.
STATIC inline INT64 MtkRtcDaysFromCivil(INT64 Year,INT64 Month,INT64 Day) {
  INT64 Era,YearOfEra,DayOfYear,DayOfEra;
  Year-=Month<=2;
  Era=(Year>=0?Year:Year-399)/400;
  YearOfEra=Year-Era*400;
  DayOfYear=(153*(Month>2?Month-3:Month+9)+2)/5+Day-1;
  DayOfEra=YearOfEra*365+YearOfEra/4-YearOfEra/100+DayOfYear;
  return Era*146097+DayOfEra-719468;
}

STATIC inline VOID MtkRtcShiftMinutes(EFI_TIME *Time,INT32 Minutes) {
  INT64 Total,Days,Era,DayOfEra,YearOfEra,DayOfYear,MonthPart,Year;
  Total=MtkRtcDaysFromCivil(Time->Year,Time->Month,Time->Day)*1440+
        (INT64)Time->Hour*60+Time->Minute+Minutes;
  Days=(Total>=0?Total:Total-1439)/1440;
  Total-=Days*1440;
  Time->Hour=(UINT8)(Total/60); Time->Minute=(UINT8)(Total%60);
  Days+=719468;
  Era=(Days>=0?Days:Days-146096)/146097;
  DayOfEra=Days-Era*146097;
  YearOfEra=(DayOfEra-DayOfEra/1460+DayOfEra/36524-DayOfEra/146096)/365;
  Year=YearOfEra+Era*400;
  DayOfYear=DayOfEra-(365*YearOfEra+YearOfEra/4-YearOfEra/100);
  MonthPart=(5*DayOfYear+2)/153;
  Time->Day=(UINT8)(DayOfYear-(153*MonthPart+2)/5+1);
  Time->Month=(UINT8)(MonthPart<10?MonthPart+3:MonthPart-9);
  Time->Year=(UINT16)(Year+(Time->Month<=2));
}

STATIC inline EFI_STATUS MtkRtcAddSeconds(
  const EFI_TIME *Current, UINT32 Seconds, EFI_TIME *Deadline
  ) {
  UINT32 SecondOfMinute=Current->Second+Seconds%60U;
  *Deadline=*Current;
  MtkRtcShiftMinutes(Deadline,(INT32)(Seconds/60U+SecondOfMinute/60U));
  Deadline->Second=(UINT8)(SecondOfMinute%60U);
  return (Deadline->Year>=1968 && Deadline->Year<=2095)?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

#endif
