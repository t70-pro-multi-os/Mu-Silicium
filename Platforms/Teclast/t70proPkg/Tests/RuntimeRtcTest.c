// SPDX-License-Identifier: BSD-2-Clause-Patent
// Execute both production runtime modules with fake EFI services and WACS2.
#include "MediaTekTest.h"
#define EFI_CALLER_ID_GUID {0}
#define EDKII_DSC_PLATFORM_GUID {0}
#include "../Library/UnavailableRealTimeClockLib/UnavailableRealTimeClockLib.c"
#include "../../../../Silicon/MediaTek/MediaTekPkg/Drivers/MtkUfsPrm/MtkUfsPrm.c"

#define TEST_VIRTUAL_BASE 0x70000000U
#define TEST_BM_ENABLE    0x0C32U
#define TEST_BM_STATUS    0x0C4AU
#define TEST_BM_RAW       0x0C4EU
#define TEST_FG_CTRL      0x0D0AU
#define TEST_CAR_LOW      0x0D14U
#define TEST_CAR_HIGH     0x0D16U
#define TEST_CAR_TRIP     0x0D20U
#define TEST_BAT1_LOW     0x0040U
#define TEST_BAT1_HIGH    0x0020U
#define TEST_BAT1_MASK    (TEST_BAT1_LOW | TEST_BAT1_HIGH)

EFI_GUID gEfiRtPropertiesTableGuid=EFI_RT_PROPERTIES_TABLE_GUID;
EFI_GUID gFdtTableGuid={1},gEfiEventExitBootServicesGuid={2},gMediaTekPmicWrapperProtocolGuid={3};
EFI_GUID gEfiEventReadyToBootGuid={4},gEfiEventVirtualAddressChangeGuid={5},gEfiEventBeforeExitBootServicesGuid={7};
EFI_GUID gMtkPmicRtcRuntimeProtocolGuid={6},gPrmConfigProtocolGuid={7};
static EFI_DXE_SERVICES DxeServices;
EFI_DXE_SERVICES *gDS=&DxeServices;

static EFI_EVENT_NOTIFY ExitNotify, ReadyNotify, BeforeExitNotify, VirtualNotify, FdtNotify;
static VOID *RtcContext;
static EFI_RT_PROPERTIES_TABLE *Published;
static MTK_PMIC_RTC_RUNTIME_PROTOCOL *Provider;
static BOOLEAN RuntimeMapped, Virtual, AfterExit;
static unsigned FailConversion, Conversions, ConversionsToVirtual;
static UINT32 Machine, InitDone;
static unsigned Commands, Writes, Clears, TriggerCount, BusyPolls, SecondsReads;
static unsigned StallRead, StallWrite, Rollovers, BusyAfterTrigger;
static BOOLEAN BusyAtEntry;
static UINT16 Data, WriteData, Calendar[MTK_RTC_FIELDS], Shadow[MTK_RTC_FIELDS];
static UINT16 AlarmRegisters[(MTK_RTC_TRIGGER-MTK_RTC_BBPU)/2];
static UINT16 AlarmShadow[ARRAY_SIZE(AlarmRegisters)];
static UINT16 SckEnable, SckPending, PscPending, OtherSummary, DropAlarmWrite;
static UINT16 BbpuShadow, BmEnable, BmPending, BmAcknowledged, FgControl, BatteryThresholds[4];
static UINT32 CarValue;
static BOOLEAN FireOnArm, FireBeforeAck, AlarmLatch, LatchStuck;
static unsigned ChildStatusReads, SckAcks, FgReads;
static UINT32 AccessNs, StuckRead;
static UINT64 DoneNs, ThresholdNs, BusyNs, BusyUntilNs, ReplayNs;
static BOOLEAN StepMode, TickOften;
static UINT16 BootEnables[0x3000/2];
static BOOLEAN PmicPresent;

#define ALARM_WORD(Reg) AlarmRegisters[((Reg)-MTK_RTC_BBPU)/2]
#define ALARM_SHADOW(Reg) AlarmShadow[((Reg)-MTK_RTC_BBPU)/2]
static UFS_RUNTIME_RANGES ConvertedRanges;
static MTK_RTC_ACPI_HANDOFF AcpiHandoff;
static unsigned AcpiHandoffFlushes, AcpiPageFlushes, AmlBufferFlushes;
static BOOLEAN AcpiAllocationFails, ModelAmlCache;
static _Alignas(EFI_PAGE_SIZE) UINT8 AcpiPage[EFI_PAGE_SIZE];
static MTK_RTC_ACPI_BUFFER AmlView;

BOOLEAN EFIAPI CompareGuid(CONST GUID *A, CONST GUID *B) {
  return !memcmp(A,B,sizeof(*A));
}
GUID *EFIAPI CopyGuid(GUID *D, CONST GUID *S) {
  return CopyMem(D,S,sizeof(*D));
}
UINT64 EFIAPI GetPerformanceCounterProperties(UINT64 *Start, UINT64 *End) {
  if (Start) *Start=0;
  if (End) *End=MAX_UINT64;
  return 1000000000;
}
UINT32 EFIAPI InterlockedCompareExchange32(volatile UINT32 *Target, UINT32 Compare, UINT32 Set) {
  UINT32 Previous=*Target;
  if (Previous==Compare) *Target=Set;
  return Previous;
}
VOID EFIAPI MemoryFence(VOID) {}
VOID ArmCallSmc(ARM_SMC_ARGS *Args) {
  (VOID)Args;
  CHECK(FALSE);
}

static UINTN Offset(UINTN Address) {
  UINTN Base=Virtual?TEST_VIRTUAL_BASE:RTC_PW_BASE;
  CHECK(AfterExit && Address>=Base && Address<Base+RTC_PW_SIZE);
  return Address-Base;
}

// The alarm sets its cause, the SCK parent status and the BBPU latch. One-shot
// mode drops the enable.
static VOID FireAlarm(VOID) {
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)&=~MTK_RTC_ALARM_ENABLE;
  ALARM_WORD(MTK_RTC_IRQ_ENABLE)&=~MTK_RTC_ALARM_ENABLE;
  ALARM_SHADOW(MTK_RTC_IRQ_STATUS)=ALARM_WORD(MTK_RTC_IRQ_STATUS)=1;
  SckPending|=MTK_RTC_SCK_ALARM;
  AlarmLatch=TRUE;
}

UINT32 EFIAPI MmioRead32(UINTN Address) {
  CHECK(mPowerLock==1);
  switch (Offset(Address)) {
    case 0: TimeNs+=ReplayNs; return InitDone;
    case 0x8A8:
      // With AccessNs a transfer is in WFDLE (4) that long. Bit 3 marks it.
      if ((Machine&8) && TimeNs>=DoneNs) Machine&=~8U;
      return (Machine&8)?4U<<1:Machine<<1;
    case 0x894: CHECK(Machine==6); return Data;
    default: CHECK(FALSE); return 0;
  }
}

UINT64 EFIAPI MmioWrite64(UINTN Address, UINT64 Value) {
  CHECK(!AfterExit && !AcpiHandoff.Signature);
  if (Address==MTK_RTC_ACPI_HANDOFF_ADDRESS+OFFSET_OF(MTK_RTC_ACPI_HANDOFF,PmicRoute)) {
    CHECK(Value==0 || (Value==MTK_RTC_ACPI_PMIC_ROUTE_READY &&
                      AcpiHandoff.BufferAddress==(UINTN)mRtcAcpiBufferAddress));
    AcpiHandoff.PmicRoute=Value;
  } else {
    CHECK(Address==MTK_RTC_ACPI_HANDOFF_ADDRESS+OFFSET_OF(MTK_RTC_ACPI_HANDOFF,BufferAddress));
    CHECK(AcpiHandoff.Length==sizeof(MTK_RTC_ACPI_BUFFER));
    AcpiHandoff.BufferAddress=Value;
  }
  return Value;
}

VOID *EFIAPI WriteBackInvalidateDataCacheRange(VOID *Address, UINTN Bytes) {
  CHECK(Address==AcpiPage);
  if (!AfterExit) {
    CHECK(Bytes==sizeof(AcpiPage) && !AcpiHandoff.Signature);
    AcpiPageFlushes++;
  } else {
    CHECK(ModelAmlCache && Bytes==sizeof(AmlView));
    // Model the AML view and the firmware's cached copy separately.
    if (AmlBufferFlushes & 1U) CopyMem(&AmlView,Address,Bytes);
    else CopyMem(Address,&AmlView,Bytes);
    AmlBufferFlushes++;
  }
  return Address;
}

VOID *EFIAPI WriteBackDataCacheRange(VOID *Address, UINTN Bytes) {
  CHECK(!AfterExit && (UINTN)Address==MTK_RTC_ACPI_HANDOFF_ADDRESS);
  CHECK(Bytes==sizeof(AcpiHandoff));
  AcpiHandoffFlushes++;
  return Address;
}

UINT32 EFIAPI MmioWrite32(UINTN Address, UINT32 Value) {
  if (Address==MTK_RTC_ACPI_HANDOFF_ADDRESS) {
    CHECK(!AfterExit && (Value==0 || AcpiHandoff.BufferAddress==(UINTN)mRtcAcpiBufferAddress));
    AcpiHandoff.Signature=Value;
    return Value;
  }
  if (Address==MTK_RTC_ACPI_HANDOFF_ADDRESS+4) {
    CHECK(!AfterExit && !AcpiHandoff.Signature);
    AcpiHandoff.Length=Value;
    return Value;
  }
  if (Address==MTK_RTC_ACPI_HANDOFF_ADDRESS+OFFSET_OF(MTK_RTC_ACPI_HANDOFF,TimerAbi)) {
    CHECK(!AfterExit && !AcpiHandoff.Signature && Value<=MTK_RTC_ACPI_TIMER_ABI);
    AcpiHandoff.TimerAbi=Value;
    return Value;
  }
  if (Address==MTK_RTC_ACPI_HANDOFF_ADDRESS+OFFSET_OF(MTK_RTC_ACPI_HANDOFF,Reserved)) {
    CHECK(!AfterExit && !AcpiHandoff.Signature && !Value);
    AcpiHandoff.Reserved=Value;
    return Value;
  }
  UINT16 Reg=(UINT16)Value;
  UINTN OffsetInRange=Offset(Address);
  CHECK(mPowerLock==1);
  if (OffsetInRange==0x8A4) {
    CHECK(Value==1 && Machine==6);
    Machine=0;
    Clears++;
    return Value;
  }
  CHECK(!(MmioRead32(Address-OffsetInRange+0x8A8)));
  if (OffsetInRange==0x884) {
    CHECK(Value<=MAX_UINT16);
    WriteData=(UINT16)Value;
    return Value;
  }
  CHECK(OffsetInRange==0x880 && !(Value&~0x2000FFFFU));
  Commands++;
  if (Value&0x20000000U) {
    Writes++;
    if (Reg==MTK_RTC_TRIGGER) {
      CHECK(WriteData==1);
      TriggerCount++;
      CopyMem(Calendar,Shadow,sizeof(Calendar));
      CopyMem(AlarmRegisters,AlarmShadow,sizeof(AlarmRegisters));
      if (BbpuShadow) {
        AlarmLatch=FALSE;
        BbpuShadow=0;
      }
      if (FireOnArm && (ALARM_WORD(MTK_RTC_IRQ_ENABLE)&MTK_RTC_ALARM_ENABLE)) FireAlarm();
      BusyPolls=BusyAfterTrigger;
      BusyUntilNs=TimeNs+BusyNs;
    } else if (Reg==MTK_RTC_BBPU) {
      // RTC_BBPU_KEY | RTC_BBPU_CLR | RTC_BBPU_PWREN of rtc-mt6397.c, no other
      // value: without PWREN the RTC lets the tablet power off.
      CHECK(WriteData==0x4303);
      BbpuShadow=WriteData;
    } else if (Reg==MTK_RTC_SCK_IRQ_ENABLE) {
      CHECK(((SckEnable^WriteData)&~MTK_RTC_SCK_ALARM)==0);
      SckEnable=WriteData;
    } else if (Reg==MTK_RTC_SCK_IRQ_STATUS) {
      CHECK(WriteData==MTK_RTC_SCK_ALARM);
      if (FireBeforeAck) FireAlarm();
      FireBeforeAck=FALSE;
      SckPending&=~WriteData;
      SckAcks++;
    } else if (Reg==TEST_BM_ENABLE) {
      CHECK(((BmEnable^WriteData)&~TEST_BAT1_MASK)==0);
      // mdelay(1) of the stock coulomb_interrupt_ht_set and _lt_set.
      CHECK(!(WriteData&~BmEnable) || TimeNs-ThresholdNs>=1000000);
      BmEnable=WriteData;
    } else if (Reg==TEST_BM_STATUS) {
      CHECK(WriteData && (WriteData&~TEST_BAT1_MASK)==0 && (BmEnable&WriteData)==0);
      BmPending&=~WriteData;
      BmAcknowledged|=WriteData;
    } else if (Reg==TEST_FG_CTRL) {
      CHECK(WriteData==0 || WriteData==1 || WriteData==8);
      FgControl=WriteData==1 && !LatchStuck ? 0x8001 : WriteData;
    } else if (Reg>=TEST_CAR_TRIP && Reg<TEST_CAR_TRIP+8 && !(Reg&1)) {
      CHECK(!(BmEnable&(Reg<TEST_CAR_TRIP+4?TEST_BAT1_LOW:TEST_BAT1_HIGH)));
      BatteryThresholds[(Reg-TEST_CAR_TRIP)/2]=WriteData;
      ThresholdNs=TimeNs;
    } else if (RtcCalendarRegister(Reg)) {
      Shadow[(Reg-MTK_RTC_SECONDS)/2]=WriteData;
    } else {
      CHECK(RtcAlarmDataRegister(Reg));
      if (Reg!=DropAlarmWrite) ALARM_SHADOW(Reg)=WriteData;
    }
    if (StallWrite==Writes) Machine=4;
    else if (AccessNs) Machine=8;
  } else {
    if (Reg==MTK_RTC_BBPU) {
      Data=(BusyAtEntry || BusyPolls || TimeNs<BusyUntilNs)?MTK_RTC_BUSY:0;
      if (BusyPolls) BusyPolls--;
    } else if (Reg==MTK_RTC_SCK_IRQ_ENABLE) {
      Data=SckEnable;
    } else if (Reg==MTK_RTC_SCK_IRQ_STATUS) {
      Data=SckPending;
    } else if (Reg==PMIC_IRQ_SUMMARY) {
      Data=OtherSummary|(SckPending?PMIC_SCK_PENDING:0)|(PscPending?PMIC_PSC_PENDING:0)|
          ((BmEnable&BmPending)?PMIC_BM_PENDING:0);
    } else if (Reg==TEST_BM_ENABLE) {
      Data=BmEnable;
    } else if (Reg==TEST_BM_STATUS) {
      Data=BmPending&BmEnable;
    } else if (Reg==TEST_BM_RAW) {
      Data=BmPending;
    } else if (Reg==TEST_FG_CTRL) {
      Data=FgControl;
      FgReads++;
    } else if (Reg==TEST_CAR_LOW || Reg==TEST_CAR_HIGH) {
      CHECK(FgControl==0x8001);
      Data=Reg==TEST_CAR_LOW ? (UINT16)CarValue : (UINT16)(CarValue>>16);
    } else if (Reg>=TEST_CAR_TRIP && Reg<TEST_CAR_TRIP+8 && !(Reg&1)) {
      Data=BatteryThresholds[(Reg-TEST_CAR_TRIP)/2];
    } else if (Reg==PMIC_PSC_STATUS) {
      Data=PscPending;
    } else if (RtcCalendarRegister(Reg)) {
      Data=Calendar[(Reg-MTK_RTC_SECONDS)/2];
      if (Reg==MTK_RTC_SECONDS && ++SecondsReads%2==0 && (Rollovers || (TickOften && SecondsReads%6))) {
        // A commit applies only what was written, so it keeps this tick.
        if (Rollovers) Rollovers--;
        Data=(Calendar[0]+1)%60;
        if (Shadow[0]==Calendar[0]) Shadow[0]=Data;
        Calendar[0]=Data;
      }
    } else {
      CHECK(RtcAlarmDataRegister(Reg) || Reg==MTK_RTC_IRQ_STATUS);
      Data=ALARM_WORD(Reg);
      if (Reg==MTK_RTC_IRQ_STATUS) {
        ALARM_WORD(Reg)=ALARM_SHADOW(Reg)=0;
        ChildStatusReads++;
      }
    }
    Machine=StallRead==Commands || (StuckRead && StuckRead==Reg)?4:AccessNs?14:6;
  }
  DoneNs=TimeNs+AccessNs;
  return Value;
}

static EFI_STATUS EFIAPI Publish(EFI_GUID *Guid, VOID *Table) {
  CHECK(CompareGuid(Guid,&gEfiRtPropertiesTableGuid) && !AfterExit);
  Published=Table;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI InstallProtocol(EFI_HANDLE *Handle, EFI_GUID *Guid,
                                         EFI_INTERFACE_TYPE Type, VOID *Interface) {
  CHECK(Type==EFI_NATIVE_INTERFACE && !AfterExit);
  if (CompareGuid(Guid,&gPrmConfigProtocolGuid)) {
    CHECK(Interface==&mConfiguration);
    *Handle=(EFI_HANDLE)&mConfiguration;
  } else {
    CHECK(CompareGuid(Guid,&gMtkPmicRtcRuntimeProtocolGuid) && *Handle==&mConfiguration);
    Provider=Interface;
  }
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI BootPmicRead(UINT16 Address, UINT16 *Value) {
  (VOID)Address; (VOID)Value;
  CHECK(FALSE);
  return EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI BootPmicWrite(UINT16 Address, UINT16 Value) {
  CHECK(!AfterExit && !(Address&1) && !Value && Address/2<ARRAY_SIZE(BootEnables));
  BootEnables[Address/2]=Value;
  return EFI_SUCCESS;
}
static MTK_PMIC_WRAPPER_PROTOCOL BootPmic={BootPmicRead,BootPmicWrite};

static EFI_STATUS EFIAPI Locate(EFI_GUID *Guid, VOID *Registration, VOID **Interface) {
  (VOID)Registration;
  CHECK(!AfterExit);
  if (CompareGuid(Guid,&gMediaTekPmicWrapperProtocolGuid)) {
    *Interface=PmicPresent?&BootPmic:NULL;
    return PmicPresent?EFI_SUCCESS:EFI_NOT_FOUND;
  }
  CHECK(CompareGuid(Guid,&gMtkPmicRtcRuntimeProtocolGuid));
  *Interface=Provider;
  return Provider?EFI_SUCCESS:EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI Descriptor(EFI_PHYSICAL_ADDRESS Address, EFI_GCD_MEMORY_SPACE_DESCRIPTOR *Result) {
  CHECK(!AfterExit && Address==RTC_PW_BASE);
  *Result=(EFI_GCD_MEMORY_SPACE_DESCRIPTOR){
    .BaseAddress=Address, .Length=RTC_PW_SIZE, .GcdMemoryType=EfiGcdMemoryTypeMemoryMappedIo,
    .Attributes=RuntimeMapped?EFI_MEMORY_RUNTIME:0
  };
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Convert(UINTN Flags, VOID **Address) {
  CHECK(!Flags && AfterExit && Conversions<3);
  Conversions++;
  if (Conversions==FailConversion) return EFI_NOT_FOUND;
  if (*Address==(VOID *)RTC_PW_BASE) {
    *Address=(VOID *)TEST_VIRTUAL_BASE;
  } else {
    CHECK(*Address==(VOID *)RuntimeRtcAccess || *Address==(VOID *)RuntimeRtcWakeAccess);
    ConversionsToVirtual++;
  }
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Create(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Notify,
                               CONST VOID *Context, CONST EFI_GUID *Group, EFI_EVENT *Event) {
  CHECK(Type==EVT_NOTIFY_SIGNAL && !AfterExit);
  if (CompareGuid(Group,&gEfiEventExitBootServicesGuid)) {
    CHECK(Tpl==TPL_NOTIFY && !ExitNotify && !Context);
    ExitNotify=Notify;
    *Event=&ExitNotify;
  } else if (CompareGuid(Group,&gEfiEventReadyToBootGuid)) {
    CHECK(Tpl==TPL_CALLBACK && !ReadyNotify && Context==RtcContext);
    ReadyNotify=Notify;
    *Event=&ReadyNotify;
  } else if (CompareGuid(Group,&gEfiEventBeforeExitBootServicesGuid)) {
    CHECK(Tpl==TPL_CALLBACK && !BeforeExitNotify && Context==RtcContext);
    BeforeExitNotify=Notify;
    *Event=&BeforeExitNotify;
  } else if (CompareGuid(Group,&gFdtTableGuid)) {
    CHECK(Tpl==TPL_CALLBACK && !FdtNotify && Context);
    FdtNotify=Notify; RtcContext=(VOID *)Context;
    *Event=&FdtNotify;
  } else {
    CHECK(CompareGuid(Group,&gEfiEventVirtualAddressChangeGuid) && Tpl==TPL_NOTIFY && !VirtualNotify);
    VirtualNotify=Notify;
    *Event=&VirtualNotify;
  }
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Close(EFI_EVENT Event) { (VOID)Event; CHECK(FALSE); return EFI_SUCCESS; }
static EFI_TPL EFIAPI Raise(EFI_TPL Tpl) { (VOID)Tpl; CHECK(FALSE); return TPL_APPLICATION; }
static VOID EFIAPI Restore(EFI_TPL Tpl) { (VOID)Tpl; CHECK(FALSE); }

static EFI_STATUS EFIAPI AllocateAcpiPage(EFI_ALLOCATE_TYPE Type, EFI_MEMORY_TYPE MemoryType,
                                          UINTN Pages, EFI_PHYSICAL_ADDRESS *Address) {
  CHECK(!AfterExit && Type==AllocateAnyPages && MemoryType==EfiRuntimeServicesData && Pages==1);
  if (AcpiAllocationFails) return EFI_OUT_OF_RESOURCES;
  *Address=(UINTN)AcpiPage;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI FreeAcpiPage(EFI_PHYSICAL_ADDRESS Address, UINTN Pages) {
  CHECK(!AfterExit && Address==(UINTN)AcpiPage && Pages==1);
  return EFI_SUCCESS;
}

static VOID Boot(VOID *Fdt, UINT32 Supported) {
  EFI_RUNTIME_SERVICES Rt={.ConvertPointer=Convert};
  // Time services retain the runtime table for the later virtual event.
  static EFI_RUNTIME_SERVICES Runtime;
  EFI_RT_PROPERTIES_TABLE In={EFI_RT_PROPERTIES_TABLE_VERSION,sizeof(In),Supported};
  static EFI_CONFIGURATION_TABLE Tables[2];
  static EFI_SYSTEM_TABLE System;
  Tables[0]=(EFI_CONFIGURATION_TABLE){gEfiRtPropertiesTableGuid,&In};
  Tables[1]=(EFI_CONFIGURATION_TABLE){gFdtTableGuid,Fdt};
  System=(EFI_SYSTEM_TABLE){.BootServices=gBS,.RuntimeServices=&Runtime,
    .NumberOfTableEntries=1,.ConfigurationTable=Tables};
  Runtime=Rt;
  *gBS=(EFI_BOOT_SERVICES){
    .InstallConfigurationTable=Publish,.InstallProtocolInterface=InstallProtocol,
    .LocateProtocol=Locate,.CreateEventEx=Create,.CloseEvent=Close,.RaiseTPL=Raise,.RestoreTPL=Restore,
    .AllocatePages=AllocateAcpiPage,.FreePages=FreeAcpiPage
  };
  gDS->GetMemorySpaceDescriptor=Descriptor;
  mRtcEnded=mRtcReading=mRtcWriteFault=mRtc.WriteFault=FALSE;
  mRtcExitEvent=mRtcVirtualEvent=NULL;
  mRtcBoot=NULL;
  mRtcRuntimeAccess=NULL;
  mRtcRuntimeWakeAccess=NULL;
  mRtcRuntimeBase=0;
  mRtcWacsPending=FALSE;
  ExitNotify=ReadyNotify=BeforeExitNotify=VirtualNotify=FdtNotify=NULL;
  RtcContext=NULL;
  Provider=NULL;
  RuntimeMapped=TRUE;
  AfterExit=Virtual=BusyAtEntry=FALSE;
  FailConversion=Conversions=ConversionsToVirtual=0;
  TimeNs=Machine=Commands=Writes=Clears=TriggerCount=BusyPolls=SecondsReads=0;
  StallRead=StallWrite=Rollovers=BusyAfterTrigger=0;
  InitDone=1;
  const UINT16 Initial[]={59,58,23,29,5,2,56};
  CopyMem(Calendar,Initial,sizeof(Calendar));
  CopyMem(Shadow,Initial,sizeof(Shadow));
  ZeroMem(AlarmRegisters,sizeof(AlarmRegisters));
  for (UINTN Index=0;Index<MTK_RTC_FIELDS;Index++) {
    ALARM_WORD(MTK_RTC_ALARM_SECONDS+2*Index)=Initial[Index]|BIT15;
  }
  ALARM_WORD(MTK_RTC_POWERON_FLAGS)=BIT10;
  ALARM_WORD(MTK_RTC_POWERON_YEAR_MONTH)=BIT15;
  ALARM_WORD(MTK_RTC_POWERON_SECONDS)=BIT14;
  CopyMem(AlarmShadow,AlarmRegisters,sizeof(AlarmShadow));
  SckEnable=SckPending=PscPending=OtherSummary=DropAlarmWrite=0;
  BmEnable=BmPending=BmAcknowledged=FgControl=0;
  CarValue=0;
  ZeroMem(BatteryThresholds,sizeof(BatteryThresholds));
  FireOnArm=FireBeforeAck=AlarmLatch=LatchStuck=FALSE;
  ChildStatusReads=SckAcks=FgReads=0;
  AccessNs=StepMode?3000:0;
  StuckRead=0;
  DoneNs=ThresholdNs=BusyNs=BusyUntilNs=0;
  TickOften=FALSE;
  BbpuShadow=0;
  PmicPresent=TRUE;
  memset(BootEnables,0xff,sizeof(BootEnables));
  AcpiHandoff=(MTK_RTC_ACPI_HANDOFF){
    .Signature=MTK_RTC_ACPI_HANDOFF_SIGNATURE,.PmicRoute=MTK_RTC_ACPI_PMIC_ROUTE_READY,
    .TimerAbi=MTK_RTC_ACPI_TIMER_ABI,.Reserved=1
  };
  AcpiHandoffFlushes=AcpiPageFlushes=AmlBufferFlushes=0;
  ModelAmlCache=FALSE;
  memset(AcpiPage,0x5a,sizeof(AcpiPage));
  CHECK(MtkUfsPrmInitialize(NULL,&System)==EFI_SUCCESS && Provider);
  CHECK(!AcpiHandoff.Signature && !AcpiHandoff.PmicRoute && !AcpiHandoff.TimerAbi &&
        !AcpiHandoff.Reserved && AcpiHandoffFlushes==1 && !mRtcAcpiEnabled);
  if (AcpiAllocationFails) {
    CHECK(!mRtcAcpiBufferAddress && !AcpiPageFlushes);
    CHECK(!mConfiguration.ModuleContextBuffers.AcpiParameterBufferDescriptorCount);
    CHECK(!mConfiguration.ModuleContextBuffers.AcpiParameterBufferDescriptors);
  } else {
    CHECK(mConfiguration.ModuleContextBuffers.AcpiParameterBufferDescriptorCount==1);
    CHECK(mConfiguration.ModuleContextBuffers.AcpiParameterBufferDescriptors==&mRtcParamDescriptor);
    CHECK(mRtcParamDescriptor.AcpiParameterBufferAddress==(UINTN)AcpiPage && AcpiPageFlushes==1);
    CHECK(CompareGuid(&mRtcParamDescriptor.HandlerGuid,&mContextBuffers[3].HandlerGuid));
    CHECK(!CompareGuid(&mRtcParamDescriptor.HandlerGuid,&mContextBuffers[2].HandlerGuid));
    CHECK(AcpiPage[EFI_PAGE_SIZE-1]==0);
  }
  ConvertedRanges=mRuntimeRanges;
  for (size_t I=0;I<RUNTIME_BANK_COUNT;I++) {
    ConvertedRanges.Range[I].VirtualBaseAddress=
      I==MtkUfsPowerBankPwrap?TEST_VIRTUAL_BASE:0x1000000+I*0x10000;
  }
  for (size_t I=0;I<ARRAY_SIZE(mContextBuffers);I++)
    mContextBuffers[I].RuntimeMmioRanges=(PRM_RUNTIME_MMIO_RANGES *)&ConvertedRanges;
  CHECK(LibRtcInitialize(NULL,&System)==EFI_SUCCESS);
  CHECK(Published->RuntimeServicesSupported==(Supported&~TIME_SERVICES));
  CHECK(ExitNotify && ReadyNotify && BeforeExitNotify && VirtualNotify && FdtNotify && !Commands);
  CHECK(!mRtcFdtValid);
  System.NumberOfTableEntries=2; // direct shell boot uses BeforeExitBootServices
}

static VOID EnterRuntime(BOOLEAN EnterVirtual) {
  BeforeExitNotify(NULL,RtcContext);
  ExitNotify(NULL,NULL);
  AfterExit=TRUE;
  if (EnterVirtual) {
    VirtualNotify(NULL,NULL);
    Virtual=TRUE;
  }
}

static VOID CheckPeers(BOOLEAN Busy) {
  UFS_RUNTIME_IO_CONTEXT Io;
  MTK_PMIC_BROKER_REQUEST Request={
    .Size=sizeof(Request),.Version=MTK_PMIC_BROKER_VERSION_SD_POWER,.Operation=MtkPmicBrokerQuery
  };
  CHECK(BuildRuntimeContext(&mContextBuffers[0],&Request,sizeof(Request),&mHandlerGuid,&Io));
  CHECK(RuntimeTryLock(&Io)==!Busy);
  if (!Busy) RuntimeUnlock(NULL);
  CHECK(MtkPmicPrmHandler(&Request,&mContextBuffers[1])==EFI_SUCCESS);
  CHECK(Request.Result==(Busy?MtkPmicBrokerResultBusy:MtkPmicBrokerResultSuccess));
  CHECK(!mPowerLock);
}

static VOID ReadCalendar(VOID) {
  EFI_TIME Time={.TimeZone=-60,.Daylight=EFI_TIME_IN_DAYLIGHT};
  CHECK(LibGetTime(&Time,NULL)==EFI_SUCCESS);
  // UTC 23:58 in zone -60 (UTC+1; Localtime = UTC - TimeZone) is 00:58 local.
  CHECK(Time.Year==2024 && Time.Month==3 && Time.Day==1 && Time.Hour==0);
  CHECK(Time.Minute==58 && Time.Second==Calendar[0] && Time.Nanosecond==0);
  CHECK(Time.TimeZone==-60 && Time.Daylight==EFI_TIME_IN_DAYLIGHT);
}

static VOID AcpiCalendar(VOID *Fdt) {
  MTK_RTC_ACPI_BUFFER Request = {
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE, .Length=sizeof(Request), .Command=MtkRtcAcpiGetTime
  };
  EFI_TIME Time={.TimeZone=-540};
  Boot(Fdt,ALL_SERVICES);
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_UNSUPPORTED && !Commands);
  EnterRuntime(TRUE);
  CHECK(AcpiHandoff.Signature==MTK_RTC_ACPI_HANDOFF_SIGNATURE && AcpiHandoffFlushes==2);
  CHECK(AcpiHandoff.Length==sizeof(MTK_RTC_ACPI_BUFFER));
  CHECK(AcpiHandoff.BufferAddress==(UINTN)mRtcAcpiBufferAddress && !Commands);

  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[0])==EFI_INVALID_PARAMETER && !Commands);
  Request.Length--;
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_INVALID_PARAMETER && !Commands);
  Request.Length=sizeof(Request);
  mPowerLock=1;
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_NOT_READY && !Commands);
  mPowerLock=0;
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_SUCCESS && Commands==8 && !Writes);
  CHECK(Request.Time.Valid==1 && Request.Time.TimeZone==0 && Request.Time.Milliseconds==1);
  CHECK(Request.Time.Year==2024 && Request.Time.Month==2 && Request.Time.Day==29);
  CHECK(Request.Time.Hour==23 && Request.Time.Minute==58 && Request.Time.Second==59);

  Request.Command=MtkRtcAcpiSetTime;
  Request.Time=(MTK_RTC_ACPI_TIME){
    .Year=2026, .Month=1, .Day=2, .Hour=3, .Minute=4, .Second=5, .TimeZone=-540
  };
  Request.Time.Reserved[1]=1;
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_INVALID_PARAMETER && Commands==8);
  Request.Time.Reserved[1]=0;
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_SUCCESS && Writes==8 && TriggerCount==1);
  CHECK(LibGetTime(&Time,NULL)==EFI_SUCCESS);
  CHECK(Time.Year==2026 && Time.Month==1 && Time.Day==2 && Time.Hour==3 &&
        Time.Minute==4 && Time.Second==5 && Time.TimeZone==-540);

  Request.Command=MtkRtcAcpiGetTime;
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_SUCCESS);
  CHECK(Request.Time.Year==2026 && Request.Time.Month==1 && Request.Time.Day==1 &&
        Request.Time.Hour==18 && Request.Time.Minute==4 && Request.Time.Second==5);

  Boot(Fdt,ALL_SERVICES);
  RuntimeMapped=FALSE;
  EnterRuntime(TRUE);
  CHECK(!AcpiHandoff.Signature && AcpiHandoffFlushes==1);
  CHECK(MtkRtcPrmHandler(&Request,&mContextBuffers[2])==EFI_UNSUPPORTED && !Commands);
}

static VOID AcpiMailbox(VOID *Fdt) {
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK(mRtcAcpiBufferAddress==(UINTN)AcpiPage && !(mRtcAcpiBufferAddress & EFI_PAGE_MASK));
  CHECK(AcpiHandoff.BufferAddress==(UINTN)AcpiPage);
  MTK_RTC_ACPI_BUFFER *Mailbox=(MTK_RTC_ACPI_BUFFER *)AcpiPage;
  AmlView=*Mailbox;
  AmlView.Command=MtkRtcAcpiGetTime;
  ModelAmlCache=TRUE;
  CHECK(MtkRtcAmlPrmHandler(AcpiPage+4,&mContextBuffers[3])==EFI_INVALID_PARAMETER);
  CHECK(MtkRtcAmlPrmHandler(Mailbox,&mContextBuffers[2])==EFI_INVALID_PARAMETER);
  CHECK(!AmlBufferFlushes && !Commands && !Mailbox->Command);
  CHECK(MtkRtcAmlPrmHandler(Mailbox,&mContextBuffers[3])==EFI_SUCCESS);
  CHECK(AmlBufferFlushes==2 && Commands==8 && AmlView.Time.Valid==1 && AmlView.Time.Second==59);
  MTK_RTC_ACPI_BUFFER Client=AmlView;
  CHECK(MtkRtcPrmHandler(&Client,&mContextBuffers[2])==EFI_SUCCESS);
  CHECK(AmlBufferFlushes==2 && Commands==16);

  AcpiAllocationFails=TRUE;
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK(!AcpiHandoff.Signature && !AcpiHandoff.BufferAddress && !Commands);
  CHECK(MtkRtcAmlPrmHandler(Mailbox,&mContextBuffers[3])==EFI_UNSUPPORTED);
  ReadCalendar();
  AcpiAllocationFails=FALSE;
}

static VOID RuntimeWakeAlarm(VOID *Fdt) {
  EFI_TIME Target={.Year=2026,.Month=1,.Day=2,.Hour=3,.Minute=4,.Second=5,.TimeZone=-540};
  EFI_TIME Time={.TimeZone=-540};
  BOOLEAN Enabled, Pending;
  unsigned Before;

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK((Published->RuntimeServicesSupported&WAKE_SERVICES)==WAKE_SERVICES);
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled && !Pending);
  CHECK(!ChildStatusReads && !Writes);
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_SUCCESS && TriggerCount==2);
  CHECK(ALARM_WORD(MTK_RTC_IRQ_ENABLE)==MTK_RTC_ALARM_ONESHOT);
  CHECK(ALARM_WORD(MTK_RTC_ALARM_MASK)==MTK_RTC_ALARM_IGNORE_DOW);
  CHECK(ALARM_WORD(MTK_RTC_ALARM_SECONDS)==(BIT15|5));
  CHECK(ALARM_WORD(MTK_RTC_ALARM_SECONDS+8)==(BIT15|5));  // Day of week preserved.
  CHECK(ALARM_WORD(MTK_RTC_POWERON_FLAGS)==(BIT10|MTK_RTC_POWERON_VALID));
  CHECK(ALARM_WORD(MTK_RTC_POWERON_SECONDS)==(BIT14|5));
  CHECK(ALARM_WORD(MTK_RTC_POWERON_DAY_TIME)==(4|(18<<6)|(1<<11)));
  CHECK(ALARM_WORD(MTK_RTC_POWERON_YEAR_MONTH)==(BIT15|(58<<8)|1));

  ALARM_SHADOW(MTK_RTC_IRQ_STATUS)=ALARM_WORD(MTK_RTC_IRQ_STATUS)=1;
  ALARM_SHADOW(MTK_RTC_POWERON_YEAR_MONTH)=ALARM_WORD(MTK_RTC_POWERON_YEAR_MONTH)|=MTK_RTC_POWERON_PENDING;
  SckPending=BIT7|MTK_RTC_SCK_ALARM;
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && Enabled && Pending);
  CHECK(Time.Year==2026 && Time.Month==1 && Time.Day==2 &&
        Time.Hour==3 && Time.Minute==4 && Time.Second==5 && Time.TimeZone==-540);
  CHECK(!ChildStatusReads && !SckAcks);

  // RTC_IRQ_EN_LP of LK: stock changes only its own bits and never refuses.
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)=ALARM_WORD(MTK_RTC_IRQ_ENABLE)|=BIT3;
  AlarmLatch=TRUE;
  CHECK(LibSetWakeupTime(FALSE,NULL)==EFI_SUCCESS && TriggerCount==4 && !AlarmLatch);
  CHECK(ALARM_WORD(MTK_RTC_IRQ_ENABLE)==BIT3);
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)=ALARM_WORD(MTK_RTC_IRQ_ENABLE)=0;
  CHECK(ChildStatusReads==1 && SckAcks==1 && SckPending==BIT7);
  CHECK(ALARM_WORD(MTK_RTC_POWERON_FLAGS)==BIT10);
  CHECK(!(ALARM_WORD(MTK_RTC_POWERON_YEAR_MONTH)&MTK_RTC_POWERON_PENDING));
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled && !Pending);

  Before=Writes;
  EFI_TIME Past=Target;
  Past.Year=2020;
  CHECK(LibSetWakeupTime(TRUE,&Past)==EFI_INVALID_PARAMETER && Writes==Before);
  StallWrite=Writes+2;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_TIMEOUT && mRtc.WriteFault && TriggerCount==4);
  Machine=0;
  /* Reads need no repair. The next write first commits the live registers
   * over whatever the failed one staged, then its own values. */
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled && TriggerCount==4);
  CHECK(LibSetTime(&Target)==EFI_SUCCESS && !mRtc.WriteFault && TriggerCount==6);
  CHECK(ALARM_WORD(MTK_RTC_IRQ_ENABLE)==0 && !memcmp(AlarmRegisters,AlarmShadow,sizeof(AlarmRegisters)));
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled);

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  DropAlarmWrite=MTK_RTC_POWERON_DAY_TIME;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_DEVICE_ERROR && TriggerCount==1);
  CHECK(!ALARM_WORD(MTK_RTC_IRQ_ENABLE) && !(ALARM_WORD(MTK_RTC_POWERON_FLAGS)&MTK_RTC_POWERON_VALID));
  DropAlarmWrite=0;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_SUCCESS && TriggerCount==3);

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  DropAlarmWrite=MTK_RTC_POWERON_FLAGS;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_DEVICE_ERROR && TriggerCount==3);
  CHECK(!ALARM_WORD(MTK_RTC_IRQ_ENABLE) && !(ALARM_WORD(MTK_RTC_POWERON_FLAGS)&MTK_RTC_POWERON_VALID));

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  FireOnArm=TRUE;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_SUCCESS && TriggerCount==2);
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled && Pending);
  CHECK(!ChildStatusReads && !SckAcks);
}

/* What else can use the PMIC while a stepped request is waiting for its next
 * call: UFS, the broker and the UEFI clock. A finished read must not stop them. */
static VOID Peers(VOID) {
  EFI_TIME Time={0};
  BOOLEAN Commit=TimeNs<BusyUntilNs || BusyPolls;
  CheckPeers(Machine==4);
  if (Machine!=4) CHECK(LibGetTime(&Time,NULL)==(Commit?EFI_NOT_READY:EFI_SUCCESS));
}

/* One PRM call. Windows makes it at DISPATCH_LEVEL, so it has 100 us. */
static EFI_STATUS Step(VOID *Buffer) {
  MTK_RTC_ACPI_BUFFER *Request=Buffer, Sent=*Request;
  UINT64 Started=TimeNs;
  UINT32 Held=mPowerLock;
  EFI_STATUS Status=MtkRtcPrmHandler(Request,&mContextBuffers[2]);
  CHECK(mPowerLock==Held && TimeNs-Started<=100000);
  if (!EFI_ERROR(Status) && Request->Reserved) {
    Sent.Reserved=Request->Reserved;
    CHECK(!memcmp(&Sent,Request,sizeof(Sent)));
  }
  return Status;
}

static EFI_STATUS Finish(VOID *Buffer, VOID (*Between)(VOID)) {
  EFI_STATUS Status;
  for (unsigned Calls=0;;Calls++) {
    CHECK(Calls<5000);
    Status=Step(Buffer);
    if (EFI_ERROR(Status) || !((MTK_RTC_ACPI_BUFFER *)Buffer)->Reserved) return Status;
    TimeNs+=1000000;
    if (Between) Between();
  }
}

static EFI_STATUS Send(VOID *Buffer) {
  if (!StepMode) return MtkRtcPrmHandler(Buffer,&mContextBuffers[2]);
  ((MTK_RTC_ACPI_BUFFER *)Buffer)->Reserved=MTK_RTC_STEP_FIRST;
  return Finish(Buffer,Peers);
}

static EFI_STATUS PmicEventRequest(UINT32 Command,UINT32 Generation,MTK_RTC_PMIC_EVENTS *Events) {
  MTK_RTC_ACPI_BUFFER Request={
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE, .Length=sizeof(Request), .Command=Command
  };
  MTK_RTC_PMIC_EVENTS Input={.Generation=Generation};
  EFI_STATUS Status;
  CopyMem(&Request.Time,&Input,sizeof(Input));
  Status=Send(&Request);
  if (!EFI_ERROR(Status)) CopyMem(Events,&Request.Time,sizeof(*Events));
  return Status;
}

static VOID PmicRtcRouteLease(VOID *Fdt) {
  MTK_RTC_PMIC_EVENTS Events;
  UINT32 Lease;
  UINTN Before;

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  SckEnable=BIT7;
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  Lease=Events.Generation;
  CHECK((Lease&MTK_RTC_ROUTE_TOKEN) && SckEnable==(BIT7|MTK_RTC_SCK_ALARM));
  Before=Writes;
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  CHECK(Events.Generation==Lease && Writes==Before);
  CHECK(PmicEventRequest(MtkRtcAcpiReleaseEventRoute,Lease+1,&Events)==EFI_NOT_FOUND);
  CHECK(PmicEventRequest(MtkRtcAcpiReleaseEventRoute,Lease,&Events)==EFI_SUCCESS);
  CHECK(Events.Generation==Lease && SckEnable==BIT7 && Writes==Before+1);
  CHECK(PmicEventRequest(MtkRtcAcpiReleaseEventRoute,Lease,&Events)==EFI_SUCCESS && Writes==Before+1);

  // As unmasking and masking one mt6358-irq interrupt: a bit that was already
  // set is taken over, and RTC_IRQ_EN has no say in it.
  SckEnable=BIT7|MTK_RTC_SCK_ALARM;
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)=ALARM_WORD(MTK_RTC_IRQ_ENABLE)=BIT3;
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  CHECK(Events.Generation!=Lease && SckEnable==(BIT7|MTK_RTC_SCK_ALARM));
  CHECK(PmicEventRequest(MtkRtcAcpiReleaseEventRoute,Events.Generation,&Events)==EFI_SUCCESS);
  CHECK(SckEnable==BIT7 && ALARM_WORD(MTK_RTC_IRQ_ENABLE)==BIT3);
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)=ALARM_WORD(MTK_RTC_IRQ_ENABLE)=0;

  SckEnable=BIT7;
  StallWrite=Writes+1;
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_TIMEOUT);
  CHECK(SckEnable==(BIT7|MTK_RTC_SCK_ALARM));
  Machine=0;
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  CHECK(PmicEventRequest(MtkRtcAcpiReleaseEventRoute,Events.Generation,&Events)==EFI_SUCCESS);
  CHECK(SckEnable==BIT7);
}

static VOID PmicRtcEvents(VOID *Fdt) {
  MTK_RTC_PMIC_EVENTS Events;
  EFI_TIME Target={.Year=2026,.Month=1,.Day=2,.Hour=3,.Minute=4,.Second=5,.TimeZone=-540};
  EFI_TIME Time={0};
  BOOLEAN Enabled,Pending;
  UINT32 Generation, RouteToken;
  UINTN Before;

  CHECK(RtcPmicEventRoute(Fdt));
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK(mRtcPmicEventRoute && AcpiHandoff.PmicRoute==MTK_RTC_ACPI_PMIC_ROUTE_READY);
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  RouteToken=Events.Generation;
  CHECK(RouteToken&MTK_RTC_ROUTE_TOKEN);
  FireOnArm=TRUE;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_SUCCESS);
  PscPending=0x8005;
  OtherSummary=BIT4;
  Before=Writes;

  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,0,&Events)==EFI_NOT_FOUND);
  CHECK(PmicEventRequest(MtkRtcAcpiClearEvent,1,&Events)==EFI_NOT_FOUND);
  CHECK(PmicEventRequest(MtkRtcAcpiReadPmicEvents,0,&Events)==EFI_SUCCESS);
  CHECK(Events.Summary==(PMIC_SCK_PENDING|PMIC_PSC_PENDING|BIT4));
  CHECK(Events.RtcStatus==1 && Events.KeyStatus==0x8005);
  CHECK(Events.Flags==MTK_RTC_EVENT_PENDING && !Events.Generation);
  CHECK(!ChildStatusReads && !SckAcks && Writes==Before);

  // RTC_IRQ_EN_LP of LK stays and does not keep the alarm from its owner.
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)=ALARM_WORD(MTK_RTC_IRQ_ENABLE)|=BIT3;
  CHECK(AlarmLatch);
  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,RouteToken,&Events)==EFI_SUCCESS);
  CHECK(ALARM_WORD(MTK_RTC_IRQ_ENABLE)==BIT3 && !AlarmLatch);
  ALARM_SHADOW(MTK_RTC_IRQ_ENABLE)=ALARM_WORD(MTK_RTC_IRQ_ENABLE)=0;
  CHECK(Events.Summary==(PMIC_PSC_PENDING|BIT4) && Events.RtcStatus==0 && Events.KeyStatus==0x8005);
  CHECK(Events.Flags==(MTK_RTC_EVENT_PENDING|MTK_RTC_EVENT_SERVICED));
  Generation=Events.Generation;
  CHECK(Generation && ChildStatusReads==1 && SckAcks==1 && PscPending==0x8005);
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled && Pending);
  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,RouteToken,&Events)==EFI_SUCCESS);
  CHECK(Events.Generation==Generation && Events.Flags==MTK_RTC_EVENT_PENDING && SckAcks==1);
  CHECK(PmicEventRequest(MtkRtcAcpiClearEvent,Generation+1,&Events)==EFI_NOT_FOUND);
  CHECK(PmicEventRequest(MtkRtcAcpiClearEvent,Generation,&Events)==EFI_SUCCESS);
  CHECK(!Events.Generation && !Events.Flags && Events.KeyStatus==0x8005);
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Time)==EFI_SUCCESS && !Enabled && !Pending);

  // Clearing a stale SCK parent indication does not fabricate an alarm.
  SckPending=MTK_RTC_SCK_ALARM;
  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,RouteToken,&Events)==EFI_SUCCESS);
  CHECK(!Events.Flags && !Events.Generation && Events.KeyStatus==0x8005);
  CHECK(Events.Summary==(PMIC_PSC_PENDING|BIT4) && ChildStatusReads==3 && SckAcks==2);

  // Nor does it cost an armed alarm: mt6358_irq_sp_handler acknowledges the
  // parent after the child handler, whatever that one found.
  FireOnArm=FALSE;
  CHECK(LibSetWakeupTime(TRUE,&Target)==EFI_SUCCESS);
  SckPending=MTK_RTC_SCK_ALARM;
  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,RouteToken,&Events)==EFI_SUCCESS);
  CHECK(!Events.Flags && !Events.Generation && !SckPending && SckAcks==3);
  CHECK(ALARM_WORD(MTK_RTC_IRQ_ENABLE)==MTK_RTC_ALARM_ONESHOT);

  // An alarm between the cause read and that acknowledgement is not lost.
  SckPending=MTK_RTC_SCK_ALARM;
  FireBeforeAck=TRUE;
  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,RouteToken,&Events)==EFI_SUCCESS);
  CHECK(Events.Flags==(MTK_RTC_EVENT_PENDING|MTK_RTC_EVENT_SERVICED) && Events.Generation==Generation+1);
  CHECK(!SckPending && !AlarmLatch && !(ALARM_WORD(MTK_RTC_IRQ_ENABLE)&MTK_RTC_ALARM_ONESHOT));
  CHECK(PmicEventRequest(MtkRtcAcpiClearEvent,Events.Generation,&Events)==EFI_SUCCESS);

  // A wrong PMIC trigger disqualifies event servicing, not the RTC calendar.
  INT32 Length;
  INT32 Node=FdtPathOffset(Fdt,"/soc/pwrap@10026000/mt6366");
  UINT8 *Interrupts=(UINT8 *)FdtGetProp(Fdt,Node,"interrupts",&Length);
  CHECK(Interrupts && Length>=16 && Interrupts[7]==4);
  Interrupts[7]=1;
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK(mRtcAcpiEnabled && !mRtcPmicEventRoute && !AcpiHandoff.PmicRoute && !AcpiHandoff.TimerAbi);
  CHECK(AcpiHandoff.Signature==MTK_RTC_ACPI_HANDOFF_SIGNATURE);
  CHECK(PmicEventRequest(MtkRtcAcpiReadPmicEvents,0,&Events)==EFI_UNSUPPORTED && !Commands);
  ReadCalendar();
  Interrupts[7]=4;
}

static EFI_STATUS TadRequest(UINT32 Command, UINT32 Input, UINT32 *Result) {
  MTK_RTC_TAD_REQUEST Request={
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE,.Length=sizeof(Request),.Command=Command,
    .Data.Value=Input
  };
  EFI_STATUS Status=Send(&Request);
  if (!EFI_ERROR(Status)) {
    CHECK(!Request.Reserved && !Request.Data.Reserved[0] && !Request.Data.Reserved[1] && !Request.Data.Reserved[2]);
    if (Result) *Result=Request.Data.Value;
  }
  return Status;
}

static VOID PmicTad(VOID *Fdt) {
  EFI_TIME Date={.Year=2028,.Month=2,.Day=28,.Hour=23,.Minute=59,.Second=59};
  EFI_TIME Alarm={0};
  BOOLEAN Enabled,Pending;
  MTK_RTC_PMIC_EVENTS Events;
  UINT32 Value=0,Token,Generation;
  unsigned Before;

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK(AcpiHandoff.TimerAbi==MTK_RTC_ACPI_TIMER_ABI);
  mPowerLock=1;
  CHECK(TadRequest(MtkRtcTadGetAbi,0,&Value)==EFI_SUCCESS && Value==MTK_RTC_ACPI_TIMER_ABI);
  CHECK(!Commands && mPowerLock==1);
  mPowerLock=0;

  MTK_RTC_TAD_REQUEST Bad={
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE,.Length=sizeof(Bad),.Command=MtkRtcTadSetTimer,
    .Data={.Value=8,.Reserved={0,0,1}}
  };
  CHECK(MtkRtcPrmHandler(&Bad,&mContextBuffers[2])==EFI_INVALID_PARAMETER && !Commands);
  CHECK(TadRequest(MtkRtcTadGetTimer,1,NULL)==EFI_INVALID_PARAMETER && !Commands);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==MTK_RTC_TAD_DISABLED);
  CHECK(TadRequest(MtkRtcTadSetTimer,8,NULL)==EFI_NOT_READY);
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  Token=Events.Generation;
  CHECK(Token&MTK_RTC_ROUTE_TOKEN);

  CHECK(LibSetTime(&Date)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadSetTimer,8,NULL)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==8);
  CHECK(!(ALARM_WORD(MTK_RTC_POWERON_FLAGS)&MTK_RTC_POWERON_VALID));
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Alarm)==EFI_SUCCESS && Enabled && !Pending);
  CHECK(Alarm.Year==2028 && Alarm.Month==2 && Alarm.Day==29 && Alarm.Hour==0 && Alarm.Second==7);

  Date.Year=2032;
  CHECK(LibSetTime(&Date)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==8);
  CHECK(LibGetWakeupTime(&Enabled,&Pending,&Alarm)==EFI_SUCCESS && Enabled && !Pending);
  CHECK(Alarm.Year==2032 && Alarm.Month==2 && Alarm.Day==29 && Alarm.Hour==0 && Alarm.Second==7);
  CHECK(!(ALARM_WORD(MTK_RTC_POWERON_FLAGS)&MTK_RTC_POWERON_VALID));
  CHECK(TadRequest(MtkRtcTadSetPolicy,37,NULL)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetPolicy,0,&Value)==EFI_SUCCESS && Value==37);

  ALARM_WORD(MTK_RTC_IRQ_STATUS)=MTK_RTC_ALARM_STATUS;
  SckPending=MTK_RTC_SCK_ALARM;
  PscPending=5;
  Before=ChildStatusReads;
  CHECK(TadRequest(MtkRtcTadGetWakeStatus,0,&Value)==EFI_SUCCESS && Value==MTK_RTC_TAD_EXPIRED);
  CHECK(ChildStatusReads==Before && PscPending==5);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==MTK_RTC_TAD_DISABLED);
  CHECK(TadRequest(MtkRtcTadGetPolicy,0,&Value)==EFI_SUCCESS && Value==MTK_RTC_TAD_DISABLED);
  CHECK(PmicEventRequest(MtkRtcAcpiServiceRtcEvent,Token,&Events)==EFI_SUCCESS);
  Generation=Events.Generation;
  CHECK(Generation && Events.KeyStatus==5 && ChildStatusReads==Before+1);
  CHECK(TadRequest(MtkRtcTadMarkWake,Generation+1,NULL)==EFI_NOT_FOUND);
  CHECK(TadRequest(MtkRtcTadMarkWake,Generation,NULL)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetWakeStatus,0,&Value)==EFI_SUCCESS &&
        Value==(MTK_RTC_TAD_EXPIRED|MTK_RTC_TAD_WOKE));
  CHECK(TadRequest(MtkRtcTadClearWakeStatus,0,NULL)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetWakeStatus,0,&Value)==EFI_SUCCESS && Value==0 && PscPending==5);
  CHECK(TadRequest(MtkRtcTadMarkWake,Generation,NULL)==EFI_NOT_FOUND);

  CHECK(TadRequest(MtkRtcTadSetTimer,0,NULL)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==1);
  CHECK(TadRequest(MtkRtcTadSetTimer,MTK_RTC_TAD_DISABLED,NULL)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==MTK_RTC_TAD_DISABLED);
  CHECK(PmicEventRequest(MtkRtcAcpiReleaseEventRoute,Token,&Events)==EFI_SUCCESS);
  CHECK(PscPending==5 && !(ALARM_WORD(MTK_RTC_POWERON_FLAGS)&MTK_RTC_POWERON_VALID));
}

static EFI_STATUS BatteryTripRequest(UINT32 Command,MTK_PMIC_BATTERY_TRIP *Data) {
  MTK_PMIC_BATTERY_TRIP_REQUEST Request={
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE,.Length=sizeof(Request),.Command=Command,.Data=*Data
  };
  EFI_STATUS Status=Send(&Request);
  if (!EFI_ERROR(Status)) *Data=Request.Data;
  return Status;
}

static VOID PmicBatteryTripEvents(VOID *Fdt) {
  static CONST UINT16 Inherited[]={0x1551,0x2662,0x3773,0x4884};
  MTK_PMIC_BATTERY_TRIP Trip={.Program={.LowMahTenth=100,.HighMahTenth=200}};
  MTK_RTC_PMIC_EVENTS Events;
  UINT32 Token,Generation;
  unsigned Before;

  Boot(Fdt,ALL_SERVICES);
  CHECK(BatteryTripRequest(MtkPmicBatteryTripProgram,&Trip)==EFI_UNSUPPORTED && !Commands);
  EnterRuntime(TRUE);
  CopyMem(BatteryThresholds,Inherited,sizeof(Inherited));
  CarValue=(UINT32)(INT32)-170000;
  /* BAT1_L is on and pending from an earlier OS; bit 3 is somebody else's. */
  BmEnable=TEST_BAT1_LOW|BIT3;
  BmPending=TEST_BAT1_LOW|BIT3;
  Before=Writes;
  mPmicBroker.GaugeLeaseToken=11;
  CHECK(BatteryTripRequest(MtkPmicBatteryTripProgram,&Trip)==EFI_NOT_READY && Writes==Before);
  mPmicBroker.GaugeLeaseToken=0;

  CHECK(BatteryTripRequest(MtkPmicBatteryTripProgram,&Trip)==EFI_SUCCESS);
  Token=Trip.Program.Token;
  CHECK(Token && BmEnable==(TEST_BAT1_MASK|BIT3) && BmPending==BIT3 && !FgControl);
  BmAcknowledged=0;
  CHECK((((UINT32)BatteryThresholds[1]<<16)|BatteryThresholds[0])==(UINT32)(INT32)(-170000-93435));
  CHECK((((UINT32)BatteryThresholds[3]<<16)|BatteryThresholds[2])==(UINT32)(INT32)(-170000+186871));
  Before=Writes;
  Trip.Program.Token=0;
  CHECK(BatteryTripRequest(MtkPmicBatteryTripProgram,&Trip)==EFI_SUCCESS &&
        Trip.Program.Token==Token && Writes==Before);

  BmPending|=TEST_BAT1_LOW;
  SckPending=MTK_RTC_SCK_ALARM;
  PscPending=5;
  CHECK(PmicEventRequest(MtkRtcAcpiReadPmicEvents,0,&Events)==EFI_SUCCESS &&
        Events.Summary==(PMIC_BM_PENDING|PMIC_SCK_PENDING|PMIC_PSC_PENDING));

  Trip=(MTK_PMIC_BATTERY_TRIP){0};
  mRtc.WriteFault=TRUE; /* The gauge owner's IRQ service stays available. */
  CHECK(BatteryTripRequest(MtkPmicBatteryTripService,&Trip)==EFI_SUCCESS);
  CHECK(Trip.Event.Token==Token && Trip.Event.Generation && Trip.Event.Causes==MTK_BATTERY_TRIP_LOW &&
        Trip.Event.Summary==(PMIC_BM_PENDING|PMIC_SCK_PENDING|PMIC_PSC_PENDING));
  CHECK(BmEnable==(TEST_BAT1_HIGH|BIT3) && BmPending==BIT3 &&
        BmAcknowledged==TEST_BAT1_LOW && PscPending==5 && SckPending==MTK_RTC_SCK_ALARM);
  Generation=Trip.Event.Generation;
  Before=Writes;
  Trip=(MTK_PMIC_BATTERY_TRIP){0};
  CHECK(BatteryTripRequest(MtkPmicBatteryTripRead,&Trip)==EFI_SUCCESS && Writes==Before &&
        Trip.Event.Generation==Generation && Trip.Event.Causes==MTK_BATTERY_TRIP_LOW);
  Trip=(MTK_PMIC_BATTERY_TRIP){.Event={.Token=Token,.Generation=Generation+1}};
  CHECK(BatteryTripRequest(MtkPmicBatteryTripAcknowledge,&Trip)==EFI_NOT_FOUND);
  Trip.Event.Generation=Generation;
  CHECK(BatteryTripRequest(MtkPmicBatteryTripAcknowledge,&Trip)==EFI_SUCCESS && !Trip.Event.Generation);

  Trip=(MTK_PMIC_BATTERY_TRIP){.Program={.Token=Token}};
  CHECK(BatteryTripRequest(MtkPmicBatteryTripRelease,&Trip)==EFI_SUCCESS && !Trip.Event.Token);
  CHECK(BmEnable==BIT3 && BmPending==BIT3 && !memcmp(BatteryThresholds,Inherited,sizeof(Inherited)));
  Before=Writes;
  Trip=(MTK_PMIC_BATTERY_TRIP){.Program={.Token=Token}};
  CHECK(BatteryTripRequest(MtkPmicBatteryTripRelease,&Trip)==EFI_SUCCESS && Writes==Before);
}

/* mt6358_irq_init clears all enables of the eight groups (mt6366/core.h). */
static VOID InterruptHandOver(VOID *Fdt) {
  static CONST UINT16 Enables[]={0x1318,0x1A50,0x1A56,0x0910,0x052E,0x0C32,0x0C38,0x0F92,0x2228,0x0188};
  for (unsigned Case=0;Case<3;Case++) {
    INT32 Length;
    INT32 Node=FdtPathOffset(Fdt,"/soc/pwrap@10026000/mt6366");
    UINT8 *Interrupts=(UINT8 *)FdtGetProp(Fdt,Node,"interrupts",&Length);
    Interrupts[7]=Case==1?1:4;
    Boot(Fdt,ALL_SERVICES);
    PmicPresent=Case!=2;
    EnterRuntime(TRUE);
    CHECK(mRtcAcpiEnabled && mRtcPmicEventRoute==(Case!=1));
    unsigned Cleared=0;
    for (UINTN I=0;I<ARRAY_SIZE(BootEnables);I++) Cleared+=!BootEnables[I];
    CHECK(Cleared==(Case?0:ARRAY_SIZE(Enables)));
    for (UINTN I=0;!Case && I<ARRAY_SIZE(Enables);I++) CHECK(!BootEnables[Enables[I]/2]);
    Interrupts[7]=4;
  }
}

static MTK_RTC_ACPI_BUFFER Request32(UINT32 Command, UINT32 Value) {
  MTK_RTC_ACPI_BUFFER Request={
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE, .Length=sizeof(Request), .Command=Command,
    .Reserved=MTK_RTC_STEP_FIRST
  };
  CopyMem(&Request.Time,&Value,sizeof(Value));
  return Request;
}

static VOID StepContract(VOID *Fdt) {
  static CONST MTK_RTC_ACPI_TIME Date={.Year=2026,.Month=1,.Day=2,.Hour=3,.Minute=4,.Second=5};
  MTK_RTC_ACPI_BUFFER First, Second;
  MTK_PMIC_BATTERY_TRIP Trip={.Program={.LowMahTenth=100,.HighMahTenth=200}};
  MTK_RTC_PMIC_EVENTS Events;
  EFI_TIME Time={.Year=2026,.Month=1,.Day=2,.TimeZone=EFI_UNSPECIFIED_TIMEZONE};
  UINT64 Started;
  UINT32 Ticket, Value;

  // Detection touches nothing. Firmware before steps refuses the flag, and
  // this one refuses a flag it does not know.
  StepMode=TRUE;
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  First=Request32(MtkRtcTadGetAbi,0);
  mPowerLock=1;
  CHECK(MtkRtcPrmHandler(&First,&mContextBuffers[2])==EFI_SUCCESS && !First.Reserved);
  CopyMem(&Value,&First.Time,sizeof(Value));
  CHECK(Value==MTK_RTC_ACPI_TIMER_ABI);
  // The holder of the PMIC lock only delays a request.
  First=Request32(MtkRtcAcpiGetTime,0);
  CHECK(MtkRtcPrmHandler(&First,&mContextBuffers[2])==EFI_SUCCESS && First.Reserved && mPowerLock==1);
  mPowerLock=0;
  First.Reserved=2;
  CHECK(Step(&First)==EFI_INVALID_PARAMETER && !Commands);
  First.Reserved=MTK_RTC_STEP_FIRST;
  mPowerCore.WacsStage=1;
  CHECK(Step(&First)==EFI_SUCCESS && First.Reserved && !Commands);
  mPowerCore.WacsStage=0;
  CHECK(Finish(&First,NULL)==EFI_SUCCESS && First.Time.Second==59 && Commands==8);

  // Stock waits one second for a commit. 900 ms is slow, longer is a fault.
  BusyNs=900000000;
  First=Request32(MtkRtcAcpiSetTime,0);
  First.Time=Date;
  Started=TimeNs;
  CHECK(Finish(&First,Peers)==EFI_SUCCESS && TimeNs-Started>=BusyNs && !mRtc.WriteFault);
  BusyNs=5000000000;
  First.Reserved=MTK_RTC_STEP_FIRST;
  Started=TimeNs;
  CHECK(Finish(&First,Peers)==EFI_TIMEOUT && mRtc.WriteFault);
  CHECK(TimeNs-Started>=1000000000 && TimeNs-Started<1010000000);
  BusyNs=0;
  TimeNs=BusyUntilNs;
  First.Reserved=MTK_RTC_STEP_FIRST;
  CHECK(Finish(&First,Peers)==EFI_SUCCESS && !mRtc.WriteFault && !memcmp(Calendar,Shadow,sizeof(Calendar)));

  // The PMIC answers the read-to-clear cause between two calls and UFS takes
  // the channel before the driver is back. The alarm is not lost.
  CHECK(PmicEventRequest(MtkRtcAcpiAcquireEventRoute,0,&Events)==EFI_SUCCESS);
  FireAlarm();
  StuckRead=MTK_RTC_IRQ_STATUS;
  First=Request32(MtkRtcAcpiServiceRtcEvent,0);
  CopyMem((UINT8 *)&First.Time+OFFSET_OF(MTK_RTC_PMIC_EVENTS,Generation),&Events.Generation,4);
  while (Machine!=4) CHECK(Step(&First)==EFI_SUCCESS && First.Reserved);
  CHECK(ChildStatusReads==1);
  StuckRead=0;
  Machine=6;
  CheckPeers(FALSE);
  CHECK(!Machine);
  CHECK(Finish(&First,Peers)==EFI_SUCCESS && ChildStatusReads==1 && !AlarmLatch && mRtc.LatchedEvent==1);

  // Without an answer, the 50 ms of pwrap_wait_for_state end the request.
  First=Request32(MtkRtcAcpiGetTime,0);
  StuckRead=MTK_RTC_SECONDS;
  Started=TimeNs;
  CHECK(Finish(&First,NULL)==EFI_TIMEOUT && TimeNs-Started>=50000000 && TimeNs-Started<52000000);
  StuckRead=Machine=0;

  // One request at a time. Another caller waits, whole requests are refused.
  First=Request32(MtkRtcTadSetTimer,100);
  CHECK(Step(&First)==EFI_SUCCESS && (First.Reserved&MTK_RTC_STEP_TICKET));
  Ticket=First.Reserved;
  Second=Request32(MtkRtcTadSetTimer,200);
  Value=Commands;
  CHECK(Step(&Second)==EFI_SUCCESS && Second.Reserved==MTK_RTC_STEP_FIRST && Commands==Value);
  Second.Reserved=0;
  CHECK(Step(&Second)==EFI_NOT_READY && Commands==Value);
  CHECK(LibSetTime(&Time)==EFI_NOT_READY && Commands==Value);
  // A caller that stays away for a second loses its place and starts over.
  // Reading the clock does not need the place.
  TimeNs+=999000000;
  Second.Reserved=MTK_RTC_STEP_FIRST;
  CHECK(Step(&Second)==EFI_SUCCESS && Second.Reserved==MTK_RTC_STEP_FIRST);
  TimeNs+=2000000;
  CHECK(LibGetTime(&Time,NULL)==EFI_SUCCESS && mRtcJob.Ticket==Ticket);
  CHECK(Step(&Second)==EFI_SUCCESS && (Second.Reserved&MTK_RTC_STEP_TICKET) && Second.Reserved!=Ticket);
  CHECK(Step(&First)==EFI_SUCCESS && First.Reserved==MTK_RTC_STEP_FIRST);
  CHECK(Finish(&Second,Peers)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==200);
  First.Reserved=Ticket;
  CHECK(Finish(&First,Peers)==EFI_SUCCESS);
  CHECK(TadRequest(MtkRtcTadGetTimer,0,&Value)==EFI_SUCCESS && Value==100);

  // Every wait and every retry in one request: a restage, an expired alarm,
  // a clock that ticks during most reads and a deadline that passes twice.
  FireAlarm();
  ALARM_SHADOW(MTK_RTC_POWERON_FLAGS)=ALARM_WORD(MTK_RTC_POWERON_FLAGS)|=MTK_RTC_POWERON_VALID;
  mRtc.WriteFault=TRUE;
  Calendar[0]=Shadow[0]=5;
  SecondsReads=0;
  TickOften=TRUE;
  // On a slow core running through the finished accesses again takes a while.
  ReplayNs=70000;
  First=Request32(MtkRtcTadSetTimer,3);
  CHECK(Finish(&First,NULL)==EFI_INVALID_PARAMETER && !mRtc.WriteFault && !AlarmLatch);
  ReplayNs=0;
  CHECK(!(ALARM_WORD(MTK_RTC_IRQ_ENABLE)&MTK_RTC_ALARM_ONESHOT));
  CHECK(mRtcJob.Count>250 && mRtcJob.Count<RTC_STEP_ACCESSES);
  TickOften=FALSE;

  // pre_gauge_update gives up after 1000 reads. The gauge client gets the
  // latch only between trip requests.
  MTK_PMIC_BATTERY_TRIP_REQUEST Program={
    .Signature=MTK_RTC_ACPI_BUFFER_SIGNATURE,.Length=sizeof(Program),.Command=MtkPmicBatteryTripProgram,
    .Reserved=MTK_RTC_STEP_FIRST,.Data=Trip
  };
  CopyMem(&Second,&Program,sizeof(Second));
  LatchStuck=TRUE;
  CHECK(Finish(&Second,Peers)==EFI_TIMEOUT && FgReads==1003 && !FgControl);
  LatchStuck=FALSE;
  CopyMem(&Second,&Program,sizeof(Second));
  CHECK(Step(&Second)==EFI_SUCCESS && Second.Reserved);
  TimeNs+=1000000;
  MTK_PMIC_BROKER_REQUEST Lease={
    .Size=sizeof(Lease),.Version=MTK_PMIC_BROKER_VERSION_GAUGE,.Operation=MtkPmicBrokerAcquireGaugeLease
  }, Granted=Lease;
  CHECK(MtkPmicPrmHandler(&Lease,&mContextBuffers[1])==EFI_SUCCESS && Lease.Result==MtkPmicBrokerResultBusy);
  CHECK(!mPmicBroker.GaugeLeaseToken);
  CHECK(Finish(&Second,Peers)==EFI_SUCCESS && BmEnable==TEST_BAT1_MASK && !FgControl);
  CHECK(MtkPmicPrmHandler(&Granted,&mContextBuffers[1])==EFI_SUCCESS);
  CHECK(Granted.Result!=MtkPmicBrokerResultBusy && mPmicBroker.GaugeLeaseToken);
  CHECK(BatteryTripRequest(MtkPmicBatteryTripService,&(MTK_PMIC_BATTERY_TRIP){0})==EFI_SUCCESS);

  // The ACPI method sees the same reply in its own buffer.
  StepMode=TRUE;
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  StepMode=FALSE;
  BusyNs=5000000;
  AmlView=*(MTK_RTC_ACPI_BUFFER *)AcpiPage;
  AmlView.Command=MtkRtcAcpiSetTime;
  AmlView.Reserved=MTK_RTC_STEP_FIRST;
  AmlView.Time=Date;
  ModelAmlCache=TRUE;
  for (Value=0;AmlView.Reserved;Value++) {
    CHECK(MtkRtcAmlPrmHandler(AcpiPage,&mContextBuffers[3])==EFI_SUCCESS && Value<100);
    TimeNs+=1000000;
  }
  CHECK(Value>5 && Calendar[0]==5 && Calendar[6]==58 && TriggerCount==1);
}

int main(int argc, char **argv) {
  static const EFI_TIME Date={.Year=2026,.Month=1,.Day=2,.Hour=3,.Minute=4,.Second=5,
                             .TimeZone=EFI_UNSPECIFIED_TIMEZONE};
  EFI_TIME Time=Date;
  CHECK(argc==2);
  FILE *File=fopen(argv[1],"rb");
  CHECK(File && fseek(File,0,SEEK_END)==0);
  long Length=ftell(File);
  CHECK(Length>0 && fseek(File,0,SEEK_SET)==0);
  VOID *Fdt=malloc((size_t)Length);
  CHECK(Fdt && fread(Fdt,1,(size_t)Length,File)==(size_t)Length);
  CHECK(fclose(File)==0);

  AcpiCalendar(Fdt);
  AcpiMailbox(Fdt);
  RuntimeWakeAlarm(Fdt);
  InterruptHandOver(Fdt);
  for (unsigned Mode=0;Mode<2;Mode++) {
    StepMode=Mode!=0;
    PmicRtcEvents(Fdt);
    PmicRtcRouteLease(Fdt);
    PmicTad(Fdt);
    PmicBatteryTripEvents(Fdt);
  }
  StepMode=FALSE;
  StepContract(Fdt);
  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(FALSE);
  CHECK(Published->RuntimeServicesSupported==ALL_SERVICES);
  ReadCalendar();
  CHECK(Commands==8 && Clears==8 && !Writes);
  EFI_TIME_CAPABILITIES Capability;
  CHECK(LibGetTime(&Time,&Capability)==EFI_SUCCESS && Commands==16);
  CHECK(Capability.Resolution==1 && Capability.Accuracy==MAX_UINT32 && !Capability.SetsToZero);
  CHECK(LibGetTime(NULL,NULL)==EFI_INVALID_PARAMETER && Commands==16);

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  CHECK(Conversions==3 && ConversionsToVirtual==2);
  Rollovers=1;
  ReadCalendar();
  CHECK(Commands==16 && Clears==16 && SecondsReads==4);
  Time=Date;
  Time.Day=0;
  CHECK(LibSetTime(&Time)==EFI_INVALID_PARAMETER && Commands==16);
  Time=Date;
  BusyAtEntry=TRUE;
  CHECK(LibSetTime(&Time)==EFI_NOT_READY && !Writes && !mRtc.WriteFault);
  BusyAtEntry=FALSE;
  BusyAfterTrigger=2;
  CHECK(LibSetTime(&Time)==EFI_SUCCESS && Writes==8 && TriggerCount==1 && !mRtc.WriteFault);
  CHECK(TimeNs==2U*MTK_RTC_STOCK_POLL_US*1000U && Commands==29 && Clears==21);
  CHECK(LibGetTime(&Time,NULL)==EFI_SUCCESS);
  CHECK(Time.Year==Date.Year && Time.Month==Date.Month && Time.Day==Date.Day &&
        Time.Hour==Date.Hour && Time.Minute==Date.Minute && Time.Second==Date.Second);

  for (unsigned Case=0;Case<4;Case++) {
    Boot(Fdt,ALL_SERVICES);
    if (Case==0) RuntimeMapped=FALSE;
    if (Case==1) Provider=NULL;
    if (Case>=2) FailConversion=Case-1;
    EnterRuntime(TRUE);
    CHECK(!(Published->RuntimeServicesSupported&CALENDAR_SERVICES));
    CHECK(LibGetTime(&Time,NULL)==EFI_UNSUPPORTED && LibSetTime(&Time)==EFI_UNSUPPORTED && !Commands);
    CHECK(Conversions==(Case==3?3:Case==2?1:0));
    CHECK((Published->RuntimeServicesSupported&WAKE_SERVICES)==(Case==3?WAKE_SERVICES:0));
  }

  Boot(Fdt,ALL_SERVICES);
  FailConversion=3;
  EnterRuntime(TRUE);
  CHECK((Published->RuntimeServicesSupported&TIME_SERVICES)==CALENDAR_SERVICES);
  CHECK(LibSetWakeupTime(FALSE,NULL)==EFI_UNSUPPORTED && !Commands);
  ReadCalendar();

  Boot(Fdt,ALL_SERVICES&~EFI_RT_SUPPORTED_SET_TIME&~EFI_RT_SUPPORTED_SET_VARIABLE);
  EnterRuntime(TRUE);
  CHECK(Published->RuntimeServicesSupported&EFI_RT_SUPPORTED_GET_TIME);
  CHECK(!(Published->RuntimeServicesSupported&(EFI_RT_SUPPORTED_SET_TIME|EFI_RT_SUPPORTED_SET_VARIABLE)));
  CHECK(LibSetTime(&Time)==EFI_UNSUPPORTED && !Commands);
  ReadCalendar();

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  mPowerLock=1;
  CHECK(LibGetTime(&Time,NULL)==EFI_NOT_READY && !Commands && mPowerLock==1);
  mPowerLock=0;
  mPowerCore.WacsStage=1;
  CHECK(LibGetTime(&Time,NULL)==EFI_NOT_READY && !Commands && !mPowerLock);
  mPowerCore.WacsStage=0;
  Machine=6;
  UINT64 Started = TimeNs;
  CHECK(LibGetTime(&Time,NULL)==EFI_TIMEOUT && Clears==1 && !Commands && !Machine);
  CHECK(TimeNs-Started==50000000ULL);
  Clears=0;
  InitDone=MAX_UINT32;
  CHECK(LibGetTime(&Time,NULL)==EFI_NOT_READY && !Commands);
  InitDone=1;

  StallRead=1;
  Started = TimeNs;
  CHECK(LibGetTime(&Time,NULL)==EFI_TIMEOUT && Commands==1 && !Clears);
  CHECK(TimeNs-Started==50000000ULL);
  CheckPeers(TRUE);
  CHECK(!Clears && Commands==1 && mRtcWacsPending);
  Machine=6;
  CheckPeers(FALSE);
  CHECK(Clears==1 && Commands==1 && !mRtcWacsPending);
  ReadCalendar();
  CHECK(Clears==9 && Commands==9);

  /* A timed-out read can be lost by the controller and go straight to
   * idle. Absent WFVLDCLR must not keep the other handlers blocked. */
  StallRead=Commands+1;
  CHECK(LibGetTime(&Time,NULL)==EFI_TIMEOUT && mRtcWacsPending);
  Machine=0;
  CheckPeers(FALSE);
  CHECK(!mRtcWacsPending);
  ReadCalendar();

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  StallWrite=2;
  Time=Date;
  CHECK(LibSetTime(&Time)==EFI_TIMEOUT && Writes==2 && !TriggerCount && mRtc.WriteFault);
  CheckPeers(TRUE);
  Machine=0;
  CheckPeers(FALSE);
  CHECK(Commands==3 && Clears==1 && Writes==2 && !TriggerCount);
  /* The failed write is not a latch: reads go on, and the next write
   * restages the live calendar before its own commit. */
  CHECK(LibGetTime(&Time,NULL)==EFI_SUCCESS && mRtc.WriteFault && !TriggerCount);
  Time=Date;
  CHECK(LibSetTime(&Time)==EFI_SUCCESS && TriggerCount==2 && !mRtc.WriteFault);
  CHECK(!memcmp(Calendar,Shadow,sizeof(Calendar)));

  Boot(Fdt,ALL_SERVICES);
  EnterRuntime(TRUE);
  BusyAfterTrigger=200000;
  CHECK(LibSetTime(&Time)==EFI_TIMEOUT && TimeNs==1000000000ULL && TriggerCount==1);
  CHECK(mRtc.WriteFault && !Machine);
  CheckPeers(FALSE);

  /* A boot write that failed is handed to the runtime owner at exit: time
   * services are still published, and the first runtime write restages. */
  Boot(Fdt,ALL_SERVICES);
  mRtcWriteFault=TRUE;
  EnterRuntime(TRUE);
  CHECK(!mRtcWriteFault && mRtc.WriteFault && mRtcRuntimeAccess && mRtcRuntimeWakeAccess);
  CHECK((Published->RuntimeServicesSupported&TIME_SERVICES)==TIME_SERVICES);
  CHECK(LibGetTime(&Time,NULL)==EFI_SUCCESS && !TriggerCount && mRtc.WriteFault);
  Time=Date;
  CHECK(LibSetTime(&Time)==EFI_SUCCESS && TriggerCount==2 && !mRtc.WriteFault);
  CHECK(!memcmp(Calendar,Shadow,sizeof(Calendar)));
  free(Fdt);
  printf("Runtime RTC: %u checks passed (EFI events, mapped time, clock and alarm commits, WACS2 ownership)\n",Checks);
  return 0;
}
