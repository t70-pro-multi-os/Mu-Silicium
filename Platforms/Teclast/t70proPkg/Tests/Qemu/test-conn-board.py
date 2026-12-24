#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the production CONN, BTIF, STP, WMT and Bluetooth HCI code of the Windows
drivers against the connectivity chip of the T70 QEMU board (t70-conn-board.inc).

The C cores are compiled for the host and reach the board over qtest; guest
memory is a shared file, so the DMA FIFOs and the EMI window are the same bytes
on both sides. Time is the board's virtual clock, one millisecond per step."""

import argparse
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[5]
RAM_BYTES = 2 << 30
EMI = 0x7F000000  # consys reservation as LK places it: 16 MiB aligned, below 2 GiB
BRIDGE = r"""
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <Library/MtkConnBoot.h>
#include <Library/MtkWmtMode.h>
#include "BtifDma.h"
#include "HciTransport.h"
#include "VendorInit.h"

#define RAM_BASE 0x40000000ULL
#define TX_VFF 0x50000000ULL
#define RX_VFF 0x50002000ULL
#define STORM 64U
#define EVENTS 64U
#define MTK_WMT_FUNCTION_BT 0U /* Driver.c */

typedef int (*SHA)(const unsigned char *, unsigned, unsigned char *);
typedef struct {
    int fd;
    size_t held;
    char bytes[1 << 16];
} WIRE;
static WIRE qtest_wire = { -1 }, qmp_wire = { -1 };
static int broken, corrupt;
static unsigned char *ram;
static unsigned long long ram_bytes, now_ns;
static SHA sha;

static int wire_open(WIRE *wire, const char *path)
{
    struct sockaddr_un name = { .sun_family = AF_UNIX };

    strncpy(name.sun_path, path, sizeof(name.sun_path) - 1);
    wire->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    return connect(wire->fd, (struct sockaddr *)&name, sizeof(name));
}

static const char *wire_line(WIRE *wire)
{
    static char line[512];
    char *end;
    size_t n;

    while (!(end = memchr(wire->bytes, '\n', wire->held))) {
        ssize_t got = wire->held < sizeof(wire->bytes) ?
            read(wire->fd, wire->bytes + wire->held, sizeof(wire->bytes) - wire->held) : 0;

        if (got <= 0) {
            broken = 1;
            return "";
        }
        wire->held += got;
    }
    n = end - wire->bytes;
    memcpy(line, wire->bytes, n < sizeof(line) - 1 ? n : sizeof(line) - 1);
    line[n < sizeof(line) - 1 ? n : sizeof(line) - 1] = 0;
    wire->held -= n + 1;
    memmove(wire->bytes, end + 1, wire->held);
    return line;
}

static const char *qtest(const char *format, ...)
{
    char command[128];
    const char *line;
    va_list ap;
    int n;

    va_start(ap, format);
    n = vsnprintf(command, sizeof(command) - 2, format, ap);
    va_end(ap);
    strcpy(command + n++, "\n");
    if (broken || write(qtest_wire.fd, command, n) != n) {
        broken = 1;
        return "0";
    }
    line = wire_line(&qtest_wire);
    if (strncmp(line, "OK", 2)) {
        fprintf(stderr, "qtest: %s-> %s\n", command, line);
        broken = 1;
        return "0";
    }
    return line[2] ? line + 3 : "0";
}

unsigned reg_read(unsigned long long address, unsigned width)
{
    return strtoul(qtest("read%c 0x%llx", width == 1 ? 'b' : 'l', address), NULL, 0);
}

void reg_write(unsigned long long address, unsigned width, unsigned value)
{
    qtest("write%c 0x%llx 0x%x", width == 1 ? 'b' : 'l', address, value);
}

static void step_us(unsigned us)
{
    now_ns = strtoull(qtest("clock_step %llu", us * 1000ULL), NULL, 0);
}

unsigned long long now_ms(void)
{
    return now_ns / 1000000;
}

/* The six interrupt lines of the chip as the board drives them into the GIC:
 * bit 0 GSIV 439, 1 441, 2 442, 3 222 (BTIF), 4 216 (TX), 5 217 (RX). */
unsigned lines(void)
{
    static const char ask[] = "{\"execute\":\"qom-get\",\"arguments\":"
        "{\"path\":\"/machine\",\"property\":\"conn-lines\"}}\n";
    const char *line, *value;

    if (broken || write(qmp_wire.fd, ask, sizeof(ask) - 1) != sizeof(ask) - 1) {
        broken = 1;
        return 0;
    }
    do {
        line = wire_line(&qmp_wire);
    } while (!broken && !strstr(line, "\"return\"") && !strstr(line, "\"error\""));
    value = strstr(line, "\"return\": ");
    if (!value) {
        broken = 1;
        return 0;
    }
    return strtoul(value + 10, NULL, 0);
}

int bridge_open(const char *qtest_path, const char *qmp_path, const char *ram_path,
                unsigned long long bytes, SHA digest)
{
    static const char hello[] = "{\"execute\":\"qmp_capabilities\"}\n";
    int fd = open(ram_path, O_RDWR);

    ram = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ram_bytes = bytes;
    sha = digest;
    if (fd < 0 || ram == MAP_FAILED || wire_open(&qtest_wire, qtest_path) ||
        wire_open(&qmp_wire, qmp_path)) {
        return 1;
    }
    wire_line(&qmp_wire);
    if (write(qmp_wire.fd, hello, sizeof(hello) - 1) < 0) {
        return 1;
    }
    wire_line(&qmp_wire);
    step_us(1);
    return broken;
}

int bridge_broken(void)
{
    return broken;
}

unsigned char *guest(unsigned long long address)
{
    return ram + (address - RAM_BASE);
}

/* ---- Windows kernel calls the cores make ---- */

ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG *counter)
{
    *counter = now_ns / 100;
    return now_ns / 100;
}

VOID KeStallExecutionProcessor(ULONG us)
{
    step_us(us);
}

VOID TestDsb(unsigned barrier)
{
}

VOID RtlCopyMemory(PVOID to, const void *from, SIZE_T bytes)
{
    memcpy(to, from, bytes);
}

PVOID RtlSecureZeroMemory(PVOID at, SIZE_T bytes)
{
    return memset(at, 0, bytes);
}

/* ---- MtkConn: power, A-die probe, ROM patches, MCU start ---- */

static MTK_CONN_BOOT boot;

static int power_read(void *context, MTK_CONN_REGION region, unsigned offset, unsigned *value)
{
    *value = reg_read((region == MtkConnSpm ? 0x10006000 : 0x10001000) + offset, 4);
    return broken;
}

static int power_write(void *context, MTK_CONN_REGION region, unsigned offset, unsigned value)
{
    reg_write((region == MtkConnSpm ? 0x10006000 : 0x10001000) + offset, 4, value);
    return broken;
}

static int wait_us(void *context, unsigned us)
{
    step_us(us);
    return broken;
}

static void barrier(void *context)
{
}

static unsigned long long boot_address(MTK_CONN_ROM_REGION region, unsigned offset)
{
    static const unsigned base[] = {
        [MtkConnRomRgu] = 0x10007000, [MtkConnRomTop] = 0x180b1000,
        [MtkConnRomMcuCfg] = 0x18002000, [MtkConnHostCsr] = 0x18007000,
        [MtkConnSysram] = 0x180c1000, [MtkConnMcuMem] = 0x180c0000,
        [MtkConnGpio] = 0x10005000, [MtkConnIoCfg] = 0x11ea0000,
        [MtkConnRfSpi] = 0x180c6000,
    };

    return base[region] + offset;
}

static int boot_read(void *context, MTK_CONN_ROM_REGION region, unsigned offset, unsigned *value)
{
    *value = reg_read(boot_address(region, offset), 4);
    return broken;
}

static int boot_write(void *context, MTK_CONN_ROM_REGION region, unsigned offset, unsigned value)
{
    reg_write(boot_address(region, offset), 4, value);
    return broken;
}

static int boot_sha(void *context, const unsigned char *data, unsigned size, unsigned char digest[32])
{
    return sha(data, size, digest);
}

static int boot_emi(void *context, unsigned long long address, const unsigned char *data, unsigned size)
{
    if (address < RAM_BASE || address + size > RAM_BASE + ram_bytes) {
        return 1;
    }
    memcpy(guest(address), data, size);
    if (corrupt && size > 64) {
        guest(address)[size / 2] ^= 1;
    }
    return 0;
}

static int rail(void *context, MTK_CONN_PROBE_RAIL which, int enable)
{
    return 0; /* VCN18 and VCN13 belong to the PMIC model, not to this chip */
}

void emi_corrupt(int on)
{
    corrupt = on;
}

int conn_probe(unsigned long long emi, unsigned *adie)
{
    static const MTK_CONN_POWER_IO power = { NULL, power_read, power_write, wait_us, barrier };
    static const MTK_CONN_BOOT_IO io = { { NULL, boot_read, boot_sha, boot_emi }, boot_write, NULL };
    static const MTK_CONN_PROBE_IO probe = { NULL, rail };
    MTK_CONN_POWER_STATUS status;

    memset(&boot, 0, sizeof(boot));
    status = MtkConnBootInit(&boot, &power, &io);
    return status != MtkConnPowerOk ? status :
           MtkConnBootProbeAdie(&boot, emi, MTK_CONN_EMI_SIZE, &probe, adie);
}

int conn_start(unsigned long long emi, unsigned adie, const unsigned char *bt, unsigned bt_bytes,
               const unsigned char *wifi, unsigned wifi_bytes,
               const unsigned char *mcu, unsigned mcu_bytes)
{
    const MTK_CONN_ROM_SET set = { {
        [MtkConnRomBluetooth] = { bt, bt_bytes }, [MtkConnRomWifi] = { wifi, wifi_bytes },
        [MtkConnRomMcu] = { mcu, mcu_bytes },
    } };
    MTK_CONN_POWER_STATUS status = MtkConnBootStart(&boot, emi, MTK_CONN_EMI_SIZE, adie, &set);

    return status != MtkConnPowerOk ? status : MtkConnBootCheck(&boot);
}

int conn_stop(void)
{
    return MtkConnBootStop(&boot);
}

/* ---- MtkBtif: the owner of Windows/MtkBtif/Driver.c, function by function ---- */

typedef struct {
    MTK_BTIF_CORE Fifo;
    MTK_BTIF_DMA Dma;
    MTK_WMT_MODE Mode;
    MTK_WMT_FULL_CONTROL Radio;
    MTK_BT_HCI_TRANSPORT Hci;
    MTK_BT_VENDOR_INIT Vendor;
    ULONG HciEpoch;
    BOOLEAN Negotiating, Session, Online, VendorReady, Child, RxPaused, PendingActive;
    NTSTATUS Fault, WriteStatus;
    ULONGLONG RetryAt;
    MTK_STP_FRAME PendingFrame;
    ULONG PendingOffset, PendingLength, PendingRawLength;
    UCHAR PendingRaw[MTK_BTIF_RX_BUDGET];
    /* The Bluetooth stack above the child device: the writes it queued, whether
     * it keeps reads pended, and the events those reads returned. */
    BOOLEAN Reads;
    unsigned WriteHead, WriteCount, EventHead, EventCount;
    struct {
        ULONG Bytes;
        UCHAR Raw[FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + 1024];
    } Write[8];
    struct {
        ULONG Bytes;
        UCHAR Data[257];
    } Event[EVENTS];
    unsigned Storms, Unclaimed, Thermal, Interrupts, Paused;
} OWNER;
typedef struct {
    ULONG Line, Written;
    BOOLEAN First, Negotiating, More, Claimed, Retry, Wrote;
    UCHAR Bytes[MTK_BTIF_RX_BUDGET];
} PASS;
static OWNER owner;

static NTSTATUS exact(NTSTATUS status)
{
    return status == STATUS_SUCCESS || !NT_SUCCESS(status) ? status : STATUS_DEVICE_NOT_READY;
}

static int btif_read(void *context, unsigned region, unsigned offset, unsigned width, unsigned *value)
{
    static const unsigned base[] = { 0x1100c000, 0x10217b00, 0x10217b80 };

    *value = reg_read(base[region] + offset, width);
    return broken;
}

static int btif_write(void *context, unsigned region, unsigned offset, unsigned width, unsigned value)
{
    static const unsigned base[] = { 0x1100c000, 0x10217b00, 0x10217b80 };

    reg_write(base[region] + offset, width, value);
    return broken;
}

/* BtifCoreWrite: the TX interrupt enable of the core serves PIO only */
static int core_write(void *context, unsigned region, unsigned offset, unsigned width, unsigned value)
{
    return owner.Dma.Running && offset == 4 ? 0 : btif_write(context, region, offset, width, value);
}

static int dma_read(void *context, unsigned region, unsigned offset, unsigned *value)
{
    return btif_read(context, region, offset, 4, value);
}

static int dma_write(void *context, unsigned region, unsigned offset, unsigned value)
{
    return btif_write(context, region, offset, 4, value);
}

static void stall(void *context, unsigned us)
{
    step_us(us);
}

/* BtifQuietFifo: the lines that were live */
static ULONG quiet(void)
{
    BOOLEAN tx = FALSE, rx = FALSE;

    (void)MtkBtifDmaQuiet(&owner.Dma, &tx, &rx);
    return (tx ? 1U << MTK_BTIF_LINE_TX_DMA : 0) | (rx ? 1U << MTK_BTIF_LINE_RX_DMA : 0);
}

/* BtifProcessFullBytes with BtifWmtEvent */
static NTSTATUS process(const UCHAR *bytes, ULONG length)
{
    MTK_STP_FULL_LINK *link = &owner.Mode.Link;

    for (ULONG at = 0; at < length;) {
        unsigned raw = 0;
        ULONG used = 0;
        MTK_STP_FRAME frame, event;
        MTK_STP_STATUS rx = MtkStpFullReceive(link, bytes + at, length - at, &raw, &frame);

        if (rx != MtkStpNeedMore && rx != MtkStpFrameReady) {
            return STATUS_DATA_ERROR;
        }
        if (rx == MtkStpFrameReady) {
            if (frame.Channel == MTK_BT_STP_CHANNEL && owner.HciEpoch) {
                NTSTATUS status = MtkBtHciReceive(&owner.Hci, owner.HciEpoch, &frame, &used);

                if (status != STATUS_SUCCESS &&
                    !(status == STATUS_DEVICE_BUSY && used == frame.Length)) {
                    ULONG tail = length - at - raw;

                    if (status != STATUS_DEVICE_BUSY) {
                        return status;
                    }
                    if (tail > sizeof(owner.PendingRaw)) {
                        return STATUS_BUFFER_OVERFLOW;
                    }
                    owner.PendingFrame = frame;
                    owner.PendingOffset = used;
                    owner.PendingLength = frame.Length;
                    owner.PendingActive = TRUE;
                    memcpy(owner.PendingRaw, bytes + at + raw, tail);
                    owner.PendingRawLength = tail;
                    owner.RxPaused = TRUE;
                    owner.Paused++;
                    return exact(MtkBtifDmaMask(&owner.Dma));
                }
            } else if (frame.Channel == MTK_STP_WMT_CHANNEL) {
                for (unsigned next = 0; MtkWmtNextMessage(&frame, &next, &event);) {
                    if (event.Length >= 2 && event.Data[1] == 0x11) {
                        owner.Thermal++;
                    } else if (owner.Radio.Link) {
                        MTK_WMT_STATUS wmt = MtkWmtFullControlEvent(&owner.Radio, &event);

                        if (wmt == MtkWmtMalformed) {
                            return STATUS_DATA_ERROR;
                        }
                        if (wmt != MtkWmtOk && wmt != MtkWmtUnrelated && wmt != MtkWmtRejected) {
                            return STATUS_IO_DEVICE_ERROR;
                        }
                    }
                }
            }
            if (MtkStpFullAccept(link) != MtkStpOk) {
                return STATUS_DATA_ERROR;
            }
        }
        if (!raw) {
            return STATUS_DATA_ERROR;
        }
        at += raw;
    }
    return STATUS_SUCCESS;
}

/* BtifServiceLink */
static NTSTATUS service_link(void)
{
    owner.Hci.NowMs = now_ms();
    switch (MtkStpFullService(&owner.Mode.Link, owner.Hci.NowMs)) {
    case MtkStpOk:
    case MtkStpFull:
        return STATUS_SUCCESS;
    case MtkStpFaulted:
        return STATUS_IO_TIMEOUT;
    default:
        return STATUS_IO_DEVICE_ERROR;
    }
}

/* BtifResumePendingRx */
static NTSTATUS resume(void)
{
    NTSTATUS status;

    if (!owner.RxPaused) {
        return STATUS_SUCCESS;
    }
    if (owner.PendingActive) {
        MTK_STP_FRAME rest = owner.PendingFrame;
        ULONG used = 0;

        rest.Data += owner.PendingOffset;
        rest.Length = owner.PendingLength - owner.PendingOffset;
        status = MtkBtHciReceive(&owner.Hci, owner.HciEpoch, &rest, &used);
        owner.PendingOffset += used;
        if (status == STATUS_DEVICE_BUSY && owner.PendingOffset < owner.PendingLength) {
            return STATUS_SUCCESS;
        }
        if (status != STATUS_SUCCESS &&
            !(status == STATUS_DEVICE_BUSY && owner.PendingOffset == owner.PendingLength)) {
            return status;
        }
        if (owner.PendingOffset != owner.PendingLength ||
            MtkStpFullAccept(&owner.Mode.Link) != MtkStpOk) {
            return STATUS_DATA_ERROR;
        }
        owner.PendingActive = FALSE;
        owner.PendingOffset = owner.PendingLength = 0;
    }
    if (owner.PendingRawLength) {
        UCHAR pending[MTK_BTIF_RX_BUDGET];
        ULONG length = owner.PendingRawLength;

        memcpy(pending, owner.PendingRaw, length);
        owner.PendingRawLength = 0;
        status = process(pending, length);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    if (owner.PendingActive) {
        return STATUS_SUCCESS;
    }
    status = service_link();
    if (status != STATUS_SUCCESS) {
        return status;
    }
    owner.RxPaused = FALSE;
    return exact(MtkBtifDmaUnmask(&owner.Dma));
}

/* BtifResumeRx: TRUE once RX runs again */
static BOOLEAN resume_rx(void)
{
    NTSTATUS status = owner.RxPaused && owner.HciEpoch ? exact(resume()) : STATUS_SUCCESS;

    if (!NT_SUCCESS(status)) {
        owner.Fault = status;
        (void)quiet();
    }
    return status == STATUS_SUCCESS && !owner.RxPaused;
}

/* BtifSendDma */
static NTSTATUS send_dma(void)
{
    ULONG moved;

    return exact(MtkBtifDmaSend(&owner.Dma, &owner.Fifo, &moved));
}

/* BtifPumpTx with BtifHciTx; no other radio shares the link here */
static NTSTATUS pump_tx(PASS *io)
{
    if (owner.Mode.Link.TxLength || !owner.VendorReady || !owner.Child) {
        return STATUS_SUCCESS;
    }
    if (MTK_BTIF_TX_BYTES - owner.Fifo.Count < MTK_STP_TX_MAX + 6U) {
        io->Retry = TRUE;
        return STATUS_SUCCESS;
    }
    if (!owner.WriteCount) {
        return STATUS_SUCCESS;
    }
    io->Wrote = TRUE;
    return exact(MtkBtHciWrite(&owner.Hci, owner.HciEpoch,
                               (PBTHX_HCI_READ_WRITE_CONTEXT)owner.Write[owner.WriteHead].Raw,
                               owner.Write[owner.WriteHead].Bytes, &io->Written));
}

/* BtifServiceFifo */
static NTSTATUS service(PASS *io)
{
    MTK_BTIF_DMA_SERVICE dma;
    NTSTATUS status;

    if (!io->Negotiating && owner.RxPaused) {
        BOOLEAN live;

        status = exact(MtkBtifDmaAsserted(&owner.Dma, io->Line, &live));
        return status != STATUS_SUCCESS ? status : live ? STATUS_INVALID_DEVICE_STATE : status;
    }
    status = exact(MtkBtifDmaService(&owner.Dma, io->Line, io->First, io->Bytes,
                                     sizeof(io->Bytes), &dma));
    io->Claimed = dma.Claimed;
    if (status != STATUS_SUCCESS) {
        return status;
    }
    io->More = dma.More;
    if (io->Negotiating) {
        ULONGLONG now = now_ms();
        MTK_WMT_STATUS wmt = MtkWmtModeReceive(&owner.Mode, io->Bytes, dma.Received, now);

        if (wmt == MtkWmtPending) {
            wmt = MtkWmtModeService(&owner.Mode, now);
        }
        status = send_dma();
        if (status == STATUS_SUCCESS && io->First && io->Line == MTK_BTIF_LINE_RX_DMA) {
            status = exact(MtkBtifDmaRearmRx(&owner.Dma));
        }
        if (status != STATUS_SUCCESS) {
            return status;
        }
        switch (wmt) {
        case MtkWmtOk:
            if (!owner.Fifo.Count) {
                return STATUS_SUCCESS;
            }
            return now - owner.Mode.SinceMs >= MTK_WMT_MODE_TIMEOUT_MS ?
                   STATUS_IO_TIMEOUT : STATUS_PENDING;
        case MtkWmtPending:
            return STATUS_PENDING;
        case MtkWmtRejected:
        case MtkWmtMalformed:
            return STATUS_DATA_ERROR;
        default:
            return now - owner.Mode.SinceMs >= MTK_WMT_MODE_TIMEOUT_MS ?
                   STATUS_IO_TIMEOUT : STATUS_IO_DEVICE_ERROR;
        }
    }
    status = process(io->Bytes, dma.Received);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = service_link();
    if (status != STATUS_SUCCESS || owner.RxPaused) {
        return status;
    }
    status = pump_tx(io);
    if (status != STATUS_SUCCESS) {
        return status;
    }
    status = send_dma();
    if (status == STATUS_SUCCESS && io->First && io->Line == MTK_BTIF_LINE_RX_DMA) {
        status = exact(MtkBtifDmaRearmRx(&owner.Dma));
    }
    return status;
}

/* BtifArmRetry */
static void arm_retry(BOOLEAN again)
{
    const MTK_STP_FULL_LINK *link = &owner.Mode.Link;
    ULONGLONG now = now_ms(), next = again ? now + 1U : 0, resend, limit;

    if (!owner.Online || owner.Fault) {
        return;
    }
    if (link->TxLength && !owner.RxPaused) {
        resend = link->LastSendMs + MTK_STP_FULL_ACK_MS;
        limit = link->FirstSendMs + MTK_STP_FULL_ACK_MS * (MTK_STP_FULL_RETRIES + 1U);
        if (resend <= now) {
            resend = now + 10U;
        }
        if (resend > limit) {
            resend = limit;
        }
        if (!next || resend < next) {
            next = resend > now ? resend : now + 1U;
        }
    }
    if (next) {
        owner.RetryAt = next;
    }
}

/* BtifCompleteReads: the pended reads of the stack take the events; TRUE while
 * receive stays paused */
static BOOLEAN complete_reads(void)
{
    while (owner.VendorReady && !owner.Fault && owner.Child && owner.Hci.Events.Count &&
           owner.Reads && owner.EventCount < EVENTS) {
        UCHAR raw[FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + 257U];
        PBTHX_HCI_READ_WRITE_CONTEXT context = (PBTHX_HCI_READ_WRITE_CONTEXT)raw;
        unsigned slot = (owner.EventHead + owner.EventCount) % EVENTS;
        SIZE_T returned = 0;

        if (MtkBtHciRead(&owner.Hci, owner.HciEpoch, HciPacketEvent, context, sizeof(raw),
                         &returned) != STATUS_SUCCESS) {
            break;
        }
        owner.Event[slot].Bytes = context->DataLen;
        memcpy(owner.Event[slot].Data, context->Data, context->DataLen);
        owner.EventCount++;
    }
    return owner.RxPaused;
}

/* BtifServiceLoop */
static BOOLEAN loop(ULONG line)
{
    const ULONG bit = line != MTK_BTIF_LINE_NONE ? 1U << line : 0;
    BOOLEAN claimed = FALSE;

    for (ULONG pass = 0; pass < 2U * MTK_BTIF_DMA_VFF_BYTES / MTK_BTIF_RX_BUDGET; pass++) {
        PASS io = { .Line = line, .First = pass == 0, .Negotiating = owner.Negotiating };
        BOOLEAN paused = FALSE;
        NTSTATUS status;

        if (owner.Fault || (!owner.Session && !io.Negotiating)) {
            return claimed || (quiet() & bit) != 0;
        }
        status = service(&io);
        claimed = claimed || io.Claimed;
        if (io.Negotiating) {
            if (status != STATUS_SUCCESS && status != STATUS_PENDING && (quiet() & bit)) {
                claimed = TRUE;
            }
            return claimed;
        }
        status = exact(status);
        if (status != STATUS_SUCCESS) {
            owner.Fault = status;
            claimed = (quiet() & bit) != 0 || claimed;
        } else {
            arm_retry(io.Retry);
        }
        if (io.Wrote) { /* BtifCompleteWrite */
            owner.WriteHead = (owner.WriteHead + 1) % 8;
            owner.WriteCount--;
            owner.WriteStatus = io.Written ? STATUS_SUCCESS : STATUS_DEVICE_NOT_CONNECTED;
        }
        if (status != STATUS_SUCCESS) {
            return claimed;
        }
        if (owner.Hci.Events.Count) {
            paused = complete_reads();
        }
        if (paused ? !resume_rx() : !io.More) {
            return claimed;
        }
    }
    return claimed;
}

/* One millisecond: the lines the board raises are delivered as BtifInterrupt,
 * the retry timer as BtifRetryTimeout. A level line that stays up after its
 * handler comes again at once; Windows would not get past that. */
static void tick(void)
{
    static const ULONG line[] = { MTK_BTIF_LINE_TX_DMA, MTK_BTIF_LINE_RX_DMA };

    step_us(1000);
    for (unsigned i = 0; i < 2; i++) {
        unsigned bit = 16U << i, turn = 0;

        while ((lines() & bit) && turn++ < STORM) {
            owner.Interrupts++;
            if (!loop(line[i])) {
                owner.Unclaimed++;
            }
        }
        if (turn > STORM) {
            owner.Storms++;
        }
    }
    if (owner.RetryAt && now_ms() >= owner.RetryAt) {
        owner.RetryAt = 0;
        (void)loop(MTK_BTIF_LINE_NONE);
    }
}

void run_ms(unsigned ms)
{
    while (ms-- && !broken) {
        tick();
    }
}

/* BtifStartFifo behind the open clock gate (MtkConnEnableBtifClock) */
int btif_open(void)
{
    static const MTK_BTIF_IO io = { NULL, btif_read, core_write, barrier };
    static const MTK_BTIF_DMA_IO dma = { NULL, dma_read, dma_write, barrier, stall };
    NTSTATUS status;

    memset(&owner, 0, sizeof(owner));
    reg_write(0x10001084, 4, 1U << 31);
    if (MtkBtifInit(&owner.Fifo, &io) != MtkBtifOk) {
        return STATUS_IO_DEVICE_ERROR;
    }
    status = MtkBtifDmaAttach(&owner.Dma, &dma, guest(TX_VFF), TX_VFF, guest(RX_VFF), RX_VFF);
    if (status != STATUS_SUCCESS) {
        return status;
    }
    if (MtkBtifStart(&owner.Fifo, MTK_BTIF_TX_TRIGGER, MTK_BTIF_RX_TRIGGER) != MtkBtifOk) {
        return STATUS_IO_DEVICE_ERROR;
    }
    return exact(MtkBtifDmaStart(&owner.Dma));
}

/* BtifStopFifo, or the halt after a fault; then the gate closes again */
int btif_close(int clean)
{
    NTSTATUS status = clean ? exact(MtkBtifDmaStop(&owner.Dma, &owner.Fifo)) :
                      exact(MtkBtifDmaHalt(&owner.Dma));

    if (status == STATUS_SUCCESS && MtkBtifStop(&owner.Fifo) != MtkBtifOk) {
        status = STATUS_IO_DEVICE_ERROR;
    }
    owner.Online = owner.Session = FALSE;
    reg_write(0x10001080, 4, 1U << 31);
    return status;
}

/* BtifAttach and BtifStartMode: the stock WMT power-on, polled */
int wmt_start(unsigned long long utc_us)
{
    NTSTATUS status;

    owner.Negotiating = owner.Session = TRUE;
    (void)MtkWmtModeInit(&owner.Mode, &owner.Fifo, MtkBtifStpWrite, MtkBtifFullStpWrite,
                         now_ms(), utc_us);
    for (;;) {
        PASS io = { .Line = MTK_BTIF_LINE_TX_DMA, .First = TRUE, .Negotiating = TRUE };

        status = service(&io);
        if (status != STATUS_PENDING || broken) {
            break;
        }
        tick();
    }
    if (status == STATUS_SUCCESS) {
        owner.Negotiating = FALSE;
    }
    return exact(status);
}

/* BtifSwitchRadio with BtifRadioPass; MtkBtHciOpen before the first */
int bt_radio(int enable)
{
    PASS io = { .Line = MTK_BTIF_LINE_TX_DMA, .First = TRUE };
    const MTK_STP_FULL_LINK *link = &owner.Mode.Link;
    BOOLEAN sent = FALSE;
    NTSTATUS status;

    if (enable && !owner.HciEpoch) {
        owner.Hci.NowMs = now_ms();
        status = MtkBtHciOpen(&owner.Hci, &owner.Mode.Link, &owner.Fifo, &owner.HciEpoch);
        if (status != STATUS_SUCCESS) {
            return status;
        }
    }
    for (;;) {
        if (owner.Fault) {
            status = STATUS_DEVICE_NOT_CONNECTED;
            break;
        }
        if (!sent) {
            MTK_WMT_STATUS wmt = MtkWmtFullControlInit(&owner.Radio, &owner.Mode.Link);

            if (wmt == MtkWmtOk) {
                wmt = MtkWmtFullControlBegin(&owner.Radio, MTK_WMT_FUNCTION_BT, enable, now_ms());
            }
            if (wmt != MtkWmtPending && wmt != MtkWmtBusy) {
                status = STATUS_IO_DEVICE_ERROR;
                break;
            }
            sent = wmt == MtkWmtPending;
        }
        status = service(&io);
        if (status == STATUS_SUCCESS &&
            !(sent && !owner.Radio.Pending && !owner.Fifo.Count && !link->TxLength &&
              !link->AckPending && !link->OfferedLength)) {
            status = sent && now_ms() - owner.Radio.SinceMs >= MTK_WMT_FULL_CONTROL_TIMEOUT_MS ?
                     STATUS_IO_TIMEOUT : STATUS_PENDING;
        }
        if (status != STATUS_PENDING || broken) {
            break;
        }
        tick();
    }
    status = exact(status);
    owner.Radio.Link = NULL;
    if (status != STATUS_SUCCESS) {
        owner.Fault = status;
    } else if (!owner.Radio.Confirmed) {
        status = STATUS_DEVICE_NOT_READY;
    }
    return status;
}

/* BtifVendorPass */
static NTSTATUS vendor_pass(void)
{
    MTK_BT_VENDOR_INIT *vendor = &owner.Vendor;
    PASS io = { .Line = MTK_BTIF_LINE_TX_DMA, .First = TRUE };
    ULONGLONG now = now_ms();
    NTSTATUS status;

    if (MtkBtVendorPoll(vendor, now) == MtkBtVendorTimeout) {
        return STATUS_IO_TIMEOUT;
    }
    if (vendor->State == MtkBtVendorSend && !owner.Mode.Link.TxLength) {
        UCHAR raw[FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + MTK_BT_VENDOR_COMMAND_MAX];
        PBTHX_HCI_READ_WRITE_CONTEXT packet = (PBTHX_HCI_READ_WRITE_CONTEXT)raw;
        ULONG bytes, written;

        status = MtkBtVendorCommand(vendor, packet->Data, MTK_BT_VENDOR_COMMAND_MAX, &bytes);
        if (status != STATUS_SUCCESS) {
            return status;
        }
        packet->Type = HciPacketCommand;
        packet->DataLen = bytes;
        owner.Hci.NowMs = now;
        status = MtkBtHciWrite(&owner.Hci, owner.HciEpoch, packet, sizeof(raw), &written);
        if (status == STATUS_SUCCESS) {
            if (written != bytes || MtkBtVendorSent(vendor) != MtkBtVendorWait) {
                return STATUS_DATA_ERROR;
            }
        } else if (status != STATUS_DEVICE_BUSY) {
            return status;
        }
    }
    status = service(&io);
    if (status != STATUS_SUCCESS) {
        owner.Fault = status;
        return status;
    }
    while (owner.Hci.Events.Count) {
        UCHAR raw[FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + 257U];
        PBTHX_HCI_READ_WRITE_CONTEXT event = (PBTHX_HCI_READ_WRITE_CONTEXT)raw;
        MTK_BT_VENDOR_STATUS result;
        SIZE_T returned;

        status = MtkBtHciRead(&owner.Hci, owner.HciEpoch, HciPacketEvent, event, sizeof(raw),
                              &returned);
        if (status != STATUS_SUCCESS) {
            return status;
        }
        result = MtkBtVendorEvent(vendor, event->Data, event->DataLen, now_ms());
        if (result == MtkBtVendorRejected || result == MtkBtVendorMalformed) {
            return STATUS_DEVICE_DATA_ERROR;
        }
    }
    if (owner.RxPaused && (status = resume()) != STATUS_SUCCESS) {
        owner.Fault = status;
        return status;
    }
    return vendor->State == MtkBtVendorDone && !owner.Mode.Link.TxLength &&
           !owner.Mode.Link.AckPending && !owner.Fifo.Count ? STATUS_SUCCESS : STATUS_PENDING;
}

/* BtifConfigureVendor, then the end of BtifStartBluetooth and BtifBringUp */
int bt_vendor(unsigned adie, const unsigned char *address)
{
    MTK_BT_VENDOR_CONFIG config = { .Adie = adie };
    const ULONGLONG start = now_ms();
    NTSTATUS status;

    memcpy(config.Address, address, MTK_BT_ADDRESS_BYTES);
    if (MtkBtVendorBegin(&owner.Vendor, &config, start) != MtkBtVendorSend) {
        return STATUS_INVALID_PARAMETER;
    }
    for (;;) {
        status = owner.Fault ? STATUS_DEVICE_NOT_CONNECTED : vendor_pass();
        if (status == STATUS_PENDING &&
            now_ms() - start >= (MTK_BT_VENDOR_STEPS + 1U) * MTK_BT_VENDOR_TIMEOUT_MS) {
            status = STATUS_IO_TIMEOUT;
        }
        if (status != STATUS_PENDING || broken) {
            break;
        }
        tick();
    }
    if (exact(status) == STATUS_SUCCESS) {
        owner.VendorReady = owner.Online = TRUE;
        MtkBtHciSetReader(&owner.Hci, owner.Child);
    }
    return exact(status);
}

/* BtifChildD0Entry and BtifChildD0Exit: the Bluetooth stack of Windows comes,
 * keeping reads pended, or goes */
void child_power(int on)
{
    owner.Child = owner.Reads = on;
    if (on) {
        MtkBtHciSetReader(&owner.Hci, TRUE);
        return;
    }
    if (owner.VendorReady) {
        MtkBtHciSetReader(&owner.Hci, FALSE);
    }
    owner.WriteCount = owner.EventCount = 0;
    if (resume_rx()) {
        (void)loop(MTK_BTIF_LINE_NONE);
    }
}

/* IOCTL_BTHX_WRITE_HCI as BtifChildIoctl takes it: packet type, then the packet.
 * Returns how the request ended, STATUS_PENDING while it waits in its queue. */
int hci_write(const unsigned char *packet, unsigned bytes)
{
    unsigned slot = (owner.WriteHead + owner.WriteCount) % 8;
    PBTHX_HCI_READ_WRITE_CONTEXT context = (PBTHX_HCI_READ_WRITE_CONTEXT)owner.Write[slot].Raw;
    ULONG result = 0;
    SIZE_T returned = 0;
    NTSTATUS status;

    if (owner.WriteCount == 8 || bytes > 1024) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    context->Type = packet[0];
    context->DataLen = bytes - 1;
    memcpy(context->Data, packet + 1, bytes - 1);
    owner.Write[slot].Bytes = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + bytes - 1;
    status = MtkBtBthxRequest(IOCTL_BTHX_WRITE_HCI, context, owner.Write[slot].Bytes, &result,
                              sizeof(result), &returned);
    if (status != STATUS_PENDING) {
        return status;
    }
    owner.WriteCount++;
    owner.WriteStatus = STATUS_PENDING;
    (void)loop(MTK_BTIF_LINE_NONE);
    return owner.WriteCount ? STATUS_PENDING : owner.WriteStatus;
}

/* The stack pends its reads again, or stops reading. As in BtifChildIoctl, a
 * read that ends the backpressure drains what waited. */
void stack_reads(int on)
{
    owner.Reads = on;
    if (on && complete_reads() && resume_rx()) {
        (void)loop(MTK_BTIF_LINE_NONE);
    }
}

/* The next event a read of the stack returned, waiting up to wait_ms for it.
 * Returns its length, or 0 when none came. */
int hci_read(unsigned char *event, unsigned wait_ms)
{
    unsigned bytes;

    while (!owner.EventCount) {
        if (!wait_ms-- || broken) {
            return 0;
        }
        tick();
    }
    bytes = owner.Event[owner.EventHead].Bytes;
    memcpy(event, owner.Event[owner.EventHead].Data, bytes);
    owner.EventHead = (owner.EventHead + 1) % EVENTS;
    if (owner.EventCount-- == EVENTS) {
        stack_reads(owner.Reads);
    }
    return bytes;
}

/* What the test looks at, in the order of STATE below. */
unsigned state(unsigned what)
{
    const unsigned values[] = {
        (unsigned)owner.Fault, owner.Storms, owner.Unclaimed, owner.Thermal, owner.Interrupts,
        owner.Paused, owner.Mode.Stage, owner.Mode.Failure, owner.Mode.FailedSteps,
        owner.Mode.ChipId, owner.Mode.HardwareVersion, owner.Mode.FirmwareVersion,
        owner.Radio.Confirmed, owner.Radio.FirmwareStatus, owner.Vendor.Index,
        owner.Mode.Link.Faulted, owner.Mode.Link.Misplaced, (unsigned)owner.WriteStatus,
        owner.WriteCount, owner.Hci.Events.Count, owner.RxPaused,
    };

    return what < sizeof(values) / sizeof(values[0]) ? values[what] : 0;
}
"""
SOURCES = (
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkConnPower.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkConnRom.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkConnBoot.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkConnRails.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkBtifCore.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkStpCore.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkStpFull.c",
    "Silicon/MediaTek/MediaTekPkg/Library/MtkStpCoreLib/MtkWmtMode.c",
    "Windows/MtkBtif/BtifDma.c", "Windows/MtkBtif/HciTransport.c", "Windows/MtkBtif/VendorInit.c",
)
PATCHES = ("soc2_2_ram_bt_1d_1_hdr.bin", "soc2_2_ram_wifi_1d_1_hdr.bin",
           "soc2_2_ram_mcu_1d_1_hdr.bin")
SUCCESS, PENDING, TIMEOUT = 0, 0x103, 0xC00000B5
ADDRESS = bytes.fromhex("00005e005302")  # what the driver writes with 0xfc1a, RFC 7042
FAULT_SILENT, FAULT_LATE, FAULT_ASSERT, FAULT_RESET, FAULT_REMOVED, FAULT_LOST = 1, 2, 4, 8, 16, 32
STATE = ("fault", "storms", "unclaimed", "thermal", "interrupts", "pauses", "stage", "failure",
         "failed_steps", "chip", "hardware", "firmware", "confirmed", "function_status",
         "vendor_steps", "link_faulted", "misplaced", "write_status", "writes", "unread",
         "paused")


def compile_bridge(tree, out):
    btif, conn = tree / "Windows/MtkBtif", tree / "Windows/MtkConn"
    source, library = out / "bridge.c", out / "bridge.so"
    source.write_text(BRIDGE)
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=gnu11", "-O2", "-shared", "-fPIC", "-Wall",
         *(["-Wl,-z,defs"] if sys.platform == "linux" else []),
         "-Wno-unused-parameter", "-Wno-multichar", "-I", btif / "Tests/include",
         "-I", conn / "Tests/include", "-I", tree / "Silicon/MediaTek/MediaTekPkg/Include",
         "-I", btif, "-include", btif / "Tests/include/wdf.h", source,
         *(tree / name for name in SOURCES), "-o", library], check=True)
    return C.CDLL(str(library))


class Qmp:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(str(path))
        self.wire = self.sock.makefile("rwb")
        self.wire.readline()
        self("qmp_capabilities")

    def __call__(self, command, **arguments):
        self.wire.write(json.dumps({"execute": command, "arguments": arguments}).encode() + b"\n")
        self.wire.flush()
        while True:
            answer = json.loads(self.wire.readline())
            if "event" not in answer:
                assert "return" in answer, (command, arguments, answer)
                return answer["return"]

    def get(self, name):
        return self("qom-get", path="/machine", property=name)

    def fault(self, kind, count=1, delay_ms=0):
        self("qom-set", path="/machine", property="conn-fault",
             value=kind | count << 8 | delay_ms << 16)


class Test:
    def __init__(self, qemu, tree, firmware, out):
        self.out, self.vm = out, None
        self.differences = []
        self.images = [(firmware / name).read_bytes() for name in PATCHES]
        self.lib = lib = compile_bridge(tree, out)
        lib.now_ms.restype = C.c_ulonglong
        lib.reg_read.argtypes = [C.c_ulonglong, C.c_uint]
        lib.reg_write.argtypes = [C.c_ulonglong, C.c_uint, C.c_uint]
        lib.conn_probe.argtypes = [C.c_ulonglong, C.POINTER(C.c_uint)]
        lib.conn_start.argtypes = [C.c_ulonglong, C.c_uint] + [C.c_char_p, C.c_uint] * 3
        lib.wmt_start.argtypes = [C.c_ulonglong]
        lib.bt_vendor.argtypes = [C.c_uint, C.c_char_p]
        lib.hci_write.argtypes = [C.c_char_p, C.c_uint]
        lib.hci_read.argtypes = [C.c_char_p, C.c_uint]
        for name in ("conn_probe", "conn_start", "conn_stop", "btif_open", "btif_close",
                     "wmt_start", "bt_radio", "bt_vendor", "hci_write", "state"):
            getattr(lib, name).restype = C.c_uint
        ram = out / "ram"
        with open(ram, "wb") as file:
            file.truncate(RAM_BYTES)
        self.vm = subprocess.Popen(
            [qemu, "-M", "t70-test,conn-board=on,memory-backend=ram", "-accel", "qtest",
             "-m", "2G", "-object", f"memory-backend-file,id=ram,size=2G,mem-path={ram},share=on",
             "-display", "none", "-nodefaults", "-d", "guest_errors", "-D", out / "qemu.log",
             "-qtest", f"unix:{out}/qtest,server=on,wait=off",
             "-qmp", f"unix:{out}/qmp,server=on,wait=off",
             "-qmp", f"unix:{out}/lines,server=on,wait=off"],
            stdout=(out / "qemu.out").open("wb"), stderr=subprocess.STDOUT)
        for _ in range(200):
            if all((out / name).exists() for name in ("qtest", "qmp", "lines")):
                break
            assert self.vm.poll() is None, (out / "qemu.out").read_text()
            time.sleep(0.05)
        self.qmp = Qmp(out / "qmp")
        self.sha = C.CFUNCTYPE(C.c_int, C.POINTER(C.c_ubyte), C.c_uint, C.POINTER(C.c_ubyte))(
            lambda data, size, digest: C.memmove(
                digest, hashlib.sha256(C.string_at(data, size)).digest(), 32) and 0)
        assert not lib.bridge_open(str(out / "qtest").encode(), str(out / "lines").encode(),
                                   str(ram).encode(), C.c_ulonglong(RAM_BYTES), self.sha)

    def differs(self, text):
        """The driver does something the stock firmware would not take."""
        self.differences.append(text)
        print("DIFFERENCE", text, flush=True)

    def close(self):
        self.vm.terminate()
        self.vm.wait(timeout=10)
        return (self.out / "qemu.log").read_text()

    def state(self):
        return {name: self.lib.state(i) for i, name in enumerate(STATE)}

    def refused(self):
        """What the model would not take since the last call."""
        text = self.qmp.get("conn-report")
        return [line for line in text.split("\n") if line]

    def healthy(self, what):
        state = self.state()
        refused = self.refused()
        assert not self.lib.bridge_broken(), what
        assert not (state["fault"] or state["storms"] or state["unclaimed"] or refused), \
            (what, state, refused)
        # Stock leaves the controller's own line (GSIV 222) unused in DMA mode.
        assert not self.qmp.get("conn-lines") & 8, what

    # ---- steps of the drivers ----

    def power_on(self):
        lib, adie = self.lib, C.c_uint()
        assert lib.conn_probe(EMI, C.byref(adie)) == 0, self.refused()
        assert adie.value == 0x6631, hex(adie.value)
        status = lib.conn_start(EMI, adie.value, *(x for image in self.images
                                                   for x in (image, len(image))))
        return status

    def bluetooth_on(self):
        lib = self.lib
        assert lib.btif_open() == SUCCESS, self.refused()
        status = lib.wmt_start(1767225600000000)
        assert status == SUCCESS, (hex(status), self.state(), self.refused())
        state = self.state()
        assert (state["chip"], state["hardware"], state["firmware"], state["failed_steps"]) == \
            (0x6789, 0x8A00, 0x8A00, 0), state
        status = lib.bt_radio(1)
        assert status == SUCCESS and self.state()["confirmed"], (hex(status), self.state())
        status = lib.bt_vendor(0x6631, ADDRESS)
        assert status == SUCCESS, (hex(status), self.state(), self.refused())
        lib.child_power(1)

    def restart(self):
        """The chip reset of the drivers: everything down, then up again."""
        lib = self.lib
        lib.btif_close(0)
        assert lib.conn_stop() == 0, self.refused()
        self.refused()
        assert self.power_on() == 0, self.refused()
        self.bluetooth_on()

    # ---- HCI as the Bluetooth stack of Windows uses the driver ----

    def send(self, opcode, parameters=b""):
        packet = struct.pack("<BHB", 1, opcode, len(parameters)) + parameters
        return self.lib.hci_write(packet, len(packet))

    def event(self, wait_ms=1000):
        data = C.create_string_buffer(260)
        length = self.lib.hci_read(data, wait_ms)
        return data.raw[:length] if length else None

    def events(self, wait_ms):
        """Everything that arrives until wait_ms pass without an event."""
        found = []
        while (event := self.event(wait_ms)) is not None:
            found.append(event)
        return found

    def command(self, opcode, parameters=b"", wait_ms=1000):
        """Send; return the parameters of Command Complete after the status."""
        status = self.send(opcode, parameters)
        assert status in (SUCCESS, PENDING), (hex(opcode), hex(status), self.state())
        event = self.event(wait_ms)
        assert event is not None, (hex(opcode), "no event", self.state(), self.refused())
        if event[0] == 0x0F:
            assert event[1] == 4 and event[4:6] == struct.pack("<H", opcode), event.hex()
            return event[2], b""
        assert event[0] == 0x0E and event[1] == len(event) - 2 and \
            event[3:5] == struct.pack("<H", opcode), (hex(opcode), event.hex())
        return event[5], event[6:]


def check_power(t):
    lib, qmp = t.lib, t.qmp
    # As LK leaves the chip: off, protected, MCU in reset, BTIF clock gated.
    assert lib.reg_read(0x10006304, 4) == 0x12 and lib.reg_read(0x10007018, 4) & 0x1000
    assert qmp.get("conn-lines") == 0 and not t.refused()
    # A window access with the island off is a bus fault on the tablet.
    lib.reg_read(0x180B1010, 4)
    assert "CONN off" in t.refused()[0]
    # The MCU does not start from a wrong image: the driver must see a timeout.
    lib.emi_corrupt(1)
    status = t.power_on()
    lib.emi_corrupt(0)
    assert status == 5, status  # MtkConnPowerTimeout
    assert "without the stock MCU patch" in t.refused()[0]
    assert lib.conn_stop() == 0
    assert t.power_on() == 0, t.refused()
    t.healthy("power on")
    assert lib.reg_read(0x18002600, 4) == 0x1D1E and lib.reg_read(0x10006304, 4) & 0x1F == 0x0D
    print("PASS power: A-die 0x6631 found, stock patches verified in EMI, MCU idle")


def check_bluetooth(t):
    t.bluetooth_on()
    t.healthy("Bluetooth start")
    # The start of a host stack, Core 5.2 Vol 4 Part E.
    assert t.command(0x0C03) == (0, b"")
    status, version = t.command(0x1001)
    assert status == 0 and version[0] == 0x0B and version[4:6] == b"\x46\x00", version.hex()
    status, commands = t.command(0x1002)
    assert status == 0 and len(commands) == 64 and commands[5] & 0xC0 == 0xC0
    status, features = t.command(0x1003)
    assert status == 0 and features[4] & 0x40, features.hex()  # LE supported
    assert t.command(0x1009) == (0, ADDRESS[::-1])
    status, sizes = t.command(0x1005)
    assert status == 0 and struct.unpack("<HBHH", sizes) == (1021, 184, 8, 1)
    assert t.command(0x1004, b"\x01")[1][:2] == b"\x01\x01"
    assert t.command(0x0C01, bytes.fromhex("fffffbff07f8bf3d")) == (0, b"")
    assert t.command(0x0C56, b"\x01") == (0, b"")
    assert t.command(0x0C6D, b"\x01\x00") == (0, b"")
    assert t.command(0x1004, b"\x01")[1][2] == 3  # SSP and LE host bits follow the writes
    assert t.command(0x0C13, b"T70".ljust(248, b"\0")) == (0, b"")
    assert t.command(0x0C14)[1][:4] == b"T70\0"
    assert t.command(0x0C45, b"\x02") == (0, b"")
    assert t.command(0x0C1A, b"\x03") == (0, b"")
    assert t.command(0x2002) == (0, b"\xfb\x00\x08")
    assert t.command(0x2003)[0] == 0 and t.command(0x2001, b"\x1f" + bytes(7)) == (0, b"")
    assert t.command(0x201C)[0] == 0 and t.command(0x200F) == (0, b"\x08")
    status, random = t.command(0x2018)
    assert status == 0 and len(random) == 8
    # A command the controller does not have: Command Status "unknown command".
    assert t.command(0x1408) == (1, b"")
    t.healthy("HCI start")
    print("PASS Bluetooth: WMT power-on, function on, vendor script, HCI start;",
          "address", ADDRESS.hex(":"))

    # Inquiry for 2.56 s with extended results.
    assert t.command(0x0401, bytes.fromhex("338b9e0200")) == (0, b"")
    found = t.events(2000)
    names = [e[19:18 + e[17]].decode() for e in found if e[0] == 0x2F]
    assert names == ["T70 test headset", "T70 test phone"], [e[:20].hex() for e in found]
    assert found[-1] == b"\x01\x01\x00", found[-1].hex()
    assert t.command(0x0419, bytes.fromhex("115300 5e0000 01 00 0000")) == (0, b"")
    name = t.event(500)
    assert name[0] == 0x07 and name[2] == 0 and name[9:25] == b"T70 test headset", name.hex()
    # LE scan, duplicates filtered: one report per device.
    assert t.command(0x200B, bytes.fromhex("01 1000 1000 00 00")) == (0, b"")
    assert t.command(0x200C, b"\x01\x01") == (0, b"")
    reports = t.events(300)
    assert [r[6:12] for r in reports] == [bytes.fromhex("2153005e0000"),
                                         bytes.fromhex("2253005e00c0")], reports
    assert t.command(0x200C, b"\x00\x00") == (0, b"")
    # Duplicates not filtered and the stack takes no event for 2.5 s: six reports
    # meet the four-packet queue of the driver, which holds its receive side back
    # while the chip repeats the frames it got no acknowledgement for.
    assert t.command(0x200C, b"\x01\x00") == (0, b"")
    t.lib.stack_reads(0)
    t.lib.run_ms(2500)
    state = t.state()
    assert state["paused"] and state["unread"] == 4, state
    t.healthy("LE scan, no reads for 2.5 s")
    t.lib.stack_reads(1)
    reports = t.events(50)
    assert [r[6] for r in reports] == [0x21, 0x22] * 3 and not t.state()["paused"], \
        (reports, t.state())
    t.healthy("LE scan, reads again")
    # No read for 6 s. Stock acknowledges every frame in sequence and drops what
    # its reader does not take (stp_core.c stp_add_to_rx_queue); a host that
    # stops acknowledging lets the chip run out of repeats.
    t.lib.stack_reads(0)
    t.lib.run_ms(6000)
    t.lib.stack_reads(1)
    if any("acknowledged no STP frame" in line for line in t.refused()):
        t.differs("no HCI read for 6 s: with four events unread the driver stops "
                  "acknowledging STP frames (BtifProcessFullBytes pauses receive) "
                  "until the chip has repeated its frames 10 times; stock "
                  "acknowledges and drops")
    assert t.events(50) and not t.state()["paused"], t.state()
    t.healthy("LE scan after 6 s without reads")
    # The stack leaves (child D0 exit) while the chip still scans: the reports
    # are acknowledged and dropped, as stock does for a function nobody reads.
    t.lib.child_power(0)
    t.lib.run_ms(3000)
    state = t.state()
    assert not (state["paused"] or state["unread"]), state
    t.healthy("LE scan without a reader")
    # It comes back and starts the controller again, which ends the scan.
    t.lib.child_power(1)
    t.events(50)
    assert t.command(0x0C03) == (0, b"") and t.events(1500) == [], t.state()
    t.refused()
    t.healthy("inquiry and LE scan")
    print("PASS Bluetooth: inquiry finds", names, "and the LE scan two devices")


def check_faults(t):
    lib, qmp = t.lib, t.qmp
    # A frame is lost on the way to the chip: the host sends it again after
    # 180 ms (MTK_STP_FULL_ACK_MS) and the command completes once.
    qmp.fault(FAULT_LOST)
    start = lib.now_ms()
    assert t.command(0x1009) == (0, ADDRESS[::-1])
    assert 180 <= lib.now_ms() - start < 400, lib.now_ms() - start
    assert t.event(300) is None
    # The answer comes 3 s late: the event still arrives, nothing breaks.
    qmp.fault(FAULT_LATE)
    assert t.command(0x1009, wait_ms=4000) == (0, ADDRESS[::-1])
    # No answer at all: the link stays up (the frame was acknowledged), the
    # stack sees no event and the next command works.
    qmp.fault(FAULT_SILENT)
    assert t.send(0x1009) in (SUCCESS, PENDING) and t.event(2500) is None
    assert t.command(0x1009) == (0, ADDRESS[::-1])
    t.healthy("lost, late and missing answers")
    print("PASS faults: lost frame resent after 180 ms; late and missing answers survived")

    # The firmware asserts during an inquiry: its message on task 5 and the BGF
    # wake line, then silence. The driver ends the session on the message, as
    # stock does (stp_core.c MTKSTP_FW_MSG), and the chip reset follows.
    assert t.command(0x0401, bytes.fromhex("338b9e0400")) == (0, b"")
    lib.run_ms(100)
    qmp.fault(FAULT_ASSERT)
    lib.run_ms(100)
    assert qmp.get("conn-lines") & 4, "the BGF wake line stays down"
    state = t.state()
    assert state["fault"] == 0xC000003E and state["link_faulted"], state
    # A write of the stack now waits in its queue until the recovery takes the
    # child away; nothing more reaches the chip.
    assert t.send(0x1009) == PENDING and t.event(300) is None and not t.refused()
    t.restart()
    assert t.command(0x1009) == (0, ADDRESS[::-1])
    t.healthy("restart after an assert")
    print("PASS faults: firmware assert seen (task 5, GSIV 442), chip reset brings it back")

    # The MCU restarts by itself during an LE scan: it is back in mandatory
    # framing and answers no full-mode frame.
    assert t.command(0x200C, b"\x01\x00") == (0, b"")
    lib.run_ms(300)
    qmp.fault(FAULT_RESET)
    t.events(50)
    status = t.send(0x1009)
    assert status in (SUCCESS, PENDING) and t.event(2500) is None, (hex(status), t.state())
    assert t.state()["link_faulted"] or t.state()["fault"], t.state()
    assert any("mandatory mode" in line for line in t.refused())
    t.restart()
    assert t.command(0x1009) == (0, ADDRESS[::-1])
    t.healthy("restart after a self reset")
    print("PASS faults: MCU self reset during a scan detected, chip reset brings it back")

    # The block disappears: every register reads all ones and no line is up.
    # The write fails, no event comes and nothing storms.
    qmp.fault(FAULT_REMOVED, 0)
    assert qmp.get("conn-lines") == 0
    status = t.send(0x1009)
    lib.run_ms(2500)
    state = t.state()
    assert status != SUCCESS and state["fault"], (hex(status), state)
    assert not (state["storms"] or state["unclaimed"]) and t.event(10) is None, state
    qmp.fault(0)
    print("PASS faults: surprise removal ends the session without an interrupt storm")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--tree", type=Path, default=ROOT, help="Mu-Silicium tree of the drivers")
    parser.add_argument("--stock-firmware", type=Path,
                        default=ROOT.parent / "analysis/stock-binaries/vendor_a_firmware")
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix="t70-conn-"))  # a short name for sockaddr_un
    test = None
    try:
        test = Test(args.qemu.resolve(), args.tree.resolve(), args.stock_firmware, out)
        check_power(test)
        check_bluetooth(test)
        check_faults(test)
    except BaseException:
        print("FAIL; the board said:", test.close() if test and test.vm else "nothing")
        raise
    finally:
        if test and test.vm and test.vm.poll() is None:
            test.close()
        shutil.rmtree(out)
    if test.differences:
        sys.exit(f"{len(test.differences)} differences from the stock firmware's rules")
    print("PASS")


if __name__ == "__main__":
    main()
