// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef DRIVER_DISK_NFIT_CORE_H_
#define DRIVER_DISK_NFIT_CORE_H_

#ifdef DRIVER_DISK_NFIT_CORE_HOST
#include <stdint.h>
#include <stddef.h>
typedef uint8_t  UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t   UINTN;
typedef char     CHAR8;
typedef uint16_t CHAR16;
typedef uint8_t  BOOLEAN;
typedef void     VOID;
#ifndef TRUE
#define TRUE  ((BOOLEAN)1)
#endif
#ifndef FALSE
#define FALSE ((BOOLEAN)0)
#endif
#ifndef CONST
#define CONST const
#endif
#ifndef STATIC
#define STATIC static
#endif
#ifndef IN
#define IN
#endif
#ifndef OUT
#define OUT
#endif
#else
#include <Base.h>
#endif

#define DRIVER_DISK_NFIT_ALIGN_BYTES      0x200000ULL
#define DRIVER_DISK_NFIT_TABLE_SIZE       224U
#define DRIVER_DISK_NFIT_SSDT_SIZE        111U
#define DRIVER_DISK_NFIT_HANDLE_NVD0      0x0000FFFEU

#define DRIVER_DISK_FAT16_SECTOR_SIZE     4096U
#define DRIVER_DISK_FAT16_PART_START_LBA  16U
#define DRIVER_DISK_FAT16_RESERVED_SECS   1U
#define DRIVER_DISK_FAT16_NUM_FATS        2U
#define DRIVER_DISK_FAT16_ROOT_ENTRIES    512U
#define DRIVER_DISK_FAT16_MIN_IMAGE_SIZE  (18U * 1024U * 1024U)
#define DRIVER_DISK_FAT16_DEF_IMAGE_SIZE  (20U * 1024U * 1024U)
#define DRIVER_DISK_FAT16_MAX_IMAGE_SIZE  (64U * 1024U * 1024U)

#pragma pack(push, 1)
typedef struct {
  UINT32 Signature;
  UINT32 Length;
  UINT8  Revision;
  UINT8  Checksum;
  UINT8  OemId[6];
  UINT8  OemTableId[8];
  UINT32 OemRevision;
  UINT32 CreatorId;
  UINT32 CreatorRevision;
  UINT32 Reserved;
  /* Structure 0: System Physical Address Range (56 bytes = 0x38) */
  UINT16 SpaType;
  UINT16 SpaLength;
  UINT16 SpaIndex;
  UINT16 SpaFlags;
  UINT32 SpaReserved;
  UINT32 SpaProximityDomain;
  UINT8  SpaRangeTypeGuid[16];
  UINT64 SpaBase;
  UINT64 SpaSize;
  UINT64 SpaMemoryAttr;
  /* Structure 1: NVDIMM Region Mapping (48 bytes = 0x30) */
  UINT16 MapType;
  UINT16 MapLength;
  UINT32 MapNfitHandle;
  UINT16 MapPhysicalId;
  UINT16 MapRegionId;
  UINT16 MapSpaIndex;
  UINT16 MapCtrlIndex;
  UINT64 MapRegionSize;
  UINT64 MapRegionOffset;
  UINT64 MapDpaBase;
  UINT16 MapInterleaveIndex;
  UINT16 MapInterleaveWays;
  UINT16 MapStateFlags;
  UINT16 MapReserved;
  /* Structure 4: NVDIMM Control Region (80 bytes = 0x50) */
  UINT16 CtrlType;
  UINT16 CtrlLength;
  UINT16 CtrlIndex;
  UINT16 CtrlVendorId;
  UINT16 CtrlDeviceId;
  UINT16 CtrlRevisionId;
  UINT16 CtrlSubsysVendorId;
  UINT16 CtrlSubsysDeviceId;
  UINT16 CtrlSubsysRevId;
  UINT8  CtrlValidFields;
  UINT8  CtrlMfgLocation;
  UINT16 CtrlMfgDate;
  UINT16 CtrlReserved0;
  UINT32 CtrlSerialNumber;
  UINT16 CtrlFormatCode;
  UINT16 CtrlNumBlockCtrlWin;
  UINT8  CtrlZeroTail[48];
} DRIVER_DISK_NFIT_TABLE;
#pragma pack(pop)

typedef CHAR8 DRIVER_DISK_ASSERT_NFIT_SIZE[(sizeof (DRIVER_DISK_NFIT_TABLE) == DRIVER_DISK_NFIT_TABLE_SIZE) ? 1 : -1];

typedef struct {
  UINT8  *Buffer;
  UINTN  TotalBytes;
  UINT32 TotalSecs;
  UINT32 PartSecs;
  UINT32 FatSecs;
  UINT32 DataStartRel;
  UINT32 DataClusters;
  UINT32 RootEntryUsed;
  UINT32 NextCluster;
  UINT8  VolumeLabel[11];
} DRIVER_DISK_FAT16_IMAGE;

extern CONST UINT8 gDriverDiskNfitSsdtAml[DRIVER_DISK_NFIT_SSDT_SIZE];

UINT8
DriverDiskAcpiChecksum (
  IN CONST UINT8 *Data,
  IN UINTN       Length
  );

BOOLEAN
DriverDiskBuildNfitTable (
  IN  UINT64         SpaBase,
  IN  UINT64         SpaSize,
  OUT DRIVER_DISK_NFIT_TABLE *OutNfit
  );

BOOLEAN
DriverDiskFat16Init (
  OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN  UINT8           *Buffer,
  IN  UINTN           BufferSize,
  IN  CONST CHAR8     *VolumeLabel
  );

BOOLEAN
DriverDiskFat16CreateDir (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN     UINT16          ParentCluster,
  IN     CONST CHAR16    *Name,
  OUT    UINT16          *OutCluster
  );

BOOLEAN
DriverDiskFat16AddFile (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN     UINT16          ParentCluster,
  IN     CONST CHAR16    *Name,
  IN     CONST UINT8     *Data,
  IN     UINT32          Size
  );

BOOLEAN
DriverDiskFat16Finalize (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img
  );

#endif
