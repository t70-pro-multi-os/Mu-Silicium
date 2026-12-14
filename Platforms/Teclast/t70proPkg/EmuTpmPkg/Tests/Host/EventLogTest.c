/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Writes the TCG crypto-agile event log that Tcg2Dxe produces for the PCR0
 * measurements of EmuTpmStoreDxe (SHA-1 and SHA-256 banks): the Spec ID
 * event, EV_S_CRTM_VERSION and EV_EFI_PLATFORM_FIRMWARE_BLOB2. The event
 * data comes from EmuTpm/Measurements.h, as in the driver. Prints the
 * digests to extend as JSON.
 *
 * Usage: event-log-test LOG IMAGE VERSION BASE
 */
#include <openssl/sha.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EmuTpm/Measurements.h>

#define EV_NO_ACTION                    0x00000003U
#define EV_S_CRTM_VERSION               0x00000008U
#define EV_EFI_PLATFORM_FIRMWARE_BLOB2  0x8000000AU
#define TPM_ALG_SHA1                    0x0004U
#define TPM_ALG_SHA256                  0x000BU

static FILE  *Log;

static void Put(const void *Data, size_t Size)
{
  if (fwrite(Data, 1, Size, Log) != Size) {
    perror("write");
    exit(1);
  }
}

static void Put16(uint16_t Value)
{
  uint8_t  Bytes[2] = { (uint8_t)Value, (uint8_t)(Value >> 8) };

  Put(Bytes, sizeof(Bytes));
}

static void Put32(uint32_t Value)
{
  uint8_t  Bytes[4] = { (uint8_t)Value, (uint8_t)(Value >> 8), (uint8_t)(Value >> 16), (uint8_t)(Value >> 24) };

  Put(Bytes, sizeof(Bytes));
}

static void Hex(const char *Name, const uint8_t *Digest, size_t Size, const char *End)
{
  printf("\"%s\": \"", Name);
  for (size_t Index = 0; Index < Size; Index++) {
    printf("%02x", Digest[Index]);
  }

  printf("\"%s", End);
}

/* TCG_PCR_EVENT2 for PCR0 with SHA-1 and SHA-256 digests of Data. */
static void Event2(uint32_t Type, const void *Event, uint32_t EventSize, const void *Data, size_t DataSize, int Last)
{
  uint8_t  Sha1[SHA_DIGEST_LENGTH];
  uint8_t  Sha256[SHA256_DIGEST_LENGTH];

  SHA1(Data, DataSize, Sha1);
  SHA256(Data, DataSize, Sha256);
  Put32(0);
  Put32(Type);
  Put32(2);
  Put16(TPM_ALG_SHA1);
  Put(Sha1, sizeof(Sha1));
  Put16(TPM_ALG_SHA256);
  Put(Sha256, sizeof(Sha256));
  Put32(EventSize);
  Put(Event, EventSize);
  printf("  {\"type\": %u, ", Type);
  Hex("sha1", Sha1, sizeof(Sha1), ", ");
  Hex("sha256", Sha256, sizeof(Sha256), Last ? "}\n" : "},\n");
}

int main(int Argc, char **Argv)
{
  static const uint8_t  Signature[16] = "Spec ID Event03";
  unsigned char         Blob[EMU_TPM_FV_BLOB2_SIZE];
  uint8_t               Zero[20] = { 0 };
  uint8_t               Version[128];
  uint32_t              VersionSize = 0;
  uint8_t               *Image;
  long                  ImageSize;
  FILE                  *File;

  if (Argc != 5) {
    fprintf(stderr, "usage: %s LOG IMAGE VERSION BASE\n", Argv[0]);
    return 2;
  }

  /* CHAR16 version string with its terminator, as PcdFirmwareVersionString. */
  for (const char *Char = Argv[3]; ; Char++) {
    if (VersionSize + 2 > sizeof(Version)) {
      return 2;
    }

    Version[VersionSize++] = (uint8_t)*Char;
    Version[VersionSize++] = 0;
    if (*Char == '\0') {
      break;
    }
  }

  File = fopen(Argv[2], "rb");
  if ((File == NULL) || (fseek(File, 0, SEEK_END) != 0) || ((ImageSize = ftell(File)) <= 0)) {
    perror(Argv[2]);
    return 1;
  }

  Image = malloc((size_t)ImageSize);
  rewind(File);
  if ((Image == NULL) || (fread(Image, 1, (size_t)ImageSize, File) != (size_t)ImageSize)) {
    perror(Argv[2]);
    return 1;
  }

  fclose(File);
  EmuTpmFvBlob2(Blob, strtoull(Argv[4], NULL, 0), (unsigned long long)ImageSize);

  Log = fopen(Argv[1], "wb");
  if (Log == NULL) {
    perror(Argv[1]);
    return 1;
  }

  /* TCG_PCR_EVENT carrying TCG_EfiSpecIDEventStruct (PFP 2.0, UINTN = 64 bits). */
  Put32(0);
  Put32(EV_NO_ACTION);
  Put(Zero, sizeof(Zero));
  Put32(sizeof(Signature) + 4 + 4 + 4 + 2 * 4 + 1);
  Put(Signature, sizeof(Signature));
  Put32(0);                               /* platform class: client */
  Put((uint8_t[]){ 0, 2, 0, 2 }, 4);      /* spec 2.0, errata 0, UINT64 */
  Put32(2);
  Put16(TPM_ALG_SHA1);
  Put16(SHA_DIGEST_LENGTH);
  Put16(TPM_ALG_SHA256);
  Put16(SHA256_DIGEST_LENGTH);
  Put((uint8_t[]){ 0 }, 1);               /* no vendor information */

  printf("[\n");
  Event2(EV_S_CRTM_VERSION, Version, VersionSize, Version, VersionSize, 0);
  Event2(EV_EFI_PLATFORM_FIRMWARE_BLOB2, Blob, sizeof(Blob), Image, (size_t)ImageSize, 1);
  printf("]\n");
  fclose(Log);
  free(Image);
  return 0;
}
