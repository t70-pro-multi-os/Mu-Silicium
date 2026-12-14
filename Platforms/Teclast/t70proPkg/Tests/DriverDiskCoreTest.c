// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit test for DriverDiskNfitCore.c (NFIT + ACPI0012 SSDT + 4K-native MBR/FAT16/VFAT-LFN).
// Optional CLI: --pack <drivers_dir> <out_20mib.img> to pack a real \$WinPEDriver$ directory
// using the exact C core compiled into DriverDiskDxe for QEMU HVF end-to-end verification.

#define DRIVER_DISK_NFIT_CORE_HOST 1
#include "../Drivers/DriverDiskDxe/DriverDiskNfitCore.h"

#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static uint16_t Rd16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t Rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void AsciiToU16(const char *s, CHAR16 *out, size_t cap) {
  size_t i = 0;
  while (s[i] && i + 1 < cap) {
    out[i] = (uint8_t)s[i];
    i++;
  }
  out[i] = 0;
}

static uint8_t SumBytes(const uint8_t *p, size_t n) {
  uint8_t s = 0;
  for (size_t i = 0; i < n; i++) s = (uint8_t)(s + p[i]);
  return s;
}

static void TestNfitAndSsdt(void) {
  DRIVER_DISK_NFIT_TABLE nfit;
  assert(!DriverDiskBuildNfitTable(0, 0x200000ULL, &nfit));
  assert(!DriverDiskBuildNfitTable(0x80001000ULL, 0x200000ULL, &nfit));
  assert(!DriverDiskBuildNfitTable(0x80000000ULL, 0x100000ULL, &nfit));
  assert(!DriverDiskBuildNfitTable(0x80000000ULL, 0x300000ULL, &nfit));
  assert(!DriverDiskBuildNfitTable(0xFFFFFFFFFFE00000ULL, 0x400000ULL, &nfit));
  assert(!DriverDiskBuildNfitTable(0x80000000ULL, 0x200000ULL, NULL));

  assert(DriverDiskBuildNfitTable(0x88000000ULL, 0x1400000ULL, &nfit));
  assert(nfit.Signature == 0x5449464EU);
  assert(nfit.Length == 224U);
  assert(nfit.Revision == 1U);
  assert(SumBytes((const uint8_t *)&nfit, sizeof(nfit)) == 0U);
  assert(nfit.SpaType == 0U && nfit.SpaLength == 0x38U && nfit.SpaIndex == 1U);
  assert(nfit.SpaBase == 0x88000000ULL && nfit.SpaSize == 0x1400000ULL);
  assert(nfit.SpaMemoryAttr == 0x8008ULL);
  assert(nfit.MapType == 1U && nfit.MapLength == 0x30U && nfit.MapNfitHandle == 0xFFFEU);
  assert(nfit.MapRegionSize == 0x1400000ULL && nfit.MapInterleaveWays == 1U && nfit.MapStateFlags == 0x20U);
  assert(nfit.CtrlType == 4U && nfit.CtrlLength == 0x50U && nfit.CtrlFormatCode == 0x1900U);
  assert(nfit.CtrlSerialNumber == 0xFFFEU);

  /* Verify ACPI0012 SSDT header + checksum + key AML payloads */
  assert(memcmp(gDriverDiskNfitSsdtAml, "SSDT", 4) == 0);
  assert(Rd32(gDriverDiskNfitSsdtAml + 4) == sizeof(gDriverDiskNfitSsdtAml));
  assert(SumBytes(gDriverDiskNfitSsdtAml, sizeof(gDriverDiskNfitSsdtAml)) == 0U);
  assert(memmem(gDriverDiskNfitSsdtAml, sizeof(gDriverDiskNfitSsdtAml), "ACPI0012", 8) != NULL);
  assert(memmem(gDriverDiskNfitSsdtAml, sizeof(gDriverDiskNfitSsdtAml), "NVDR", 4) != NULL);
  assert(memmem(gDriverDiskNfitSsdtAml, sizeof(gDriverDiskNfitSsdtAml), "NVD0", 4) != NULL);
}

/* Independent FAT16 + VFAT LFN reader for verification */
typedef struct {
  char     name[256];
  uint8_t  attr;
  uint16_t clus;
  uint32_t size;
} PARSED_ENT;

static uint8_t TestLfnChk(const uint8_t s[11]) {
  uint8_t sum = 0;
  for (int i = 0; i < 11; i++) {
    sum = (uint8_t)((((sum & 1) ? 0x80 : 0) + (sum >> 1) + s[i]) & 0xFF);
  }
  return sum;
}

static size_t ParseDirEntries(
    const uint8_t *img,
    const DRIVER_DISK_FAT16_IMAGE *meta,
    uint16_t dir_clus,
    PARSED_ENT *out,
    size_t max_out) {
  size_t fat1_off = (size_t)(DRIVER_DISK_FAT16_PART_START_LBA + DRIVER_DISK_FAT16_RESERVED_SECS) * DRIVER_DISK_FAT16_SECTOR_SIZE;
  size_t root_off = fat1_off + (size_t)DRIVER_DISK_FAT16_NUM_FATS * meta->FatSecs * DRIVER_DISK_FAT16_SECTOR_SIZE;
  size_t data_off = (size_t)(DRIVER_DISK_FAT16_PART_START_LBA + meta->DataStartRel) * DRIVER_DISK_FAT16_SECTOR_SIZE;

  uint16_t lfn_buf[260];
  int has_lfn = 0;
  uint8_t expected_chk = 0;
  size_t count = 0;

  uint16_t cur = dir_clus;
  int is_root = (dir_clus == 0);
  while (1) {
    const uint8_t *base = is_root ? (img + root_off)
                                  : (img + data_off + (size_t)(cur - 2) * DRIVER_DISK_FAT16_SECTOR_SIZE);
    size_t nslots = is_root ? DRIVER_DISK_FAT16_ROOT_ENTRIES : (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U);
    int hit_end = 0;
    for (size_t i = 0; i < nslots; i++) {
      const uint8_t *e = base + i * 32U;
      if (e[0] == 0x00) { hit_end = 1; break; }
      if (e[0] == 0xE5) continue;
      if (e[11] == 0x0F) {
        uint8_t ord = e[0];
        uint8_t seq = ord & 0x1F;
        if (ord & 0x40) {
          memset(lfn_buf, 0, sizeof(lfn_buf));
          has_lfn = 1;
          expected_chk = e[13];
        } else {
          assert(has_lfn && e[13] == expected_chk);
        }
        assert(seq >= 1 && seq <= 20);
        size_t pos = (size_t)(seq - 1) * 13U;
        for (int k = 0; k < 5; k++) lfn_buf[pos + k] = Rd16(e + 1 + k * 2);
        for (int k = 0; k < 6; k++) lfn_buf[pos + 5 + k] = Rd16(e + 14 + k * 2);
        lfn_buf[pos + 11] = Rd16(e + 28);
        lfn_buf[pos + 12] = Rd16(e + 30);
        continue;
      }
      if (e[11] & 0x08) { /* volume label */
        has_lfn = 0;
        continue;
      }
      assert(count < max_out);
      PARSED_ENT *pe = &out[count++];
      memset(pe, 0, sizeof(*pe));
      if (has_lfn) {
        assert(TestLfnChk(e) == expected_chk);
        size_t j = 0;
        while (j < 255 && lfn_buf[j] != 0x0000 && lfn_buf[j] != 0xFFFF) {
          pe->name[j] = (char)lfn_buf[j];
          j++;
        }
        pe->name[j] = '\0';
        has_lfn = 0;
      } else {
        int b = 8, x = 3;
        while (b > 0 && e[b - 1] == ' ') b--;
        while (x > 0 && e[8 + x - 1] == ' ') x--;
        memcpy(pe->name, e, (size_t)b);
        if (x > 0) {
          pe->name[b] = '.';
          memcpy(pe->name + b + 1, e + 8, (size_t)x);
          pe->name[b + 1 + x] = '\0';
        } else {
          pe->name[b] = '\0';
        }
      }
      pe->attr = e[11];
      pe->clus = Rd16(e + 26);
      pe->size = Rd32(e + 28);
    }
    if (is_root || hit_end) break;
    uint16_t nxt = Rd16(img + fat1_off + (size_t)cur * 2U);
    if (nxt >= 0xFFF8U) break;
    cur = nxt;
  }
  return count;
}

static void ReadFatFile(
    const uint8_t *img,
    const DRIVER_DISK_FAT16_IMAGE *meta,
    uint16_t first_clus,
    uint32_t size,
    uint8_t *out) {
  size_t fat1_off = (size_t)(DRIVER_DISK_FAT16_PART_START_LBA + DRIVER_DISK_FAT16_RESERVED_SECS) * DRIVER_DISK_FAT16_SECTOR_SIZE;
  size_t data_off = (size_t)(DRIVER_DISK_FAT16_PART_START_LBA + meta->DataStartRel) * DRIVER_DISK_FAT16_SECTOR_SIZE;
  uint16_t cur = first_clus;
  uint32_t done = 0;
  while (done < size) {
    assert(cur >= 2 && cur < meta->DataClusters + 2);
    uint32_t chunk = (size - done > DRIVER_DISK_FAT16_SECTOR_SIZE) ? DRIVER_DISK_FAT16_SECTOR_SIZE : (size - done);
    memcpy(out + done, img + data_off + (size_t)(cur - 2) * DRIVER_DISK_FAT16_SECTOR_SIZE, chunk);
    done += chunk;
    uint16_t nxt = Rd16(img + fat1_off + (size_t)cur * 2U);
    if (done < size) {
      assert(nxt >= 2 && nxt < 0xFFF8U);
      cur = nxt;
    } else {
      assert(nxt >= 0xFFF8U);
    }
  }
}

static void TestFat16Builder(void) {
  uint8_t *buf = calloc(1, DRIVER_DISK_FAT16_DEF_IMAGE_SIZE);
  assert(buf != NULL);
  DRIVER_DISK_FAT16_IMAGE img;

  /* Reject invalid sizes/alignment */
  assert(!DriverDiskFat16Init(&img, buf, 16U * 1024U * 1024U, "WOADRV"));
  assert(!DriverDiskFat16Init(&img, buf, 19U * 1024U * 1024U, "WOADRV"));
  assert(!DriverDiskFat16Init(&img, NULL, DRIVER_DISK_FAT16_DEF_IMAGE_SIZE, "WOADRV"));

  assert(DriverDiskFat16Init(&img, buf, DRIVER_DISK_FAT16_DEF_IMAGE_SIZE, "WOADRV"));
  assert(img.DataClusters == 5093U);

  /* Invalid filenames must be rejected */
  CHAR16 u16[128];
  UINT16 dummy = 0;
  AsciiToU16("", u16, 128);       assert(!DriverDiskFat16CreateDir(&img, 0, u16, &dummy));
  AsciiToU16("..", u16, 128);     assert(!DriverDiskFat16CreateDir(&img, 0, u16, &dummy));
  AsciiToU16("bad/x", u16, 128);  assert(!DriverDiskFat16CreateDir(&img, 0, u16, &dummy));
  AsciiToU16("trail.", u16, 128); assert(!DriverDiskFat16CreateDir(&img, 0, u16, &dummy));

  /* Create exact 13-char LFN boundary directory \$WinPEDriver$ */
  UINT16 winpe = 0;
  AsciiToU16("$WinPEDriver$", u16, 128);
  assert(DriverDiskFat16CreateDir(&img, 0, u16, &winpe));
  assert(winpe == 2U);

  /* Uppercase 8.3 file without LFN */
  const uint8_t tag[] = "NFIT OK\r\n";
  AsciiToU16("DRVTAG.TXT", u16, 128);
  assert(DriverDiskFat16AddFile(&img, 0, u16, tag, (uint32_t)(sizeof(tag) - 1)));

  /* Subdirectory with multi-cluster file, empty file, and colliding 8.3 prefixes */
  UINT16 sub = 0;
  AsciiToU16("MtkUfsPower", u16, 128);
  assert(DriverDiskFat16CreateDir(&img, winpe, u16, &sub));

  uint8_t big[25000];
  for (size_t i = 0; i < sizeof(big); i++) big[i] = (uint8_t)((i * 73U + 19U) & 0xFFU);
  AsciiToU16("MtkUfsPower.sys", u16, 128);
  assert(DriverDiskFat16AddFile(&img, sub, u16, big, sizeof(big)));

  AsciiToU16("MtkUfsPower_extra_very_long_name_26chars.inf", u16, 128);
  assert(DriverDiskFat16AddFile(&img, sub, u16, tag, (uint32_t)(sizeof(tag) - 1)));

  AsciiToU16("EMPTY.DAT", u16, 128);
  assert(DriverDiskFat16AddFile(&img, sub, u16, NULL, 0));

  /* Trigger chained subdirectory cluster expansion (>128 slots in one dir!) */
  UINT16 many = 0;
  AsciiToU16("ManyFilesDir", u16, 128);
  assert(DriverDiskFat16CreateDir(&img, winpe, u16, &many));
  for (int i = 0; i < 80; i++) {
    char fn[64];
    snprintf(fn, sizeof(fn), "LongCollisionPrefix_%03d.inf", i);
    AsciiToU16(fn, u16, 128);
    uint8_t b = (uint8_t)i;
    assert(DriverDiskFat16AddFile(&img, many, u16, &b, 1));
  }

  assert(DriverDiskFat16Finalize(&img));

  /* Verify MBR, VBR, and FAT1 == FAT2 */
  assert(Rd32(buf + 440) == 0x54373050U);
  assert(buf[446 + 4] == 0x0EU);
  assert(Rd32(buf + 446 + 8) == DRIVER_DISK_FAT16_PART_START_LBA);
  assert(Rd16(buf + 510) == 0xAA55U);

  const uint8_t *vbr = buf + DRIVER_DISK_FAT16_PART_START_LBA * DRIVER_DISK_FAT16_SECTOR_SIZE;
  assert(Rd16(vbr + 11) == 4096U);
  assert(vbr[13] == 1U);
  assert(memcmp(vbr + 43, "WOADRV     ", 11) == 0);
  assert(memcmp(vbr + 54, "FAT16   ", 8) == 0);
  assert(Rd16(vbr + 510) == 0xAA55U);

  size_t fat_bytes = (size_t)img.FatSecs * DRIVER_DISK_FAT16_SECTOR_SIZE;
  size_t fat1_off = (size_t)(DRIVER_DISK_FAT16_PART_START_LBA + DRIVER_DISK_FAT16_RESERVED_SECS) * DRIVER_DISK_FAT16_SECTOR_SIZE;
  assert(memcmp(buf + fat1_off, buf + fat1_off + fat_bytes, fat_bytes) == 0);

  /* Parse and verify all entries back from raw FAT16 bytes */
  PARSED_ENT ents[128];
  size_t n = ParseDirEntries(buf, &img, 0, ents, 128);
  assert(n == 2);
  assert(strcmp(ents[0].name, "$WinPEDriver$") == 0 && (ents[0].attr & 0x10));
  assert(strcmp(ents[1].name, "DRVTAG.TXT") == 0 && ents[1].size == sizeof(tag) - 1);

  uint16_t winpe_c = ents[0].clus;
  n = ParseDirEntries(buf, &img, winpe_c, ents, 128);
  assert(n == 4); /* ., .., MtkUfsPower, ManyFilesDir */
  assert(strcmp(ents[0].name, ".") == 0 && ents[0].clus == winpe_c);
  assert(strcmp(ents[1].name, "..") == 0 && ents[1].clus == 0);
  assert(strcmp(ents[2].name, "MtkUfsPower") == 0);
  assert(strcmp(ents[3].name, "ManyFilesDir") == 0);

  uint16_t sub_c = ents[2].clus;
  uint16_t many_c = ents[3].clus;
  n = ParseDirEntries(buf, &img, sub_c, ents, 128);
  assert(n == 5);
  assert(strcmp(ents[2].name, "MtkUfsPower.sys") == 0 && ents[2].size == sizeof(big));
  uint8_t big_read[sizeof(big)];
  ReadFatFile(buf, &img, ents[2].clus, ents[2].size, big_read);
  assert(memcmp(big, big_read, sizeof(big)) == 0);
  assert(strcmp(ents[3].name, "MtkUfsPower_extra_very_long_name_26chars.inf") == 0);
  assert(strcmp(ents[4].name, "EMPTY.DAT") == 0 && ents[4].size == 0 && ents[4].clus == 0);

  n = ParseDirEntries(buf, &img, many_c, ents, 128);
  assert(n == 82); /* . + .. + 80 files across multiple chained directory clusters! */
  for (int i = 0; i < 80; i++) {
    char expected[64];
    snprintf(expected, sizeof(expected), "LongCollisionPrefix_%03d.inf", i);
    assert(strcmp(ents[2 + i].name, expected) == 0);
    uint8_t b = 0xFF;
    ReadFatFile(buf, &img, ents[2 + i].clus, 1, &b);
    assert(b == (uint8_t)i);
  }

  free(buf);
}

static void PackHostDirRecursive(DRIVER_DISK_FAT16_IMAGE *img, UINT16 parent, const char *path) {
  DIR *d = opendir(path);
  assert(d != NULL);
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (de->d_name[0] == '.') continue;
    char full[1024];
    snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
    struct stat st;
    assert(stat(full, &st) == 0);
    CHAR16 name16[256];
    AsciiToU16(de->d_name, name16, 256);
    if (S_ISDIR(st.st_mode)) {
      UINT16 sub = 0;
      assert(DriverDiskFat16CreateDir(img, parent, name16, &sub));
      PackHostDirRecursive(img, sub, full);
    } else if (S_ISREG(st.st_mode)) {
      FILE *fp = fopen(full, "rb");
      assert(fp != NULL);
      uint8_t *data = NULL;
      if (st.st_size > 0) {
        data = malloc((size_t)st.st_size);
        assert(data != NULL);
        assert(fread(data, 1, (size_t)st.st_size, fp) == (size_t)st.st_size);
      }
      fclose(fp);
      assert(DriverDiskFat16AddFile(img, parent, name16, data, (uint32_t)st.st_size));
      free(data);
    }
  }
  closedir(d);
}

int main(int argc, char **argv) {
  TestNfitAndSsdt();
  TestFat16Builder();

  if (argc == 4 && strcmp(argv[1], "--pack") == 0) {
    uint8_t *buf = calloc(1, DRIVER_DISK_FAT16_DEF_IMAGE_SIZE);
    assert(buf != NULL);
    DRIVER_DISK_FAT16_IMAGE img;
    assert(DriverDiskFat16Init(&img, buf, DRIVER_DISK_FAT16_DEF_IMAGE_SIZE, "WOADRV"));
    UINT16 winpe = 0;
    CHAR16 name16[32];
    AsciiToU16("$WinPEDriver$", name16, 32);
    assert(DriverDiskFat16CreateDir(&img, 0, name16, &winpe));
    PackHostDirRecursive(&img, winpe, argv[2]);
    assert(DriverDiskFat16Finalize(&img));
    FILE *out = fopen(argv[3], "wb");
    assert(out != NULL);
    assert(fwrite(buf, 1, DRIVER_DISK_FAT16_DEF_IMAGE_SIZE, out) == DRIVER_DISK_FAT16_DEF_IMAGE_SIZE);
    fclose(out);
    free(buf);
    printf("Packed %s -> %s (%u clusters used)\n", argv[2], argv[3], img.NextCluster - 2U);
    return 0;
  }

  printf("DriverDiskCoreTest: ALL PASSED\n");
  return 0;
}
