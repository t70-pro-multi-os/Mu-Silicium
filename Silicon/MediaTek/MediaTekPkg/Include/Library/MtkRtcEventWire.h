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
  MtkRtcAcpiReleaseEventRoute,
  MtkPmicBatteryTripProgram,
  MtkPmicBatteryTripRelease,
  MtkPmicBatteryTripRead,
  MtkPmicBatteryTripService,
  MtkPmicBatteryTripAcknowledge,
  MtkRtcTadSetTimer,
  MtkRtcTadGetTimer,
  MtkRtcTadSetPolicy,
  MtkRtcTadGetPolicy,
  MtkRtcTadGetWakeStatus,
  MtkRtcTadClearWakeStatus,
  MtkRtcTadMarkWake,
  MtkRtcTadGetAbi
} MTK_RTC_ACPI_COMMAND;

/* Windows calls PRM handlers at DISPATCH_LEVEL, where MSDN allows 100 us.
 * A request with Reserved 0 waits for the PMIC within its call. With
 * MTK_RTC_STEP_FIRST there, a call returns after about 50 us: EFI_SUCCESS with
 * Reserved not zero means "in progress, call again with this buffer
 * unchanged", Reserved 0 means finished, and an EFI error ends the request.
 * A request nobody continues for a second gives way to another one and starts
 * over when it is called again.
 * Firmware without steps refuses a nonzero Reserved before it accesses
 * anything. A caller detects them with MtkRtcTadGetAbi: EFI_SUCCESS to a
 * request with MTK_RTC_STEP_FIRST. */
#define MTK_RTC_STEP_FIRST     0x00000001U
#define MTK_RTC_STEP_TICKET    0x80000000U  // set by the firmware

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

// Single platform timer. UINT32_MAX disables the timer or the power-source policy.
#define MTK_RTC_TAD_DISABLED  UINT32_MAX
#define MTK_RTC_TAD_EXPIRED   0x01U
#define MTK_RTC_TAD_WOKE      0x02U

typedef struct {
  uint32_t Value;
  uint32_t Reserved[3];
} MTK_RTC_TAD_PAYLOAD;

typedef struct {
  uint32_t Signature;
  uint32_t Length;
  uint32_t Command;
  uint32_t Reserved;
  MTK_RTC_TAD_PAYLOAD Data;
} MTK_RTC_TAD_REQUEST;

/* BAT1 uses its own lease and notification sequence. Firmware programs
 * a distance from a latched CAR sample. Windows confirms actual battery
 * capacity after the interrupt. A zero distance leaves that bound off. */
#define MTK_BATTERY_TRIP_LOW  0x01U
#define MTK_BATTERY_TRIP_HIGH 0x02U
#define MTK_BATTERY_TRIP_MAX_MAH_TENTH 100000U
#define PMIC_BM_PENDING 0x0010U

typedef union {
  struct {
    uint32_t Token;
    uint32_t LowMahTenth;
    uint32_t HighMahTenth;
    uint32_t Reserved;
  } Program;
  struct {
    uint32_t Token;
    uint32_t Generation;
    uint32_t Causes;
    uint32_t Summary;
  } Event;
} MTK_PMIC_BATTERY_TRIP;

typedef struct {
  uint32_t Signature;
  uint32_t Length;
  uint32_t Command;
  uint32_t Reserved;
  MTK_PMIC_BATTERY_TRIP Data;
} MTK_PMIC_BATTERY_TRIP_REQUEST;

#endif
