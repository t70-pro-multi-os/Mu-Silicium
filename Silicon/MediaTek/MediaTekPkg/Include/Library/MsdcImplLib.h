#ifndef _MSDC_IMPL_LIB_H_
#define _MSDC_IMPL_LIB_H_

typedef struct {
  UINT32 HostMask;
  BOOLEAN ReadOnly;
  UINT32 MaxClockHz;
  BOOLEAN UseTop;
  UINT32 MsdcPadTuneReg;
  UINT32 TuningStep[2];
  BOOLEAN AsyncFifo;
  BOOLEAN BusyCheck;
  BOOLEAN StopClkFix;
  BOOLEAN EnhanceRx;
  // Slot 1: PowerControl power-cycles the card and SetIoVoltage works.
  BOOLEAN Sd18V;
  // Restrict writable SD slots to the audited block command set.
  BOOLEAN SdBlockWritesOnly;
} MSDC_PLATFORM_INFO;

EFI_STATUS
GetSourceClockRate (
  UINT32 Index,
  UINTN *Hz
  );

EFI_STATUS
SourceClockControl (
  UINT32 Index,
  BOOLEAN Enable
  );

EFI_STATUS
ClockControl (
  UINT32 Index,
  BOOLEAN Enable
  );

EFI_STATUS
PowerControl (
  UINT32 Index,
  BOOLEAN Enable
  );

// Lowers the signal voltage of a powered card slot. Only a power cycle by
// PowerControl raises it again.
EFI_STATUS
SetIoVoltage (
  UINT32 Index,
  UINT32 Uv
  );

EFI_STATUS
InitGpio (
  UINT32 Index
  );

EFI_STATUS
GetCardPresent (UINT32 Index, BOOLEAN *Present);

extern MSDC_PLATFORM_INFO gPlatformInfo;

#endif /* _MSDC_IMPL_LIB_H_ */