// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_PMIC_RTC_RUNTIME_PROTOCOL_H
#define MTK_PMIC_RTC_RUNTIME_PROTOCOL_H

#include <Uefi.h>
#include <Library/MtkRtcAlarm.h>

// The library validates and converts the PWRAP mapping before calling
// into the same runtime image that owns the PRM WACS2 lock.
typedef EFI_STATUS (EFIAPI *MTK_PMIC_RTC_ACCESS)(
  IN UINTN PwrapBase,
  IN BOOLEAN SetTime,
  IN OUT EFI_TIME *Time
  );

typedef EFI_STATUS (EFIAPI *MTK_PMIC_RTC_WAKE_ACCESS)(
  IN UINTN PwrapBase,
  IN BOOLEAN SetAlarm,
  IN OUT MTK_RTC_WAKE_ALARM *Alarm
  );

typedef VOID (EFIAPI *MTK_PMIC_RTC_PUBLISH_ACPI)(IN BOOLEAN PmicEventRoute);

// Called once at ExitBootServices when a boot-time RTC write failed, so the
// runtime's next committing call restages the RTC write buffer first.
typedef VOID (EFIAPI *MTK_PMIC_RTC_MARK_WRITE_FAULT)(VOID);

typedef struct {
  MTK_PMIC_RTC_ACCESS Access;
  MTK_PMIC_RTC_WAKE_ACCESS WakeAccess;
  // Publish the ACPI clock once the T70 DT and runtime mapping are qualified.
  MTK_PMIC_RTC_PUBLISH_ACPI PublishAcpi;
  MTK_PMIC_RTC_MARK_WRITE_FAULT MarkWriteFault;
} MTK_PMIC_RTC_RUNTIME_PROTOCOL;

extern EFI_GUID gMtkPmicRtcRuntimeProtocolGuid;

#endif
