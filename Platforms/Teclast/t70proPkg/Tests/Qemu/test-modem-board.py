#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The modem of the virtual T70 (t70-modem-board.inc) against the production
cores of MtkMdm.

The board runs under qtest. The cores of Windows/MtkWwan are built for the host
and joined by the glue of MdmControl.c and MdmDevice.c, written again in BRIDGE
because the originals need the WDK. Registers go through qtest, the modem's
shared memory is the board's RAM file, the firmware's PRM handler is the
board's BL31 service (machine property modem-smc). The modem's files land in a
folder of the work directory; every identity in the dialogue is invented.

handoff() is LK's modem hand-off for the board; virtual-tablet.py loads it."""

import argparse
import ctypes
import json
import mmap
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parents[4]                       # Mu-Silicium
PROJECT = ROOT.parent                         # holds t70pro-lk too
RAM, LK_DTB = 0x40000000, 0x47C80000
# Where the tablet's LK puts the hand-off: holes of the tablet's Windows memory
# map (virtual-tablet.py RESERVED). The image place and the tag place are
# concluded from the sizes of the holes alone.
PLACES = dict(tags=0x48410000, shared=0x8E000000, cached=0x8C000000,
              image=(0xDA000000, 0x08000000))
CACHE_OFFSET = 0x08000000
# Sizes LK takes from a callback instead of its table (id: size, LK address):
# 10 RAW_DFD 0x21db4; 41 MD_DRDI 0x21f14, 64 KiB for an image with
# drdi_version 3, which is what fills the tablet's hole of 0xe20000; 22
# 0x21fb0, "consys_size", taken as the rest of the cached hole of 0x16a0000.
# 23 (0x755a0, "md1_phy_cap_gear") and 42 (0x754d0, "md_data_en") keep the
# table's value without those settings.
SIZED = ({10: 0x800000, 41: 0x10000}, {22: 0x40000})
CORES = ("MdPower", "CcifHif", "CcciRing", "CcciCcifCore", "MdRuntime", "MdSmem", "LkCcciTags", "MdBoot",
         "MdCcb", "MdException", "FsTransport", "FsServer", "MdRpc", "MbimCore", "AtEngine")
BASIC = bytes.fromhex("a289cc33bcbb8b4fb6b0133ec2aae6df")      # MBIM basic connect
INTERNET = bytes.fromhex("7e5e2a7e4e6f7272736b656e7e5e2a7e")   # context type


def handoff(lk, places=PLACES):
    """{"info": the property ccci,modem_info_v2, "loads": [(address, bytes)]} as the
    tablet's LK (00-lk.bin) leaves them: region rows from its tables at 0xc2bc0
    (non-cached) and 0xc2e00 (cached), laid out as LK 0x23274 and 0x233f0 do,
    with one padding row where an alignment skips bytes."""
    def rows(off, count, base, md, sized):
        out, cur = [], 0
        for k in range(count):
            i, _, size, align, flags, _, _ = struct.unpack_from("<IIIIIIQ", lk, off + 32 * k)
            size = sized.get(i, size)
            start = (cur + align - 1) & ~(align - 1) if align else cur
            if start != cur:
                out.append((base + cur, i, cur, start - cur, 0, 4, md + cur))
                cur = start
            out.append((base + cur, i, cur, size, 0, flags, md + cur))
            cur += size
        return out

    def pack(table):
        return b"".join(struct.pack("<QQiIIIII", p, 0, i, o, s, a, f, m) for p, i, o, s, a, f, m in table)

    image, image_size = places["image"]
    nc = rows(0xC2BC0, 18, places["shared"], 0, SIZED[0])
    c = rows(0xC2E00, 3, places["cached"], CACHE_OFFSET, SIZED[1])
    total, cached = nc[-1][2] + nc[-1][3], c[-1][2] + c[-1][3]
    ccb = next(r for r in c if r[1] == 1)
    tags = [
        ("hdr_count", struct.pack("<I", 1)),
        ("hdr_tbl_inf", struct.pack("<QIhhII", image, image_size, 0, 0, 6, 6)),
        ("md_generation", struct.pack("<I", 6295)),
        ("smem_layout", struct.pack("<Q8I", places["shared"], 0, total, 0, 0, 0, 0, total, 0)),
        ("nc_smem_layout_num", struct.pack("<I", len(nc))), ("c_smem_layout_num", struct.pack("<I", len(c))),
        ("nc_smem_layout", pack(nc)), ("c_smem_layout", pack(c)),
        ("ccb_info", struct.pack("<QII", ccb[0], ccb[3], 0)),
        ("md1_bank4_cache_info", struct.pack("<QIII4x", places["cached"], CACHE_OFFSET, cached, len(c))),
        ("md1_bank4_cache_layout", b"".join(struct.pack("<QIII4x", r[0], r[6], r[3], r[1]) for r in c)),
        ("md1_smem_cahce_offset", struct.pack("<I", CACHE_OFFSET)),
        ("nc_smem_info_ext_num", struct.pack("<I", len(nc))),
        ("nc_smem_info_ext", b"".join(struct.pack("<IIII", r[2], r[6], r[3], r[1]) for r in nc)),
        ("md1_phy_cap", struct.pack("<I", 0)), ("mtee_support", struct.pack("<I", 0)),
        ("md1img", struct.pack("<I", 0x02000000)), ("md1_chk", b"CHECK_HEADER".ljust(0x200, b"\0")),
    ]
    blob = b""
    for name, value in tags:
        data = len(blob) + 76
        following = (data + len(value) + 7) & ~7
        blob += name.encode().ljust(64, b"\0") + struct.pack("<III", data, len(value), following) + value
        blob += bytes(following - len(blob))
    return dict(info=struct.pack("<QIiiiIi", places["tags"], len(blob), 0, 3, len(tags), 0, 0),
                loads=[(places["tags"], blob)], count=len(tags), shared=(places["shared"], total),
                cached=(places["cached"], cached), image=places["image"])


def tree(info):
    """A device tree with nothing but /chosen/ccci,modem_info_v2."""
    strings = b"ccci,modem_info_v2\0"
    body = (struct.pack(">I4xI8s", 1, 1, b"chosen") + struct.pack(">III", 3, len(info), 0) + info +
            bytes(-len(info) % 4) + struct.pack(">III", 2, 2, 9))
    head = struct.pack(">10I", 0xD00DFEED, 56 + len(body) + len(strings), 56, 56 + len(body), 40, 17, 16, 0,
                       len(strings), len(body))
    return head + bytes(16) + body + strings


BRIDGE = r"""
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <Library/MtkMdPrm.h>
#include "MdPower.h"
#include "CcifHif.h"
#include "MdRuntime.h"
#include "MdBoot.h"
#include "MdCcb.h"
#include "MdException.h"
#include "FsServer.h"
#include "MdRpc.h"
#include "MbimCore.h"
#include "AtEngine.h"
#include "LkCcciTags.h"
#include "MdSmem.h"

#define RAM 0x40000000ULL
#define POLL_MS 10U /* MDM_POLL_MS */
enum { LINE_CCIF = 258 - 32, LINE_WDT = 142 - 32, /* inputs of the interrupt controller */
       QUEUE_CONTROL = 0, QUEUE_RPC = 1, QUEUE_FS = 4, QUEUE_AT = 5,
       SYSTEM_RX = 2, SYSTEM_TX = 3, AT_RX = 10, AT_TX = 12, FS_RX = 14, RPC_RX = 32 };

typedef void (*MONITOR)(const uint64_t *, uint64_t *);
static int Wire;
static FILE *Replies;
static uint8_t *Ram, Level[640], Image[1 << 16];
static uint32_t Edges[640];
static uint64_t Clock;
static MONITOR Monitor;
static char Root[512], Dialogue[1 << 16];
static size_t DialogueBytes;

static struct {
    MTK_LK_TAGS Tags;
    MTK_MD_SMEM_LAYOUT Layout;
    MTK_CCIF_HIF Hif;
    MTK_MD_POWER_TRACE Trace;
    MTK_MD_BOOT Boot;
    MTK_CCCI_CCIF_LINE_STATE Lines[2];
    MTK_MD_EXCEPTION Exception;
    MDM_FS_TRANSPORT Fs;
    MDM_FS_SERVER Files;
    MDM_RPC Rpc;
    MBIM_CORE Mbim;
    MBIM_CORE_IP_INFO Ip;
    uint32_t Pending, RpcReplyBytes, Fault, ExceptionChannels, Unclaimed, BootResult, RuntimeBuild;
    uint32_t SystemDetail, FaultStatus[2], Session, Battery, ForceReason, StopStep;
    uint8_t Cold, Routed, Watchdog, ForceAsserted, TxPower, CcifReady, CcifPowered, NeedsPowerOff, Ready;
    uint8_t Handshake[MTK_MD_RT_HS1_BYTES], Packet[4096], Records[MTK_MD_RT_AP_AREA_BYTES];
} C;

/* ---- the board ---- */

static uint64_t Ask(const char *Format, ...)
{
    char Text[160];
    va_list Args;
    int Line;
    va_start(Args, Format);
    vdprintf(Wire, Format, Args);
    va_end(Args);
    for (;;) {
        if (!fgets(Text, sizeof(Text), Replies)) {
            fprintf(stderr, "the board is gone\n");
            exit(2);
        }
        if (sscanf(Text, "IRQ raise %d", &Line) == 1) {
            Level[Line] = 1;
            ++Edges[Line];
        } else if (sscanf(Text, "IRQ lower %d", &Line) == 1) {
            Level[Line] = 0;
        } else if (!strncmp(Text, "OK", 2)) {
            return strtoull(Text + 2, NULL, 0);
        } else {
            fprintf(stderr, "qtest: %s", Text);
            exit(2);
        }
    }
}

uint32_t h_read(uint64_t Address) { return (uint32_t)Ask("readl 0x%llx\n", (unsigned long long)Address); }
void h_write(uint64_t Address, uint32_t Value) { Ask("writel 0x%llx 0x%x\n", (unsigned long long)Address, Value); }
void h_step(uint64_t Ns) { Clock = Ask("clock_step %llu\n", (unsigned long long)Ns); }
int h_line(unsigned Gsiv) { return Level[Gsiv - 32]; }
static void *Shared(uint64_t Address) { return Ram + (Address - RAM); }

int h_open(const char *Socket, const char *Memory, uint64_t Bytes, const char *Controller, const char *Files,
           MONITOR Call)
{
    struct sockaddr_un Name = {.sun_family = AF_UNIX};
    const int File = open(Memory, O_RDWR);
    strncpy(Name.sun_path, Socket, sizeof(Name.sun_path) - 1);
    Wire = socket(AF_UNIX, SOCK_STREAM, 0);
    if (File < 0 || connect(Wire, (struct sockaddr *)&Name, sizeof(Name)))
        return 1;
    Ram = mmap(NULL, Bytes, PROT_READ | PROT_WRITE, MAP_SHARED, File, 0);
    Replies = fdopen(Wire, "r");
    snprintf(Root, sizeof(Root), "%s", Files);
    Monitor = Call;
    if (Ram == MAP_FAILED || !Replies)
        return 2;
    Ask("irq_intercept_in %s\n", Controller);
    h_step(1000000);
    return 0;
}

/* ---- the folder that holds the modem's files (MdmFs.c for the host) ---- */

typedef struct { int Fd; DIR *Dir; char Path[768]; } NODE;
static int32_t Err(void)
{
    return errno == ENOENT || errno == ENOTDIR ? MtkFsErrNotFound : errno == EACCES ? MtkFsErrAccess :
           errno == EMFILE ? MtkFsErrTooManyFiles : MtkFsErrDevice;
}
static char *Name(const uint16_t *Path)
{
    static char Text[2][768];
    static unsigned Turn;
    char *Out = Text[Turn ^= 1];
    int At = snprintf(Out, 512, "%s/", Root);
    for (; *Path && At < 766; ++Path)
        Out[At++] = *Path == '\\' ? '/' : (char)*Path;
    Out[At] = 0;
    return Out;
}
static void Fill(MDM_FS_STAT *Out, const struct stat *St)
{
    *Out = (MDM_FS_STAT){(S_ISDIR(St->st_mode) ? MTK_FS_ATTR_DIR : 0) |
        ((St->st_mode & 0444) && !(St->st_mode & 0222) ? MTK_FS_ATTR_READ_ONLY : 0),
        (uint64_t)St->st_size, St->st_mtime, St->st_atime, St->st_ctime};
}
static int32_t FileOpen(void *X, const uint16_t *Path, uint32_t Flags, void **File)
{
    const int Mode = Flags & MTK_FS_OPEN_CREATE_ALWAYS ? O_RDWR | O_CREAT | O_TRUNC :
                     Flags & MTK_FS_OPEN_CREATE ? O_RDWR | O_CREAT :
                     Flags & MTK_FS_OPEN_READ_ONLY ? O_RDONLY : O_RDWR;
    const int Fd = open(Name(Path), Mode, 0660);
    NODE *N;
    if (Fd < 0)
        return Err();
    N = calloc(1, sizeof(*N));
    N->Fd = Fd;
    *File = N;
    return 0;
}
static int32_t FileOpenDir(void *X, const uint16_t *Path, void **Out)
{
    NODE *N = calloc(1, sizeof(*N));
    snprintf(N->Path, sizeof(N->Path), "%s", Name(Path));
    N->Dir = opendir(N->Path);
    if (!N->Dir) {
        const int32_t E = Err();
        free(N);
        return E;
    }
    *Out = N;
    return 0;
}
static int32_t FileNext(void *X, void *Directory, MDM_FS_ENTRY *Entry)
{
    NODE *N = Directory;
    struct dirent *E = readdir(N->Dir);
    char Full[1100];
    struct stat St;
    if (!E)
        return MtkFsErrNoMoreFiles;
    snprintf(Full, sizeof(Full), "%s/%s", N->Path, E->d_name);
    if (stat(Full, &St))
        return Err();
    Fill(&Entry->Stat, &St);
    Entry->Length = (uint32_t)strlen(E->d_name);
    for (uint32_t I = 0; I <= Entry->Length && I < MDM_FS_NAME_CHARS; ++I)
        Entry->Name[I] = (uint8_t)E->d_name[I];
    return 0;
}
static int32_t FileRead(void *X, void *File, uint64_t At, void *Data, uint32_t Bytes, uint32_t *Done)
{
    const ssize_t N = pread(((NODE *)File)->Fd, Data, Bytes, (off_t)At);
    *Done = N < 0 ? 0 : (uint32_t)N;
    return N < 0 ? Err() : 0;
}
static int32_t FileWrite(void *X, void *File, uint64_t At, const void *Data, uint32_t Bytes, uint32_t *Done)
{
    const ssize_t N = pwrite(((NODE *)File)->Fd, Data, Bytes, (off_t)At);
    *Done = N < 0 ? 0 : (uint32_t)N;
    return N < 0 ? Err() : 0;
}
static int32_t FileSize(void *X, void *File, uint64_t *Bytes)
{
    struct stat St;
    if (fstat(((NODE *)File)->Fd, &St))
        return Err();
    *Bytes = (uint64_t)St.st_size;
    return 0;
}
static int32_t FileFlush(void *X, void *File) { return 0; }
static void FileClose(void *X, void *File)
{
    NODE *N = File;
    if (N->Dir)
        closedir(N->Dir);
    else
        close(N->Fd);
    free(N);
}
static int32_t FileStat(void *X, const uint16_t *Path, MDM_FS_STAT *Out)
{
    struct stat St;
    if (stat(Name(Path), &St))
        return Err();
    Fill(Out, &St);
    return 0;
}
static int32_t FileMakeDir(void *X, const uint16_t *Path) { return mkdir(Name(Path), 0770) ? Err() : 0; }
static int32_t FileRemove(void *X, const uint16_t *Path, bool Directory)
{
    return (Directory ? rmdir(Name(Path)) : unlink(Name(Path))) ? Err() : 0;
}
static int32_t FileRename(void *X, const uint16_t *From, const uint16_t *To)
{
    return rename(Name(From), Name(To)) ? Err() : 0;
}
static int32_t FileVolume(void *X, uint32_t *Block, uint64_t *Blocks)
{
    *Block = 4096;
    *Blocks = 16384;
    return 0;
}
static int32_t FileUtcOffset(void *X) { return 9 * 3600; }
static const MDM_FS_BACKEND Folder = {FileOpen, FileOpenDir, FileNext, FileRead, FileWrite, FileSize, FileFlush,
                                      FileClose, FileStat, FileMakeDir, FileRemove, FileRename, FileVolume,
                                      FileUtcOffset};

/* ---- MdmControl.c for the host, function by function ---- */

static void Isr(void);
static int ReadCcif(void *Base, uint32_t Offset, uint32_t *Value)
{
    *Value = h_read((uintptr_t)Base + Offset);
    return Offset < MTK_CCIF_SRAM_OFFSET && *Value == UINT32_MAX ? -1 : 0;
}
static int WriteCcif(void *Base, uint32_t Offset, uint32_t Value)
{
    h_write((uintptr_t)Base + Offset, Value);
    return 0;
}
static const MTK_CCCI_CCIF_IO Ap = {(void *)0x10209000, ReadCcif, WriteCcif},
                              Md = {(void *)0x1020A000, ReadCcif, WriteCcif};
static const uint64_t Regions[] = {0x10006000, 0x10001000, 0x10000000};
static int ReadPower(void *X, uint32_t Region, uint32_t Offset, uint32_t *Value)
{
    *Value = h_read(Regions[Region] + Offset);
    return 0;
}
static int WritePower(void *X, uint32_t Region, uint32_t Offset, uint32_t Value)
{
    h_write(Regions[Region] + Offset, Value);
    return 0;
}
static int ReadPhysical(void *X, uint64_t Address, uint32_t *Value)
{
    *Value = h_read(Address);
    return 0;
}
static int WritePhysical(void *X, uint64_t Address, uint32_t Value)
{
    h_write(Address, Value);
    return 0;
}
/* InvokeModem: the firmware's handler passes the three words to the monitor. */
static int InvokeModem(void *X, const uint64_t In[4], uint64_t Out[4])
{
    if (In[0] != MTK_MD_PRM_SIP_ID || !MtkMdPrmOperationValid(In[1], In[2], In[3]))
        return -1;
    Monitor(In, Out);
    return 0;
}
static void DelayUs(void *X, uint32_t Microseconds)
{
    h_step((uint64_t)Microseconds * 1000);
    Isr();
}
static const MTK_MD_POWER_OPS Ops = {.Read32 = ReadPower, .Write32 = WritePower, .Smc = InvokeModem,
                                     .ReadPhysical = ReadPhysical, .WritePhysical = WritePhysical,
                                     .DelayUs = DelayUs};
static void ClearViolation(void *X) { h_write(0x10219000 + 0x1fc, 0x80000000U); }

static void *Region(uint32_t Id, uint32_t *Bytes)
{
    const MTK_MD_SMEM_REGION *R = MtkMdSmemFind(&C.Layout, Id);
    if (!R || !R->Mapped)
        return NULL;
    *Bytes = R->Size;
    return R->Size ? Shared(R->ApAccess) : NULL;
}

static bool QueueCcif(uint32_t Queue, uint8_t *Packet, uint32_t Bytes)
{
    const MTK_CCIF_HIF_STATUS Status = MtkCcifHifSend(&C.Hif, &Ap, Queue, Packet, Bytes,
                                                      C.Boot.State == MtkMdBootWaitHs2);
    return Status == MtkCcifHifOk || Status == MtkCcifHifPosted;
}
static bool FsSend(void *X, uint8_t *Packet, uint32_t Bytes)
{
    return QueueCcif(C.Hif.UseException ? QUEUE_RPC : QUEUE_FS, Packet, Bytes);
}
static void FsDispatch(void *X, uint32_t Op, const MDM_FS_ARG *Args, uint32_t Count, MDM_FS_RESULT *Result)
{
    MdmFsServe(&C.Files, Op, Args, Count, Result);
}
static bool RpcRandom(uint32_t *Value)
{
    *Value = 0x70707070;
    return true;
}
static uint32_t RpcGpioInput(void *X, uint32_t Pin)
{
    return (h_read(0x10005200 + Pin / 32U * 0x10U) >> (Pin % 32U)) & 1U;
}

static bool ResetSram(void)
{
    const MTK_MD_SMEM_REGION *Debug = MtkMdSmemFind(&C.Layout, MTK_SMEM_USER_RAW_MDSS_DBG);
    return Debug && MtkCcifHifResetSram(&Ap, &Md, Debug->MdView, Debug->Size) == MtkCcifHifOk;
}

static int StartHif(void *X)
{
    uint32_t NormalBytes = 0, ExceptionBytes = 0, CcbBytes = 0;
    const MTK_MD_SMEM_REGION *CcbRegion;
    void *Normal, *Exception, *Ccb;
    MTK_MD_POWER_STATUS Status = MtkMdPowerCcifClocksOn(&Ops, &C.Trace);
    if (Status == MtkMdPowerOk) {
        C.CcifPowered = 1;
        Status = MtkMdPowerCcifReset(&Ops, &C.Trace);
    }
    if (Status == MtkMdPowerOk)
        Status = MtkMdPowerDpmaifClocksOn(&Ops, &C.Trace);
    if (Status == MtkMdPowerOk)
        Status = MtkMdPowerDpmaifReset(&Ops, &C.Trace);
    if (Status == MtkMdPowerOk)
        Status = MtkMdPowerDpmaifWakeup(&Ops, &C.Trace);
    if (Status != MtkMdPowerOk || !ResetSram())
        return -1;
    Normal = Region(MTK_SMEM_USER_CCISM_MCU, &NormalBytes);
    Exception = Region(MTK_SMEM_USER_CCISM_MCU_EXP, &ExceptionBytes);
    if (!Normal || !Exception)
        return -1;
    CcbRegion = MtkMdSmemFind(&C.Layout, MTK_SMEM_USER_RAW_CCB_CTRL);
    if (CcbRegion && CcbRegion->Size) {
        Ccb = Region(MTK_SMEM_USER_RAW_CCB_CTRL, &CcbBytes);
        if (MtkMdCcbWriteControl(Ccb, CcbBytes) != 0)
            return -1;
    }
    if (MtkCcifHifInitialize(&C.Hif, Normal, NormalBytes, Exception, ExceptionBytes) != MtkCcifHifOk)
        return -1;
    ((MTK_MD_SMEM_REGION *)MtkMdSmemFind(&C.Layout, MTK_SMEM_USER_CCISM_MCU))->Size =
        (uint32_t)C.Hif.Normal.UsedBytes;
    C.CcifReady = 1;
    return 0; /* StartData: the DPMAIF is not part of this test yet */
}

static int StartPower(void *X)
{
    uint32_t Domain = 0;
    MTK_MD_POWER_STATUS Status = ReadPower(NULL, MTK_MD_REGION_SPM, MTK_MD_SPM_PWR_STATUS, &Domain) ?
                                 MtkMdPowerIoError : MtkMdPowerOk;
    if (Status == MtkMdPowerOk && (C.Cold || (Domain & MTK_MD_PWR_STATUS_MD))) {
        C.NeedsPowerOff = 1;
        Status = MtkMdPowerStartPlatform(&Ops, &C.Trace);
        if (Status == MtkMdPowerOk)
            C.NeedsPowerOff = C.Cold = 0;
    }
    if (Status == MtkMdPowerOk) { /* the boot rails belong to the PMIC model */
        C.NeedsPowerOff = 1;
        Status = MtkMdPowerOn(&Ops, &C.Trace);
    }
    if (Status == MtkMdPowerOk) {
        (void)MtkCcciCcifRestoreLines(&Ap, C.Lines);
        C.Routed = 1;
        Status = MtkMdPowerLetGo(&Ops, &C.Trace);
    }
    return Status == MtkMdPowerOk ? 0 : -1;
}

/* MdmControlInterrupt for both lines and the watchdog, called where Windows
 * would deliver them. A level line nobody claims is delivered again at once
 * by Windows: counted, never left to spin here. */
static void Isr(void)
{
    for (unsigned Line = 0; Line < 2; ++Line) {
        for (unsigned Turn = 0; Level[LINE_CCIF + Line]; ++Turn) {
            MTK_CCCI_CCIF_LINE_RESULT Rx;
            if (!C.Routed || Turn == 64 ||
                MtkCcciCcifServiceLine(&Ap, Line ? MtkCcciCcifExceptionInterrupt : MtkCcciCcifDataInterrupt,
                                       &C.Lines[Line], &Rx) != MtkCcciCcifSuccess ||
                !(Rx.Claimed || Rx.Masked)) {
                ++C.Unclaimed;
                break;
            }
            if (Rx.Claimed && Rx.ReceivedChannels)
                C.Pending |= Rx.AckMask & Rx.ReceivedChannels;
        }
    }
    if (Edges[LINE_WDT]) {
        Edges[LINE_WDT] = 0;
        C.Watchdog |= C.Routed;
    }
}

static void ForceAssert(uint32_t Type, uint32_t P0, uint32_t P1, uint32_t P2)
{
    uint32_t Bytes = 0;
    uint32_t *Words = Region(MTK_SMEM_USER_RAW_FORCE_ASSERT, &Bytes);
    if (!Words || Bytes < 16U || C.ForceAsserted)
        return;
    Words[0] = Type;
    Words[1] = P0;
    Words[2] = P1;
    Words[3] = P2;
    (void)MtkCcciCcifSend(&Ap, MTK_CCIF_CH_SEQ_ERROR);
    C.ForceAsserted = 1;
    C.ForceReason = Type;
}

static bool SendMessage(uint32_t Channel, uint32_t Message, uint32_t Value)
{
    uint8_t Packet[16];
    MdmFsPut32(Packet, 0xffffffffU);
    MdmFsPut32(Packet + 4, Message);
    MdmFsPut32(Packet + 8, Channel);
    MdmFsPut32(Packet + 12, Value);
    return QueueCcif(QUEUE_CONTROL, Packet, sizeof(Packet));
}

static void SystemMessage(uint32_t Message, uint32_t Value)
{
    switch (Message) {
    case 0x105: /* MD_GET_BATTERY_INFO: the battery driver's voltage */
        Value = C.Battery;
        break;
    case 0x114:
    case 0x116:
        ++Message;
        break;
    case 0x110:
        C.TxPower = 1;
        return;
    default:
        C.SystemDetail = Message;
        return;
    }
    if (C.Boot.State == MtkMdBootReady)
        (void)SendMessage(SYSTEM_TX, Message, Value);
}

static void Note(char Side, const uint8_t *Text, size_t Bytes)
{
    for (size_t I = 0, Start = 1; I < Bytes && DialogueBytes + 4 < sizeof(Dialogue); ++I) {
        if (Text[I] == '\r' || Text[I] == '\n') {
            Start = 1;
            continue;
        }
        if (Start) {
            Dialogue[DialogueBytes++] = '\n';
            Dialogue[DialogueBytes++] = Side;
            Dialogue[DialogueBytes++] = ' ';
            Start = 0;
        }
        Dialogue[DialogueBytes++] = (char)Text[I];
    }
}

static MTK_MD_EVENT_ID Deliver(const MTK_CCIF_PACKET *Packet)
{
    switch (Packet->Channel) {
    case MTK_CCCI_CONTROL_RX:
        if (Packet->Data1 == 0)
            return MtkMdBootClassifyControl(Packet->Data1, Packet->Reserved);
        if (MtkMdExceptionMessage(&C.Exception, C.Packet, Packet->Bytes))
            (void)SendMessage(MTK_CCCI_CONTROL_TX, MTK_MD_EX, MTK_MD_EX_CHK_ID);
        break;
    case SYSTEM_RX:
        SystemMessage(Packet->Data1, Packet->Reserved);
        break;
    case AT_RX:
        Note('<', C.Packet + 16, Packet->Bytes - 16);
        MbimCoreAtReceive(&C.Mbim, C.Packet + 16, Packet->Bytes - 16, Clock / 1000000);
        break;
    case FS_RX:
        if (!MdmFsIngest(&C.Fs, C.Packet, Packet->Bytes))
            ForceAssert(0x400, 0, 0, 0);
        MdmFsPump(&C.Fs);
        break;
    case RPC_RX:
        C.RpcReplyBytes = MdmRpcReply(&C.Rpc, C.Packet, Packet->Bytes);
        break;
    default:
        break;
    }
    return MtkMdEventNone;
}

static bool PortBlocked(uint32_t Queue)
{
    if (Queue == QUEUE_AT)
        return C.Boot.State != MtkMdBootReady;
    if (Queue != QUEUE_RPC || !C.RpcReplyBytes)
        return false;
    if (C.Fault == MtkMdEeNone &&
        MtkCcifHifSend(&C.Hif, &Ap, QUEUE_RPC, C.Rpc.Reply, C.RpcReplyBytes,
                       C.Boot.State == MtkMdBootWaitHs2) == MtkCcifHifFull)
        return true;
    C.RpcReplyBytes = 0;
    return false;
}

static int Drain(MTK_MD_EVENT *Event)
{
    for (int More = 1; More;) {
        More = 0;
        for (uint32_t Queue = 0; Queue < MTK_CCIF_QUEUES; ++Queue) {
            for (unsigned Budget = 0; Budget < 16 && !PortBlocked(Queue); ++Budget) {
                MTK_CCIF_PACKET Packet;
                const MTK_CCIF_HIF_STATUS Status = MtkCcifHifReceive(&C.Hif, Queue, C.Packet, sizeof(C.Packet),
                                                                     &Packet);
                if (Status == MtkCcifHifEmpty)
                    break;
                if (Status != MtkCcifHifOk && Status != MtkCcifHifSequenceGap)
                    break;
                More = 1;
                Event->Id = Deliver(&Packet);
                Event->Bytes = Packet.Bytes;
                Event->Data = C.Packet;
                if (Status == MtkCcifHifSequenceGap)
                    ForceAssert(0x200, Packet.Channel, C.Hif.LastGapPrevious, Packet.Sequence);
                if (Event->Id != MtkMdEventNone)
                    return 1;
            }
        }
    }
    return 0;
}

static int NextEvent(void *X, MTK_MD_EVENT *Event)
{
    uint32_t Pending;
    if (C.Watchdog) {
        C.Watchdog = 0;
        Event->Id = MtkMdEventWatchdog;
        return 1;
    }
    MdmFsPump(&C.Fs);
    Pending = C.Pending;
    C.Pending = 0;
    if (Pending & (1U << MTK_CCIF_CH_D2H_EXCEPTION_INIT)) {
        C.ExceptionChannels = Pending;
        Event->Id = MtkMdEventException;
        return 1;
    }
    if (Pending & (1U << MTK_CCIF_CH_SRAM)) {
        MTK_CCIF_PACKET Packet;
        const MTK_CCIF_HIF_STATUS Status = MtkCcifHifReadHandshake1(&C.Hif, &Ap, MTK_MD_RT_MD_QUERY_BYTES,
                                                                    C.Handshake, sizeof(C.Handshake), &Packet);
        if (Status == MtkCcifHifSequenceGap)
            ForceAssert(0x200, Packet.Channel, C.Hif.LastGapPrevious, Packet.Sequence);
        if ((Status == MtkCcifHifOk || Status == MtkCcifHifSequenceGap) && Packet.Channel == MTK_CCCI_CONTROL_RX &&
            MtkMdBootClassifyControl(Packet.Data1, Packet.Reserved) == MtkMdEventHs1) {
            Event->Id = MtkMdEventHs1;
            Event->Bytes = Packet.Bytes;
            Event->Data = C.Handshake;
            return 1;
        }
    }
    return Drain(Event);
}

static int SendRuntime(void *X, const uint8_t *Message, uint32_t Bytes, int QueryValid)
{
    MTK_MD_HS1 Hs1;
    MTK_MD_HS2 Hs2;
    MTK_MD_RT_RESULT Result = {0};
    MTK_MD_BOOT_ENV Env;
    MTK_MD_RT_STATUS Built;
    uint8_t Payload[256], Dbm[MTK_MD_RT_DBM_BYTES];
    uint32_t RegionBytes = 0;
    uint64_t DbmPa = 0;
    void *Destination = Region(MTK_SMEM_USER_RAW_RUNTIME_DATA, &RegionBytes);
    MtkMdBootEnvDefaults(&Env);
    Env.ArchCounter = Clock;
    Env.TimeZone = -540;
    Env.UnixSeconds = 1798000000 + (int64_t)(Clock / 1000000000);
    C.RuntimeBuild = UINT32_MAX;
    if (!QueryValid || !Destination || !RpcRandom(&Env.RandomSeed))
        return -1;
    Built = MtkMdRuntimeParseHs1(Message, Bytes, &Hs1);
    if (Built == MtkMdRtOk)
        Built = MtkMdRuntimeBuild(&C.Layout, &Env, &Hs1, C.Records, sizeof(C.Records), &Result);
    if (Built == MtkMdRtOk && Result.Bytes > RegionBytes)
        Built = MtkMdRtTooSmall;
    if (Built == MtkMdRtOk)
        Built = MtkMdRuntimeBuildHs2(&C.Layout, Result.MultiMdMpu, Payload, sizeof(Payload), &Hs2);
    C.RuntimeBuild = (uint32_t)Built;
    if (Built != MtkMdRtOk)
        return -1;
    memcpy(Destination, C.Records, Result.Bytes);
    if (MtkMdRuntimeBuildDbm(&C.Layout, Dbm, sizeof(Dbm), &DbmPa) == MtkMdRtOk)
        memcpy(Shared(DbmPa), Dbm, sizeof(Dbm));
    return (int)MtkCcifHifWriteHandshake2(&C.Hif, &Ap, MTK_MD_RT_MD_QUERY_BYTES, Payload, Hs2.PayloadBytes,
                                          MTK_CCCI_CONTROL_TX);
}

static uint64_t NowMs(void *X) { return Clock / 1000000; }
static void WaitMs(void *X, uint32_t Milliseconds)
{
    h_step((uint64_t)Milliseconds * 1000000);
    Isr();
}
static void DropEvents(void *X) { C.Watchdog = 0; C.Pending = 0; }
static void BootStage(void *X, MTK_MD_BOOT_STATE State, uint32_t Detail) {}
static int StopRequested(void *X) { return 0; }

static uint32_t ServiceException(void *X)
{
    MTK_MD_EVENT Ignored;
    const uint32_t Pending = C.Pending;
    C.Pending = 0;
    MdmFsPump(&C.Fs);
    while (Drain(&Ignored)) {
    }
    return Pending;
}
static void SendException(void *X, uint32_t Channel)
{
    if (Channel == MTK_CCIF_CH_H2D_EXCEPTION_CLEARQ_ACK)
        (void)MtkCcifHifEnterException(&C.Hif);
    (void)MtkCcciCcifSend(&Ap, Channel);
}
static uint32_t ReadExceptionRecord(void *X, uint8_t *Record, uint32_t Bytes)
{
    uint32_t RegionBytes = 0;
    const void *Words = Region(MTK_SMEM_USER_RAW_MDSS_DBG, &RegionBytes);
    if (!Words)
        return 0;
    Bytes = Bytes < RegionBytes ? Bytes : RegionBytes;
    memcpy(Record, Words, Bytes);
    return Bytes;
}
static void ReadExceptionSram(void *X, uint32_t Words[MTK_MD_EE_SRAM_WORDS]) { (void)MtkCcifHifDumpSram(&Ap, Words); }

static void RunException(void)
{
    const MTK_MD_EXCEPTION_OPS Flow = {NULL, ServiceException, SendException, ClearViolation, ReadExceptionRecord,
                                       ReadExceptionSram, StopRequested, NowMs, WaitMs};
    if (C.Fault == MtkMdEeNone || !C.CcifReady)
        return;
    MtkMdExceptionRun(&C.Exception, &Flow, C.Fault, C.ExceptionChannels, !C.Boot.Hs1Got);
    (void)MtkMdPowerBootStatus(&Ops, C.FaultStatus);
}

static bool Service(void)
{
    MTK_MD_EVENT Event;
    while (C.Boot.State == MtkMdBootReady && NextEvent(NULL, &Event)) {
        if (Event.Id == MtkMdEventException || Event.Id == MtkMdEventWatchdog) {
            C.Fault = Event.Id == MtkMdEventException ? MtkMdEeException : MtkMdEeWatchdog;
            MtkMdBootSetException(&C.Boot);
        }
    }
    if (C.Boot.State == MtkMdBootReady && C.TxPower && SendMessage(SYSTEM_TX, 0x10E, 1))
        C.TxPower = 0;
    return C.Boot.State == MtkMdBootReady;
}

static bool SendAt(void *X, const uint8_t *Data, size_t Length)
{
    uint8_t Packet[16 + AT_ENGINE_MAX_COMMAND + AT_ENGINE_MAX_PAYLOAD];
    if (!Data || !Length || Length > sizeof(Packet) - 16 || C.Boot.State != MtkMdBootReady)
        return false;
    memset(Packet, 0, 16);
    MdmFsPut32(Packet + 4, (uint32_t)Length + 16U);
    MdmFsPut32(Packet + 8, AT_TX);
    memcpy(Packet + 16, Data, Length);
    Note('>', Data, Length);
    return QueueCcif(QUEUE_AT, Packet, (uint32_t)Length + 16);
}

/* ---- MdmDevice.c: start, service timer, stop ---- */

static void ResponseReady(void *X) {}
static void SessionChanged(void *X, uint32_t Id, bool Up, const MBIM_CORE_IP_INFO *Info)
{
    C.Session = (C.Session & ~(1U << Id)) | ((uint32_t)Up << Id);
    if (Up && Info)
        C.Ip = *Info;
}

int h_prepare(uint64_t Tags, uint32_t Bytes, uint32_t Count, uint64_t ImageBase, uint32_t ImageBytes,
              const uint8_t *Drdi, uint32_t DrdiBytes, uint32_t Battery)
{
    static uint8_t Snapshot[MTK_LK_TAGS_MAX_BYTES];
    static const MBIM_CORE_CONFIG Config = {.MaxControlTransfer = 4096, .MaxSessions = 8, .DefaultMtu = 1500,
                                            .HardwareInfo = "MediaTek MT6789"};
    const MBIM_CORE_IO Io = {NULL, SendAt, ResponseReady, SessionChanged, NULL};
    const MTK_MD_SMEM_PARAMS Params = {6295, 6789, ImageBase, ImageBytes, MTK_SMEM_CCB_CTRL_2M};
    memset(&C, 0, sizeof(C));
    if (Bytes > sizeof(Snapshot) || DrdiBytes > sizeof(Image))
        return 1;
    memcpy(Snapshot, Shared(Tags), Bytes);
    memcpy(Image, Drdi, DrdiBytes);
    /* the firmware's hand-off record: LK's image and a matching boot status */
    if (MtkLkTagsInit(&C.Tags, Snapshot, Bytes, 3, Count) != MtkLkTagsOk)
        return 2;
    if (MtkMdSmemInit(&C.Layout, &C.Tags, &Params) != MtkMdSmemOk)
        return 3;
    if (MtkMdRuntimeLkModemReady(&C.Layout, MTK_MD_RT_HANDOFF_IMAGE_LOAD_OK |
            (h_read(MTK_MD_BOOT_STATUS) == MTK_MD_EXPECTED_BOOT_STATUS ? MTK_MD_RT_HANDOFF_BOOT_STATUS_MATCHED : 0)) !=
        MtkMdRtOk)
        return 4;
    C.Fs.Send = FsSend;
    C.Fs.Dispatch = FsDispatch;
    C.Files.Io = &Folder;
    C.Rpc.Random = RpcRandom;
    C.Rpc.GpioInput = RpcGpioInput;
    C.Rpc.Drdi = Image;
    C.Rpc.DrdiBytes = DrdiBytes;
    C.Rpc.DrdiShared = Region(MTK_SMEM_USER_MD_DRDI, &C.Rpc.DrdiSharedBytes);
    if (!C.Rpc.DrdiShared)
        C.Rpc.DrdiSharedBytes = 0;
    C.Cold = 1;
    C.Battery = Battery;
    MtkMdBootInitialize(&C.Boot, MTK_MD_RT_MD_QUERY_BYTES);
    MbimCoreInitialize(&C.Mbim, &Config, &Io);
    return 0;
}

/* StartDevice and BootWork; the result is MTK_MD_BOOT_RESULT. */
int h_start(void)
{
    const MTK_MD_BOOT_OPS Boot = {NULL, StartHif, ClearViolation, StartPower, NextEvent, DropEvents, SendRuntime,
                                  NowMs, WaitMs, BootStage};
    memset(&C.Trace, 0, sizeof(C.Trace));
    memset(&C.Exception, 0, sizeof(C.Exception));
    C.Fault = MtkMdEeNone;
    C.RpcReplyBytes = C.ForceAsserted = C.TxPower = 0;
    C.ForceReason = C.SystemDetail = C.ExceptionChannels = 0;
    C.Fs.Requests = C.Fs.Rejected = 0;
    C.Files.Operations = 0;
    C.Files.Failures = C.Files.LastOp = C.Files.FailedOp = 0;
    C.Files.FailedStatus = 0;
    C.Rpc.Operations = C.Rpc.LastOp = C.Rpc.RefusedOp = C.Rpc.DrdiPairs = C.Rpc.DrdiStatus = 0;
    MbimCoreSetModemState(&C.Mbim, MbimModemBooting, NowMs(NULL));
    C.BootResult = (uint32_t)MtkMdBootStart(&C.Boot, &Boot);
    switch (C.BootResult) {
    case MtkMdBootStartFailed:
    case MtkMdBootHs1Timeout: C.Fault = MtkMdEeHs1Timeout; break;
    case MtkMdBootHs2Timeout: C.Fault = MtkMdEeHs2Timeout; break;
    case MtkMdBootWatchdog: C.Fault = MtkMdEeWatchdog; break;
    case MtkMdBootEarlyException: C.Fault = MtkMdEeException; break;
    default: break;
    }
    C.Ready = C.BootResult == MtkMdBootOk;
    MbimCoreSetModemState(&C.Mbim, C.Ready ? MbimModemReady : MbimModemFailed, NowMs(NULL));
    if (!C.Ready)
        RunException();
    return (int)C.BootResult;
}

/* The service timer for Milliseconds; 1 when the modem failed, which makes the
 * driver ask for a restart of the device (h_stop, h_start). */
int h_run(uint32_t Milliseconds)
{
    for (const uint64_t End = NowMs(NULL) + Milliseconds; NowMs(NULL) < End;) {
        WaitMs(NULL, POLL_MS);
        if (C.Ready && !Service()) {
            C.Ready = 0;
            MbimCoreSetModemState(&C.Mbim, MbimModemFailed, NowMs(NULL));
            RunException();
            return 1;
        }
        MbimCoreTick(&C.Mbim, NowMs(NULL));
    }
    return 0;
}

/* StopDevice with MdmControlStop; 0 when the modem is off. */
int h_stop(void)
{
    C.Ready = 0;
    MbimCoreSetModemState(&C.Mbim, MbimModemOff, NowMs(NULL));
    C.CcifReady = 0;
    C.StopStep = 0;
    MdmFsCloseAll(&C.Files);
    MdmFsReset(&C.Fs);
    if (C.NeedsPowerOff || C.CcifPowered) {
        C.Trace.FailedStep = 0;
        if (C.NeedsPowerOff && MtkMdPowerOff(&Ops, &C.Trace) == MtkMdPowerOk)
            C.NeedsPowerOff = 0;
        C.StopStep = C.Trace.FailedStep;
        if (!C.NeedsPowerOff && C.CcifPowered && MtkMdPowerCcifReset(&Ops, &C.Trace) == MtkMdPowerOk) {
            (void)ResetSram();
            C.Routed = 0;
            (void)MtkMdPowerCcifClocksOff(&Ops, &C.Trace);
            C.CcifPowered = 0;
        }
        if (C.Trace.FailedStep)
            C.StopStep = C.Trace.FailedStep;
    }
    Isr();
    if (C.NeedsPowerOff)
        return 1;
    MtkMdBootSetStopped(&C.Boot);
    return 0;
}

int h_mbim_send(const uint8_t *Data, uint32_t Bytes)
{
    return (int)MbimCoreSubmitFragment(&C.Mbim, Data, Bytes, NowMs(NULL));
}
int h_mbim_fetch(uint8_t *Data, uint32_t Capacity)
{
    size_t Bytes = 0;
    bool More;
    return MbimCoreFetchResponse(&C.Mbim, Data, Capacity, &Bytes, &More) == MbimCoreOk ? (int)Bytes : -1;
}
int h_drdi_copied(uint32_t Source, uint32_t Target, uint32_t Bytes)
{
    return C.Rpc.DrdiShared && Target + Bytes <= C.Rpc.DrdiSharedBytes &&
           !memcmp(C.Rpc.DrdiShared + Target, Image + Source, Bytes);
}
const char *h_dialogue(void)
{
    Dialogue[DialogueBytes] = 0;
    DialogueBytes = 0;
    return Dialogue;
}

const char *h_state(void)
{
    static char Text[1536];
    MBIM_CORE_SNAPSHOT M;
    MTK_MD_EE_INFO Info;
    MbimCoreGetSnapshot(&C.Mbim, &M);
    MtkMdExceptionParse(C.Exception.Record, C.Exception.RecordBytes, &Info);
    snprintf(Text, sizeof(Text),
             "boot=%u result=%u hs1-bytes=%u hs1-ms=%u wait-ms=%u runtime=%d build=%u power-step=%u failed-step=%u "
             "brom=%u slave=%u release-status=%#x unclaimed=%u masked=%u gaps=%u tx=%u rx=%u busy=%u "
             "fs-requests=%u fs-rejected=%u fs-failures=%u fs-failed-op=%#x fs-failed-status=%d fs-ops=%#llx "
             "rpc-ops=%#x rpc-refused=%#x drdi=%d drdi-shared=%u fault=%u force=%#x system=%#x stop-step=%u "
             "ee-flags=%#x ee-channels=%#x ee-bytes=%u ee-from-message=%u ee-class=%u ee-type=%#x ee-line=%u "
             "ee-status=%#x "
             "modem=%u init=%u init-failures=%u sim=%u radio=%u register=%u packet=%u sessions=%#x at-timeouts=%u "
             "failed-at=%u failed-at-result=%u failed-at-error=%u connect-at=%u connect-result=%u "
             "connect-error=%u connect-cause=%u up=%#x interface=%u mtu=%u address=%u.%u.%u.%u/%u dns=%u.%u.%u.%u "
             "ee-file=[%.200s]",
             C.Boot.State, C.BootResult, C.Boot.Hs1Bytes, C.Boot.Hs1Ms, C.Boot.WaitMs, C.Boot.RuntimeStatus,
             C.RuntimeBuild, C.Trace.Step, C.Trace.FailedStep, C.Trace.BromResult, C.Trace.SlaveEnable,
             C.Trace.ReleaseStatus[0], C.Unclaimed, C.Lines[0].Faulted | C.Lines[1].Faulted << 1,
             C.Hif.SequenceGaps, C.Hif.TxPackets, C.Hif.RxPackets, C.Hif.BusySkips, C.Fs.Requests, C.Fs.Rejected,
             C.Files.Failures, C.Files.FailedOp, C.Files.FailedStatus, (unsigned long long)C.Files.Operations,
             C.Rpc.Operations, C.Rpc.RefusedOp, (int)C.Rpc.DrdiStatus, C.Rpc.DrdiSharedBytes, C.Fault,
             C.ForceReason, C.SystemDetail, C.StopStep, C.Exception.Flags, C.Exception.Channels,
             C.Exception.RecordBytes, C.Exception.FromMessage, Info.Class, Info.Type, Info.Line, C.FaultStatus[0],
             M.ModemState, M.InitDone, M.InitFailures, M.ReadyState, M.RadioOn, M.RegisterState, M.PacketState,
             M.SessionsUp, M.AtTimeouts, M.FailedAtId, M.FailedAtResult, M.FailedAtError, M.ConnectAtId,
             M.ConnectResult, M.ConnectError, M.ConnectCause, C.Session, C.Ip.Interface, C.Ip.V4.Mtu,
             C.Ip.V4.Address[0], C.Ip.V4.Address[1], C.Ip.V4.Address[2], C.Ip.V4.Address[3], C.Ip.V4.PrefixLength,
             C.Ip.V4.Dns[0][0], C.Ip.V4.Dns[0][1], C.Ip.V4.Dns[0][2], C.Ip.V4.Dns[0][3], Info.File);
    return Text;
}
"""


def pairs(text):
    """ "a=1 b=[x y]" -> dict; numbers as int """
    out = {}
    for key, value in re.findall(r"([\w-]+)=(\[[^\]]*\]|\S+)", text):
        try:
            out[key] = int(value, 0)
        except ValueError:
            out[key] = value.strip("[]")
    return out


class Board:
    """One QEMU with the modem model, its monitor and the cores' library."""

    def __init__(self, qemu, out, library, ram=4 << 30):
        self.out, self.ram, self.events = out, ram, []
        memory = out / "ram"
        with memory.open("wb") as file:
            file.truncate(ram)
        self.log = (out / "qemu.log").open("wb")
        self.vm = subprocess.Popen(
            [str(qemu), "-M", "t70-test,modem-board=on,memory-backend=ram", "-object",
             f"memory-backend-file,id=ram,size={ram},mem-path={memory},share=on", "-m", str(ram >> 20),
             "-accel", "qtest", "-display", "none", "-nodefaults", "-qtest-log", "/dev/null",
             "-qtest", f"unix:{out}/qtest,server=on,wait=off", "-qmp", f"unix:{out}/qmp,server=on,wait=off"],
            stdout=self.log, stderr=subprocess.STDOUT)
        self.monitor = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try:
                self.monitor.connect(str(out / "qmp"))
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if self.vm.poll() is not None:
                    raise SystemExit(f"QEMU ended, see {out}/qemu.log")
                time.sleep(0.05)
        self.lines = self.monitor.makefile("rb")
        self.lines.readline()
        self.qmp("qmp_capabilities")
        self.memory = mmap.mmap(os.open(memory, os.O_RDWR), ram)
        gic = next(k["name"] for k in self.qmp("qom-list", path="/machine/unattached")
                   if k["type"] == "child<arm-gicv3>")
        self.cores = ctypes.CDLL(str(library))
        for name, result in (("h_read", ctypes.c_uint32), ("h_state", ctypes.c_char_p),
                             ("h_dialogue", ctypes.c_char_p)):
            getattr(self.cores, name).restype = result
        self.cores.h_read.argtypes = [ctypes.c_uint64]
        self.cores.h_write.argtypes = [ctypes.c_uint64, ctypes.c_uint32]
        self.cores.h_step.argtypes = [ctypes.c_uint64]
        self.cores.h_prepare.argtypes = [ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint64,
                                         ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint32, ctypes.c_uint32]
        self.call = ctypes.CFUNCTYPE(None, ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(ctypes.c_uint64))(
            self.smc)
        self.cores.h_open.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint64, ctypes.c_char_p,
                                      ctypes.c_char_p, ctypes.c_void_p]
        status = self.cores.h_open(str(out / "qtest").encode(), str(memory).encode(), ram,
                                   f"/machine/unattached/{gic}".encode(), str(out / "files").encode(),
                                   ctypes.cast(self.call, ctypes.c_void_p))
        assert status == 0, f"bridge start {status}"

    def qmp(self, command, **arguments):
        self.monitor.sendall(json.dumps({"execute": command, "arguments": arguments}).encode() + b"\n")
        while True:
            answer = json.loads(self.lines.readline())
            if "error" in answer:
                raise RuntimeError(f"{command} {arguments}: {answer['error']['desc']}")
            if "return" in answer:
                return answer["return"]
            self.events.append(answer.get("event"))

    def get(self, name):
        return self.qmp("qom-get", path="/machine", property=name)

    def set(self, name, value):
        self.qmp("qom-set", path="/machine", property=name, value=value)

    def smc(self, x, out):
        """MtkMdPrm: the request, argument and value go to the monitor, x0..x3 come back."""
        self.set("modem-smc", f"{x[1]} {x[2]} {x[3]}")
        for i, word in enumerate(self.get("modem-smc").split()):
            out[i] = int(word, 0)

    def monitor_call(self, *words):
        self.set("modem-smc", " ".join(str(w) for w in words))
        return [int(w, 0) for w in self.get("modem-smc").split()]

    def modem(self):
        return pairs(self.get("modem-state"))

    def driver(self):
        return pairs(self.cores.h_state().decode())

    def reset(self):
        """A cold start of the board: LK's state again."""
        self.events.clear()
        self.qmp("system_reset")             # the event can come before the answer
        while "RESET" not in self.events:
            self.events.append(json.loads(self.lines.readline()).get("event"))
        self.cores.h_step(1000000)

    def load(self, address, data):
        self.memory[address - RAM:address - RAM + len(data)] = data

    def close(self):
        self.vm.kill()
        self.vm.wait()
        self.log.close()


def build(cores, out):
    source = out / "bridge.c"
    source.write_text(BRIDGE, encoding="ascii")
    library = out / "cores.so"
    subprocess.run(["cc", "-shared", "-fPIC", "-O1", "-g", "-w", "-DMTK_CCCI_HOST_TEST", "-I", str(cores),
                    "-I", str(ROOT / "Silicon/MediaTek/MediaTekPkg/Include"),
                    "-o", str(library), str(source), *[str(cores / f"{name}.c") for name in CORES]], check=True)
    return library


class Run:
    def __init__(self, board, lk):
        self.board, self.cores, self.failed, self.notes = board, board.cores, [], []
        self.hand = handoff(lk)
        self.drdi = bytes((i * 31 + 7) & 0xFF for i in range(0x10000))    # invented md1drdi
        self.transaction = 0

    def check(self, name, good, detail=""):
        print(("ok    " if good else "FAIL  ") + name + (f"   {detail}" if detail and not good else ""), flush=True)
        if not good:
            self.failed.append(name)
        return good

    def cold(self, fault="none"):
        """LK's hand-off in memory, the board reset, the driver prepared."""
        board = self.board
        for address, data in self.hand["loads"]:
            board.load(address, data)
        board.load(LK_DTB, tree(self.hand["info"]))
        board.reset()
        board.set("modem-fault", fault)
        status = self.cores.h_prepare(self.hand["loads"][0][0], len(self.hand["loads"][0][1]), self.hand["count"],
                                      *self.hand["image"], self.drdi, len(self.drdi), 3987)
        return status

    def until(self, test, seconds=20):
        """Run the service timer until test(driver state) holds; False after the limit."""
        for _ in range(seconds * 10):
            if test(self.board.driver()):
                return True
            self.cores.h_run(100)
        return test(self.board.driver())

    def mbim(self, kind, body=b""):
        self.transaction += 1
        message = struct.pack("<III", kind, 12 + len(body), self.transaction) + body
        assert self.cores.h_mbim_send(message, len(message)) == 0
        return self.transaction

    def command(self, cid, kind, info=b""):
        return self.mbim(3, struct.pack("<II16sIII", 1, 0, BASIC, cid, kind, len(info)) + info)

    def answer(self, transaction, seconds=20):
        """(status, information) of a command, None when none came."""
        buffer = ctypes.create_string_buffer(4096)
        for _ in range(seconds * 10):
            while (size := self.cores.h_mbim_fetch(buffer, len(buffer))) >= 0:
                kind, _, number = struct.unpack_from("<III", buffer.raw)
                if number == transaction and kind == 0x80000001:
                    return struct.unpack_from("<I", buffer.raw, 12)[0], b""
                if number == transaction and kind == 0x80000003:
                    return struct.unpack_from("<I", buffer.raw, 40)[0], buffer.raw[48:size]
            self.cores.h_run(100)
        return None

    # ---- cases ----

    def registers(self):
        """What LK leaves and what the BL31 answers (B: the stock tee.img)."""
        board, read = self.board, self.cores.h_read
        self.check("hand-off parsed by the driver cores", self.cold() == 0)
        modem = board.modem()
        self.check("model read LK's hand-off", modem["state"] == "held" and modem["rows"] > 20 and modem["image"] == 1,
                   modem)
        self.check("MD1 on and held: PWR_CON 5, PWR_STATUS bit 0, boot ROM words 1",
                   read(0x10006300) == 5 and read(0x1000616C) & 1 and
                   [read(0x1001A824 + 4 * i) for i in range(4)] == [1] * 4)
        self.check("boot status is the device tree's value", read(0x1020E300) == 0x5443000C)
        self.check("CCIF lines low at start", not self.cores.h_line(258) and not self.cores.h_line(259))
        call = board.monitor_call
        self.check("BL31: unknown requests -15", all(call(n)[0] == 2 ** 64 - 15 for n in (0, 1, 4, 8, 14, 15)))
        self.check("BL31: MD_POWER_CONFIG op 2 and 3 give the boot ROM words",
                   call(6, 2) == [1, 1, 1, 1] and call(6, 3) == [0, 1, 1, 1], (call(6, 2), call(6, 3)))
        self.check("BL31: boot status through op 4", call(6, 4)[:2] == [0, 0x5443000C])
        self.check("BL31: unknown op of request 6", call(6, 5)[0] == 0xFFFFFFF2)
        self.check("BL31: flight mode", call(7, 1)[0] == 0 and call(7, 0)[0] == 0)
        self.check("BL31: clock request order", call(5, 1)[0] == 2 ** 64 - 15 and call(5, 0, 1)[0] == 0 and
                   call(5, 2)[0] == 0 and call(5, 1)[0] == 0 and call(5, 0, 0)[0] == 0)

    def boot(self, name="start"):
        result = self.cores.h_start()
        driver, modem = self.board.driver(), self.board.modem()
        self.check(f"{name}: handshake 1, runtime data, services, handshake 2",
                   result == 0 and driver["boot"] == 6 and modem["state"] == "ready" and modem["hs2"] == 1,
                   (result, driver, modem))
        self.check(f"{name}: the modem found nothing wrong",
                   not any(modem[k] for k in ("stray", "gaps", "bad-frames", "bus-errors", "rpc-refused",
                                              "fs-mismatch", "fs-short")) and not modem["assert"], modem)
        self.check(f"{name}: the driver found nothing wrong",
                   not any(driver[k] for k in ("unclaimed", "masked", "gaps", "fs-rejected", "rpc-refused",
                                               "force", "fault")), driver)
        return result == 0

    def services(self):
        driver, modem = self.board.driver(), self.board.modem()
        self.check("HS1 has 240 bytes", driver["hs1-bytes"] == 240, driver["hs1-bytes"])
        self.check("file requests served", driver["fs-requests"] == modem["fs"] >= 20 and
                   driver["fs-failures"] == 0, (driver["fs-requests"], modem["fs"], driver["fs-failures"],
                                                hex(driver["fs-failed-op"]), driver["fs-failed-status"]))
        nvram = self.board.out / "files/MD-Z/NVRAM/NVD_DATA"
        self.check("NVRAM folders made on the drive Z:", nvram.is_dir() and not any(nvram.iterdir()))
        self.check("RPC requests answered", modem["rpc"] >= 20 and driver["rpc-refused"] == 0)
        self.check("DRDI piece copied to the shared memory", driver["drdi"] == 1 and
                   self.cores.h_drdi_copied(0, 0, 0x200) == 1, driver["drdi"])
        self.cores.h_run(500)
        modem = self.board.modem()
        self.check("battery voltage answered", modem["battery"] == 3987, modem["battery"])

    def network(self):
        """The AT dialogue of the MBIM core up to a registered card."""
        up = self.until(lambda d: d["init"] and d["sim"] == 1 and d["register"] == 3 and d["packet"] == 2, 40)
        driver, modem = self.board.driver(), self.board.modem()
        self.check("card ready, registered at home, packet service attached", up, driver)
        self.check("no AT command failed or timed out", driver["at-timeouts"] == 0 and driver["failed-at"] == 0,
                   (driver["at-timeouts"], driver["failed-at"], driver["failed-at-result"],
                    driver["failed-at-error"]))
        self.check("no AT command the model does not know", modem["unknown-at"] == 0, modem["last-at"])

    def connect(self):
        status = self.answer(self.mbim(1, struct.pack("<I", 4096)))
        self.check("MBIM open", status is not None and status[0] == 0, status)
        apn = "internet".encode("utf-16-le")
        info = struct.pack("<11I16s", 0, 1, 60, len(apn), 0, 0, 0, 0, 0, 0, 0, INTERNET) + apn
        done = self.answer(self.command(12, 1, info), 60)
        driver = self.board.driver()
        self.check("MBIM connect: session 0 activated",
                   done is not None and done[0] == 0 and struct.unpack_from("<II", done[1])[1] == 1 and
                   driver["sessions"] & 1 and driver["up"] & 1, (done and done[0], driver))
        self.check("address, mask, name server and MTU of the context",
                   driver["address"] == "10.70.0.2/24" and driver["dns"] == "10.70.0.1" and driver["mtu"] == 1500,
                   (driver["address"], driver["dns"], driver["mtu"]))
        ip = self.answer(self.command(15, 0, struct.pack("<I", 0)))
        self.check("MBIM IP configuration", ip is not None and ip[0] == 0 and
                   bytes([24, 0, 0, 0, 10, 70, 0, 2]) in ip[1], ip and ip[0])

    def exception(self, fault, text, line=None):
        """A fault while the modem runs, the exception flow, then the restart."""
        self.board.set("modem-fault", fault)
        failed = self.until(lambda d: d["boot"] != 6, 15)
        driver, modem = self.board.driver(), self.board.modem()
        self.check(f"{fault}: the driver saw the exception", failed and driver["fault"] == 4, driver)
        self.check(f"{fault}: handshake and the three messages", driver["ee-flags"] & 0xF == 0xF and
                   modem["ee-step"] == 4 and modem["ex-ack"] >= 1, (hex(driver["ee-flags"]), modem))
        self.check(f"{fault}: the record names {text}", driver["ee-class"] == 0 and text in driver["ee-file"] and
                   (line is None or driver["ee-line"] == line), (driver["ee-class"], driver["ee-file"],
                                                                 driver["ee-line"]))
        return self.restart(fault)

    def restart(self, name):
        stopped = self.cores.h_stop()
        modem = self.board.modem()
        self.check(f"{name}: stop switches the modem off", stopped == 0 and modem["state"] == "off" and
                   not self.cores.h_line(258) and not self.cores.h_line(259), (stopped, modem["state"]))
        self.board.set("modem-fault", "none")
        return self.boot(f"{name}: restart")

    def refused(self, fault):
        """A malformed file request: the driver answers 'parameter' and goes on."""
        before = self.board.driver()["fs-rejected"]
        self.board.set("modem-fault", fault)
        self.cores.h_run(300)
        driver, modem = self.board.driver(), self.board.modem()
        self.check(f"{fault}: refused with -2, modem still up", driver["fs-rejected"] == before + 1 and
                   modem["fs-status"] == -2 and modem["state"] == "ready" and driver["boot"] == 6,
                   (driver["fs-rejected"], modem["fs-status"], modem["state"]))

    def silent(self, fault, result, reason):
        """A modem that never sends a handshake."""
        self.check(f"{fault}: prepared", self.cold(fault) == 0)
        got = self.cores.h_start()
        driver, modem = self.board.driver(), self.board.modem()
        self.check(f"{fault}: start ends with boot result {result}", got == result and driver["fault"] == reason,
                   (got, driver))
        self.check(f"{fault}: no interrupt left unclaimed", driver["unclaimed"] == 0, driver["unclaimed"])
        stopped = self.cores.h_stop()
        self.check(f"{fault}: stop", stopped == 0 and self.board.modem()["state"] == "off", stopped)
        return driver, modem


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qemu", type=Path, required=True, help="qemu-system-aarch64 with the t70-test board")
    parser.add_argument("--cores", type=Path, default=ROOT / "Windows/MtkWwan", help="driver sources")
    parser.add_argument("--lk", type=Path, default=PROJECT / "t70pro-lk/out/stock/00-lk.bin")
    parser.add_argument("--out", type=Path, help="keep the work folder (bridge, logs, the modem's files) here")
    args = parser.parse_args()
    out = args.out or Path(tempfile.mkdtemp(prefix="t70-modem-"))
    out.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(out / "files", ignore_errors=True)
    for drive in "OQSUVXYZ":                                  # MdmFs.c makes these roots
        (out / "files" / f"MD-{drive}").mkdir(parents=True)
    board = Board(args.qemu, out, build(args.cores, out))
    run = Run(board, args.lk.read_bytes())
    try:
        run.registers()
        if run.boot():
            run.services()
            run.network()
            run.connect()
            for fault in ("fs-zero", "fs-argc", "fs-long"):
                run.refused(fault)
            run.exception("assert", "injected by the test", 1)
            run.network()
            run.exception("fs-slot", "forced by the AP")
        run.silent("no-hs1", 5, 1)
        run.silent("no-hs2", 6, 2)
        (out / "dialogue.txt").write_text(board.cores.h_dialogue().decode(errors="replace") + "\n")
        print("unmodelled registers:", board.get("unmodelled").replace("\n", "; ") or "none")
    finally:
        board.close()
        (out / "ram").unlink(missing_ok=True)
        if not args.out:
            shutil.rmtree(out, ignore_errors=True)
    print(f"{len(run.failed)} failed" + (": " + "; ".join(run.failed) if run.failed else ""))
    return 1 if run.failed else 0


if __name__ == "__main__":
    sys.exit(main())
