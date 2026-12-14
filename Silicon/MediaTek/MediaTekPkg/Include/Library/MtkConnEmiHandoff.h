/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef T70_MTK_CONN_EMI_HANDOFF_H
#define T70_MTK_CONN_EMI_HANDOFF_H

#include <stdint.h>

/*
 * Firmware-published CONN (connsys) EMI region. Stock LK allocates it as the
 * "consys_emi_reserved" mblock, protects it for connsys and patches the
 * effective DT /soc/consys emi-addr; the stock WMT driver uses that region
 * (wmt_allocate_connsys_emi_by_lk2) and never allocates its own. UEFI
 * validates the LK cells against the same DT's /reserved-memory, confirms the
 * range is reserved in the OS memory map, and only then publishes this
 * record. The WCN0 driver maps EmiBase and must not allocate a substitute.
 *
 * Slot 0x43F7F1C0..0x43F7F1FF of the reserved boot handoff page, exposed to
 * WCN0 as Memory32Fixed (ReadOnly, 0x43F7F1C0, 0x40). Neighbours: USB
 * 0x100-0x13F, CCCI map state 0x150, CCCI MD1 0x180-0x1BF, Type-C 0x400.
 */
#define MTK_CONN_EMI_HANDOFF_ADDRESS UINT64_C(0x43f7f1c0)
#define MTK_CONN_EMI_HANDOFF_BYTES 0x40U
#define MTK_CONN_EMI_HANDOFF_LEGACY 1U
#define MTK_CONN_EMI_HANDOFF_VERSION 2U
#define MTK_CONN_EMI_GPS_PROTECTED UINT64_C(1)
#define MTK_CONN_GPS_EMI_OFFSET UINT64_C(0x400000)
#define MTK_CONN_GPS_EMI_BYTES UINT64_C(0xfffff)
#define MTK_CONN_EMI_HANDOFF_SIGNATURE UINT64_C(0x494d454e4f433754) /* "T7CONEMI" */
/* Stock /soc/consys: emi-size 0x500000, emi-alignment 16 MiB, emi-max-addr 2 GiB. */
#define MTK_CONN_EMI_HANDOFF_EMI_BYTES UINT64_C(0x500000)
#define MTK_CONN_EMI_HANDOFF_ALIGNMENT UINT64_C(0x1000000)
#define MTK_CONN_EMI_HANDOFF_LIMIT UINT64_C(0x80000000)

typedef struct {
  uint64_t Signature;
  uint32_t Version;
  uint32_t Bytes;
  uint64_t EmiBase;        /* LK /soc/consys emi-addr */
  uint64_t EmiBytes;       /* LK /soc/consys emi-size */
  uint64_t ReservedBase;   /* covering LK /reserved-memory no-map range */
  uint64_t ReservedBytes;
  uint64_t Features;       /* v2: GNSS MPU completed */
  uint64_t Reserved;
} MTK_CONN_EMI_HANDOFF;

typedef char T70_CONN_EMI_HANDOFF_SIZE_CHECK[
    sizeof(MTK_CONN_EMI_HANDOFF) == MTK_CONN_EMI_HANDOFF_BYTES ? 1 : -1];

static inline int
MtkConnEmiHandoffIsValid(const MTK_CONN_EMI_HANDOFF *Handoff)
{
  return Handoff != 0 &&
      Handoff->Signature == MTK_CONN_EMI_HANDOFF_SIGNATURE &&
      ((Handoff->Version == MTK_CONN_EMI_HANDOFF_LEGACY && !Handoff->Features) ||
       (Handoff->Version == MTK_CONN_EMI_HANDOFF_VERSION &&
        Handoff->Features == MTK_CONN_EMI_GPS_PROTECTED)) &&
      Handoff->Bytes == sizeof(*Handoff) &&
      Handoff->EmiBytes == MTK_CONN_EMI_HANDOFF_EMI_BYTES &&
      Handoff->EmiBase != 0U &&
      (Handoff->EmiBase & (MTK_CONN_EMI_HANDOFF_ALIGNMENT - 1U)) == 0U &&
      Handoff->EmiBase < MTK_CONN_EMI_HANDOFF_LIMIT &&
      Handoff->EmiBytes <= MTK_CONN_EMI_HANDOFF_LIMIT - Handoff->EmiBase &&
      Handoff->ReservedBytes != 0U &&
      Handoff->ReservedBase <= Handoff->EmiBase &&
      Handoff->ReservedBytes <= UINT64_MAX - Handoff->ReservedBase &&
      Handoff->EmiBase + Handoff->EmiBytes <=
          Handoff->ReservedBase + Handoff->ReservedBytes &&
      Handoff->Reserved == 0U;
}

#endif
