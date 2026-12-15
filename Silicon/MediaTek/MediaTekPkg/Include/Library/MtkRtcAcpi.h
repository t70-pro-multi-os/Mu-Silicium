// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_RTC_ACPI_H
#define MTK_RTC_ACPI_H

#include <Uefi.h>

// Reserved boot handoff slot, read by the T70 Pro RTC0 AML.
#define MTK_RTC_ACPI_HANDOFF_ADDRESS  0x43F7F880U
#define MTK_RTC_ACPI_HANDOFF_SIGNATURE SIGNATURE_32('T', '7', 'R', 'T')
#define MTK_RTC_ACPI_BUFFER_SIGNATURE SIGNATURE_32('P', 'R', 'M', 'P')
#define MTK_RTC_ACPI_PRM_HANDLER_GUID \
  {0x427d2c9e, 0x4a99, 0x472f, {0x8e, 0x75, 0x4f, 0xda, 0xc0, 0xdb, 0x34, 0x86}}

typedef struct {
  UINT32 Signature;
  UINT32 Length;
  UINT64 BufferAddress;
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

typedef enum {
  MtkRtcAcpiGetTime = 1,
  MtkRtcAcpiSetTime
} MTK_RTC_ACPI_COMMAND;

typedef struct {
  UINT32 Signature;
  UINT32 Length;
  UINT32 Command;
  UINT32 Reserved;
  MTK_RTC_ACPI_TIME Time;
} MTK_RTC_ACPI_BUFFER;

STATIC_ASSERT (sizeof (MTK_RTC_ACPI_HANDOFF) == 16, "RTC handoff layout");
STATIC_ASSERT (sizeof (MTK_RTC_ACPI_TIME) == 16, "ACPI clock layout");
STATIC_ASSERT (OFFSET_OF (MTK_RTC_ACPI_TIME, Milliseconds) == 8, "ACPI clock precision");
STATIC_ASSERT (OFFSET_OF (MTK_RTC_ACPI_BUFFER, Time) == 16, "RTC parameter layout");
STATIC_ASSERT (sizeof (MTK_RTC_ACPI_BUFFER) == 32, "RTC parameter size");

#endif
