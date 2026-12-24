/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * LTE modem (MD1, generation 6295) of the virtual T70 as the application
 * processor meets it: power and boot registers, the CCCI service of the stock
 * BL31, CCIF0 with its SRAM, the modem firmware's side of CCCI (handshake,
 * rings, RPC, NVRAM file requests, AT, exception), and the data path: DPMAIF
 * for the downlink, the shared uplink rings and one host behind the modem.
 *
 * Sources named in the comments:
 *   K   vendor kernel 6.12, drivers/misc/mediatek/eccci
 *   M   md1rom of the stock ROM V1.08 (MOLY.LR13.R2.MP.V184), address in it
 *   B   BL31 of the stock tee.img V1.08, address
 *   DT  stock device tree
 *   RIL field lists of libmtk-ril.so in the stock vendor image
 * The modem works through LK's bank 4 mapping, read from LK's hand-off
 * ("ccci,modem_info_v2" and its tag block) as the tablet's LK builds it. The
 * card, the network, its host 10.70.0.1 and every file content are invented
 * (test network 001/01); nothing of a subscriber or a calibration is in here.
 */
#include <libfdt.h>
#include "qemu/timer.h"

#define T70_MODEM_SMC

#define MDM_SPM 0x6000
#define MDM_INFRA 0x1000
#define MDM_BROM 0x1a824            /* four boot ROM result words */
#define MDM_STATUS 0x20e300         /* DT: mediatek,boot-status-value */
#define MDM_SELECT 0x20e700
#define MDM_CCIF 0x209000           /* AP block, the MD block follows */
#define MDM_VIEW 0x40000000u        /* bank 4 in the modem's address space */
/* DT dpmaif@10014000: ao_ul with ao_dl at 0x400, pd_ul with pd_dl at 0x100 and
 * pd_misc at 0x400, pd_md_misc, pd_sram; SPI 241 */
#define MDM_DP_AO 0x14000
#define MDM_DP_MISC 0x22c000
#define MDM_DP_PD 0x22d000
#define MDM_NET_HOST 0x0a460001u    /* 10.70.0.1 */
#define MDM_NET_SELF 0x0a460002u    /* 10.70.0.2, the context's address */
#define MDM_TICK (1 * SCALE_MS)
#define MDM_MESSAGE 4096

/* K: hif/ccif_hif_reg.h */
enum {
    MDM_CH_SRAM = 15, MDM_CH_EX = 16, MDM_CH_EX_DONE = 17, MDM_CH_EX_CLEARQ = 18,
    MDM_CH_EX_RESET = 19, MDM_CH_FORCE = 18, MDM_CH_SEQ_ERROR = 21,
    MDM_CH_DATA = 23,
};

/* CCCI channels and their queues: M table at 0x22d26fe4 */
enum {
    MDM_CONTROL_RX = 0, MDM_CONTROL_TX = 1, MDM_SYSTEM_RX = 2, MDM_SYSTEM_TX = 3,
    MDM_AT_RX = 10, MDM_AT_TX = 12, MDM_FS_RX = 14, MDM_FS_TX = 15,
    MDM_RPC_RX = 32, MDM_RPC_TX = 33,
    MDM_Q_CONTROL = 0, MDM_Q_RPC = 1, MDM_Q_FS = 4, MDM_Q_AT = 5,
};

enum {
    MDM_OFF,    /* MTCMOS off or in reset */
    MDM_HELD,   /* boot ROM passed, waiting for the boot vector enable */
    MDM_BOOT,   /* released */
    MDM_HS1,    /* handshake 1 in the SRAM, polling for the answer */
    MDM_INIT,   /* tasks start; ends with handshake 2 */
    MDM_READY,
    MDM_EE,     /* exception */
    MDM_DEAD,   /* silent until the next power cycle */
};

enum {
    MDM_FAULT_NO_HS1 = 1, MDM_FAULT_NO_HS2 = 2,
    MDM_EVENT_NETWORK = 1, MDM_EVENT_INTERFACE = 2, MDM_EVENT_UPLINK = 4,
};

typedef struct {
    uint32_t md, size;
    hwaddr ap;
    int32_t id;
} MdmRow;

typedef struct {
    uint32_t md, rx, tx;
} MdmRing;

typedef struct {
    uint8_t queue;
    uint32_t bytes;
    uint8_t data[];
} MdmPacket;

typedef struct {
    uint16_t op;
    uint8_t kind;
    const char *name;
    uint32_t value;
} MdmStep;

static struct {
    T70Test *s;
    qemu_irq irq[2], wdt, data_irq;
    MemoryRegion boot;
    QEMUTimer *timer;
    GQueue backlog, downlink;
    uint32_t fault;
    uint64_t smc[4];
    /* cleared by a reset from here on */
    unsigned rows;
    MdmRow row[48];
    bool image;
    uint32_t state, select, slave, clock, events;
    int64_t limit;
    /* CCIF0: side 0 is the AP */
    uint32_t con[2], busy[2], rch[2], mask[2], bell;
    uint8_t sram[512];
    /* CCCI */
    MdmRing ring[2][16];
    bool rings, exception_rings, sequence;
    uint16_t sequence_out[64], sequence_in[64];
    uint32_t record[64][4], record_bytes[64];
    uint32_t step, pending, slot, handle, find, ee_step;
    uint8_t reply[0x4200];
    uint32_t reply_bytes;
    uint8_t ee_record[2048];
    char at[512];
    unsigned at_bytes;
    /* invented network */
    bool radio, registered, attached, context, numeric;
    uint32_t report_reg, report_ps;
    char apn[64];
    /* DPMAIF: the request and the fragment buffer table, the packet table */
    struct {
        uint64_t base;
        uint32_t size, wr, rd;
        bool on;
    } table[3];
    uint32_t ul_status, ul_mask, dl_status, dl_mask, ip_busy, pit_free;
    uint8_t settle[4];
    /* what a test reads back, counted from each power-on */
    uint32_t hs1, hs2, rpc, fs, lines, unknown_at, stray, gaps, bad_frames;
    uint32_t bus_errors, rpc_refused, fs_mismatch, fs_short, queries, battery;
    uint32_t ex_ack, ul_packets, ul_errors, ul_lost, dl_packets, dl_made;
    uint32_t dp_refused, dp_unclocked;
    int32_t fs_status;
    char last_at[96], assert_at[96];
} mdm;

static void mdm_assert(const char *file, uint32_t line, uint32_t a, uint32_t b,
                       uint32_t c);

static void mdm_kick(int64_t ns)
{
    int64_t at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns;

    if (!timer_pending(mdm.timer) || timer_expire_time_ns(mdm.timer) > at) {
        timer_mod(mdm.timer, at);
    }
}

/* Bank 4: the rows of LK's nc_smem_layout and c_smem_layout tags. */
static bool mdm_at(uint32_t md, uint32_t bytes, hwaddr *ap)
{
    for (unsigned i = 0; i < mdm.rows; i++) {
        const MdmRow *row = &mdm.row[i];

        if (md >= row->md && bytes <= row->size &&
            md - row->md <= row->size - bytes) {
            *ap = row->ap + (md - row->md);
            return true;
        }
    }
    mdm.bus_errors++;
    return false;
}

static bool mdm_rd(uint32_t md, void *data, uint32_t bytes)
{
    hwaddr ap;

    return mdm_at(md, bytes, &ap) &&
           address_space_read(&address_space_memory, ap, MEMTXATTRS_UNSPECIFIED,
                              data, bytes) == MEMTX_OK;
}

static bool mdm_wr(uint32_t md, const void *data, uint32_t bytes)
{
    hwaddr ap;

    return mdm_at(md, bytes, &ap) &&
           address_space_write(&address_space_memory, ap, MEMTXATTRS_UNSPECIFIED,
                               data, bytes) == MEMTX_OK;
}

static uint32_t mdm_ld(uint32_t md)
{
    uint8_t raw[4] = { 0 };

    mdm_rd(md, raw, 4);
    return ldl_le_p(raw);
}

static void mdm_st(uint32_t md, uint32_t value)
{
    uint8_t raw[4];

    stl_le_p(raw, value);
    mdm_wr(md, raw, 4);
}

/*
 * LK's hand-off as the firmware reads it (MemoryMapLib: any node's property
 * "ccci,modem_info_v2" = struct _ccci_lk_info_v2, tags of struct _ccci_tag_v2;
 * K: ccci_util_lib_fo.c). hdr_tbl_inf says whether LK loaded an image for MD1.
 */
static void mdm_handoff(void)
{
    AddressSpace *as = &address_space_memory;
    g_autofree uint8_t *fdt = NULL, *tags = NULL;
    const uint8_t *info = NULL;
    uint8_t head[8];
    uint32_t size, bytes, count;
    int length = 0;

    mdm.rows = 0;
    mdm.image = false;
    if (address_space_read(as, T70_LK_DTB, MEMTXATTRS_UNSPECIFIED, head,
                           8) != MEMTX_OK) {
        return;
    }
    size = ldl_be_p(head + 4);
    if (ldl_be_p(head) != FDT_MAGIC || size > 4 * MiB) {
        return;
    }
    fdt = g_malloc(size);
    if (address_space_read(as, T70_LK_DTB, MEMTXATTRS_UNSPECIFIED, fdt,
                           size) != MEMTX_OK || fdt_check_header(fdt)) {
        return;
    }
    for (int node = 0; node >= 0 && !info;
         node = fdt_next_node(fdt, node, NULL)) {
        info = fdt_getprop(fdt, node, "ccci,modem_info_v2", &length);
    }
    if (!info || length < 24) {
        return;
    }
    bytes = ldl_le_p(info + 8);
    count = ldl_le_p(info + 20);
    if (!bytes || bytes > 0x10000) {
        return;
    }
    tags = g_malloc(bytes);
    if (address_space_read(as, ldq_le_p(info), MEMTXATTRS_UNSPECIFIED, tags,
                           bytes) != MEMTX_OK) {
        return;
    }
    for (uint32_t at = 0, i = 0; i < count && at <= bytes - 76; i++) {
        const char *name = (const char *)tags + at;
        uint32_t data = ldl_le_p(tags + at + 64), n = ldl_le_p(tags + at + 68);
        uint32_t next = ldl_le_p(tags + at + 72);
        const uint8_t *p = tags + data;

        if (data > bytes || n > bytes - data) {
            break;
        }
        if (!strncmp(name, "hdr_tbl_inf", 64)) {
            /* struct _modem_info: md_id at 12, errno at 13 */
            for (uint32_t k = 0; k + 24 <= n; k += 24) {
                mdm.image |= !p[k + 12] && !p[k + 13] && ldl_le_p(p + k + 8);
            }
        } else if (!strncmp(name, "nc_smem_layout", 64) ||
                   !strncmp(name, "c_smem_layout", 64)) {
            /* struct _smem_layout: ap_phy 0, id 16, size 24, md_offset 36 */
            for (uint32_t k = 0; k + 40 <= n &&
                 mdm.rows < ARRAY_SIZE(mdm.row); k += 40) {
                mdm.row[mdm.rows] = (MdmRow) {
                    MDM_VIEW + ldl_le_p(p + k + 36), ldl_le_p(p + k + 24),
                    ldq_le_p(p + k), ldl_le_p(p + k + 16) };
                mdm.rows += mdm.row[mdm.rows].size != 0;
            }
        }
        if (next <= at) {
            break;
        }
        at = next;
    }
}

/*
 * CCIF0. A side sets BUSY, then writes the channel number to TCHNUM, which
 * sets the bit in the peer's RCHNUM; the peer's ACK clears that bit and the
 * sender's BUSY (K: ccci_hif_ccif.c md_ccif_send, md_ccif_isr0/1). Line 0 and
 * line 1 of the AP are RCHNUM under IRQ0_MASK and IRQ1_MASK (bit set =
 * routed, K: ccif_mask_setting). The reset values of the masks are in no
 * source: taken as the split the stock handlers need, channels 0..15 on
 * line 0 and 16..30 on line 1 except DATA_NOTIFY (23), which the stock
 * driver unmasks itself before use.
 */
static void mdm_ccif_lines(void)
{
    for (unsigned i = 0; i < 2; i++) {
        qemu_set_irq(mdm.irq[i], (mdm.rch[0] & mdm.mask[i]) != 0);
    }
}

/* The firmware waits for the peer's ACK before it rings a channel again
 * (M 0xec178); what could not be rung follows the ACK. */
static void mdm_ring_bell(unsigned channel)
{
    uint32_t bit = 1u << channel;

    if (mdm.busy[1] & bit) {
        mdm.bell |= bit;
        return;
    }
    mdm.busy[1] |= bit;
    mdm.rch[0] |= bit;
    mdm_ccif_lines();
}

static uint32_t mdm_ccif_read(unsigned side, hwaddr reg, unsigned size)
{
    uint32_t value = 0;

    if (reg >= 0x100 && reg - 0x100 + size <= sizeof(mdm.sram)) {
        memcpy(&value, mdm.sram + reg - 0x100, size);
        return le32_to_cpu(value);
    }
    switch (reg) {
    case 0x00: return mdm.con[side];
    case 0x04: return mdm.busy[side];
    case 0x08: return mdm.rch[!side];            /* START: not yet acked */
    case 0x10: return mdm.rch[side];
    case 0x20: return side ? 0 : mdm.mask[0];
    case 0x24: return side ? 0 : mdm.mask[1];
    default: return 0;
    }
}

static void mdm_ccif_write(unsigned side, hwaddr reg, uint32_t value,
                           unsigned size)
{
    if (reg >= 0x100 && reg - 0x100 + size <= sizeof(mdm.sram)) {
        value = cpu_to_le32(value);
        memcpy(mdm.sram + reg - 0x100, &value, size);
        return;
    }
    switch (reg) {
    case 0x00:
        mdm.con[side] = value;
        break;
    case 0x04:
        mdm.busy[side] |= value;
        break;
    case 0x0c:
        mdm.rch[!side] |= 1u << (value & 31);
        break;
    case 0x14:
        mdm.rch[side] &= ~value;
        mdm.busy[!side] &= ~value;
        break;
    case 0x20:
    case 0x24:
        if (!side) {
            mdm.mask[(reg - 0x20) / 4] = value;
        }
        break;
    }
    mdm_ccif_lines();
    mdm_kick(MDM_TICK);
}

/* K: ccci_hif_ccif.c ccci_reset_ccif_hw, "this reset bit will clear CCIF's
 * busy/wch/irq, but not SRAM". */
static void mdm_ccif_reset(void)
{
    memset(mdm.busy, 0, sizeof(mdm.busy));
    memset(mdm.rch, 0, sizeof(mdm.rch));
    mdm.bell = 0;
    mdm_ccif_lines();
}

/* Rings of the CCIF shared memory (K: hif/ccci_ringbuf.c): per queue
 * 0xEE0000EE twice, the AP's rx {read, write, length} and tx {read, write,
 * length}, both buffers, 0xFF0000FF twice. The firmware writes the AP's rx. */
static bool mdm_ring_copy(uint32_t base, uint32_t length, uint32_t at,
                          uint8_t *data, uint32_t bytes, bool write)
{
    uint32_t first = MIN(bytes, length - at);

    return write ? mdm_wr(base + at, data, first) &&
                   mdm_wr(base, data + first, bytes - first)
                 : mdm_rd(base + at, data, first) &&
                   mdm_rd(base, data + first, bytes - first);
}

/* 1 written, 0 no room, -1 no ring */
static int mdm_ring_put(unsigned queue, const uint8_t *message, uint32_t bytes)
{
    const MdmRing *ring = &mdm.ring[mdm.exception_rings][queue];
    uint32_t read = mdm_ld(ring->md + 8), write = mdm_ld(ring->md + 12);
    uint32_t length = mdm_ld(ring->md + 16), body = (bytes + 7) & ~7u;
    g_autofree uint8_t *frame = g_malloc0(body + 16);

    if (!mdm.rings || !ring->rx || length != ring->rx || read >= length ||
        write >= length || body + 16 > length - 1) {
        return -1;
    }
    if (body + 16 > length - 1 - (write >= read ? write - read
                                                : length - read + write)) {
        return 0;
    }
    stl_le_p(frame, 0xaabbaabb);
    stl_le_p(frame + 4, bytes);
    memcpy(frame + 8, message, bytes);
    stl_le_p(frame + 8 + body, 0xccddeeff);
    stl_le_p(frame + 12 + body, 0xccddeeff);
    if (!mdm_ring_copy(ring->md + 32, length, write, frame, body + 16, true)) {
        return -1;
    }
    mdm_st(ring->md + 12, (write + body + 16) % length);
    return 1;
}

/* bytes of the next message of the AP, 0 when empty, -1 when the ring or a
 * frame is broken */
static int mdm_ring_get(unsigned queue, uint8_t *message)
{
    const MdmRing *ring = &mdm.ring[mdm.exception_rings][queue];
    uint32_t read = mdm_ld(ring->md + 20), write = mdm_ld(ring->md + 24);
    uint32_t length = mdm_ld(ring->md + 28), base = ring->md + 32 + ring->rx;
    uint32_t used, bytes, body;
    uint8_t edge[8];

    if (!mdm.rings || !ring->tx || length != ring->tx || read >= length ||
        write >= length) {
        return -1;
    }
    used = write >= read ? write - read : length - read + write;
    if (!used) {
        return 0;
    }
    if (used < 16 || !mdm_ring_copy(base, length, read, edge, 8, false) ||
        ldl_le_p(edge) != 0xaabbaabb) {
        return -1;
    }
    bytes = ldl_le_p(edge + 4);
    body = (bytes + 7) & ~7u;
    if (bytes < 16 || bytes > MDM_MESSAGE || body + 16 > used ||
        !mdm_ring_copy(base, length, (read + 8) % length, message, bytes,
                       false) ||
        !mdm_ring_copy(base, length, (read + 8 + body) % length, edge, 8,
                       false) ||
        ldl_le_p(edge) != 0xccddeeff || ldl_le_p(edge + 4) != 0xccddeeff) {
        return -1;
    }
    mdm_st(ring->md + 20, (read + body + 16) % length);
    return bytes;
}

static void mdm_flush(void)
{
    MdmPacket *packet;

    while ((packet = g_queue_peek_head(&mdm.backlog))) {
        int done = mdm_ring_put(packet->queue, packet->data, packet->bytes);

        if (!done) {
            break;
        }
        if (done > 0) {
            mdm_ring_bell(packet->queue);
        }
        g_free(g_queue_pop_head(&mdm.backlog));
    }
}

/*
 * One CCCI message. Sequence numbers once the AP's MISC_INFO_CCCI record
 * asked for them (M 0xddb50): a 15-bit counter per channel from 0 with the
 * assert bit, which makes the AP check the order (K: ccci_port.c).
 */
static void mdm_send(unsigned queue, unsigned channel, uint32_t data0,
                     uint32_t data1, uint32_t reserved, const void *body,
                     uint32_t bytes)
{
    MdmPacket *packet = g_malloc(sizeof(*packet) + 16 + bytes);
    uint16_t sequence = 0;

    if (mdm.sequence) {
        sequence = 0x8000 | mdm.sequence_out[channel];
        mdm.sequence_out[channel] = (mdm.sequence_out[channel] + 1) & 0x7fff;
    }
    packet->queue = queue;
    packet->bytes = 16 + bytes;
    stl_le_p(packet->data, data0);
    stl_le_p(packet->data + 4, data1);
    stw_le_p(packet->data + 8, channel);
    stw_le_p(packet->data + 10, sequence);
    stl_le_p(packet->data + 12, reserved);
    if (bytes) {
        memcpy(packet->data + 16, body, bytes);
    }
    g_queue_push_tail(&mdm.backlog, packet);
    mdm_flush();
}

static void mdm_trace(uint32_t code)
{
    /* boot trace of the firmware, read by the AP as word 1 of its SRAM dump
     * (M 0xdd338; K: mdee_dumper_v3.c md_ee_get_buf_ptr) */
    stl_le_p(mdm.sram + sizeof(mdm.sram) - 72 + 4, code);
}

/* ---- requests of the firmware to the AP ---- */

static GByteArray *mdm_request(uint32_t op)
{
    GByteArray *request = g_byte_array_new();
    uint8_t head[8];

    stl_le_p(head, op);
    stl_le_p(head + 4, 0);
    return g_byte_array_append(request, head, 8);
}

static void mdm_arg(GByteArray *request, const void *data, uint32_t bytes)
{
    static const uint8_t zero[4];
    uint8_t length[4];

    stl_le_p(length, bytes);
    g_byte_array_append(request, length, 4);
    g_byte_array_append(request, data, bytes);
    g_byte_array_append(request, zero, -bytes & 3);
    stl_le_p(request->data + 4, ldl_le_p(request->data + 4) + 1);
}

static void mdm_arg_word(GByteArray *request, uint32_t value)
{
    uint8_t raw[4];

    stl_le_p(raw, value);
    mdm_arg(request, raw, 4);
}

/* UTF-16LE with its terminator, as the file system of the firmware has it */
static void mdm_arg_path(GByteArray *request, const char *path)
{
    uint8_t wide[2 * 96] = { 0 };
    size_t n = strlen(path);

    for (size_t i = 0; i < n; i++) {
        wide[2 * i] = path[i];
    }
    mdm_arg(request, wide, 2 * n + 2);
}

/* K: port_rpc.c struct rpc_buffer: header, op, count, {length, data}. */
static void mdm_rpc(GByteArray *request)
{
    mdm.pending = ldl_le_p(request->data) | 0xffff0000;
    mdm.rpc++;
    mdm_send(MDM_Q_RPC, MDM_RPC_RX, 0, 16 + request->len, 0, request->data,
             request->len);
    g_byte_array_unref(request);
}

/* File request: data[0] bit 31 = more packets follow, reserved = one of the
 * five buffers of the firmware, 3456 bytes after the operation word per
 * packet (stock ccci_mdinit, see the driver's FsProtocol.h). */
static void mdm_fs_send(GByteArray *request, uint32_t slot, uint32_t length)
{
    uint32_t op = ldl_le_p(request->data), at = 4;

    mdm.pending = op | 0xffff0000;
    mdm.slot = slot;
    mdm.reply_bytes = 0;
    mdm.fs++;
    do {
        uint32_t part = MIN(request->len - at, 3456);
        g_autofree uint8_t *body = g_malloc(4 + part);

        stl_le_p(body, op);
        memcpy(body + 4, request->data + at, part);
        at += part;
        mdm_send(MDM_Q_FS, MDM_FS_RX, at < request->len ? 0x80000000 : 0,
                 length ? length : 20 + part, slot, body, 4 + part);
    } while (at < request->len);
    g_byte_array_unref(request);
}

static void mdm_fs(GByteArray *request)
{
    mdm_fs_send(request, 0, 0);
}

/* ---- the start of the firmware's tasks up to handshake 2 ---- */

enum {
    MDM_RPC_GPIO, MDM_RPC_EINT, MDM_CCB, MDM_FS_DISK, MDM_FS_ROOT,
    MDM_FS_ATTR, MDM_FS_MKDIR, MDM_FS_CREATE, MDM_FS_WRITE, MDM_FS_CLOSE,
    MDM_FS_COMPOUND, MDM_FS_OPEN, MDM_FS_SIZE, MDM_FS_SEEK, MDM_FS_READ,
    MDM_FS_FIND, MDM_FS_NEXT, MDM_FS_FINDCLOSE, MDM_FS_ABSENT, MDM_FS_DELETE,
    MDM_RPC_DRDI, MDM_RPC_LHIF, MDM_RPC_DTSI, MDM_HS2,
};

#define MDM_ITEM "Z:\\NVRAM\\NVD_DATA\\VT70_000"
#define MDM_ITEM_BYTES 64

/*
 * What the firmware asks before handshake 2, in the order the stock image
 * does it under emulation (init steps 57 to 76): the SIM hot-plug pins and
 * their interrupt attributes, the CCB control blocks, NVRAM, the DRDI copy,
 * the LHIF table, the device-tree query and the SIM pins. The operations,
 * their arguments' layout and the folders are the image's; the NVRAM item and
 * its bytes are invented, and one item stands for the image's 159 requests.
 * The length argument of a name is taken with its terminator.
 */
static const MdmStep mdm_steps[] = {
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM1_HOT_PLUG" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM2_HOT_PLUG" },
#define EINT(name) { 0x4005, MDM_RPC_EINT, name, 6 }, \
    { 0x4005, MDM_RPC_EINT, name, 0 }, { 0x4005, MDM_RPC_EINT, name, 5 }
    EINT("MD1_SIM1_HOT_PLUG_EINT"), EINT("MD1_SIM2_HOT_PLUG_EINT"),
    EINT("MD1_SIM3_HOT_PLUG_EINT"), EINT("MD1_SIM4_HOT_PLUG_EINT"),
#undef EINT
    { 0, MDM_CCB },
    { 0x100e, MDM_FS_DISK, "Z:\\" },
    { 0x1001, MDM_FS_ROOT, "Z:\\NVRAM", 0x900 },
    { 0x1005, MDM_FS_CLOSE },
    { 0x1010, MDM_FS_ATTR, "Z:\\NVRAM" },
    { 0x1007, MDM_FS_MKDIR, "Z:\\NVRAM" },
    { 0x1010, MDM_FS_ATTR, "Z:\\NVRAM\\NVD_DATA" },
    { 0x1007, MDM_FS_MKDIR, "Z:\\NVRAM\\NVD_DATA" },
    { 0x1001, MDM_FS_CREATE, MDM_ITEM, 0x20000 },
    { 0x1004, MDM_FS_WRITE },
    { 0x1005, MDM_FS_CLOSE },
    { 0x1022, MDM_FS_COMPOUND, MDM_ITEM },
    { 0x1001, MDM_FS_OPEN, MDM_ITEM, 0x100 },
    { 0x1009, MDM_FS_SIZE },
    { 0x1002, MDM_FS_SEEK, NULL, 16 },
    { 0x1003, MDM_FS_READ, NULL, 32 },
    { 0x1005, MDM_FS_CLOSE },
    { 0x1012, MDM_FS_FIND, "Z:\\NVRAM\\NVD_DATA\\*" },
    { 0x1013, MDM_FS_NEXT },
    { 0x1014, MDM_FS_FINDCLOSE },
    { 0x1001, MDM_FS_ABSENT, "X:\\VT70_NONE", 0x100 },
    { 0x1001, MDM_FS_ABSENT, "Y:\\VT70_NONE", 0x100 },
    { 0x1001, MDM_FS_ABSENT, "V:\\VT70_NONE", 0x100 },
    { 0x1001, MDM_FS_ABSENT, "S:\\VT70_NONE", 0x100 },
    { 0x100f, MDM_FS_DELETE, MDM_ITEM },
    { 0x4014, MDM_RPC_DRDI, NULL, 1 },
    { 0x4014, MDM_RPC_DRDI, NULL, 2 },
    { 0x400d, MDM_RPC_LHIF },
    { 0x400e, MDM_RPC_DTSI, "mediatek,md_attr_node" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM1_SIO" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM1_SCLK" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM1_SRST" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM2_SIO" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM2_SCLK" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM2_SRST" },
    { 0x4002, MDM_RPC_GPIO, "GPIO_SIM3_HOT_PLUG" },
    { 0, MDM_HS2 },
};

static uint8_t mdm_item_byte(unsigned i)
{
    return 0xa5 ^ (i * 7);
}

/* M 0xe8440, ccci_shm_bm.c:594-607 for the downlink half of each of the 20
 * blocks (struct buffer_header, K: port_smem.h) and :678-690 for the uplink
 * half, whose single checks the model does not tell apart. */
static bool mdm_ccb_check(void)
{
    static const char file[] = "service/hif/cccisrv/ccci_shm_bm/src/ccci_shm_bm.c";
    uint32_t base = mdm.record[15][0];

    for (unsigned block = 0; mdm.record_bytes[15] >= 8 && block < 20; block++) {
        for (unsigned up = 0; up < 2; up++) {
            uint32_t at = base + block * 64 + up * 32;
            uint32_t page = mdm_ld(at + 20), size = mdm_ld(at + 24);
            uint32_t guard = mdm_ld(at + 28);
            uint32_t line = !page ? 594 : page % 32 ? 595 : !size ? 598 :
                            size % page ? 601 :
                            guard != 0xeeff0011 && guard != 0xeeff0012 ? 607 : 0;

            if (line) {
                mdm_assert(file, up ? 678 : line, block, page, size);
                return false;
            }
        }
    }
    return true;
}

static void mdm_step(void)
{
    const MdmStep *step = &mdm_steps[mdm.step];
    GByteArray *request = mdm_request(step->op);
    uint8_t blob[188] = { 0 };

    switch (step->kind) {
    case MDM_RPC_GPIO:
    case MDM_RPC_EINT:
        mdm_arg(request, step->name, strlen(step->name) + 1);
        mdm_arg_word(request, strlen(step->name) + 1);
        if (step->kind == MDM_RPC_EINT) {
            mdm_arg_word(request, step->value);
        }
        mdm_rpc(request);
        return;
    case MDM_RPC_DRDI:
        /* K: the 188-byte AMMS_DRDI_CONTROL request of ccci_rpcd; one piece
         * of 512 bytes from the start of md1drdi stands for the image's own
         * list, which was not read from it */
        blob[0] = step->value;
        blob[4] = step->value == 1 ? 3 : 1;
        blob[5] = 1;
        stl_le_p(blob + (step->value == 1 ? 12 : 16), 0x200);
        mdm_arg(request, blob, sizeof(blob));
        mdm_rpc(request);
        return;
    case MDM_RPC_LHIF:
        mdm_arg_word(request, 0);
        mdm_rpc(request);
        return;
    case MDM_RPC_DTSI:
        stl_le_p(blob, 0);
        strcpy((char *)blob + 4, step->name);
        mdm_arg(request, blob, 68);
        mdm_rpc(request);
        return;
    case MDM_CCB:
        g_byte_array_unref(request);
        if (mdm_ccb_check()) {
            mdm.step++;
            mdm_kick(MDM_TICK);
        }
        return;
    case MDM_HS2:
        g_byte_array_unref(request);
        if (mdm.fault == MDM_FAULT_NO_HS2) {
            mdm.state = MDM_DEAD;
            return;
        }
        /* M 0xdf1d4: a ring message on the boot channel of the AP's
         * BOOT_INFO record, data[1] its ready id (K: control_msg_handler) */
        mdm_trace(0x20f);
        mdm_send(MDM_Q_CONTROL, mdm.record[0][0], 0xffffffff, mdm.record[0][3],
                 0, NULL, 0);
        mdm.hs2++;
        mdm.state = MDM_READY;
        mdm.step++;
        mdm_kick(100 * SCALE_MS);
        return;
    case MDM_FS_DISK:
        mdm_arg_path(request, step->name);
        mdm_arg_word(request, 0);
        break;
    case MDM_FS_ROOT:
    case MDM_FS_CREATE:
    case MDM_FS_OPEN:
    case MDM_FS_ABSENT:
        mdm_arg_path(request, step->name);
        mdm_arg_word(request, step->value);
        break;
    case MDM_FS_ATTR:
    case MDM_FS_MKDIR:
    case MDM_FS_DELETE:
        mdm_arg_path(request, step->name);
        break;
    case MDM_FS_WRITE:
        for (unsigned i = 0; i < MDM_ITEM_BYTES; i++) {
            blob[i] = mdm_item_byte(i);
        }
        mdm_arg_word(request, mdm.handle);
        mdm_arg(request, blob, MDM_ITEM_BYTES);
        mdm_arg_word(request, MDM_ITEM_BYTES);
        break;
    case MDM_FS_CLOSE:
    case MDM_FS_SIZE:
        mdm_arg_word(request, mdm.handle);
        break;
    case MDM_FS_COMPOUND:
        /* open, size, seek, read, close in one request */
        stl_le_p(blob, 0x1f);
        stl_le_p(blob + 12, 0x100);
        stl_le_p(blob + 32, MDM_ITEM_BYTES);
        mdm_arg_path(request, step->name);
        mdm_arg(request, blob, 40);
        break;
    case MDM_FS_SEEK:
        mdm_arg_word(request, mdm.handle);
        mdm_arg_word(request, step->value);
        mdm_arg_word(request, 0);
        break;
    case MDM_FS_READ:
        mdm_arg_word(request, mdm.handle);
        mdm_arg_word(request, step->value);
        break;
    case MDM_FS_FIND:
        mdm_arg_path(request, step->name);
        mdm_arg(request, blob, 1);
        mdm_arg(request, blob, 1);
        mdm_arg_word(request, 520);
        break;
    case MDM_FS_NEXT:
        mdm_arg_word(request, mdm.find);
        mdm_arg_word(request, 520);
        break;
    case MDM_FS_FINDCLOSE:
        mdm_arg_word(request, mdm.find);
        break;
    }
    mdm_fs(request);
}

/* Reply arguments of an answer: the count, then {length, data} */
static const uint8_t *mdm_reply_arg(const uint8_t *args, uint32_t bytes,
                                    unsigned index, uint32_t *length)
{
    uint32_t at = 4;

    *length = 0;
    for (unsigned i = 0; at + 4 <= bytes; i++) {
        uint32_t n = ldl_le_p(args + at);

        if (n > bytes - at - 4) {
            break;
        }
        if (i == index) {
            *length = n;
            return args + at + 4;
        }
        at += 4 + ((n + 3) & ~3u);
    }
    return args;
}

static uint32_t mdm_reply_word(const uint8_t *args, uint32_t bytes,
                               unsigned index)
{
    uint32_t length;
    const uint8_t *data = mdm_reply_arg(args, bytes, index, &length);

    return length >= 4 ? ldl_le_p(data) : 0;
}

/* The shapes of the answers the firmware's file system expects; another
 * count is ASSERT ccci_fs.c:1285 (expected, got, operation). */
static bool mdm_fs_reply(const uint8_t *args, uint32_t bytes)
{
    static const uint8_t counts[] = {
        [0x01] = 1, [0x02] = 1, [0x03] = 3, [0x04] = 2, [0x05] = 1,
        [0x07] = 1, [0x09] = 2, [0x0e] = 2, [0x0f] = 1, [0x10] = 1,
        [0x12] = 3, [0x13] = 3, [0x14] = 1, [0x22] = 4,
    };
    const MdmStep *step = &mdm_steps[mdm.step];
    uint32_t op = mdm.pending & 0xffff, count = ldl_le_p(args), length;
    int32_t status = mdm_reply_word(args, bytes, 0);
    const uint8_t *data;
    bool good = true;

    mdm.fs_status = status;
    if (count != counts[op & 0xff]) {
        /* seen in the image for an answer that worked; a failure answered
         * with its status alone is only counted */
        if (status >= 0 || count != 1) {
            mdm_assert("service/hif/cccisrv/ccci_fs/src/ccci_fs.c", 1285,
                       counts[op & 0xff], count, op);
            return false;
        }
        mdm.fs_short++;
    }
    if (mdm.state != MDM_INIT) {
        return true;
    }
    switch (step->kind) {
    case MDM_FS_ROOT:
    case MDM_FS_CREATE:
    case MDM_FS_OPEN:
        mdm.handle = status;
        good = status >= 0 || step->kind == MDM_FS_ROOT;
        if (status < 0) {
            mdm.step++;             /* nothing to close */
        }
        break;
    case MDM_FS_ATTR:
        good = status >= 0 || status == -9;
        if (status >= 0) {
            mdm.step++;             /* the folder exists */
        }
        break;
    case MDM_FS_WRITE:
        good = !status && mdm_reply_word(args, bytes, 1) == MDM_ITEM_BYTES;
        break;
    case MDM_FS_SIZE:
        good = !status && mdm_reply_word(args, bytes, 1) == MDM_ITEM_BYTES;
        break;
    case MDM_FS_SEEK:
        good = status == step->value;
        break;
    case MDM_FS_READ:
        data = mdm_reply_arg(args, bytes, 2, &length);
        good = !status && length == step->value;
        for (unsigned i = 0; good && i < length; i++) {
            good = data[i] == mdm_item_byte(16 + i);
        }
        break;
    case MDM_FS_COMPOUND:
        /* {steps done, error}, size, bytes read, data */
        data = mdm_reply_arg(args, bytes, 0, &length);
        good = length == 8 && status == 0x1f && !ldl_le_p(data + 4) &&
               mdm_reply_word(args, bytes, 1) == MDM_ITEM_BYTES &&
               mdm_reply_word(args, bytes, 2) == MDM_ITEM_BYTES;
        data = mdm_reply_arg(args, bytes, 3, &length);
        good = good && length == MDM_ITEM_BYTES;
        for (unsigned i = 0; good && i < length; i++) {
            good = data[i] == mdm_item_byte(i);
        }
        break;
    case MDM_FS_FIND:
        mdm.find = status;
        good = status >= 0;
        if (status < 0) {
            mdm.step += 2;
        }
        break;
    case MDM_FS_NEXT:
        if (status >= 0) {
            mdm.step--;             /* until "no more files" */
        } else {
            good = status == -6;
        }
        break;
    case MDM_FS_ABSENT:
        good = status == -9;        /* a served drive without the file */
        break;
    case MDM_FS_DISK:
        break;
    default:
        good = status >= 0;
        break;
    }
    mdm.fs_mismatch += !good;
    return true;
}

/* A refused DRDI request is ASSERT dmmgr_amms_v2.c:562 in the image; a
 * wrong count of the others gives the firmware -1001 and its default. */
static bool mdm_rpc_reply(const uint8_t *args, uint32_t bytes)
{
    if (mdm.pending == 0xffff4014 &&
        (ldl_le_p(args) != 2 || mdm_reply_word(args, bytes, 0))) {
        mdm_assert("service/sys_svc/dsmgr/src/dmmgr_amms_v2.c", 562,
                   mdm_reply_word(args, bytes, 0), 0, 0);
        return false;
    }
    mdm.rpc_refused += ldl_le_p(args) != 2;
    return true;
}

/* ---- AT, as the stock RIL talks to this firmware ---- */

static void G_GNUC_PRINTF(1, 2) mdm_at_send(const char *format, ...)
{
    g_autofree char *text = NULL;
    va_list ap;

    va_start(ap, format);
    text = g_strdup_vprintf(format, ap);
    va_end(ap);
    mdm_send(MDM_Q_AT, MDM_AT_RX, 0, 16 + strlen(text), 0, text, strlen(text));
}

/* Formats: M 0x127d56c (ECSQ), +EREG/+EGREG strings of the image; fields:
 * RIL. Tracking area 1, cell 0x101, E-UTRAN, RSRP -90 dBm, RSRQ -9.5 dB. */
static void mdm_at_network(void)
{
    if (mdm.report_reg) {
        mdm_at_send(mdm.registered ? "\r\n+EREG: 1,\"0001\",\"00000101\",7,0,0\r\n"
                                   : "\r\n+EREG: 0\r\n");
    }
    if (mdm.report_ps) {
        mdm_at_send(mdm.registered
                    ? "\r\n+EGREG: 1,\"0001\",\"00000101\",7,\"01\",0,0\r\n"
                    : "\r\n+EGREG: 0\r\n");
    }
    if (mdm.registered) {
        mdm_at_send("\r\n+ECSQ: 20,50,-260,1,1,-38,-360,7,60,3\r\n");
    }
}

static bool mdm_at_is(const char *line, const char *command)
{
    return g_str_has_prefix(line, command);
}

static void mdm_at_command(const char *line)
{
    static const char *const plain[] = {
        "ATZ", "ATE", "AT+CMEE", "AT+CMER", "AT+ESIMS", "AT+ESADM", "AT+EBOOT",
        "AT+CGEREP", "AT+ECSQ=", "AT+EDALLOW", "AT+CPIN=", "AT+EPIN1",
        "AT+CPWD", "AT+COPS=0", "AT+CGATT=", "AT+EAPNLOCK", "AT+EAPNSET",
        "AT+EIF=", "AT+CMGF", "AT+CNMI", "AT+CSCA=", "AT+CMGD", "AT+CMGL",
        "AT+ES3G", "AT+ICCID=", "AT+EGRAT", "AT+ECFGSET",
        "AT+ESBP", "AT+CSCS", "AT+EDSBP", "AT+EPOC", "AT+ESLOTSINFO",
        "AT+PSBEARER", "AT+CTZR", "AT+EOPS", "AT+EMDRSRA", "AT+EIAREG",
        "AT+ECCAUSE", "AT+ECNCFG", "AT+EIAAPN", "AT+CLCK=\"SC\",0",
        "AT+CLCK=\"SC\",1",
    };
    g_autofree char *info = NULL;
    const char *end = "OK";
    unsigned n;

    mdm.lines++;
    g_strlcpy(mdm.last_at, line, sizeof(mdm.last_at));
    if (!strcmp(line, "AT")) {
    } else if (mdm_at_is(line, "AT+CGSN")) {
        /* 3GPP 27.007 5.4: the bare number; the image has no "+CGSN:" */
        info = g_strdup("001001000000015");
    } else if (mdm_at_is(line, "AT+CGMR")) {
        /* M: "+CGMR: %s, %s" */
        info = g_strdup("+CGMR: MOLY.LR13.R2.MP.V184, 2026/12/22 00:00");
    } else if (mdm_at_is(line, "AT+EFUN=") || mdm_at_is(line, "AT+CFUN=")) {
        mdm.radio = line[8] != '0';
        mdm.registered = mdm.attached = mdm.radio;
        if (!mdm.radio) {
            mdm.context = false;
        }
        mdm.events |= MDM_EVENT_NETWORK;
    } else if (mdm_at_is(line, "AT+CFUN?")) {
        info = g_strdup_printf("+CFUN: %d", mdm.radio);
    } else if (mdm_at_is(line, "AT+EFUN?")) {
        info = g_strdup_printf("+EFUN: %d", mdm.radio);
    } else if (mdm_at_is(line, "AT+CPIN?")) {
        info = g_strdup("+CPIN: READY");
    } else if (mdm_at_is(line, "AT+EPINC")) {
        info = g_strdup("+EPINC: 3, 3, 10, 10");
    } else if (mdm_at_is(line, "AT+CLCK=\"SC\",2")) {
        info = g_strdup("+CLCK: 0");
    } else if (mdm_at_is(line, "AT+CIMI")) {
        info = g_strdup("001010000000001");
    } else if (mdm_at_is(line, "AT+ICCID?")) {
        info = g_strdup("+ICCID: 89001010000000000018");
    } else if (mdm_at_is(line, "AT+CNUM")) {
        info = g_strdup("+CNUM: \"\",\"+15555550100\",145,,4");
    } else if (mdm_at_is(line, "AT+CRSM=176,28589")) {
        info = g_strdup("+CRSM: 144, 0, \"00000002\"");
    } else if (mdm_at_is(line, "AT+CRSM=176,28486")) {
        info = g_strdup("+CRSM: 144, 0, "
                        "\"015437302054657374FFFFFFFFFFFFFFFF\"");
    } else if (mdm_at_is(line, "AT+CRSM")) {
        info = g_strdup("+CRSM: 106, 130");
    } else if (mdm_at_is(line, "AT+EREG=")) {
        mdm.report_reg = line[8] - '0';
    } else if (mdm_at_is(line, "AT+EGREG=")) {
        mdm.report_ps = line[9] - '0';
    } else if (mdm_at_is(line, "AT+EREG?")) {
        info = mdm.registered
            ? g_strdup_printf("+EREG: %u,1,\"0001\",\"00000101\",7,0,0",
                              mdm.report_reg)
            : g_strdup_printf("+EREG: %u,0", mdm.report_reg);
    } else if (mdm_at_is(line, "AT+EGREG?")) {
        info = mdm.registered
            ? g_strdup_printf("+EGREG: %u,1,\"0001\",\"00000101\",7,0,0,0",
                              mdm.report_ps)
            : g_strdup_printf("+EGREG: %u,0", mdm.report_ps);
    } else if (mdm_at_is(line, "AT+COPS=3,")) {
        mdm.numeric = line[10] == '2';
    } else if (mdm_at_is(line, "AT+COPS=1,2,")) {
        end = strstr(line, "\"00101\"") ? "OK" : "+CME ERROR: 30";
    } else if (mdm_at_is(line, "AT+COPS=?")) {
        info = g_strdup("+COPS: (2,\"T70 Test\",\"T70\",\"00101\",7),,"
                        "(0-4),(0-2)");
    } else if (mdm_at_is(line, "AT+COPS?")) {
        info = !mdm.registered ? g_strdup("+COPS: 0") :
               g_strdup_printf("+COPS: 0,%s,7",
                               mdm.numeric ? "2,\"00101\"" : "0,\"T70 Test\"");
    } else if (mdm_at_is(line, "AT+CGATT?")) {
        info = g_strdup_printf("+CGATT: %d", mdm.attached);
    } else if (mdm_at_is(line, "AT+ECSQ")) {
        info = g_strdup("+ECSQ: 20,50,-260,1,1,-38,-360,7,60,3");
    } else if (mdm_at_is(line, "AT+EAPNACT=1,")) {
        /* RIL activatePdn: AT+EAPNACT=1,"<apn>","<type>",<index>, answered
         * with the PDN id; the interface follows as +EIF (M 0x115755c) */
        if (!mdm.registered) {
            end = "+CME ERROR: 30";
        } else {
            n = strcspn(line + 14, "\"");
            g_strlcpy(mdm.apn, line + 14, MIN(n + 1, sizeof(mdm.apn)));
            mdm.context = true;
            info = g_strdup("+CGEV: ME PDN ACT 1");
            mdm.events |= MDM_EVENT_INTERFACE;
        }
    } else if (mdm_at_is(line, "AT+EAPNACT=0,")) {
        end = mdm.context ? "OK" : "+CME ERROR: 3";
        if (mdm.context) {
            info = g_strdup("+CGEV: ME PDN DEACT 1");
            mdm.context = false;
            mdm.events |= MDM_EVENT_INTERFACE;
        }
    } else if (mdm_at_is(line, "AT+EPDN=1,\"ifst\"")) {
        /* RIL updatePdnInformation: id, "new", RAT, interface, MTU, family,
         * address */
        if (mdm.context) {
            info = g_strdup("+EPDN: 1, \"new\", 1, 0, 1500, 1, \"10.70.0.2\"");
        } else {
            end = "+CME ERROR: 3";
        }
    } else if (mdm_at_is(line, "AT+EPDN=")) {
        end = mdm.context ? "OK" : "+CME ERROR: 3";
    } else if (mdm_at_is(line, "AT+CGCONTRDP")) {
        if (mdm.context) {
            info = g_strdup_printf("+CGCONTRDP: 1,5,\"%s\","
                                   "\"10.70.0.2.255.255.255.0\",\"10.70.0.1\","
                                   "\"10.70.0.1\",\"0.0.0.0\"", mdm.apn);
        } else {
            end = "+CME ERROR: 3";
        }
    } else if (mdm_at_is(line, "AT+CPMS?")) {
        info = g_strdup("+CPMS: \"SM\", 0, 10, \"SM\", 0, 10, \"SM\", 0, 10");
    } else if (mdm_at_is(line, "AT+CPMS=")) {
        /* M: "+CPMS: %u, %u, %u, %u, %u, %u", used and total per store */
        info = g_strdup("+CPMS: 0, 10, 0, 10, 0, 10");
    } else if (mdm_at_is(line, "AT+CSCA?")) {
        info = g_strdup("+CSCA: \"+15555550199\", 145");
    } else if (mdm_at_is(line, "AT+CMGR") || mdm_at_is(line, "AT+CMGS")) {
        end = "+CMS ERROR: 302";
    } else {
        for (n = 0; n < ARRAY_SIZE(plain) && !mdm_at_is(line, plain[n]); n++) {
        }
        if (n == ARRAY_SIZE(plain)) {
            mdm.unknown_at++;
            end = "+CME ERROR: 100";
        }
    }
    if (info) {
        mdm_at_send("\r\n%s\r\n\r\n%s\r\n", info, end);
    } else {
        mdm_at_send("\r\n%s\r\n", end);
    }
}

static void mdm_at_input(const uint8_t *text, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; i++) {
        if (text[i] == '\r' || text[i] == '\n') {
            mdm.at[mdm.at_bytes] = 0;
            if (mdm.at_bytes) {
                mdm_at_command(mdm.at);
            }
            mdm.at_bytes = 0;
        } else if (mdm.at_bytes < sizeof(mdm.at) - 1) {
            mdm.at[mdm.at_bytes++] = text[i];
        }
    }
}

/* ---- the network behind the context: one host, which answers echo requests,
 * name queries (every name is this host) and HTTP on port 80 ---- */

static uint16_t mdm_sum(const uint8_t *data, unsigned bytes, uint32_t sum)
{
    for (unsigned i = 0; i < bytes; i++) {
        sum += data[i] << (i & 1 ? 0 : 8);
    }
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return ~sum;
}

static uint32_t mdm_pseudo(unsigned protocol, unsigned bytes)
{
    return (MDM_NET_HOST >> 16) + (MDM_NET_HOST & 0xffff) +
           (MDM_NET_SELF >> 16) + (MDM_NET_SELF & 0xffff) + protocol + bytes;
}

/* One packet of the host for the context, on its interface 0 */
static void mdm_net_send(unsigned protocol, uint8_t *body, unsigned bytes)
{
    unsigned at = protocol == 1 ? 2 : protocol == 6 ? 16 : 6;
    MdmPacket *packet = g_malloc0(sizeof(*packet) + 20 + bytes);
    uint8_t *ip = packet->data;
    uint16_t sum;

    stw_be_p(body + at, 0);
    sum = mdm_sum(body, bytes, protocol == 1 ? 0 : mdm_pseudo(protocol, bytes));
    stw_be_p(body + at, protocol == 17 && !sum ? 0xffff : sum);
    packet->bytes = 20 + bytes;
    ip[0] = 0x45;
    stw_be_p(ip + 2, 20 + bytes);
    stw_be_p(ip + 4, mdm.dl_made++);
    ip[8] = 64;
    ip[9] = protocol;
    stl_be_p(ip + 12, MDM_NET_HOST);
    stl_be_p(ip + 16, MDM_NET_SELF);
    stw_be_p(ip + 10, mdm_sum(ip, 20, 0));
    memcpy(ip + 20, body, bytes);
    g_queue_push_tail(&mdm.downlink, packet);
}

/* A name query: the question again and, for an address, this host */
static unsigned mdm_net_name(const uint8_t *in, unsigned bytes, uint8_t *out)
{
    static const uint8_t answer[] = {
        0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 70, 0, 1,
    };
    unsigned end = 12;

    if (bytes < 17 || (in[2] & 0x80) || lduw_be_p(in + 4) != 1) {
        return 0;
    }
    while (end < bytes && in[end]) {
        end += 1 + in[end];
    }
    end += 5;
    if (end > bytes) {
        return 0;
    }
    memcpy(out, in, end);
    out[2] = 0x80 | (in[2] & 0x79);
    out[3] = 0x80;
    memset(out + 6, 0, 6);
    if (lduw_be_p(in + end - 4) == 1 && lduw_be_p(in + end - 2) == 1) {
        out[7] = 1;
        memcpy(out + end, answer, sizeof(answer));
        end += sizeof(answer);
    }
    return end;
}

/* An uplink packet as the modem's network sees it. A packet on another
 * interface than the context's, for another address, in pieces or with a
 * wrong checksum has no receiver. TCP keeps no state: the first sequence
 * number follows from the port, so a repeated segment gets the same answer. */
static void mdm_net_receive(unsigned channel, const uint8_t *ip, unsigned bytes)
{
    static const char page[] = "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n"
        "Content-Length: 18\r\nConnection: close\r\n\r\nT70 virtual modem\n";
    unsigned head = (ip[0] & 15) * 4, total = lduw_be_p(ip + 2);
    unsigned n = total - head, used = 0, data;
    const uint8_t *in = ip + head;
    uint8_t out[1480] = { 0 };
    uint32_t first;

    if (!mdm.context || channel || bytes < 28 || ip[0] >> 4 != 4 ||
        head < 20 || total > bytes || total < head + 8 || n > sizeof(out) ||
        mdm_sum(ip, head, 0) || ldl_be_p(ip + 12) != MDM_NET_SELF ||
        ldl_be_p(ip + 16) != MDM_NET_HOST || (lduw_be_p(ip + 6) & 0x3fff)) {
        mdm.ul_lost++;
        return;
    }
    if (ip[9] == 1 && in[0] == 8 && !mdm_sum(in, n, 0)) {
        memcpy(out, in, n);
        out[0] = 0;
        used = n;
    } else if (ip[9] == 17 && lduw_be_p(in + 2) == 53 &&
               (!lduw_be_p(in + 6) || !mdm_sum(in, n, mdm_pseudo(17, n)))) {
        used = mdm_net_name(in + 8, n - 8, out + 8);
        used += used ? 8 : 0;
        stw_be_p(out, 53);
        memcpy(out + 2, in, 2);
        stw_be_p(out + 4, used);
    } else if (ip[9] == 6 && n >= 20 && lduw_be_p(in + 2) == 80 &&
               (in[12] >> 4) * 4 >= 20 && (in[12] >> 4) * 4 <= n &&
               !(in[13] & 4) && !mdm_sum(in, n, mdm_pseudo(6, n))) {
        data = n - (in[12] >> 4) * 4;
        first = 0x54373000 + lduw_be_p(in) * 16;
        memcpy(out, in + 2, 2);
        memcpy(out + 2, in, 2);
        out[12] = 5 << 4;
        out[13] = 0x10;
        stw_be_p(out + 14, 0xffff);
        if ((in[13] & 0x12) == 2) {             /* SYN: SYN, ACK, MSS 1460 */
            stl_be_p(out + 4, first);
            stl_be_p(out + 8, ldl_be_p(in + 4) + 1);
            out[12] = 6 << 4;
            out[13] = 0x12;
            stl_be_p(out + 20, 0x020405b4);
            used = 24;
        } else if (data || (in[13] & 1)) {      /* request or FIN */
            memcpy(out + 4, in + 8, 4);
            stl_be_p(out + 8, ldl_be_p(in + 4) + data + (in[13] & 1));
            used = 20;
            if (ldl_be_p(in + 8) == first + 1) { /* the page, FIN */
                out[13] = 0x19;
                memcpy(out + 20, page, sizeof(page) - 1);
                used += sizeof(page) - 1;
            }
        } else {
            return;                             /* an acknowledgement */
        }
    }
    if (used) {
        mdm_net_send(ip[9], out, used);
    } else {
        mdm.ul_lost++;
    }
}

/* 3000 datagrams of 1200 bytes from the host's port 7 to the context's: more
 * than the buffer table and the packet table hold */
static void mdm_net_flood(void)
{
    uint8_t body[8 + 1200];

    for (unsigned i = 0; i < 3000; i++) {
        stw_be_p(body, 7);
        stw_be_p(body + 2, 7);
        stw_be_p(body + 4, sizeof(body));
        for (unsigned k = 8; k < sizeof(body); k++) {
            body[k] = i + k;
        }
        stl_be_p(body + 8, i);
        mdm_net_send(17, body, sizeof(body));
    }
}

/* ---- DPMAIF v1 (K: hif/ccci_dpmaif_drv_v1.c, ccci_dpmaif_drv_com.c,
 * ccci_dpmaif_reg_v1.h, ccci_dpmaif_reg_com.h, ccci_dpmaif_com.h) ---- */

static const MdmRow *mdm_region(int id)
{
    const MdmRow *found = NULL;

    for (unsigned i = 0; i < mdm.rows; i++) {
        if (mdm.row[i].id == id) {
            found = &mdm.row[i];        /* after the padding row of its id */
        }
    }
    return found;
}

/* K: clk-mt6789-bus.c ifrao_dpmaif_main, MODULE_SW_CG_3 bit 26, behind
 * dpmaif_main_sel with its off bit 31 of CLK_CFG_13 (clk-mt6789.c) */
static bool mdm_dp_clock(void)
{
    return !(t70_reg(mdm.s, MDM_INFRA + 0xc8) & (1u << 26)) &&
           !(t70_reg(mdm.s, 0xe0) & (1u << 31));
}

/* K: drv1_isr takes both status words under their masks; the downlink mask
 * is also kept in AO_DL_RDY_CHK_THRES (drv1_set_dl_interrupt_mask). */
static void mdm_dp_line(void)
{
    uint32_t dl = mdm.dl_status & ~mdm.dl_mask & 0x7f &
                  ~t70_reg(mdm.s, MDM_DP_AO + 0x40c);

    qemu_set_irq(mdm.data_irq, dl || (mdm.ul_status & ~mdm.ul_mask));
}

/*
 * The downlink engine: struct dpmaif_msg_pit_v1 with the channel, then struct
 * dpmaif_normal_pit_v1 with the packet in the next buffer of the request
 * table (struct dpmaif_bat_base), above the reserve and within the buffer
 * size and the limits dpmaif_rx_hw_init programs. Every packet of this
 * network fits one buffer; how the engine splits a longer one over the
 * fragment table is in no source, so that table only keeps its indexes.
 */
static void mdm_dp_pump(void)
{
    T70Test *s = mdm.s;
    AddressSpace *as = &address_space_memory;
    typeof(mdm.table[0]) *bat = &mdm.table[0], *pit = &mdm.table[2];
    uint32_t con2 = t70_reg(s, MDM_DP_AO + 0x408);
    uint32_t room = ((con2 >> 8) & 0x1ff) * 128, reserve = con2 & 0xff;
    uint32_t spare = (t70_reg(s, MDM_DP_AO + 0x40c) >> 16) & 0x3f;
    MdmPacket *packet;
    bool done = false;

    while (mdm_dp_clock() && bat->on && pit->on &&
           (packet = g_queue_peek_head(&mdm.downlink))) {
        uint8_t slot[8], entry[24] = { 0 };
        uint64_t data;

        if (packet->bytes > t70_reg(s, MDM_DP_AO + 0x404) ||
            packet->bytes + reserve > room) {
            mdm.dl_status |= 1u << 6;       /* DPMAIF_DL_INT_MTU_ERR_MSK */
            g_free(g_queue_pop_head(&mdm.downlink));
            continue;
        }
        if (mdm.pit_free < MAX(2, con2 >> 24) ||
            (bat->wr + bat->size - bat->rd) % bat->size < MAX(1, spare)) {
            break;
        }
        address_space_read(as, bat->base + 8 * bat->rd, MEMTXATTRS_UNSPECIFIED,
                           slot, sizeof(slot));
        data = (ldl_le_p(slot) | (uint64_t)slot[4] << 32) + reserve;
        address_space_write(as, data, MEMTXATTRS_UNSPECIFIED, packet->data,
                            packet->bytes);
        stl_le_p(entry, 1 | packet->queue << 16);
        stl_le_p(entry + 12, bat->rd << 3 | packet->bytes << 16);
        stl_le_p(entry + 16, data);
        stl_le_p(entry + 20, data >> 32);
        for (unsigned i = 0; i < 2; i++) {
            address_space_write(as, pit->base + 12 * pit->wr,
                                MEMTXATTRS_UNSPECIFIED, entry + 12 * i, 12);
            pit->wr = (pit->wr + 1) % pit->size;
        }
        bat->rd = (bat->rd + 1) % bat->size;
        mdm.pit_free -= 2;
        mdm.dl_packets++;
        done = true;
        g_free(g_queue_pop_head(&mdm.downlink));
    }
    if (done) {
        mdm.dl_status |= 1;                 /* DPMAIF_DL_INT_QDONE_MSK */
        mdm.ip_busy |= 1;
    }
    mdm_dp_line();
}

/*
 * MT6789 uplink (K: ccci_dpmaif_v1_6789.c): SMEM_USER_MD_DATA holds three
 * struct drb_queue_info {rd, wr, rel, sz}, their descriptor rings of two
 * 8-byte entries per slot and the data buffers. The AP adds struct
 * dpmaif_drb_msg and the struct dpmaif_drb_pd of a packet, moves wr and writes
 * 3 to pd_md_misc + 0x1c; the modem takes them, moves rd and rings
 * AP_MD_DATA_NOTIFY for the release (dpmaif_smem_tx_irq_func).
 */
static void mdm_dp_uplink(void)
{
    const MdmRow *area = mdm_region(42);
    uint8_t packet[1600];
    bool taken = false;

    for (unsigned queue = 0; area && queue < 3; queue++) {
        uint32_t info = area->md + 16 * queue, rd = mdm_ld(info);
        uint32_t wr = mdm_ld(info + 4), size = mdm_ld(info + 12);
        uint32_t ring = area->md + 0x30 + queue * 16 * size;
        uint32_t bytes = 0, want = 0, channel = 0;
        bool open = false;

        if (!size || size > (area->size - 0x30) / 48 || rd >= size ||
            wr >= size) {
            mdm.ul_errors += size != 0;
            continue;
        }
        for (; rd != wr; rd = (rd + 1) % size, taken = true) {
            uint32_t a = mdm_ld(ring + 8 * rd), n = a >> 16;
            uint32_t b = mdm_ld(ring + 8 * rd + 4);

            if ((a & 3) == 1) {
                open = true;
                want = n;
                channel = (b >> 16) & 0xff;
                bytes = 0;
            } else if (open && !(a & 0xff03) && n <= sizeof(packet) - bytes &&
                       mdm_rd(b, packet + bytes, n)) {
                bytes += n;
                if (a & 4) {                    /* c_bit: more follows */
                    continue;
                }
                open = false;
                if (bytes == want) {
                    mdm.ul_packets++;
                    mdm_net_receive(channel, packet, bytes);
                } else {
                    mdm.ul_errors++;
                }
            } else {
                open = false;
                mdm.ul_errors++;
            }
        }
        mdm_st(info, rd);
    }
    if (taken) {
        mdm_ring_bell(MDM_CH_DATA);
    }
    mdm_dp_pump();
}

/* BAT_INIT, BAT_ADD, PIT_INIT and PIT_ADD of pd_dl: 0 to 3 */
static unsigned mdm_dp_request(hwaddr off)
{
    return ((off >> 5) & 1) * 2 + ((off >> 2) & 1);
}

static uint32_t mdm_dp_read(hwaddr off)
{
    const typeof(mdm.table[0]) *t = mdm.table;
    uint32_t value = t70_reg(mdm.s, off);
    unsigned i = mdm_dp_request(off);

    mdm.dp_unclocked += off >= MDM_DP_MISC && !mdm_dp_clock();
    switch (off) {
    case MDM_DP_PD + 0x100:
    case MDM_DP_PD + 0x104:
    case MDM_DP_PD + 0x120:
    case MDM_DP_PD + 0x124:
        /* *_NOT_READY: the engine takes a request a little later; K:
         * ccci_drv_dl_bat_init_done and the add functions poll for it */
        value = (value & 0x7fffffff) | (mdm.settle[i] ? 0x80000000 : 0);
        mdm.settle[i] -= mdm.settle[i] != 0;
        break;
    case MDM_DP_PD + 0x088: /* UL_DBG_STA2: idle with the arbitration off */
        value = t70_reg(mdm.s, MDM_DP_PD + 0x010) & 0xf00 ? 0 : 1u << 26;
        break;
    case MDM_DP_PD + 0x1b4: /* DL_DBG_STA1: DPMAIF_DL_IDLE_STS */
        value = t[0].on ? 0 : 1u << 25;
        break;
    case MDM_DP_PD + 0x400: return mdm.ul_status;
    case MDM_DP_PD + 0x404: return mdm.ul_mask;
    case MDM_DP_PD + 0x450: return mdm.dl_status;
    case MDM_DP_PD + 0x454: return mdm.dl_mask;
    case MDM_DP_PD + 0x460: return mdm.ip_busy;
    /* BAT_STA2, PIT_STA2 (drv1_dl_get_wridx), FRGBAT_STA2: the read index
     * above the write index, as ccci_dpmaif_drv_v2.c takes them apart */
    case MDM_DP_AO + 0x418: return t[0].rd << 16 | t[0].wr;
    case MDM_DP_AO + 0x428: return t[2].rd << 16 | t[2].wr;
    case MDM_DP_AO + 0x448: return t[1].rd << 16 | t[1].wr;
    }
    return value;
}

static void mdm_dp_write(hwaddr off, uint32_t value)
{
    T70Test *s = mdm.s;
    unsigned i = mdm_dp_request(off), n = value & 0xffff;
    typeof(mdm.table[0]) *t = &mdm.table[i < 2 ? (value >> 16) & 1 : 2];
    uint32_t con1 = t70_reg(s, MDM_DP_PD + (i < 2 ? 0x10c : 0x12c));

    mdm.dp_unclocked += off >= MDM_DP_MISC && !mdm_dp_clock();
    switch (off) {
    case MDM_DP_PD + 0x400: mdm.ul_status &= ~value; break;  /* L2TISAR0 */
    case MDM_DP_PD + 0x408: mdm.ul_mask &= ~value; break;    /* L2TICR0 */
    case MDM_DP_PD + 0x40c: mdm.ul_mask |= value; break;     /* L2TISR0 */
    case MDM_DP_PD + 0x450: mdm.dl_status &= ~value; break;
    case MDM_DP_PD + 0x458: mdm.dl_mask &= ~value; break;
    case MDM_DP_PD + 0x45c: mdm.dl_mask |= value; break;
    case MDM_DP_PD + 0x460: mdm.ip_busy &= ~value; break;
    case MDM_DP_PD + 0x088:
    case MDM_DP_PD + 0x1b4:
    case MDM_DP_PD + 0x404:
    case MDM_DP_PD + 0x454:
        break;
    case MDM_DP_PD + 0x100:
    case MDM_DP_PD + 0x104:
    case MDM_DP_PD + 0x120:
    case MDM_DP_PD + 0x124:
        t70_put(s, off, value);
        if (!(value & 0x80000000)) {
            break;
        }
        mdm.dp_refused += mdm.settle[i] != 0;
        mdm.settle[i] = 2;
        if (!(i & 1)) {
            /* *_INIT: with ALLSET the base (CON0, high bits in CON1) and
             * the size; the enable bit of CON1, for the packet table CON3 */
            if (value & 1) {
                *t = (typeof(*t)) {
                    t70_reg(s, off + 8) | (uint64_t)(con1 >> 24) << 32,
                    con1 & 0xffff };
                mdm.pit_free = i ? MAX(t->size, 1) - 1 : mdm.pit_free;
            }
            t->on = t->size && (i ? t70_reg(s, MDM_DP_PD + 0x134) & 1
                                  : (con1 >> 16) & 1);
        } else if (!t->size || n >= t->size - (i == 1
                   ? (t->wr + t->size - t->rd) % t->size : mdm.pit_free)) {
            mdm.dp_refused++;               /* more than the table holds */
        } else if (i == 1) {
            t->wr = (t->wr + n) % t->size;
        } else {
            t->rd = (t->rd + n) % t->size;
            mdm.pit_free += n;
        }
        break;
    case MDM_DP_MISC + 0x01c:
        if (value == 3) {
            mdm.events |= MDM_EVENT_UPLINK;
            mdm_kick(MDM_TICK);
        }
        /* fall through */
    default:
        t70_put(s, off, value);
        break;
    }
    mdm_dp_pump();
}

/* K: drv1_hw_reset: INFRA_RST0_REG_AO bit 6 for the AO page, INFRA_RST0_REG_PD
 * bit 2 for the other pages and the engine. Every source comes up masked. */
static void mdm_dp_reset(bool ao)
{
    if (ao) {
        memset(mdm.s->registers + MDM_DP_AO, 0, 0x1000);
    } else {
        memset(mdm.s->registers + MDM_DP_MISC, 0, 0x3000);
        memset(mdm.table, 0, sizeof(mdm.table));
        memset(mdm.settle, 0, sizeof(mdm.settle));
        mdm.ul_status = mdm.dl_status = mdm.ip_busy = mdm.pit_free = 0;
        mdm.ul_mask = mdm.dl_mask = 0xffffffff;
    }
    mdm_dp_line();
}

/* ---- exception (K: ccci_fsm_ee.c, mdee_dumper_v3.h) ---- */

static void mdm_assert(const char *file, uint32_t line, uint32_t a, uint32_t b,
                       uint32_t c)
{
    uint8_t *record = mdm.ee_record;

    if (mdm.state == MDM_EE || mdm.state == MDM_DEAD) {
        return;
    }
    /* struct ex_overview_t with one offending core and struct ex_assert_v3 */
    memset(record, 0, sizeof(mdm.ee_record));
    stl_le_p(record, 0xab000000);
    stl_le_p(record + 4, 1);
    strcpy((char *)record + 8, "MCU_core0");
    record[8 + 11] = 1;
    stw_le_p(record + 104, 0x50);               /* ASSERT_FAIL_EXCEPTION */
    g_strlcpy((char *)record + 112, file, 256);
    stl_le_p(record + 368, line);
    stl_le_p(record + 372, a);
    stl_le_p(record + 376, b);
    stl_le_p(record + 380, c);
    stl_le_p(record + 388, 7);
    snprintf(mdm.assert_at, sizeof(mdm.assert_at), "%s:%u", file, line);
    /* the AP left the place of the record in the SRAM: "nbtr", address,
     * size (K: ccci_hif_ccif.c md_ccif_sram_reset) */
    if (ldl_le_p(mdm.sram + 500) == 0x7274626e && mdm.rows) {
        mdm_wr(ldl_le_p(mdm.sram + 504), record,
               MIN(ldl_le_p(mdm.sram + 508), sizeof(mdm.ee_record)));
    }
    mdm.state = MDM_EE;
    mdm.ee_step = 0;
    mdm.pending = 0;
    g_queue_clear_full(&mdm.backlog, g_free);
    g_queue_clear_full(&mdm.downlink, g_free);
    mdm_ring_bell(MDM_CH_EX);
    mdm_kick(MDM_TICK);
}

/* EXCEPTION_INIT, the AP's ACK, INIT_DONE and CLEARQ_DONE, the AP's
 * CLEARQ_ACK, the exception rings, ALLQ_RESET, then MD_EX, MD_EX_REC_OK with
 * the record and MD_EX_PASS on the control channel. */
static void mdm_exception(void)
{
    switch (mdm.ee_step) {
    case 0:
        if (mdm.rch[1] & (1u << MDM_CH_EX)) {
            mdm_ccif_write(1, 0x14, 1u << MDM_CH_EX, 4);
            mdm_ring_bell(MDM_CH_EX_DONE);
            mdm_ring_bell(MDM_CH_EX_CLEARQ);
            mdm.ee_step = 1;
        }
        break;
    case 1:
        if (mdm.rch[1] & (1u << MDM_CH_EX_DONE)) {
            mdm_ccif_write(1, 0x14, 1u << MDM_CH_EX_DONE, 4);
            mdm.exception_rings = true;
            memset(mdm.sequence_out, 0, sizeof(mdm.sequence_out));
            mdm_ring_bell(MDM_CH_EX_RESET);
            mdm_send(MDM_Q_CONTROL, MDM_CONTROL_RX, 0xffffffff, 4, 0x45584350,
                     NULL, 0);
            mdm.ee_step = 2;
            mdm_kick(50 * SCALE_MS);
        }
        break;
    case 2:
        mdm_send(MDM_Q_CONTROL, MDM_CONTROL_RX, 0xffffffff, 6, 0x45524543,
                 mdm.ee_record, sizeof(mdm.ee_record));
        mdm.ee_step = 3;
        mdm_kick(50 * SCALE_MS);
        break;
    case 3:
        mdm_send(MDM_Q_CONTROL, MDM_CONTROL_RX, 0xffffffff, 8, 0, NULL, 0);
        mdm.ee_step = 4;
        break;
    }
}

/* ---- the firmware's receive side ---- */

static void mdm_receive(const uint8_t *message, uint32_t bytes)
{
    uint32_t channel = lduw_le_p(message + 8), word = lduw_le_p(message + 10);
    const uint8_t *body = message + 16;
    bool more;

    if (channel < ARRAY_SIZE(mdm.sequence_in) && (word & 0x8000)) {
        uint16_t last = mdm.sequence_in[channel];

        mdm.gaps += last && ((word - last) & 0x7fff) != 1;
        mdm.sequence_in[channel] = word & 0x7fff;
    }
    switch (channel) {
    case MDM_CONTROL_TX:
        mdm.ex_ack += mdm.state == MDM_EE && ldl_le_p(message + 4) == 4;
        break;
    case MDM_SYSTEM_TX:
        /* the answer to MD_GET_BATTERY_INFO carries millivolts */
        if (ldl_le_p(message + 4) == 0x105) {
            mdm.battery = ldl_le_p(message + 12);
        }
        break;
    case MDM_AT_TX:
        if (mdm.state == MDM_READY) {
            mdm_at_input(body, bytes - 16);
        }
        break;
    case MDM_RPC_TX:
        if (bytes < 24 || ldl_le_p(body) != mdm.pending) {
            mdm.stray++;
            break;
        }
        mdm.pending = 0;
        if (mdm_rpc_reply(body + 4, bytes - 20) && mdm.state == MDM_INIT) {
            mdm.step++;
        }
        break;
    case MDM_FS_TX:
        /* packets of 3456 bytes after the operation word; data[0] bit 31
         * says that another one follows */
        if (bytes < 20 || ldl_le_p(body) != mdm.pending ||
            ldl_le_p(message + 12) != mdm.slot ||
            bytes - 20 > sizeof(mdm.reply) - mdm.reply_bytes) {
            mdm.stray++;
            break;
        }
        more = ldl_le_p(message) & 0x80000000;
        memcpy(mdm.reply + mdm.reply_bytes, body + 4, bytes - 20);
        mdm.reply_bytes += bytes - 20;
        if (more || mdm.reply_bytes < 4) {
            break;
        }
        if (mdm_fs_reply(mdm.reply, mdm.reply_bytes)) {
            mdm.pending = 0;
            mdm.step += mdm.state == MDM_INIT;
        }
        break;
    default:
        mdm.stray++;
        break;
    }
}

/* Runtime data of the AP (K: struct ccci_runtime_feature, one per feature
 * number). A record that leaves the area or is out of order is ASSERT
 * ccci_apis.c:2374 or :2375; the model reports the first for both. */
static bool mdm_runtime(uint32_t area, uint32_t size)
{
    uint32_t at = 0;

    memset(mdm.record_bytes, 0, sizeof(mdm.record_bytes));
    for (unsigned id = 0; id < 64; id++) {
        uint8_t head[8] = { 0 };
        uint32_t bytes;

        if (at + 8 > size || !mdm_rd(area + at, head, 8) || head[0] != id ||
            (bytes = ldl_le_p(head + 4)) > size - at - 8) {
            mdm_assert("service/hif/ccci/src/ccci_apis.c", 2374, id, at, size);
            return false;
        }
        if ((head[1] & 0xf) == 2) {             /* CCCI_FEATURE_MUST_SUPPORT */
            for (unsigned i = 0; i < 4 && i * 4 + 4 <= bytes; i++) {
                mdm.record[id][i] = mdm_ld(area + at + 8 + i * 4);
            }
            mdm.record_bytes[id] = bytes;
        }
        at += 8 + bytes;
    }
    return true;
}

/* The queue sizes are constants of both sides (K: ccci_hif_ccif.c
 * rx/tx_queue_buffer_size and the _exp tables): the firmware finds a queue
 * only where its own sizes put it. */
static bool mdm_rings_attach(unsigned set, unsigned feature)
{
    static const uint16_t kib[2][2][16] = {
        { { 80, 80, 40, 80, 20, 20, 64, 0, 8 },
          { 128, 40, 8, 40, 20, 20, 64, 0, 8 } },
        { { 12, 32, 8, 0, 0, 0, 8 }, { 12, 32, 8, 0, 0, 0, 8 } },
    };
    uint32_t at = mdm.record[feature][0], end = at + mdm.record[feature][1];

    for (unsigned queue = 0; queue < 16; queue++) {
        MdmRing *ring = &mdm.ring[set][queue];
        uint32_t rx = kib[set][0][queue] * KiB, tx = kib[set][1][queue] * KiB;

        *ring = (MdmRing) { at, rx, tx };
        if (mdm.record_bytes[feature] < 8 || at + 40 + rx + tx > end ||
            mdm_ld(at) != 0xee0000ee || mdm_ld(at + 4) != 0xee0000ee ||
            mdm_ld(at + 16) != rx || mdm_ld(at + 28) != tx ||
            mdm_ld(at + 32 + rx + tx) != 0xff0000ff ||
            mdm_ld(at + 36 + rx + tx) != 0xff0000ff) {
            return false;
        }
        at += 40 + rx + tx;
    }
    return true;
}

/* The AP's answer to handshake 1: header at CHDATA + 0xf0, struct
 * ap_query_md_feature_v2_1 behind it (M 0xebdd4, 0xdf0f8). */
static void mdm_answer(void)
{
    const uint8_t *head = mdm.sram + 0xf0, *answer = mdm.sram + 0x100;
    uint32_t bytes = ldl_le_p(head + 4);

    mdm_ccif_write(1, 0x14, 1u << MDM_CH_SRAM, 4);
    if (bytes != 16 + 156) {
        mdm_assert("service/hif/ccci/src/ccci_hs.c", 651, bytes, 0, 0);
        return;
    }
    if (ldl_le_p(answer) != 0x43434349 || ldl_le_p(answer + 152) != 0x43434349 ||
        ldl_le_p(answer + 68) != 2) {
        mdm.state = MDM_DEAD;       /* what the image does here was not read */
        return;
    }
    for (unsigned i = 0; i < 64; i++) {
        mdm.queries += (answer[4 + i] & 0xf) != 0;
    }
    if (!mdm_runtime(ldl_le_p(answer + 72), ldl_le_p(answer + 76))) {
        return;
    }
    mdm.rings = true;
    if (mdm.record_bytes[0] < 16 || !mdm_rings_attach(0, 2) ||
        !mdm_rings_attach(1, 28)) {
        mdm.rings = false;
        mdm.state = MDM_DEAD;
        return;
    }
    mdm.sequence = mdm.record[10][0] & 1;       /* MISC_INFO_CCCI */
    mdm_trace(0x208);
    mdm.state = MDM_INIT;
    mdm.step = 0;
}

static void mdm_handshake1(void)
{
    uint8_t *hs1 = mdm.sram;

    /* 240 bytes as the stock image writes them (M 0xebd84): ccci_header and
     * struct md_query_ap_feature with feature 0 "must" and 1..49 "optional" */
    memset(hs1, 0, 240);
    stl_le_p(hs1, 0xffffffff);
    stl_le_p(hs1 + 12, 0x5555ffff);
    stl_le_p(hs1 + 16, 0x49434343);
    hs1[20] = 2;
    memset(hs1 + 21, 3, 49);
    stl_le_p(hs1 + 84, 0x49434343);
    mdm_trace(0x200);
    mdm.hs1++;
    mdm.state = MDM_HS1;
    /* M 0xebcf0: the answer is polled for 20 s, then ASSERT
     * ccismcore_ccci.c:1933 */
    mdm.limit = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 20 * NANOSECONDS_PER_SECOND;
    mdm_ring_bell(MDM_CH_SRAM);
    mdm_kick(20 * NANOSECONDS_PER_SECOND);
}

static void mdm_stop(void)
{
    timer_del(mdm.timer);
    g_queue_clear_full(&mdm.backlog, g_free);
    g_queue_clear_full(&mdm.downlink, g_free);
    mdm.rings = mdm.exception_rings = mdm.sequence = false;
    mdm.pending = mdm.at_bytes = mdm.events = 0;
    mdm.radio = mdm.registered = mdm.attached = mdm.context = false;
    memset(mdm.sequence_out, 0, sizeof(mdm.sequence_out));
    memset(mdm.sequence_in, 0, sizeof(mdm.sequence_in));
}

/* MD1 follows MD1_PWR_CON as mtk-scpsys drives it: RST_B bit 0, PWR_ON bit 2
 * with its acknowledge in PWR_STATUS bit 0, PWR_ON_2ND bit 3 in the second
 * status. Out of reset the boot ROM runs and waits for the boot vector. */
static void mdm_power(void)
{
    T70Test *s = mdm.s;
    uint32_t con = t70_reg(s, MDM_SPM + 0x300);
    bool on = (con & 5) == 5;

    t70_put(s, MDM_SPM + 0x16c,
            (t70_reg(s, MDM_SPM + 0x16c) & ~1u) | ((con >> 2) & 1));
    t70_put(s, MDM_SPM + 0x170,
            (t70_reg(s, MDM_SPM + 0x170) & ~1u) | ((con >> 3) & 1));
    if (!on && mdm.state != MDM_OFF) {
        mdm_stop();
        mdm.state = MDM_OFF;
        mdm.slave = 0;
    } else if (on && mdm.state == MDM_OFF) {
        memset(&mdm.hs1, 0, sizeof(mdm) - offsetof(typeof(mdm), hs1));
        mdm.state = MDM_HELD;
    }
}

/* Boot vector enable (K: md_cd_let_md_go writes 1 to 0x20000024 for
 * generation 6295; B 0x4820aff4 does the same for MD_KERNEL_BOOT_UP). */
static void mdm_release(void)
{
    mdm_power();
    if (mdm.state != MDM_HELD) {
        return;
    }
    mdm.slave = 1;
    mdm_handoff();
    /* without an image from LK, or with the fault "no-hs1", nothing follows */
    mdm.state = mdm.image && mdm.rows && mdm.fault != MDM_FAULT_NO_HS1
                ? MDM_BOOT : MDM_DEAD;
    mdm_kick(100 * SCALE_MS);
}

static void mdm_run(void *opaque)
{
    uint8_t message[MDM_MESSAGE];
    uint32_t bits;
    int bytes;

    mdm_power();
    switch (mdm.state) {
    case MDM_BOOT:
        mdm_handshake1();
        return;
    case MDM_HS1:
        if (mdm.rch[1] & (1u << MDM_CH_SRAM)) {
            mdm_answer();
        } else if (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= mdm.limit) {
            mdm_assert("driver/ccismcore/src/ccismcore_ccci.c", 1933, 0, 0, 0);
        }
        break;
    case MDM_EE:
        mdm_exception();
        break;
    case MDM_INIT:
    case MDM_READY:
        break;
    default:
        return;
    }
    /* the AP forces an assert with AP_MD_SEQ_ERROR after it wrote its reason
     * to the shared memory, or with the older FORCE_MD_ASSERT (K:
     * ccci_md_force_assert); the file name of the record is the model's */
    bits = mdm.rch[1] & ((1u << MDM_CH_SEQ_ERROR) | (1u << MDM_CH_FORCE));
    if (bits && mdm.state != MDM_EE) {
        mdm_ccif_write(1, 0x14, bits, 4);
        mdm_assert("forced by the AP", 0, bits, 0, 0);
    }
    for (unsigned queue = 0; mdm.rings && queue < 8; queue++) {
        if (!(mdm.rch[1] & (1u << queue))) {
            continue;
        }
        mdm_ccif_write(1, 0x14, 1u << queue, 4);
        while ((bytes = mdm_ring_get(queue, message)) > 0) {
            mdm_receive(message, bytes);
        }
        mdm.bad_frames += bytes < 0;
    }
    bits = mdm.bell & ~mdm.busy[1];
    mdm.bell &= ~bits;
    for (unsigned channel = 0; bits >> channel; channel++) {
        if (bits & (1u << channel)) {
            mdm_ring_bell(channel);
        }
    }
    mdm_flush();
    if (mdm.state == MDM_INIT && !mdm.pending) {
        mdm_step();
    } else if (mdm.state == MDM_READY && mdm.step == ARRAY_SIZE(mdm_steps)) {
        /* the AT port opens with "+EIND: 128" (stock gsm0710muxd waits for
         * it); the firmware asks for the battery voltage (K: port_sys.c) */
        mdm.step++;
        mdm_at_send("\r\n+EIND: 128\r\n");
        mdm_send(MDM_Q_CONTROL, MDM_SYSTEM_RX, 0xffffffff, 0x105, 0, NULL, 0);
    } else if (mdm.state == MDM_READY) {
        if (mdm.events & MDM_EVENT_NETWORK) {
            mdm_at_network();
        }
        if (mdm.events & MDM_EVENT_INTERFACE) {
            /* M 0x115755c and 0x1157704 */
            mdm_at_send(mdm.context ? "\r\n+EIF: 0, ifup, 1, 10.70.0.2, 1500\r\n"
                                    : "\r\n+EIF: 0, ifdown, 0\r\n");
        }
        if (mdm.events & MDM_EVENT_UPLINK) {
            mdm_dp_uplink();
        }
        mdm.events = 0;
    }
    if (mdm.state == MDM_HS1 && !timer_pending(mdm.timer)) {
        timer_mod(mdm.timer, mdm.limit);
    } else if (!g_queue_is_empty(&mdm.backlog)) {
        mdm_kick(10 * SCALE_MS);
    }
}

/* ---- registers, the BL31 service and the switches of a test ---- */

static uint32_t mdm_boot_status(void)
{
    /* The select register chooses the word (K: md_cd_get_md_bootup_status).
     * Word 0 in the boot ROM is the device tree's value, which the tablet's
     * firmware also read at hand-off; word 1 and the values of a running
     * modem are in no source and read 0 and the boot ROM's value here. */
    mdm_power();
    return mdm.state == MDM_OFF || mdm.select ? 0 : 0x5443000c;
}

/*
 * MTK_SIP_KERNEL_CCCI_CONTROL, B 0x482056ac: x1 selects the request, the
 * three result words come back in x1 to x3. Requests the BL31 does not have
 * (CCIF_CLK_REQUEST 14 and _RELEASE 15 among them) return -15.
 */
static bool t70_modem_smc(T70Test *s, uint64_t *x)
{
    uint64_t request = x[1], op = x[2], value = x[3];

    x[1] = x[2] = x[3] = 0;
    switch (request) {
    case 5: /* MD_CLOCK_REQUEST, B 0x48204f6c: the order is checked */
        x[0] = -15ULL;
        if (op == 0 && value <= 1 && (!value || !mdm.clock)) {
            mdm.clock = value;
        } else if (op == 1 && mdm.clock == 3) {
            mdm.clock |= 4;
        } else if (op == 2 && mdm.clock == 1) {
            mdm.clock |= 2;
        } else if (op != 3 && op != 4) {
            break;
        }
        x[0] = 0;
        break;
    case 6: /* MD_POWER_CONFIG, B 0x4820bd5c */
        x[0] = 0;
        if (op == 0) {              /* MD_KERNEL_BOOT_UP, B 0x4820aff4 */
            mdm_release();
            x[3] = mdm.slave;
        } else if (op == 2 || op == 3) {
            /* MD_CHECK_FLAG and MD_CHECK_DONE: the boot ROM result words */
            mdm_power();
            x[1] = x[2] = x[3] = mdm.state != MDM_OFF;
            x[0] = op == 2 ? x[1] : !x[1];
        } else if (op == 4) {       /* MD_BOOT_STATUS, B 0x482081f0 */
            mdm.select = 0;
            x[1] = mdm_boot_status();
            mdm.select = 1;
            x[2] = mdm_boot_status();
        } else if (op != 8) {
            x[0] = 0xfffffff2;      /* -14 as a 32-bit value */
        }
        break;
    case 7:  /* MD_FLIGHT_MODE_SET: a notifier chain of the SPM code */
    case 9:  /* MD_DEBUG_DUMP: registers for the log */
    case 13: /* SCP_CLK_SET_DONE */
        x[0] = 0;
        break;
    default:
        x[0] = -15ULL;
        break;
    }
    return true;
}

/* INFRACFG_AO and TOPCKGEN set and clear registers the modem start uses; the
 * state is kept in the status register, which other models share. */
static const struct {
    hwaddr set, clear, status;
} mdm_gates[] = {
    { MDM_INFRA + 0x088, MDM_INFRA + 0x08c, MDM_INFRA + 0x094 },
    { MDM_INFRA + 0x0c0, MDM_INFRA + 0x0c4, MDM_INFRA + 0x0c8 },
    { MDM_INFRA + 0x2a0, MDM_INFRA + 0x2a4, MDM_INFRA + 0x228 },
    { MDM_INFRA + 0xb84, MDM_INFRA + 0xb88, MDM_INFRA + 0xb90 },
    { MDM_INFRA + 0x140, MDM_INFRA + 0x144, MDM_INFRA + 0x140 },
    { MDM_INFRA + 0x150, MDM_INFRA + 0x154, MDM_INFRA + 0x150 },
    { 0xe4, 0xe8, 0xe0 },
};

static bool t70_modem_read(T70Test *s, hwaddr off, unsigned size,
                           uint64_t *value)
{
    if (off >= MDM_CCIF && off < MDM_CCIF + 0x2000) {
        *value = mdm_ccif_read((off - MDM_CCIF) >> 12, off & 0xfff, size);
    } else if ((off & ~0xfffull) == MDM_DP_AO ||
               (off >= MDM_DP_MISC && off < MDM_DP_MISC + 0x3000)) {
        *value = mdm_dp_read(off & ~3ull) >> 8 * (off & 3);
    } else if (off >= MDM_BROM && off < MDM_BROM + 16) {
        /* all four words read 1 after the boot ROM's check of the image */
        mdm_power();
        *value = !(off & 3) && mdm.state != MDM_OFF;
    } else if (off == MDM_STATUS) {
        *value = mdm_boot_status();
    } else if (off == MDM_SELECT) {
        *value = mdm.select;
    } else if (off == 0x24d014 || off == 0x25d014 ||
               (off >= 0x2191f0 && off < 0x219200)) {
        /* ACK of the modem's CCIF4/5 side; EMI MPU violation: none */
        *value = 0;
    } else if (off == MDM_SPM + 0x300 || off == MDM_SPM + 0x16c ||
               off == MDM_SPM + 0x170) {
        mdm_power();
        *value = t70_reg(s, off);
    } else {
        return false;
    }
    return true;
}

static bool t70_modem_write(T70Test *s, hwaddr off, uint64_t value,
                            unsigned size)
{
    if (off >= MDM_CCIF && off < MDM_CCIF + 0x2000) {
        mdm_ccif_write((off - MDM_CCIF) >> 12, off & 0xfff, value, size);
        return true;
    }
    if (off == MDM_SELECT) {
        mdm.select = value & 1;
        return true;
    }
    if ((off >= MDM_BROM && off < MDM_BROM + 16) || off == MDM_STATUS ||
        off == 0x24d014 || off == 0x25d014 ||
        (off >= 0x2191f0 && off < 0x219200)) {
        return true;
    }
    if (size != 4) {
        return false;
    }
    if ((off & ~0xfffull) == MDM_DP_AO ||
        (off >= MDM_DP_MISC && off < MDM_DP_MISC + 0x3000)) {
        mdm_dp_write(off, value);
        return true;
    }
    if (off == MDM_SPM + 0x300) {
        t70_put(s, off, value);
        mdm_power();
        return true;
    }
    if (off == 0x008) {
        /* CLK_CFG_UPDATE1: the update bit of the DPMAIF mux clears itself */
        t70_put(s, off, value & ~(1u << 24));
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(mdm_gates); i++) {
        if (off == mdm_gates[i].set) {
            t70_put(s, mdm_gates[i].status,
                    t70_reg(s, mdm_gates[i].status) | value);
        } else if (off == mdm_gates[i].clear) {
            t70_put(s, mdm_gates[i].status,
                    t70_reg(s, mdm_gates[i].status) & ~value);
        } else {
            continue;
        }
        if (off == MDM_INFRA + 0x2a0 || off == MDM_INFRA + 0x2a4) {
            t70_put(s, MDM_INFRA + 0x220, t70_reg(s, MDM_INFRA + 0x228));
        } else if (off == MDM_INFRA + 0x150 && (value & (1u << 8))) {
            mdm_ccif_reset();
        }
        if ((off == MDM_INFRA + 0x140 && (value & (1u << 6))) ||
            (off == MDM_INFRA + 0x150 && (value & (1u << 2)))) {
            mdm_dp_reset(off == MDM_INFRA + 0x140);
        }
        mdm_dp_pump();                      /* its clock gates are here too */
        return true;
    }
    return false;
}

static uint64_t mdm_boot_read(void *opaque, hwaddr off, unsigned size)
{
    mdm_power();
    return off == 0x24 ? mdm.slave : 0;
}

static void mdm_boot_write(void *opaque, hwaddr off, uint64_t value,
                           unsigned size)
{
    if (off == 0x24 && (value & 1)) {
        mdm_release();
    }
}

static char *mdm_get_state(Object *obj, Error **errp)
{
    static const char *const names[] = {
        "off", "held", "boot", "hs1", "init", "ready", "exception", "dead",
    };

    return g_strdup_printf(
        "state=%s step=%u/%u hs1=%u hs2=%u rpc=%u fs=%u at=%u unknown-at=%u "
        "stray=%u gaps=%u bad-frames=%u bus-errors=%u rpc-refused=%u "
        "fs-mismatch=%u fs-short=%u fs-status=%d queries=%u battery=%u "
        "ee-step=%u ex-ack=%u rows=%u image=%u ul=%u ul-errors=%u ul-lost=%u "
        "dl=%u dl-held=%u dp-refused=%u dp-unclocked=%u assert=[%s] "
        "last-at=[%s]",
        names[mdm.state], mdm.step, (unsigned)ARRAY_SIZE(mdm_steps), mdm.hs1,
        mdm.hs2, mdm.rpc, mdm.fs, mdm.lines, mdm.unknown_at, mdm.stray,
        mdm.gaps, mdm.bad_frames, mdm.bus_errors, mdm.rpc_refused,
        mdm.fs_mismatch, mdm.fs_short, mdm.fs_status, mdm.queries, mdm.battery,
        mdm.ee_step, mdm.ex_ack, mdm.rows, mdm.image, mdm.ul_packets,
        mdm.ul_errors, mdm.ul_lost, mdm.dl_packets,
        g_queue_get_length(&mdm.downlink), mdm.dp_refused, mdm.dp_unclocked,
        mdm.assert_at, mdm.last_at);
}

/* Faults of a test: none, no-hs1 and no-hs2 for the next start; assert, wdt,
 * flood (downlink datagrams) and the malformed file requests fs-zero,
 * fs-argc, fs-long, fs-slot and fs-length at once. */
static void mdm_set_fault(Object *obj, const char *value, Error **errp)
{
    GByteArray *request = mdm_request(0x1001);
    uint8_t filler[0x40c8] = { 0 };
    bool up = mdm.state == MDM_READY && !mdm.pending;

    if (!strcmp(value, "none") || !strcmp(value, "no-hs1") ||
        !strcmp(value, "no-hs2")) {
        mdm.fault = value[3] == 'h' ? value[5] - '0' : 0;
    } else if (!strcmp(value, "assert")) {
        mdm_assert("injected by the test", 1, 0, 0, 0);
    } else if (!strcmp(value, "wdt")) {
        /* K: md_cd_wdt_isr, edge interrupt; the modem is gone until the AP
         * powers it again */
        mdm_power();
        if (mdm.state > MDM_HELD) {
            mdm_stop();
            mdm.state = MDM_DEAD;
            qemu_irq_pulse(mdm.wdt);
        }
    } else if (!up) {
        error_setg(errp, "modem-fault %s needs a ready modem", value);
    } else if (!strcmp(value, "flood") && mdm.context) {
        mdm_net_flood();
        mdm_dp_pump();
    } else if (!strcmp(value, "fs-zero")) {
        mdm_arg(request, filler, 0);
        mdm_arg_word(request, 0x100);
        mdm_fs(g_byte_array_ref(request));
    } else if (!strcmp(value, "fs-argc")) {
        for (unsigned i = 0; i < 7; i++) {
            mdm_arg_word(request, 0);
        }
        mdm_fs(g_byte_array_ref(request));
    } else if (!strcmp(value, "fs-long")) {
        mdm_arg(request, filler, sizeof(filler));
        mdm_fs(g_byte_array_ref(request));
    } else if (!strcmp(value, "fs-slot") || !strcmp(value, "fs-length")) {
        mdm_arg_path(request, "Z:\\NVRAM");
        mdm_arg_word(request, 0x100);
        mdm_fs_send(g_byte_array_ref(request), value[3] == 's' ? 5 : 0,
                    value[3] == 's' ? 0 : 0x4000);
    } else {
        error_setg(errp, "unknown modem-fault %s", value);
    }
    g_byte_array_unref(request);
    mdm_kick(MDM_TICK);
}

/* "request op value" runs the BL31 service for a test without a CPU. */
static void mdm_set_smc(Object *obj, const char *value, Error **errp)
{
    unsigned long long x[3] = { 0 };

    if (sscanf(value, "%lli %lli %lli", &x[0], &x[1], &x[2]) < 1) {
        error_setg(errp, "modem-smc takes: request [op [value]]");
        return;
    }
    mdm.smc[0] = 0xc2000505;
    mdm.smc[1] = x[0];
    mdm.smc[2] = x[1];
    mdm.smc[3] = x[2];
    t70_modem_smc(mdm.s, mdm.smc);
}

static char *mdm_get_smc(Object *obj, Error **errp)
{
    return g_strdup_printf("%#" PRIx64 " %#" PRIx64 " %#" PRIx64 " %#" PRIx64,
                           mdm.smc[0], mdm.smc[1], mdm.smc[2], mdm.smc[3]);
}

static void t70_modem_reset(T70Test *s)
{
    mdm_stop();
    memset(&mdm.rows, 0, sizeof(mdm) - offsetof(typeof(mdm), rows));
    mdm.mask[0] = 0x0000ffff;
    mdm.mask[1] = 0x7f7f0000;
    mdm_ccif_lines();
    mdm_dp_reset(true);
    mdm_dp_reset(false);
    /* LK loads the image, powers MD1 for the boot ROM's check and leaves it
     * so with the boot vector off (K: md_cd_start_platform reads the result
     * and switches it off before the first real start). */
    t70_put(s, MDM_SPM + 0x300, 5);
    mdm_power();
    mdm_handoff();
}

static void t70_modem_init(T70Test *s, MachineState *machine, DeviceState *gic)
{
    static const MemoryRegionOps boot = {
        .read = mdm_boot_read,
        .write = mdm_boot_write,
        .endianness = DEVICE_LITTLE_ENDIAN,
        .valid.min_access_size = 4,
        .valid.max_access_size = 4,
    };
    Object *owner = OBJECT(machine);

    mdm.s = s;
    /* DT ccifdriver@10209000: SPI 226 and 227; mddriver: MD WDT SPI 110 */
    mdm.irq[0] = qdev_get_gpio_in(gic, 258 - 32);
    mdm.irq[1] = qdev_get_gpio_in(gic, 259 - 32);
    mdm.wdt = qdev_get_gpio_in(gic, 142 - 32);
    mdm.data_irq = qdev_get_gpio_in(gic, 273 - 32);
    mdm.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, mdm_run, NULL);
    g_queue_init(&mdm.backlog);
    g_queue_init(&mdm.downlink);
    /* the page of the modem's boot vector enable, 0x20000024 */
    memory_region_init_io(&mdm.boot, owner, &boot, NULL, "t70.modem-boot",
                          0x1000);
    memory_region_add_subregion(get_system_memory(), 0x20000000, &mdm.boot);
    object_property_add_str(owner, "modem-state", mdm_get_state, NULL);
    object_property_add_str(owner, "modem-fault", NULL, mdm_set_fault);
    object_property_add_str(owner, "modem-smc", mdm_get_smc, mdm_set_smc);
}
