/**
  Copyright (c) Microsoft Corporation. All rights reserved.
  Copyright (c) DuoWoA authors. All rights reserved.
  Copyright (c) Project Silicium. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/DebugLib.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/BootGraphics.h>
#include <Library/PrintLib.h>

#include <Protocol/DxeSmmReadyToLock.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

//
// BDS Combo Message
//
#ifdef T70_PLATFORM_SETUP
STATIC CONST CHAR8 *ComboMessage = "[Del] UEFI Setup    [Volume Up] Boot Manager";
#else
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";
#endif

VOID
EFIAPI
PlatformBootManagerBeforeConsole (VOID)
{
  // Signal End Of DXE
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);

  // Publish ReadyToLock so DXE drivers dispatched after EndOfDxe can observe it
  {
    EFI_HANDLE  ReadyToLockHandle = NULL;
    VOID       *ReadyToLock       = NULL;
    if (EFI_ERROR (gBS->LocateProtocol (&gEfiDxeSmmReadyToLockProtocolGuid, NULL, &ReadyToLock))) {
      (VOID)gBS->InstallProtocolInterface (
                   &ReadyToLockHandle,
                   &gEfiDxeSmmReadyToLockProtocolGuid,
                   EFI_NATIVE_INTERFACE,
                   NULL
                   );
    }
  }

  // Dispatch Deferred Images
  EfiBootManagerDispatchDeferredImages ();

  // Register Boot Options
  MsBootOptionsLibRegisterDefaultBootOptions ();

  // Register Console Variables
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath,      NULL);
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&UsbKeyboardDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ConOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath,     NULL);
  EfiBootManagerUpdateConsoleVariable (ErrOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath,     NULL);

  // Execute Secondary Before Console
  DeviceBootManagerBeforeConsole (NULL, NULL);

  // Initialise USB Controller
  EfiEventGroupSignal (&gUsbControllerInitGuid);
}

VOID
EFIAPI
PlatformBootManagerAfterConsole (VOID)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GopProtocol;

  // Locate GOP Protocol
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID *)&GopProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
  }

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }

  // Register Key Callback
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
#ifdef T70_PLATFORM_SETUP
  // An external keyboard can enter setup even if the tablet keypad is absent.
  if (GopProtocol != NULL) {
#else
  if (!EFI_ERROR (Status) && GopProtocol != NULL) {
#endif
    // Set Screen Resolution
    UINT32 ScreenWidth  = GopProtocol->Mode->Info->HorizontalResolution;
    UINT32 ScreenHeight = GopProtocol->Mode->Info->VerticalResolution;

    // Set Combo Message Position
    UINTN Width = AsciiStrLen (ComboMessage) * EFI_GLYPH_WIDTH;
    XPos = (ScreenWidth > Width) ? (ScreenWidth - Width) / 2 : 0;
    YPos = ScreenHeight * 48 / 50;
  }

  // Execute Secondary After Console
  DeviceBootManagerAfterConsole ();
}

VOID
EFIAPI
PlatformBootManagerOnDemandConInConnect (VOID)
{
#ifdef T70_PLATFORM_SETUP
  DeviceBootManagerOnDemandConInConnect ();
#endif
}

VOID
EFIAPI
PlatformBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
#ifdef T70_PLATFORM_SETUP
  DeviceBootManagerProcessBootCompletion (BootOption);
#else
  (VOID)BootOption;
#endif
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;

  // Unregister Key Callback
  UnregisterKeyCallback ();

#ifdef T70_PLATFORM_SETUP
  Status = DeviceBootManagerPriorityBoot (&LoadOption);
  if (!EFI_ERROR (Status)) {
    EfiBootManagerBoot (&LoadOption);
    EfiBootManagerFreeLoadOption (&LoadOption);
    return;
  }
#endif

  // Get Boot Manager Flag
  if (!EnterBootManager ()) {
    return;
  }

  // Get Boot Manager Load Option
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Boot Manager Load Option! Status = %r", __FUNCTION__, Status));
    return;
  }

  // Execute Boot Manager Load Option
  EfiBootManagerBoot           (&LoadOption);
  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  // Verify Combo Message Position
  if (XPos == 0 && YPos == 0) {
    return;
  }

  // Get Timeout Time
  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);

  // Check Remaining Timeout
  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {
    // Set Draw Color
    Color.Red = Color.Green = Color.Blue = (TimeoutRemain == Timeout) ? 0xFF : 0x00;

    // Print Combo Message
    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);
  }
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot (VOID)
{
  EFI_STATUS Status;

#ifdef T70_PLATFORM_SETUP
  DeviceBootManagerUnableToBoot ();
#endif

  // Display No Boot OS Logo
  Status = DisplayBootGraphic (BG_NO_BOOT_OS);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display No Boot OS Logo! Status = %r\n", __FUNCTION__, Status));
    Print (L"No Operating System Found! Please make sure that an OS is Installed.\n");
  }

  // Wait 10s
  gBS->Stall (10000000);

  // Shutdown
  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);

  // Do Cpu Dead Loop
  CpuDeadLoop ();
}

VOID
EFIAPI
PlatformBootManagerBdsEntry (VOID)
{
  // Update ACPI Tables
  UpdateAcpiTables ();

  // Execute Secondary BDS Entry
  DeviceBootManagerBdsEntry ();
}
