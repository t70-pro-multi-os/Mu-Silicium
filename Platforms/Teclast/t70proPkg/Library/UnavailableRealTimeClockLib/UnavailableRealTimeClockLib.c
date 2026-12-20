// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Guid/RtPropertiesTable.h>
#include <PiDxe.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MtkRtcCalendar.h>
#include <Protocol/MtkPmicRtcRuntime.h>
#include <Library/RealTimeClockLib.h>
#include "StockRtcRead.h"

// Advertise time services once the shared PWRAP runtime owner is available.
static EFI_RT_PROPERTIES_TABLE mProperties;
static EFI_RUNTIME_SERVICES *mRtcRuntimeServices;
static MTK_PMIC_RTC_ACCESS mRtcRuntimeAccess;
static MTK_PMIC_RTC_WAKE_ACCESS mRtcRuntimeWakeAccess;
static EFI_EVENT mRtcVirtualEvent;
static UINTN mRtcRuntimeBase;
static UINT32 mRtcAllowed;
#define RTC_PW_BASE 0x10026000U
#define RTC_PW_SIZE 0x1000U
#define CALENDAR_SERVICES (EFI_RT_SUPPORTED_GET_TIME | EFI_RT_SUPPORTED_SET_TIME)
#define WAKE_SERVICES (EFI_RT_SUPPORTED_GET_WAKEUP_TIME | EFI_RT_SUPPORTED_SET_WAKEUP_TIME)
#define TIME_SERVICES (CALENDAR_SERVICES | WAKE_SERVICES)
#define ALL_SERVICES (TIME_SERVICES | EFI_RT_SUPPORTED_GET_VARIABLE | \
  EFI_RT_SUPPORTED_GET_NEXT_VARIABLE_NAME | EFI_RT_SUPPORTED_SET_VARIABLE | \
  EFI_RT_SUPPORTED_SET_VIRTUAL_ADDRESS_MAP | EFI_RT_SUPPORTED_CONVERT_POINTER | \
  EFI_RT_SUPPORTED_GET_NEXT_HIGH_MONOTONIC_COUNT | EFI_RT_SUPPORTED_RESET_SYSTEM | \
  EFI_RT_SUPPORTED_UPDATE_CAPSULE | EFI_RT_SUPPORTED_QUERY_CAPSULE_CAPABILITIES | \
  EFI_RT_SUPPORTED_QUERY_VARIABLE_INFO)

static MTK_PMIC_RTC_RUNTIME_PROTOCOL *StockRtcQualifyRuntime(VOID *Context) {
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Range;
  MTK_PMIC_RTC_RUNTIME_PROTOCOL *Provider=NULL;
  if (mRtcEnded) return NULL;
  StockRtcFdtChanged(NULL,Context);
  mRtcRuntimeAccess=NULL;
  mRtcRuntimeWakeAccess=NULL;
  mProperties.RuntimeServicesSupported&=~TIME_SERVICES;
  if (!mRtcFdtValid ||
      EFI_ERROR(gDS->GetMemorySpaceDescriptor(RTC_PW_BASE,&Range)) ||
      (Range.GcdMemoryType!=EfiGcdMemoryTypeMemoryMappedIo &&
       Range.GcdMemoryType!=EfiGcdMemoryTypeReserved) ||
      !(Range.Attributes&EFI_MEMORY_RUNTIME) ||
      Range.BaseAddress>RTC_PW_BASE || Range.Length<RTC_PW_BASE-Range.BaseAddress+RTC_PW_SIZE) return NULL;
  if (EFI_ERROR(mRtcBoot->LocateProtocol(&gMtkPmicRtcRuntimeProtocolGuid,NULL,(VOID **)&Provider)) ||
      !Provider) return NULL;
  // A boot write that failed needs the runtime owner's restage; one that
  // cannot take the hand-over gets no time services, as before.
  mRtcHandFault=Provider->MarkWriteFault;
  if (mRtcWriteFault && !mRtcHandFault) return NULL;
  mRtcRuntimeBase=RTC_PW_BASE;
  if (Provider->Access && (mRtcAllowed&CALENDAR_SERVICES)) {
    mRtcRuntimeAccess=Provider->Access;
    mProperties.RuntimeServicesSupported|=mRtcAllowed&CALENDAR_SERVICES;
  }
  if (Provider->WakeAccess && (mRtcAllowed&WAKE_SERVICES)) {
    mRtcRuntimeWakeAccess=Provider->WakeAccess;
    mProperties.RuntimeServicesSupported|=mRtcAllowed&WAKE_SERVICES;
  }
  return Provider;
}

static VOID EFIAPI StockRtcRuntimeReady(EFI_EVENT Event,VOID *Context) {
  (VOID)Event;
  (VOID)StockRtcQualifyRuntime(Context);
}

static VOID EFIAPI StockRtcBeforeExit(EFI_EVENT Event,VOID *Context) {
  MTK_PMIC_RTC_RUNTIME_PROTOCOL *Provider;
  (VOID)Event;
  Provider=StockRtcQualifyRuntime(Context);
  if (Provider && Provider->PublishAcpi && mRtcRuntimeAccess &&
      (mRtcAllowed&CALENDAR_SERVICES)==CALENDAR_SERVICES) {
    Provider->PublishAcpi(mRtcFdtEventRoute);
  }
}

static VOID EFIAPI StockRtcVirtual(EFI_EVENT Event,VOID *Context) {
  VOID *Base=(VOID *)mRtcRuntimeBase;
  (VOID)Event; (VOID)Context;
  if (!mRtcRuntimeAccess && !mRtcRuntimeWakeAccess) return;
  if (EFI_ERROR(mRtcRuntimeServices->ConvertPointer(0,&Base)) ||
      !Base || ((UINTN)Base&EFI_PAGE_MASK)) {
    mRtcRuntimeAccess=NULL;
    mRtcRuntimeWakeAccess=NULL;
    mRtcRuntimeBase=0;
    mProperties.RuntimeServicesSupported&=~TIME_SERVICES;
    return;
  }
  mRtcRuntimeBase=(UINTN)Base;
  if (mRtcRuntimeAccess &&
      (EFI_ERROR(mRtcRuntimeServices->ConvertPointer(0,(VOID **)&mRtcRuntimeAccess)) || !mRtcRuntimeAccess)) {
    mRtcRuntimeAccess=NULL;
    mProperties.RuntimeServicesSupported&=~CALENDAR_SERVICES;
  }
  if (mRtcRuntimeWakeAccess &&
      (EFI_ERROR(mRtcRuntimeServices->ConvertPointer(0,(VOID **)&mRtcRuntimeWakeAccess)) ||
       !mRtcRuntimeWakeAccess)) {
    mRtcRuntimeWakeAccess=NULL;
    mProperties.RuntimeServicesSupported&=~WAKE_SERVICES;
  }
}

static VOID StockRtcEnableRuntime(EFI_SYSTEM_TABLE *SystemTable) {
  EFI_EVENT Ready=NULL,Virtual=NULL,BeforeExit=NULL;
  EFI_STATUS Status;
  if (!mRtcBoot || mRtcVirtualEvent || !mRtcAllowed || !mRtcBoot->CloseEvent ||
      !gDS || !gDS->GetMemorySpaceDescriptor ||
      !SystemTable->RuntimeServices || !SystemTable->RuntimeServices->ConvertPointer) return;
  Status=mRtcBoot->CreateEventEx(EVT_NOTIFY_SIGNAL,TPL_NOTIFY,StockRtcVirtual,NULL,
                               &gEfiEventVirtualAddressChangeGuid,&Virtual);
  if (EFI_ERROR(Status) || !Virtual) return;
  // PRM maps the runtime MMIO at EndOfDxe. Shell boots can skip ReadyToBoot.
  Status=mRtcBoot->CreateEventEx(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,StockRtcBeforeExit,SystemTable,
                               &gEfiEventBeforeExitBootServicesGuid,&BeforeExit);
  if (EFI_ERROR(Status) || !BeforeExit) { (VOID)mRtcBoot->CloseEvent(Virtual); return; }
  (VOID)mRtcBoot->CreateEventEx(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,StockRtcRuntimeReady,SystemTable,
                               &gEfiEventReadyToBootGuid,&Ready);
  mRtcRuntimeServices=SystemTable->RuntimeServices;
  mRtcVirtualEvent=Virtual;
}

// The PMIC RTC keeps UTC, as the tablet's other OS does. EFI_TIME.TimeZone
// follows UEFI 2.10 section 8.3.1: Localtime = UTC - TimeZone, in minutes
// (PST is 480, Korea -540), so UTC = Localtime + TimeZone. The in-tree PL031
// and virtual RTC libraries use the opposite sign. TimeZone already includes
// daylight saving time; Daylight only describes it.
// A time with EFI_UNSPECIFIED_TIMEZONE is a local time of unknown offset:
// it is written as given and read back as it is. Linux sets the clock that
// way with UTC fields, and Windows with RealTimeIsUniversal set hands over
// UTC, so the calendar stays in UTC for every OS on the tablet.
// GetTime returns the zone and daylight bits recorded by the last SetTime,
// which the parent wrapper puts in Time before calling LibGetTime.
static VOID RtcReportZone(EFI_TIME *Time) {
  if (Time->TimeZone!=EFI_UNSPECIFIED_TIMEZONE &&
      Time->TimeZone>=-1440 && Time->TimeZone<=1440) {
    MtkRtcShiftMinutes(Time,-Time->TimeZone);
  }
}

static EFI_TIME *RtcUtcRequest(EFI_TIME *Time,EFI_TIME *Utc) {
  UINT16 Values[MTK_RTC_FIELDS];
  // Invalid input reaches the provider unchanged and fails there, in order.
  if (!Time || Time->TimeZone==EFI_UNSPECIFIED_TIMEZONE ||
      EFI_ERROR(MtkRtcEncodeCalendar(Time,Values))) return Time;
  *Utc=*Time;
  MtkRtcShiftMinutes(Utc,Time->TimeZone);
  Utc->TimeZone=0; Utc->Daylight=0;
  return Utc;
}

EFI_STATUS EFIAPI LibGetTime (OUT EFI_TIME *Time, OUT EFI_TIME_CAPABILITIES *Capabilities) {
  EFI_STATUS Status;
  if (!mRtcEnded) {
    Status=StockRtcGetTime(Time);
  } else {
    if (!mRtcRuntimeAccess || !(mRtcAllowed&EFI_RT_SUPPORTED_GET_TIME)) return EFI_UNSUPPORTED;
    if (!Time) return EFI_INVALID_PARAMETER;
    Status=mRtcRuntimeAccess(mRtcRuntimeBase,FALSE,Time);
  }
  if (!EFI_ERROR(Status)) RtcReportZone(Time);
  if (!EFI_ERROR(Status) && Capabilities) {
    Capabilities->Resolution=1;
    Capabilities->Accuracy=MAX_UINT32; // No calibrated accuracy is available.
    Capabilities->SetsToZero=FALSE;
  }
  return Status;
}
EFI_STATUS EFIAPI LibSetTime (IN EFI_TIME *Time) {
  EFI_TIME Utc;
  if (!mRtcEnded) return StockRtcSetTime(RtcUtcRequest(Time,&Utc));
  if (!mRtcRuntimeAccess || !(mRtcAllowed&EFI_RT_SUPPORTED_SET_TIME)) return EFI_UNSUPPORTED;
  return mRtcRuntimeAccess(mRtcRuntimeBase,TRUE,RtcUtcRequest(Time,&Utc));
}
static EFI_STATUS RtcWakeAccess(MTK_RTC_WAKE_ALARM *Alarm,BOOLEAN Write,UINT32 Service) {
  if (!mRtcEnded) {
    if (!mRtcBoot || !mRtcFdtValid) return EFI_UNSUPPORTED;
    return StockRtcAccess(NULL,Write,NULL,Alarm);
  }
  if (!mRtcRuntimeWakeAccess || !(mRtcAllowed&Service)) return EFI_UNSUPPORTED;
  return mRtcRuntimeWakeAccess(mRtcRuntimeBase,Write,Alarm);
}

EFI_STATUS EFIAPI LibGetWakeupTime (OUT BOOLEAN *Enabled, OUT BOOLEAN *Pending, OUT EFI_TIME *Time) {
  MTK_RTC_WAKE_ALARM Alarm={0};
  EFI_STATUS Status;

  if (!Enabled || !Pending || !Time) return EFI_INVALID_PARAMETER;
  Status=RtcWakeAccess(&Alarm,FALSE,EFI_RT_SUPPORTED_GET_WAKEUP_TIME);
  if (EFI_ERROR(Status)) return Status;
  Alarm.Time.TimeZone=Time->TimeZone;
  Alarm.Time.Daylight=Time->Daylight;
  RtcReportZone(&Alarm.Time);
  *Time=Alarm.Time;
  *Enabled=Alarm.Enabled;
  *Pending=Alarm.Pending;
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI LibSetWakeupTime (IN BOOLEAN Enabled, IN EFI_TIME *Time) {
  MTK_RTC_WAKE_ALARM Alarm={.Enabled=Enabled};
  EFI_TIME Utc;
  UINT16 Values[MTK_RTC_FIELDS];
  EFI_STATUS Status;

  if (Enabled) {
    Status=MtkRtcEncodeCalendar(Time,Values);
    if (EFI_ERROR(Status)) return Status;
    Alarm.Time=*RtcUtcRequest(Time,&Utc);
  }
  return RtcWakeAccess(&Alarm,TRUE,EFI_RT_SUPPORTED_SET_WAKEUP_TIME);
}
EFI_STATUS EFIAPI LibRtcInitialize (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable) {
  UINTN Index;
  EFI_RT_PROPERTIES_TABLE Properties = {EFI_RT_PROPERTIES_TABLE_VERSION, sizeof(Properties), ALL_SERVICES};
  (VOID)ImageHandle;
  if (SystemTable == NULL || SystemTable->BootServices == NULL ||
      SystemTable->BootServices->InstallConfigurationTable == NULL ||
      (SystemTable->NumberOfTableEntries != 0 && SystemTable->ConfigurationTable == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  // Preserve every other provider's unsupported-service bits. Without a table,
  // UEFI's default is that all runtime services are supported.
  for (Index = 0; Index < SystemTable->NumberOfTableEntries; ++Index) {
    EFI_CONFIGURATION_TABLE *Entry = &SystemTable->ConfigurationTable[Index];
    if (CompareGuid (&Entry->VendorGuid, &gEfiRtPropertiesTableGuid)) {
      EFI_RT_PROPERTIES_TABLE *Previous = Entry->VendorTable;
      if (Previous == NULL || Previous->Version != EFI_RT_PROPERTIES_TABLE_VERSION ||
          Previous->Length != sizeof(Properties)) {
        return EFI_COMPROMISED_DATA;
      }
      Properties = *Previous;
      break;
    }
  }
  mRtcAllowed=Properties.RuntimeServicesSupported&TIME_SERVICES;
  Properties.RuntimeServicesSupported &= ~TIME_SERVICES;
  mProperties = Properties;
  // Failure stops the parent RTC driver from publishing an inconsistent service.
  {
    EFI_STATUS Status=SystemTable->BootServices->InstallConfigurationTable (&gEfiRtPropertiesTableGuid, &mProperties);
    if (!EFI_ERROR(Status)) {
      StockRtcEnable(SystemTable);
      StockRtcEnableRuntime(SystemTable);
    }
    return Status;
  }
}
