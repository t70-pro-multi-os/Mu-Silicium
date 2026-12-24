#include <Uefi.h>
#include <Library/MsdcImplLib.h>

MSDC_PLATFORM_INFO gPlatformInfo = {
  .HostMask = 0,
};

EFI_STATUS
GetSourceClockRate (
  UINT32 Index,
  UINTN *Hz)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
SourceClockControl (
  UINT32 Index,
  BOOLEAN Enable)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
ClockControl (
  UINT32 Index,
  BOOLEAN Enable)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
PowerControl (
  UINT32 Index,
  BOOLEAN Enable)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
SetIoVoltage (
  UINT32 Index,
  UINT32 Uv)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
InitGpio (
  UINT32 Index)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
GetCardPresent (
  UINT32 Index,
  BOOLEAN *Present)
{
  return EFI_UNSUPPORTED;
}

RETURN_STATUS
EFIAPI
MsdcLibConstructor (VOID)
{
  return EFI_SUCCESS;
}
