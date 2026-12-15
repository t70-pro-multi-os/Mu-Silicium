// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_RTC_EVENT_WIRE_H
#define MTK_RTC_EVENT_WIRE_H

#include <stdint.h>

#define MTK_RTC_ACPI_BUFFER_SIGNATURE 0x504D5250U  // PRMP, little endian
#define MTK_RTC_ACPI_PRM_HANDLER_GUID \
  {0x427d2c9e, 0x4a99, 0x472f, {0x8e, 0x75, 0x4f, 0xda, 0xc0, 0xdb, 0x34, 0x86}}

typedef enum {
  MtkRtcAcpiGetTime = 1,
  MtkRtcAcpiSetTime,
  MtkRtcAcpiReadPmicEvents,
  MtkRtcAcpiServiceRtcEvent,
  MtkRtcAcpiClearEvent,
  MtkRtcAcpiAcquireEventRoute,
  MtkRtcAcpiReleaseEventRoute
} MTK_RTC_ACPI_COMMAND;

#define MTK_RTC_EVENT_PENDING  0x01U
#define MTK_RTC_EVENT_SERVICED 0x02U
#define MTK_RTC_ROUTE_TOKEN   0x80000000U

#define PMIC_IRQ_SUMMARY  0x19EU
#define PMIC_PSC_STATUS   0x91CU
#define PMIC_PSC_PENDING  0x0004U
#define PMIC_SCK_PENDING  0x0008U

typedef struct {
  uint32_t Summary;
  uint16_t RtcStatus;
  uint16_t KeyStatus;
  uint32_t Flags;
  uint32_t Generation;
} MTK_RTC_PMIC_EVENTS;

// The clock and event requests share the PRMP header, handler and length.
// Reading events changes no status bits. Servicing clears just the RTC
// source and returns the still-pending PMIC summary, plus a retained RTC
// notification generation. Clear takes only that generation as input and
// releases the retained notification once the RTC source is quiet.
// The GPIO188 owner uses Acquire/Release to lease the SCK RTC enable bit.
// Servicing and release take that route token (bit 31 set) as input.
// Servicing returns the separate RTC notification generation on output.
typedef struct {
  uint32_t Signature;
  uint32_t Length;
  uint32_t Command;
  uint32_t Reserved;
  MTK_RTC_PMIC_EVENTS Events;
} MTK_RTC_EVENT_REQUEST;

#endif
