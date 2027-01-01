// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_LK_BOOT_H
#define T70_LK_BOOT_H

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/FdtLib.h>

STATIC inline BOOLEAN
T70LkChargingBoot (IN CONST VOID *Fdt)
{
  CONST UINT8 *Tag;
  INT32       Node;
  INT32       Length;
  UINT32      Mode;

  if (Fdt == NULL || FdtCheckHeader (Fdt) != 0) {
    return FALSE;
  }
  Node = FdtPathOffset (Fdt, "/chosen");
  if (Node < 0) {
    return FALSE;
  }
  // Stock LK boot tag: size, ATAG_BOOT, mode and a trailing constant 2.
  Tag = FdtGetProp (Fdt, Node, "atag,boot", &Length);
  if (Tag == NULL || Length != 16 ||
      ReadUnaligned32 ((CONST UINT32 *)Tag) != 16U ||
      ReadUnaligned32 ((CONST UINT32 *)(Tag + 4)) != 0x41000802U ||
      ReadUnaligned32 ((CONST UINT32 *)(Tag + 12)) != 2U) {
    return FALSE;
  }
  Mode = ReadUnaligned32 ((CONST UINT32 *)(Tag + 8));
  return Mode == 8U || Mode == 9U;
}

#endif
