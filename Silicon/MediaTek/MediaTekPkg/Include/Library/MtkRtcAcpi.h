// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_RTC_ACPI_H
#define MTK_RTC_ACPI_H

#include <Uefi.h>
#include <Library/MtkRtcEventWire.h>

// Reserved boot handoff slot, read by the T70 Pro RTC0 AML.
#define MTK_RTC_ACPI_HANDOFF_ADDRESS  0x43F7F880U
#define MTK_RTC_ACPI_HANDOFF_SIGNATURE SIGNATURE_32('T', '7', 'R', 'T')
#define MTK_RTC_ACPI_PMIC_ROUTE_READY 1U

typedef struct {
  UINT32 Signature;
  UINT32 Length;
  UINT64 BufferAddress;
  UINT64 PmicRoute;
} MTK_RTC_ACPI_HANDOFF;

typedef struct {
  UINT16 Year;
  UINT8 Month;
  UINT8 Day;
  UINT8 Hour;
  UINT8 Minute;
  UINT8 Second;
  UINT8 Valid;
  UINT16 Milliseconds;
  INT16 TimeZone;
  UINT8 Daylight;
  UINT8 Reserved[3];
} MTK_RTC_ACPI_TIME;

typedef struct {
  UINT32 Signature;
  UINT32 Length;
  UINT32 Command;
  UINT32 Reserved;
  MTK_RTC_ACPI_TIME Time;
} MTK_RTC_ACPI_BUFFER;

STATIC_ASSERT (sizeof (MTK_RTC_PMIC_EVENTS) == 16, "PMIC event payload");
STATIC_ASSERT (sizeof (MTK_RTC_EVENT_REQUEST) == 32, "PMIC event request");
STATIC_ASSERT (OFFSET_OF (MTK_RTC_ACPI_HANDOFF, BufferAddress) == 8, "RTC handoff address");
STATIC_ASSERT (OFFSET_OF (MTK_RTC_ACPI_HANDOFF, PmicRoute) == 16, "RTC handoff PMIC route");
STATIC_ASSERT (sizeof (MTK_RTC_ACPI_HANDOFF) == 24, "RTC handoff layout");
STATIC_ASSERT (sizeof (MTK_RTC_ACPI_TIME) == 16, "ACPI clock layout");
STATIC_ASSERT (OFFSET_OF (MTK_RTC_ACPI_TIME, Milliseconds) == 8, "ACPI clock precision");
STATIC_ASSERT (OFFSET_OF (MTK_RTC_ACPI_BUFFER, Time) == 16, "RTC parameter layout");
STATIC_ASSERT (sizeof (MTK_RTC_ACPI_BUFFER) == 32, "RTC parameter size");

#endif
