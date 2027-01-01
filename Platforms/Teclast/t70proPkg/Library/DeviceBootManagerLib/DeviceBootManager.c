/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <Pi/PiFirmwareFile.h>
#include <Guid/EventGroup.h>
#include <Library/BootLogoLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/MtkPanelCore.h>
#include "../PlatformSecLib/RamBootWatchdog.h"
#include "DvfsrcStartup.h"
#include "ChargerMode.h"
#include "T70Setup.h"
#ifdef T70_GPU_MEMORY_MENU
#include "GpuMemoryPolicy.h"
#endif
#ifdef T70_WINDOWS_URS_AUTO
#include <Library/PcdLib.h>
#include "UsbBootProfile.h"
#endif
#include <Library/DxeServicesLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/SimpleTextOut.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/UsbIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/T70UsbBootReady.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/MtkGpio.h>

STATIC BOOLEAN mBootDevicesReady;
STATIC EFI_HANDLE mUsbBootReadyHandle;
STATIC CONST UINT32 mUsbBootReadyRevision = T70_USB_BOOT_READY_REVISION;
STATIC BOOLEAN mConnecting;
STATIC BOOLEAN mInputRescanPending, mOutputRescanPending;
STATIC EFI_EVENT mOutputNotifyEvents[2];
STATIC VOID *mOutputRegistrations[2];
STATIC BOOLEAN mOutputNotifyActive[2], mOutputNotifyStarted;
STATIC BOOLEAN mInputNotifyStarted, mInputNotifyActive, mInputServicesEnded;
STATIC EFI_EVENT mInputNotifyEvent, mInputExitEvent;
STATIC VOID *mInputRegistration;
STATIC BOOLEAN mRecoveryShellActive;
STATIC BOOLEAN mSetupActive, mSetupAttempted;
STATIC UINT32 mSetupLaunchPhase, mSetupLaunchStatus;
STATIC CONST EFI_GUID mSetupGuid = T70_SETUP_FILE_GUID;
STATIC VOID LaunchRamTrialSetup (VOID);
STATIC CONST EFI_GUID mRecoveryShellGuid = {
  0x7c04a583, 0x9e3e, 0x4f1c, {0xad,0x65,0xe0,0x52,0x68,0xd0,0xb4,0xd1}
};
// Recovery must not execute a removable medium's startup.nsh automatically.
STATIC CONST CHAR16 mRecoveryShellArguments[] = L"-nostartup";


STATIC UINT32 mRegisteredInputCount, mRegisteredOutputCount, mTraceSequence;

// Own fixed RAM record: protocol counts and booleans only, never handles,
// key contents, filenames or framebuffer contents. Protocol presence alone
// does not establish that a physical key or touch has worked.
STATIC UINT32
ProtocolHandleCount (EFI_GUID *Protocol)
{
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0;
  EFI_STATUS Status = gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) return 0;
  if (Handles != NULL) FreePool (Handles);
  return (UINT32)(Count > MAX_UINT16 ? MAX_UINT16 : Count);
}

STATIC VOID
RecordBdsProgress (UINT32 Stage)
{
  UINT32 Words[14];
  if (MmioRead64 (0x43F7F000) != 0x0000000148303754ULL ||
      MmioRead64 (0x43F7F060) != 0x0000000147503754ULL ||
      MmioRead32 (0x43F7F068) != 8 || MmioRead64 (0x43F7F070) != EFI_SUCCESS)
    return;
  if (mTraceSequence < MAX_UINT16) mTraceSequence++;
  // On-demand input may run inside SendForm; preserve the application's
  // actual entry/SendForm marker while refreshing the console counts.
  if (mSetupActive && Stage == 6) {
    UINT32 UiStage = MmioRead32 (0x43F7F810);
    if (UiStage >= 9 && UiStage <= 11) Stage = UiStage;
  }
  Words[0] = Stage; Words[1] = mTraceSequence;
  Words[2] = mRegisteredInputCount; Words[3] = mRegisteredOutputCount;
  Words[4] = ProtocolHandleCount (&gEfiAbsolutePointerProtocolGuid);
  Words[5] = ProtocolHandleCount (&gEfiSimplePointerProtocolGuid);
  Words[6] = ProtocolHandleCount (&gEfiUsbIoProtocolGuid);
  Words[7] = ProtocolHandleCount (&gEfiSimpleFileSystemProtocolGuid);
  Words[8] = ProtocolHandleCount (&gEfiGraphicsOutputProtocolGuid);
  Words[9] = gST != NULL && gST->ConsoleInHandle != NULL && gST->ConIn != NULL;
  Words[10] = gST != NULL && gST->ConsoleOutHandle != NULL && gST->ConOut != NULL;
  Words[11] = (mConnecting ? 1U : 0U) | (mRecoveryShellActive ? 2U : 0U) | (mSetupActive ? 4U : 0U);
  Words[12] = mSetupLaunchPhase; Words[13] = mSetupLaunchStatus;
  MmioWrite64 (0x43F7F800, 0);
  MmioWrite32 (0x43F7F808, 0x43F7F060U);
  MmioWrite32 (0x43F7F80C, 0);
  for (UINTN Index = 0; Index < ARRAY_SIZE (Words); Index++)
    MmioWrite32 (0x43F7F810 + Index * 4, Words[Index]);
  MemoryFence ();
  MmioWrite64 (0x43F7F800, 0x000000074C443754ULL);
  WriteBackDataCacheRange ((VOID *)(UINTN)0x43F7F800, 72);
}

STATIC VOID
RegisterConsoleHandles (IN EFI_GUID *Protocol, IN CONSOLE_TYPE ConsoleType, IN BOOLEAN Recursive)
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  EFI_DEVICE_PATH_PROTOCOL *Path;
  UINTN Count, Index;

  if (mInputServicesEnded) return;
  if (ConsoleType == ConIn) mRegisteredInputCount = 0;
  if (ConsoleType == ConOut) mRegisteredOutputCount = 0;
  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) return;
  for (Index = 0; Index < Count && !mInputServicesEnded; Index++) {
    Path = DevicePathFromHandle (Handles[Index]);
    if (mInputServicesEnded) break;
    if (Path == NULL || !IsDevicePathValid (Path, 0)) continue;
    Status = EfiBootManagerUpdateConsoleVariable (ConsoleType, Path, NULL);
    if (mInputServicesEnded) break;
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "T70 console registration failed: %r\n", Status));
    } else {
      if (ConsoleType == ConIn) {
        if (mRegisteredInputCount < MAX_UINT16) mRegisteredInputCount++;
        // ConPlatform checks ConIn when it starts; register the device path
        // first, then bind it and ConSplitter to the live system console.
        Status = gBS->ConnectController (Handles[Index], NULL, NULL, Recursive);
        if (EFI_ERROR (Status) && Status != EFI_ALREADY_STARTED)
          DEBUG ((DEBUG_WARN, "T70 input console connection failed: %r\n", Status));
      }
      if (ConsoleType == ConOut && mRegisteredOutputCount < MAX_UINT16) mRegisteredOutputCount++;
    }
  }
  if (!mInputServicesEnded) FreePool (Handles);
}

// Connect only physical, path-bearing console handles. The virtual splitter
// GOP has no device path and must not be recursively connected to itself.
STATIC VOID
ConnectConsoleProtocol (EFI_GUID *Protocol, BOOLEAN Recursive)
{
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0;
  if (mInputServicesEnded || EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles))) return;
  for (UINTN Index = 0; Index < Count && !mInputServicesEnded; Index++) {
    EFI_DEVICE_PATH_PROTOCOL *Path = DevicePathFromHandle (Handles[Index]);
    if (mInputServicesEnded) break;
    if (Path != NULL && IsDevicePathValid (Path, 0))
      (VOID)gBS->ConnectController (Handles[Index], NULL, NULL, Recursive);
  }
  if (!mInputServicesEnded) FreePool (Handles);
}

STATIC VOID
RegisterOutputConsoles (BOOLEAN Recursive)
{
  if (mInputServicesEnded) return;
  // ConPlatform reads both variables in Start, so populate both before bind.
  RegisterConsoleHandles (&gEfiSimpleTextOutProtocolGuid, ConOut, Recursive);
  RegisterConsoleHandles (&gEfiSimpleTextOutProtocolGuid, ErrOut, Recursive);
  ConnectConsoleProtocol (&gEfiSimpleTextOutProtocolGuid, Recursive);
}

STATIC VOID
DrainConsoleNotifications (BOOLEAN Recursive)
{
  UINTN Passes = 0;
  if (mConnecting || mInputServicesEnded) return;
  mConnecting = TRUE;
  do {
    BOOLEAN Input = mInputRescanPending, Output = mOutputRescanPending;
    mInputRescanPending = mOutputRescanPending = FALSE;
    if (Input) RegisterConsoleHandles (&gEfiSimpleTextInProtocolGuid, ConIn, Recursive);
    if (Output && !mInputServicesEnded) {
      ConnectConsoleProtocol (&gEfiGraphicsOutputProtocolGuid, Recursive);
      RegisterOutputConsoles (Recursive);
    }
    Passes++;
  } while ((mInputRescanPending || mOutputRescanPending) && !mInputServicesEnded && Passes < 8);
  // Keep pending work on exhaustion; do not create a self-signalling loop.
  mConnecting = FALSE;
}

STATIC VOID EFIAPI
OutputConsoleNotify (EFI_EVENT Event, VOID *Context)
{
  (VOID)Context;
  if (mInputServicesEnded) return;
  for (UINTN Index = 0; Index < 2; Index++) {
    if (Event == mOutputNotifyEvents[Index] && mOutputNotifyActive[Index]) {
      mOutputRescanPending = TRUE;
      DrainConsoleNotifications (FALSE);
      return;
    }
  }
}

STATIC VOID
StartOutputConsoleNotify (VOID)
{
  EFI_GUID *Protocols[2] = { &gEfiGraphicsOutputProtocolGuid, &gEfiSimpleTextOutProtocolGuid };
  EFI_STATUS Status;
  if (mOutputNotifyStarted || mInputServicesEnded || mInputExitEvent == NULL) return;
  mOutputNotifyStarted = TRUE;
  for (UINTN Index = 0; Index < 2; Index++) {
    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OutputConsoleNotify, NULL, &mOutputNotifyEvents[Index]);
    if (EFI_ERROR (Status)) { mOutputNotifyEvents[Index] = NULL; continue; }
    Status = gBS->RegisterProtocolNotify (Protocols[Index], mOutputNotifyEvents[Index], &mOutputRegistrations[Index]);
    if (EFI_ERROR (Status)) {
      if (!EFI_ERROR (gBS->CloseEvent (mOutputNotifyEvents[Index]))) mOutputNotifyEvents[Index] = NULL;
      continue;
    }
    mOutputNotifyActive[Index] = TRUE;
  }
}

STATIC VOID EFIAPI
InputConsoleExit (EFI_EVENT Event, VOID *Context)
{
  (VOID)Event; (VOID)Context;
  mInputServicesEnded = TRUE;
  mInputNotifyActive = FALSE;
}

STATIC VOID EFIAPI
InputConsoleNotify (EFI_EVENT Event, VOID *Context)
{
  (VOID)Context;
  if (Event != mInputNotifyEvent || !mInputNotifyActive || mInputServicesEnded) return;
  mInputRescanPending = TRUE;
  DrainConsoleNotifications (FALSE);
  if (!mConnecting && !mInputServicesEnded) RecordBdsProgress (6);
}

STATIC VOID
StartInputConsoleNotify (VOID)
{
  EFI_STATUS Status;
  if (mInputNotifyStarted || mInputServicesEnded) return;
  mInputNotifyStarted = TRUE;
  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_NOTIFY, InputConsoleExit,
                              NULL, &gEfiEventExitBootServicesGuid, &mInputExitEvent);
  if (EFI_ERROR (Status)) { mInputExitEvent = NULL; return; }
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, InputConsoleNotify,
                            NULL, &mInputNotifyEvent);
  if (EFI_ERROR (Status)) { mInputNotifyEvent = NULL; return; }
  Status = gBS->RegisterProtocolNotify (&gEfiSimpleTextInProtocolGuid,
                                        mInputNotifyEvent, &mInputRegistration);
  if (EFI_ERROR (Status)) {
    if (!EFI_ERROR (gBS->CloseEvent (mInputNotifyEvent))) mInputNotifyEvent = NULL;
    return;
  }
  mInputNotifyActive = TRUE;
}

// An interactive RAM trial has no automatic reset deadline.
STATIC BOOLEAN
ValidRamTrial (VOID)
{
  return MmioRead64 (T70_HANDOFF_BASE) == T70_HANDOFF_MAGIC &&
    MmioRead64 (T70_TRIAL_RECORD) == T70_TRIAL_MAGIC &&
    MmioRead64 (T70_TRIAL_RECORD + 8) == T70_TRIAL_INVERSE &&
    MmioRead64 (T70_TRIAL_RECORD + 24) == 2 &&
    (MmioRead32 (T70_WDT_BASE) & 1U) == 0U;
}

STATIC EFI_STATUS
PrepareRamTrialSetup (VOID)
{
  if (!ValidRamTrial ()) return EFI_NOT_READY;
  // Disable the UEFI software watchdog as well as the early hardware one.
  return gBS->SetWatchdogTimer (0, 0, 0, NULL);
}

STATIC VOID
RecordSetupLaunch (UINT32 Phase, EFI_STATUS Status)
{
  mSetupLaunchPhase = Phase;
  mSetupLaunchStatus = (UINT32)(Status & 0xFFFFU) | (EFI_ERROR (Status) ? 0x10000U : 0);
  RecordBdsProgress (5);
}

STATIC VOID
LaunchRamTrialSetup (VOID)
{
  EFI_STATUS Status;
  EFI_DEVICE_PATH_PROTOCOL *Path = NULL;
  EFI_HANDLE Image = NULL;
  if (mSetupAttempted || mSetupActive || !ValidRamTrial ()) return;
  mSetupAttempted = TRUE;
  RecordSetupLaunch (1, EFI_SUCCESS);
  Status = GetFileDevicePathFromAnyFv (&mSetupGuid, EFI_SECTION_PE32, 0, &Path);
  if (EFI_ERROR (Status)) {
    RecordSetupLaunch (2, Status);
    return;
  }
  RecordSetupLaunch (3, EFI_SUCCESS);
  // Load the FV application directly. EfiBootManagerBoot first tries to create
  // Boot#### even for a transient option; setup must not depend on that write.
  Status = gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, &Image);
  FreePool (Path);
  if (EFI_ERROR (Status)) {
    // Only SECURITY_VIOLATION may return an owned image on failure.
    // Other error outputs are not valid handles and must not be unloaded.
    if ((Status == EFI_SECURITY_VIOLATION) && (Image != NULL))
      (VOID)gBS->UnloadImage (Image);
    RecordSetupLaunch (4, Status);
    return;
  }
  RecordSetupLaunch (5, EFI_SUCCESS);
  Status = PrepareRamTrialSetup ();
  if (EFI_ERROR (Status)) {
    (VOID)gBS->UnloadImage (Image);
    RecordSetupLaunch (6, Status);
    return;
  }
  mSetupActive = TRUE;
  RecordSetupLaunch (7, EFI_SUCCESS);
  // StartImage unloads an EFI application when its entry point returns.
  Status = gBS->StartImage (Image, NULL, NULL);
  mSetupActive = FALSE;
  RecordSetupLaunch (8, Status);
}

STATIC VOID
ConnectBoardDevices (VOID)
{
  if (mConnecting || mInputServicesEnded) return;
  if (EfiGetCurrentTpl () != TPL_APPLICATION) {
    // A console wait callback must not start recursive bus enumeration.
    mInputRescanPending = TRUE;
    mOutputRescanPending = TRUE;
    return;
  }
  if (mBootDevicesReady && (mUsbBootReadyHandle == NULL)) {
    EFI_HANDLE Handle = NULL;
    EFI_STATUS Status = gBS->InstallProtocolInterface (&Handle, &gT70UsbBootReadyProtocolGuid,
                        EFI_NATIVE_INTERFACE, (VOID *)&mUsbBootReadyRevision);
    if (!EFI_ERROR (Status)) {
      mUsbBootReadyHandle = Handle;
    }
  }
  StartInputConsoleNotify ();
  StartOutputConsoleNotify ();
  mConnecting = TRUE;
  // EndOfDxe has published the verified GOP and UFS host by this point.
  // Recursive connection is required for USB HID/mass storage and for
  // UFS -> SCSI bus -> read-only LU2 BlockIo -> partition -> FAT children.
  // ScsiDiskDxe is deliberately absent: only our LU2 read-only adapter binds.
  EfiBootManagerConnectAll ();
  RegisterConsoleHandles (&gEfiSimpleTextInProtocolGuid, ConIn, TRUE);
  RegisterOutputConsoles (TRUE);
  mConnecting = FALSE;
  if (mInputRescanPending || mOutputRescanPending) DrainConsoleNotifications (TRUE);
}

EFI_HANDLE EFIAPI
DeviceBootManagerBeforeConsole (
  OUT EFI_DEVICE_PATH_PROTOCOL **DevicePath,
  OUT BDS_CONSOLE_CONNECT_ENTRY **PlatformConsoles
  )
{
  if (DevicePath != NULL) *DevicePath = NULL;
  if (PlatformConsoles != NULL) *PlatformConsoles = NULL;
  // The power-bus timer serves charging before this publishes USB host readiness.
  T70ChargerMode ();
  T70PrepareDvfsrc ();
  mBootDevicesReady = TRUE;
  RecordBdsProgress (2);
  ConnectBoardDevices ();
  RecordBdsProgress (3);
  return NULL;
}

STATIC BOOLEAN
BootPathIsUsb (IN EFI_DEVICE_PATH_PROTOCOL *Path)
{
  for (; Path != NULL && !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
    if (DevicePathType (Path) == MESSAGING_DEVICE_PATH &&
        (DevicePathSubType (Path) == MSG_USB_DP || DevicePathSubType (Path) == MSG_USB_CLASS_DP ||
         DevicePathSubType (Path) == MSG_USB_WWID_DP)) return TRUE;
  }
  return FALSE;
}

STATIC BOOLEAN mUsbFirst;

STATIC INTN EFIAPI
CompareBootPriority (IN CONST VOID *Left, IN CONST VOID *Right)
{
  CONST EFI_BOOT_MANAGER_LOAD_OPTION *L = Left, *R = Right;
  BOOLEAN LeftUsb = BootPathIsUsb (L->FilePath), RightUsb = BootPathIsUsb (R->FilePath);
  if (LeftUsb != RightUsb) return (LeftUsb != mUsbFirst) ? 1 : -1;
  return (L->OptionNumber > R->OptionNumber) - (L->OptionNumber < R->OptionNumber);
}

STATIC BOOLEAN
HaveUsbBootOption (VOID)
{
  EFI_BOOT_MANAGER_LOAD_OPTION *Options;
  UINTN Count, Index;
  BOOLEAN Found = FALSE;
  Options = EfiBootManagerGetLoadOptions (&Count, LoadOptionTypeBoot);
  for (Index = 0; Index < Count && !Found; Index++)
    Found = BootPathIsUsb (Options[Index].FilePath);
  if (Options != NULL) EfiBootManagerFreeLoadOptions (Options, Count);
  return Found;
}

// Restore only the enable signal for LK's already-powered panel. This is
// display handoff, not charging policy: do not set mux/direction, cycle the
// panel rails, poll battery telemetry, or blank a screen LK left lit.
STATIC BOOLEAN
LkPanelOutputMatches (MTK_GPIO_PROTOCOL *Gpio, UINT32 Pin, BOOLEAN Expected)
{
  BOOLEAN Output;
  BOOLEAN High;
  UINTN ModeReg = 0x10005300U + (Pin / 8U) * 0x10U;
  UINTN Shift = (Pin % 8U) * 4U;

  return ((MmioRead32 (ModeReg) >> Shift) & 7U) == 0 &&
         !EFI_ERROR (Gpio->GetDir (Pin, &Output)) && Output &&
         !EFI_ERROR (Gpio->GetState (Pin, &High)) && (High == Expected);
}

STATIC VOID
RestoreLkLogoBacklight (VOID)
{
  STATIC CONST UINT32 Rails[] = {
    MTK_PANEL_GPIO_AVDD, MTK_PANEL_GPIO_VDD18, MTK_PANEL_GPIO_VDD33,
    MTK_PANEL_GPIO_AVEE, MTK_PANEL_GPIO_VDD12
  };
  MTK_GPIO_PROTOCOL *Gpio = NULL;

  if (EFI_ERROR (gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Gpio)) ||
      Gpio == NULL || Gpio->GetDir == NULL || Gpio->GetState == NULL || Gpio->SetState == NULL ||
      !LkPanelOutputMatches (Gpio, MTK_PANEL_GPIO_BACKLIGHT, FALSE)) {
    return;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (Rails); Index++) {
    if (!LkPanelOutputMatches (Gpio, Rails[Index], TRUE)) {
      return;
    }
  }
  if (!LkPanelOutputMatches (Gpio, MTK_PANEL_GPIO_EDP_RESET, FALSE)) {
    return;
  }

  // The GPIO protocol rejects writes if another driver already leased GPIO15.
  (VOID)Gpio->SetState (MTK_PANEL_GPIO_BACKLIGHT, TRUE);
}

// This platform uses on-demand ConIn, which disables BDS Key####. Register
// on the console splitter so USB keyboards attached during the logo also work.
// The notification runs at TPL_CALLBACK. Only BDS may launch the application.
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mSetupInput;
STATIC VOID *mSetupNotify;
STATIC BOOLEAN mSetupRequested;

STATIC EFI_STATUS EFIAPI
SetupKey (IN EFI_KEY_DATA *Key)
{
  if (Key->Key.ScanCode == SCAN_DELETE && Key->Key.UnicodeChar == CHAR_NULL &&
      !(Key->KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED |
        EFI_LEFT_ALT_PRESSED | EFI_RIGHT_ALT_PRESSED | EFI_LEFT_SHIFT_PRESSED |
        EFI_RIGHT_SHIFT_PRESSED | EFI_LEFT_LOGO_PRESSED | EFI_RIGHT_LOGO_PRESSED)))
    mSetupRequested = TRUE;
  return EFI_SUCCESS;
}

STATIC VOID
RegisterSetupKey (VOID)
{
  EFI_KEY_DATA Delete = { .Key = { SCAN_DELETE, CHAR_NULL } };
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *Input;
  EFI_STATUS Status;

  if (mSetupNotify != NULL || gST == NULL || gST->ConsoleInHandle == NULL) return;
  Status = gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid,
                  (VOID **)&Input);
  if (EFI_ERROR (Status)) return;
  Status = Input->RegisterKeyNotify (Input, &Delete, SetupKey, &mSetupNotify);
  if (EFI_ERROR (Status)) {
    mSetupNotify = NULL;
    return;
  }
  mSetupInput = Input;
}

EFI_DEVICE_PATH_PROTOCOL ** EFIAPI
DeviceBootManagerAfterConsole (VOID)
{
  RegisterSetupKey ();
  RecordBdsProgress (4);
  if (gST != NULL && gST->ConOut != NULL && gST->ConOut->ClearScreen != NULL)
    (VOID)gST->ConOut->ClearScreen (gST->ConOut);
  if (BootLogoEnableLogo () == EFI_SUCCESS) {
    RestoreLkLogoBacklight ();
  }
  ConnectBoardDevices ();
  // The generic policy registered its defaults before the board devices were
  // connected. Enumerate the actual filesystems now, including removable EFI.
  EfiBootManagerRefreshAllBootOption ();
  // Variables live only in RAM, so Windows Setup's BootOrder is gone after a
  // reset and the generic order puts removable USB first. A normal boot tries
  // internal disks first: one without a loader fails and falls through to
  // USB, and an installed Windows wins over a still-connected installer.
  // A RAM trial (fastboot boot) is an installer session: USB goes first and
  // boots directly; the setup browser opens only when no USB option exists.
  // Volume Up still opens the one-time boot menu.
  mUsbFirst = ValidRamTrial ();
#ifdef T70_GPU_MEMORY_MENU
  // The SD ESP is available now. A missing setting must never stop boot.
  if (!mUsbFirst) {
    UINT32 Limit;
    (VOID)T70GpuLoadPolicy (&Limit, NULL);
  }
#endif
  EfiBootManagerSortLoadOptionVariable (LoadOptionTypeBoot, CompareBootPriority);
  RecordBdsProgress (5);
  if (!mUsbFirst || !HaveUsbBootOption ()) LaunchRamTrialSetup ();
  return NULL;
}

EFI_DEVICE_PATH_PROTOCOL ** EFIAPI
DeviceBootManagerOnDemandConInConnect (VOID)
{
  ConnectBoardDevices ();
  RecordBdsProgress (6);
  return NULL;
}

VOID EFIAPI DeviceBootManagerBdsEntry (VOID)
{
  // A prior boot's RAM snapshot must not remain valid if this boot cannot
  // publish a fresh record.
  if (MmioRead64 (0x43F7F000) == 0x0000000148303754ULL) {
    MmioWrite64 (0x43F7F800, 0);
    MemoryFence ();
    WriteBackDataCacheRange ((VOID *)(UINTN)0x43F7F800, sizeof (UINT64));
  }
#ifdef T70_WINDOWS_URS_AUTO
  T70UsbBootProfileInitialize ((CONST EFI_GUID *)PcdGetPtr (PcdBootManagerMenuFile));
#endif
  RecordBdsProgress (1);
}
VOID EFIAPI DeviceBootManagerProcessBootCompletion (IN EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  (VOID)BootOption;
#ifdef T70_WINDOWS_URS_AUTO
  T70UsbBootProfileFinish ();
#endif
}
EFI_STATUS EFIAPI DeviceBootManagerPriorityBoot (IN EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  EFI_DEVICE_PATH_PROTOCOL *Path = NULL;
  EFI_STATUS Status;

  if (mSetupNotify != NULL) {
    mSetupInput->UnregisterKeyNotify (mSetupInput, mSetupNotify);
    mSetupNotify = NULL;
    mSetupInput = NULL;
  }
  if (!mSetupRequested) return EFI_NOT_FOUND;
  mSetupRequested = FALSE;
  if (BootOption == NULL) return EFI_INVALID_PARAMETER;
  if (mSetupAttempted || mSetupActive) return EFI_NOT_FOUND;
  Status = GetFileDevicePathFromAnyFv (&mSetupGuid, EFI_SECTION_PE32, 0, &Path);
  if (EFI_ERROR (Status)) return Status;
  Status = EfiBootManagerInitializeLoadOption (
             BootOption, LoadOptionNumberUnassigned, LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE | LOAD_OPTION_CATEGORY_APP, T70_SETUP_NAME, Path, NULL, 0);
  FreePool (Path);
  return Status;
}

VOID EFIAPI
DeviceBootManagerUnableToBoot (VOID)
{
  EFI_STATUS Status;
  EFI_DEVICE_PATH_PROTOCOL *Path;
  EFI_BOOT_MANAGER_LOAD_OPTION Option;
  EFI_HANDLE Image = NULL;
  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage;

  if (mRecoveryShellActive) return;
#ifdef T70_WINDOWS_URS_AUTO
  T70UsbBootProfileFinish ();
#endif
  Path = NULL;
  Status = GetFileDevicePathFromAnyFv (&mRecoveryShellGuid, EFI_SECTION_PE32, 0, &Path);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "T70 recovery shell not found: %r\n", Status));
    return;
  }
  Status = EfiBootManagerInitializeLoadOption (
             &Option, LoadOptionNumberUnassigned, LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE | LOAD_OPTION_CATEGORY_APP, L"UEFI Shell", Path,
             (UINT8 *)mRecoveryShellArguments, sizeof (mRecoveryShellArguments));
  FreePool (Path);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "T70 recovery shell option failed: %r\n", Status));
    return;
  }
  mRecoveryShellActive = TRUE;
  // EfiBootManagerBoot persists even temporary Boot#### options and refuses
  // to launch if that write fails. Recovery must work without variable writes.
  RecordBdsProgress (7);
  Status = gBS->LoadImage (FALSE, gImageHandle, Option.FilePath, NULL, 0, &Image);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (Image, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
    if (!EFI_ERROR (Status)) {
      LoadedImage->LoadOptions = Option.OptionalData;
      LoadedImage->LoadOptionsSize = Option.OptionalDataSize;
      // StartImage unloads an EFI application when its entry point returns.
      Status = gBS->StartImage (Image, NULL, NULL);
    } else {
      (VOID)gBS->UnloadImage (Image);
    }
  } else if ((Status == EFI_SECURITY_VIOLATION) && (Image != NULL)) {
    // LoadImage may return an owned but prohibited image for this status only.
    (VOID)gBS->UnloadImage (Image);
  }
  if (EFI_ERROR (Status)) DEBUG ((DEBUG_ERROR, "T70 recovery shell failed: %r\n", Status));
  mRecoveryShellActive = FALSE;
  RecordBdsProgress (8);
  EfiBootManagerFreeLoadOption (&Option);
}

