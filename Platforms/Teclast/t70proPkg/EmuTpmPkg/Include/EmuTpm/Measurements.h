/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Event data of the PCR0 measurements made by EmuTpmStoreDxe. Plain C so
 * the host event log test builds the same bytes.
 *
 * The firmware blob is the main firmware volume as SEC decompressed it,
 * whose bytes depend only on the build. The loaded FD is not measured: SEC
 * runs in place from it, so its bytes are not fixed by the build alone.
 */
#ifndef EMU_TPM_MEASUREMENTS_H_
#define EMU_TPM_MEASUREMENTS_H_

/* [FV.FVMAIN] FvNameGuid, and the FVMAIN_COMPACT file that carries it (t70pro.fdf). */
#define EMU_TPM_FV_MAIN_NAME_STR "2C099D7D-0E0A-4EA0-877A-3690F2CF52C7"
#define EMU_TPM_FV_MAIN_NAME \
  { 0x2c099d7d, 0x0e0a, 0x4ea0, { 0x87, 0x7a, 0x36, 0x90, 0xf2, 0xcf, 0x52, 0xc7 } }
#define EMU_TPM_FV_MAIN_FILE_STR "8642F9E8-2005-4199-89F2-0552C6810876"
#define EMU_TPM_FV_MAIN_FILE \
  { 0x8642f9e8, 0x2005, 0x4199, { 0x89, 0xf2, 0x05, 0x52, 0xc6, 0x81, 0x08, 0x76 } }

/* Named as edk2's Tcg2Pei names a volume, and terminated as it writes it. */
#define EMU_TPM_FV_DESCRIPTION       "Fv(" EMU_TPM_FV_MAIN_NAME_STR ")"
#define EMU_TPM_FV_DESCRIPTION_SIZE  sizeof (EMU_TPM_FV_DESCRIPTION)

/* UEFI_PLATFORM_FIRMWARE_BLOB2: description size, description, base, length. */
#define EMU_TPM_FV_BLOB2_SIZE  (1 + EMU_TPM_FV_DESCRIPTION_SIZE + 8 + 8)

static inline void
EmuTpmFvBlob2 (
  unsigned char       *Out,
  unsigned long long  Base,
  unsigned long long  Length
  )
{
  unsigned int  Index;

  Out[0] = (unsigned char)EMU_TPM_FV_DESCRIPTION_SIZE;
  for (Index = 0; Index < EMU_TPM_FV_DESCRIPTION_SIZE; Index++) {
    Out[1 + Index] = (unsigned char)EMU_TPM_FV_DESCRIPTION[Index];
  }

  for (Index = 0; Index < 8; Index++) {
    Out[1 + EMU_TPM_FV_DESCRIPTION_SIZE + Index]     = (unsigned char)(Base >> (8 * Index));
    Out[1 + EMU_TPM_FV_DESCRIPTION_SIZE + 8 + Index] = (unsigned char)(Length >> (8 * Index));
  }
}

#endif
