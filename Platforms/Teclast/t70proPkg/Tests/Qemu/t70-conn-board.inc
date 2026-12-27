/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * MT6789 CONNSYS as the application processor sees it: the power island with
 * its bus protection, the CONN register window, the MCU that starts from the
 * ROM patches in the EMI window, BTIF with its two APDMA channels, and the
 * firmware end of STP, WMT and Bluetooth HCI. There is no radio: inquiry and
 * LE scan find two invented devices each, nothing can be connected. FM and
 * GPS can be switched on and off but carry no data.
 *
 * Sources: the stock kernel modules of the tablet (connectivity/common
 * wmt_core.c, wmt_ic_soc.c, wmt_func.c, stp_core.c, platform/mt6789.c; btif
 * btif_plat.c, btif_dma_plat.c, plat_inc/btif_dma_priv.h; mtk-scpsys), the
 * stock device tree (consys@18002000, btif@1100c000), the shipped patches
 * soc2_2_ram_{mcu,bt,wifi}_1d_1_hdr.bin, and Bluetooth Core 5.2 Vol 4 Part E
 * for HCI. Version numbers, feature masks and the command list of the
 * Bluetooth controller are not dumped from the chip: the model reports what
 * it implements. The firmware's own retransmission is assumed to mirror the
 * host's (stp_core.h:120-127), its real timing is not known.
 */
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/guest-random.h"
#include "qapi/visitor.h"

#define CONN_BASE 0x18000000
#define CONN_SIZE 0x00100000
#define CONN_BTIF 0x0100c000
#define CONN_APDMA_TX 0x00217b00
#define CONN_APDMA_RX 0x00217b80
#define CONN_SPM 0x6000
#define CONN_INFRA 0x1000
#define CONN_RGU_RESET 0x7018
#define CONN_ADIE 0x6631          /* MT6631, the part on the T70 Pro */
#define CONN_ROM_US 3000          /* reset release to the idle loop */
#define CONN_READY 0xc1140        /* TOP_MISC_ON SW_SYNC0 */

enum { CONN_IRQ_SCO, CONN_IRQ_WLAN, CONN_IRQ_BGF, CONN_IRQ_BTIF,
       CONN_IRQ_TX, CONN_IRQ_RX };

/*
 * Faults for tests: machine properties "conn-fault" and "wifi-fault" (QMP or
 * HMP qom-set /machine). Bits 7:0 kind, bits 15:8 how often (0 = until
 * cleared), bits 31:16 delay in ms of a late answer (0 = 3000).
 * "conn-errors" counts and "conn-report" lists what the chip would not take
 * from a driver; "conn-lines" shows the six interrupt lines in the order of
 * the enum above, which no GIC register does for a level line.
 */
enum {
    T70_FAULT_SILENT = 1,   /* the firmware takes a command and says nothing */
    T70_FAULT_LATE = 2,     /* the answer comes after the delay */
    T70_FAULT_ASSERT = 4,   /* the firmware asserts now */
    T70_FAULT_RESET = 8,    /* the MCU restarts by itself now */
    T70_FAULT_REMOVED = 16, /* the block is gone: all ones, no interrupt */
    T70_FAULT_LOST = 32,    /* a frame from the host is lost on the way */
};

typedef struct T70ConnEvent {
    int64_t at;
    void (*fn)(void *arg);
    void *arg;
    struct T70ConnEvent *next;
} T70ConnEvent;

/* The Wi-Fi half of the chip, t70-wifi-board.inc. Offsets in the window. */
typedef struct {
    bool (*read)(hwaddr off, uint32_t *value);
    bool (*write)(hwaddr off, uint32_t value);
    void (*mcu)(bool running);
} T70ConnClient;

typedef struct {
    T70Test *board;
    MemoryRegion window;
    qemu_irq irq[6];
    uint8_t *regs;
    QEMUTimer *timer;
    T70ConnEvent *events;
    const T70ConnClient *wifi;
    uint32_t fault, errors, lines;
    GString *report;
    bool powered, released;     /* island and MCU reset as last seen */
    bool running, dead;         /* MCU left the ROM; firmware stopped */
    bool bt_rom, wifi_rom;      /* patch of the function is in EMI */
    int64_t idle_at, last_due;
    bool bgf, wlan;             /* GSIV 442 and 441 */
    GByteArray *rx;             /* BTIF receive FIFO */
    uint8_t rx_flag;
    bool tx_flag;
    /* STP as the firmware runs it */
    GByteArray *in;
    bool full, asleep;
    uint8_t seq, expect, resends, config[4];
    GPtrArray *unacked;
    /* Bluetooth controller */
    bool bt_on, inquiry, le_scan, le_all, le_connect;
    GByteArray *h4;
    uint8_t address[6], vars[520];
} T70Conn;

static T70Conn t70_conn;

static void t70_conn_update_irqs(T70Test *s);
static void t70_conn_sync(T70Test *s);
static void t70_stp_send(unsigned type, const uint8_t *data, unsigned n,
                         int64_t delay_us);

/* Something the stock hardware or firmware would not accept from a driver. */
static void G_GNUC_PRINTF(1, 2) t70_conn_refuse(const char *fmt, ...)
{
    T70Conn *c = &t70_conn;
    g_autofree char *text = NULL;
    va_list ap;

    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    c->errors++;
    qemu_log_mask(LOG_GUEST_ERROR, "t70-conn: %s\n", text);
    if (c->report->len < 16384) {
        g_string_append_printf(c->report, "%s\n", text);
    }
}

static bool t70_fault_take(uint32_t *fault, uint32_t kind)
{
    uint32_t count = (*fault >> 8) & 0xff;

    if (!(*fault & kind)) {
        return false;
    }
    if (count == 1) {
        *fault = 0;
    } else if (count) {
        *fault -= 0x100;
    }
    return true;
}

/* Delay of the next answer in microseconds; -1 = no answer at all. */
static int64_t t70_fault_delay(uint32_t *fault, int64_t normal_us)
{
    uint32_t ms = *fault >> 16;

    if (t70_fault_take(fault, T70_FAULT_SILENT)) {
        return -1;
    }
    return t70_fault_take(fault, T70_FAULT_LATE) ?
           (ms ? ms : 3000) * 1000LL : normal_us;
}

static void t70_conn_arm(void)
{
    T70Conn *c = &t70_conn;

    if (c->events) {
        timer_mod(c->timer, c->events->at);
    } else {
        timer_del(c->timer);
    }
}

static void t70_conn_after(int64_t us, void (*fn)(void *arg), void *arg)
{
    T70Conn *c = &t70_conn;
    T70ConnEvent *event = g_new(T70ConnEvent, 1), **at = &c->events;

    event->at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + us * 1000;
    event->fn = fn;
    event->arg = arg;
    while (*at && (*at)->at <= event->at) {
        at = &(*at)->next;
    }
    event->next = *at;
    *at = event;
    t70_conn_arm();
}

/* Drop what was scheduled for fn; every fn if NULL. Arguments are freed. */
static void t70_conn_cancel(void (*fn)(void *arg))
{
    T70Conn *c = &t70_conn;

    for (T70ConnEvent **at = &c->events; *at;) {
        T70ConnEvent *event = *at;

        if (fn && event->fn != fn) {
            at = &event->next;
            continue;
        }
        *at = event->next;
        g_free(event->arg);
        g_free(event);
    }
    t70_conn_arm();
}

static void t70_conn_timer(void *opaque)
{
    T70Conn *c = &t70_conn;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    t70_conn_sync(opaque);
    while (c->events && c->events->at <= now) {
        T70ConnEvent *event = c->events;

        c->events = event->next;
        event->fn(event->arg);
        g_free(event->arg);
        g_free(event);
    }
    t70_conn_arm();
    t70_conn_update_irqs(opaque);
}

static bool t70_conn_powered(T70Test *s)
{
    return (t70_reg(s, CONN_SPM + 0x304) & 0x1f) == 0x0d &&
           !(t70_reg(s, CONN_INFRA + 0x220) & 0x46000) &&
           !(t70_reg(s, CONN_INFRA + 0x250) & 0x400);
}

/* The MCU runs its firmware and has not asserted. */
static bool t70_conn_alive(void)
{
    T70Conn *c = &t70_conn;

    return c->running && !c->dead &&
           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= c->idle_at;
}

/* ---- BTIF and APDMA (btif_plat.c, btif_dma_plat.c) ---- */

static uint32_t t70_vff_length(T70Test *s, hwaddr ch)
{
    uint32_t length = t70_reg(s, ch + 0x24) & 0xffff;

    return length ? length : 0x2000;
}

static uint32_t t70_vff_valid(T70Test *s, hwaddr ch)
{
    uint32_t w = t70_reg(s, ch + 0x2c), r = t70_reg(s, ch + 0x30);
    uint32_t n = (w & 0xffff) - (r & 0xffff);

    return (w ^ r) & 0x10000 ? n + t70_vff_length(s, ch) : n;
}

/* Copy between the virtual FIFO in guest memory and bytes; advance pointer. */
static void t70_vff_move(T70Test *s, hwaddr ch, unsigned pointer,
                         uint8_t *bytes, uint32_t n, bool write)
{
    uint64_t base = ((uint64_t)t70_reg(s, ch + 0x54) << 32) |
                    t70_reg(s, ch + 0x1c);
    uint32_t length = t70_vff_length(s, ch), p = t70_reg(s, ch + pointer);
    uint32_t at = p & 0xffff, wrap = p & 0x10000;

    for (uint32_t i = 0; i < n; i++) {
        address_space_rw(&address_space_memory, base + at,
                         MEMTXATTRS_UNSPECIFIED, bytes + i, 1, write);
        if (++at >= length) {
            at = 0;
            wrap ^= 0x10000;
        }
    }
    t70_put(s, ch + pointer, wrap | at);
}

static void t70_stp_receive(const uint8_t *data, unsigned n);

/* Bytes that left BTIF towards the chip. */
static void t70_conn_chip_rx(const uint8_t *data, unsigned n)
{
    if (t70_conn_alive()) {
        t70_stp_receive(data, n);
    } else if (!t70_conn.dead) {
        t70_conn_refuse("%u BTIF bytes sent while the MCU does not run", n);
    }
}

static void t70_btif_pump(T70Test *s)
{
    T70Conn *c = &t70_conn;
    uint32_t dma = t70_reg(s, CONN_BTIF + 0x4c);

    /* TX moves whole bursts of eight; FLUSH also moves a shorter tail. */
    if ((t70_reg(s, CONN_APDMA_TX + 8) & 1) && (dma & 2)) {
        uint32_t valid = t70_vff_valid(s, CONN_APDMA_TX);
        uint32_t n = t70_reg(s, CONN_APDMA_TX + 0x14) & 1 ? valid : valid & ~7U;

        if (valid > t70_vff_length(s, CONN_APDMA_TX)) {
            t70_conn_refuse("APDMA TX pointers %#x/%#x outside the FIFO",
                            t70_reg(s, CONN_APDMA_TX + 0x2c),
                            t70_reg(s, CONN_APDMA_TX + 0x30));
        } else if (n) {
            g_autofree uint8_t *bytes = g_malloc(n);

            t70_vff_move(s, CONN_APDMA_TX, 0x30, bytes, n, false);
            t70_conn_chip_rx(bytes, n);
        }
        if (n == valid) {
            t70_put(s, CONN_APDMA_TX + 0x14, 0);
        }
    }
    if (c->rx->len && (t70_reg(s, CONN_APDMA_RX + 8) & 1) && (dma & 1)) {
        uint32_t room = t70_vff_length(s, CONN_APDMA_RX) -
                        t70_vff_valid(s, CONN_APDMA_RX);
        uint32_t n = MIN(room, c->rx->len);

        if (n) {
            t70_vff_move(s, CONN_APDMA_RX, 0x2c, c->rx->data, n, true);
            g_byte_array_remove_range(c->rx, 0, n);
            c->rx_flag = 3; /* threshold and receive timeout */
        }
    }
}

static bool t70_btif_tx_room(T70Test *s)
{
    uint32_t threshold = t70_reg(s, CONN_APDMA_TX + 0x28) & 0xffff;

    return (t70_reg(s, CONN_APDMA_TX + 8) & 1) && threshold &&
           t70_vff_length(s, CONN_APDMA_TX) -
           t70_vff_valid(s, CONN_APDMA_TX) >= threshold;
}

static bool t70_btif_clocked(T70Test *s)
{
    return !(t70_reg(s, CONN_INFRA + 0x90) & (1U << 31));
}

static void t70_conn_update_irqs(T70Test *s)
{
    T70Conn *c = &t70_conn;
    bool gone = c->fault & T70_FAULT_REMOVED;
    bool on = t70_conn_powered(s) && !gone, bt = t70_btif_clocked(s) && !gone;
    uint32_t ier = t70_reg(s, CONN_BTIF + 4);
    uint32_t threshold = t70_reg(s, CONN_APDMA_RX + 0x28) & 0xffff;

    if (threshold && t70_vff_valid(s, CONN_APDMA_RX) >= threshold) {
        c->rx_flag |= 1;
    }
    /* INT_EN and the threshold raise the TX flag, and the channel clears INT_EN
     * with it ("HW auto set to 0 when left size >= threshold", Linux
     * mtk-uart-apdma.c). The flag alone then holds the line. */
    if ((t70_reg(s, CONN_APDMA_TX + 4) & 1) && t70_btif_tx_room(s)) {
        c->tx_flag = true;
        t70_put(s, CONN_APDMA_TX + 4, t70_reg(s, CONN_APDMA_TX + 4) & ~1U);
    }
    const bool level[] = {
        [CONN_IRQ_SCO] = false, /* no SCO link exists */
        [CONN_IRQ_WLAN] = on && c->wlan,
        [CONN_IRQ_BGF] = on && c->bgf,
        [CONN_IRQ_BTIF] = bt && ((c->rx->len && (ier & 1)) || (ier & 2)),
        [CONN_IRQ_TX] = bt && c->tx_flag,
        [CONN_IRQ_RX] = bt && (c->rx_flag & t70_reg(s, CONN_APDMA_RX + 4) & 3),
    };

    c->lines = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(level); i++) {
        qemu_set_irq(c->irq[i], level[i]);
        c->lines |= level[i] << i;
    }
}

typedef struct {
    unsigned n;
    uint8_t data[];
} T70ConnBytes;

static void t70_conn_deliver(void *arg)
{
    T70Conn *c = &t70_conn;
    T70ConnBytes *bytes = arg;

    g_byte_array_append(c->rx, bytes->data, bytes->n);
    t70_btif_pump(c->board);
}

/* Queue bytes of the chip for BTIF; the stream keeps its order. */
static void t70_conn_chip_tx(const uint8_t *data, unsigned n, int64_t delay_us)
{
    T70Conn *c = &t70_conn;
    T70ConnBytes *bytes = g_malloc(sizeof(*bytes) + n);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t due = MAX(now + delay_us * 1000, c->last_due);

    bytes->n = n;
    memcpy(bytes->data, data, n);
    c->last_due = due;
    t70_conn_after((due - now) / 1000, t70_conn_deliver, bytes);
}

/* ---- Bluetooth controller behind STP task 0 ---- */

/* Invented neighbours; addresses from the documentation range of RFC 7042. */
static const struct {
    uint8_t address[6], class[3];
    const char *name;
} t70_bt_classic[] = {
    { { 0x11, 0x53, 0x00, 0x5e, 0x00, 0x00 }, { 0x04, 0x04, 0x24 },
      "T70 test headset" },
    { { 0x12, 0x53, 0x00, 0x5e, 0x00, 0x00 }, { 0x0c, 0x02, 0x5a },
      "T70 test phone" },
};
static const struct {
    uint8_t type, address_type, address[6];
    const char *name;
    int8_t rssi;
} t70_bt_le[] = {
    { 0, 0, { 0x21, 0x53, 0x00, 0x5e, 0x00, 0x00 }, "T70 test LE 1", -50 },
    { 3, 1, { 0x22, 0x53, 0x00, 0x5e, 0x00, 0xc0 }, "T70 test LE 2", -70 },
};

/*
 * Commands the controller knows: opcode, octet and bit in Supported Commands
 * (Core 5.2 Vol 4 Part E 6.27), bytes returned after the status, and where a
 * written value is kept (offset in vars, 0 = not kept) and how long it is.
 */
typedef struct {
    uint16_t opcode;
    uint8_t octet, bit, returns;
    uint16_t var;
    uint8_t length;
} T70BtCommand;

enum { BT_NAME = 1, BT_SCAN = 249, BT_CLASS = 250, BT_VOICE = 253,
       BT_INQUIRY_MODE = 255, BT_PAGE_TIMEOUT = 256, BT_ACCEPT = 258,
       BT_PAGE_SCAN = 260, BT_INQUIRY_SCAN = 264, BT_SSP = 268,
       BT_LE_HOST = 269, BT_SC = 271, BT_POLICY = 272, BT_AUTH = 274,
       BT_SCAN_TYPE = 275, BT_PAGE_TYPE = 276, BT_EIR = 277 };

static const T70BtCommand t70_bt_commands[] = {
    { 0x0401, 0, 0 }, { 0x0402, 0, 1 }, { 0x0405, 0, 4 }, { 0x0408, 0, 7, 6 },
    { 0x0419, 2, 3 }, { 0x041a, 2, 4, 6 },
    { 0x080e, 5, 3, 2, BT_POLICY, 2 }, { 0x080f, 5, 4, 0, BT_POLICY, 2 },
    { 0x0c01, 5, 6 }, { 0x0c03, 5, 7 }, { 0x0c05, 6, 0 },
    { 0x0c0d, 6, 5, 4 }, { 0x0c12, 6, 7, 2 },
    { 0x0c13, 7, 0, 0, BT_NAME, 248 }, { 0x0c14, 7, 1, 248, BT_NAME, 248 },
    { 0x0c15, 7, 2, 2, BT_ACCEPT, 2 }, { 0x0c16, 7, 3, 0, BT_ACCEPT, 2 },
    { 0x0c17, 7, 4, 2, BT_PAGE_TIMEOUT, 2 },
    { 0x0c18, 7, 5, 0, BT_PAGE_TIMEOUT, 2 },
    { 0x0c19, 7, 6, 1, BT_SCAN, 1 }, { 0x0c1a, 7, 7, 0, BT_SCAN, 1 },
    { 0x0c1b, 8, 0, 4, BT_PAGE_SCAN, 4 }, { 0x0c1c, 8, 1, 0, BT_PAGE_SCAN, 4 },
    { 0x0c1d, 8, 2, 4, BT_INQUIRY_SCAN, 4 },
    { 0x0c1e, 8, 3, 0, BT_INQUIRY_SCAN, 4 },
    { 0x0c1f, 8, 4, 1, BT_AUTH, 1 }, { 0x0c20, 8, 5, 0, BT_AUTH, 1 },
    { 0x0c23, 9, 0, 3, BT_CLASS, 3 }, { 0x0c24, 9, 1, 0, BT_CLASS, 3 },
    { 0x0c25, 9, 2, 2, BT_VOICE, 2 }, { 0x0c26, 9, 3, 0, BT_VOICE, 2 },
    { 0x0c33, 10, 6 }, { 0x0c38, 11, 2, 1 }, { 0x0c39, 11, 3, 4 },
    { 0x0c3a, 11, 4 },
    { 0x0c42, 12, 4, 1, BT_SCAN_TYPE, 1 },
    { 0x0c43, 12, 5, 0, BT_SCAN_TYPE, 1 },
    { 0x0c44, 12, 6, 1, BT_INQUIRY_MODE, 1 },
    { 0x0c45, 12, 7, 0, BT_INQUIRY_MODE, 1 },
    { 0x0c46, 13, 0, 1, BT_PAGE_TYPE, 1 },
    { 0x0c47, 13, 1, 0, BT_PAGE_TYPE, 1 },
    { 0x0c51, 17, 0, 241, BT_EIR, 241 }, { 0x0c52, 17, 1, 0, BT_EIR, 241 },
    { 0x0c55, 17, 5, 1, BT_SSP, 1 }, { 0x0c56, 17, 6, 0, BT_SSP, 1 },
    { 0x0c58, 18, 0, 1 }, { 0x0c63, 22, 2 },
    { 0x0c6c, 24, 5, 2, BT_LE_HOST, 2 }, { 0x0c6d, 24, 6, 0, BT_LE_HOST, 2 },
    { 0x0c79, 32, 2, 1, BT_SC, 1 }, { 0x0c7a, 32, 3, 0, BT_SC, 1 },
    { 0x1001, 14, 3, 8 }, { 0x1002, 14, 4, 64 }, { 0x1003, 14, 5, 8 },
    { 0x1004, 14, 6, 10 }, { 0x1005, 14, 7, 7 }, { 0x1009, 15, 1, 6 },
    { 0x2001, 25, 0 }, { 0x2002, 25, 1, 3 }, { 0x2003, 25, 2, 8 },
    { 0x2005, 25, 4 }, { 0x2006, 25, 5 }, { 0x2007, 25, 6, 1 },
    { 0x2008, 25, 7 }, { 0x2009, 26, 0 }, { 0x200a, 26, 1 }, { 0x200b, 26, 2 },
    { 0x200c, 26, 3 }, { 0x200d, 26, 4 }, { 0x200e, 26, 5 },
    { 0x200f, 26, 6, 1 }, { 0x2010, 26, 7 }, { 0x2011, 27, 0 },
    { 0x2012, 27, 1 }, { 0x2018, 27, 7, 8 }, { 0x201c, 28, 3, 8 },
    /* Vendor commands of the stock start script (libbluetooth_mtk.so). */
    { 0xfc1a }, { 0xfc79 }, { 0xfc2d }, { 0xfc93 }, { 0xfc7a },
};

static void t70_bt_event(uint8_t code, const uint8_t *data, unsigned n,
                         int64_t delay_us)
{
    uint8_t packet[3 + 255] = { 4, code, n };

    memcpy(packet + 3, data, n);
    t70_stp_send(0, packet, 3 + n, delay_us);
}

static void t70_bt_inquiry_result(void *arg);
static void t70_bt_inquiry_done(void *arg);
static void t70_bt_le_report(void *arg);

static void t70_bt_reset(void)
{
    T70Conn *c = &t70_conn;

    t70_conn_cancel(t70_bt_inquiry_result);
    t70_conn_cancel(t70_bt_inquiry_done);
    t70_conn_cancel(t70_bt_le_report);
    memset(c->vars, 0, sizeof(c->vars));
    stw_le_p(c->vars + BT_PAGE_TIMEOUT, 0x2000);
    stw_le_p(c->vars + BT_ACCEPT, 0x1f40);
    stl_le_p(c->vars + BT_PAGE_SCAN, 0x00120800);
    stl_le_p(c->vars + BT_INQUIRY_SCAN, 0x00121000);
    stw_le_p(c->vars + BT_VOICE, 0x0060);
    c->inquiry = c->le_scan = c->le_connect = false;
}

static void t70_bt_inquiry_result(void *arg)
{
    T70Conn *c = &t70_conn;
    unsigned mode = c->vars[BT_INQUIRY_MODE];
    uint8_t event[255] = { 1 };

    if (!c->inquiry) {
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70_bt_classic); i++) {
        unsigned n = mode ? 9 : 10;

        memset(event + 1, 0, sizeof(event) - 1);
        memcpy(event + 1, t70_bt_classic[i].address, 6);
        event[7] = 1; /* page scan repetition R1 */
        memcpy(event + n, t70_bt_classic[i].class, 3);
        n += 5; /* class and clock offset */
        if (mode) {
            event[n++] = (uint8_t)(-60 - 10 * i);
        }
        if (mode == 2) {
            size_t length = strlen(t70_bt_classic[i].name);

            event[n] = length + 1;
            event[n + 1] = 0x09; /* complete local name */
            memcpy(event + n + 2, t70_bt_classic[i].name, length);
            n += 240;
        }
        t70_bt_event(mode == 2 ? 0x2f : mode ? 0x22 : 0x02, event, n, 500);
    }
}

static void t70_bt_inquiry_done(void *arg)
{
    static const uint8_t done[] = { 0 };

    if (t70_conn.inquiry) {
        t70_conn.inquiry = false;
        t70_bt_event(0x01, done, 1, 500);
    }
}

static void t70_bt_le_report(void *arg)
{
    T70Conn *c = &t70_conn;

    if (!c->le_scan) {
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70_bt_le); i++) {
        size_t length = strlen(t70_bt_le[i].name);
        uint8_t event[64] = { 0x02, 1, t70_bt_le[i].type,
                              t70_bt_le[i].address_type };

        memcpy(event + 4, t70_bt_le[i].address, 6);
        event[10] = 5 + length;
        memcpy(event + 11, "\x02\x01\x06", 3); /* discoverable, LE only */
        event[14] = length + 1;
        event[15] = 0x09;
        memcpy(event + 16, t70_bt_le[i].name, length);
        event[16 + length] = t70_bt_le[i].rssi;
        t70_bt_event(0x3e, event, 17 + length, 500);
    }
    if (c->le_all) { /* duplicates are not filtered: every advertising second */
        t70_conn_after(1000000, t70_bt_le_report, NULL);
    }
}

static void t70_bt_name(void *arg)
{
    uint8_t event[255] = { 0x04 }; /* page timeout for an unknown device */
    const uint8_t *address = arg;

    memcpy(event + 1, address, 6);
    for (unsigned i = 0; i < ARRAY_SIZE(t70_bt_classic); i++) {
        if (!memcmp(address, t70_bt_classic[i].address, 6)) {
            event[0] = 0;
            strcpy((char *)event + 7, t70_bt_classic[i].name);
        }
    }
    t70_bt_event(0x07, event, 255, 500);
}

static void t70_bt_page_timeout(void *arg)
{
    uint8_t event[11] = { 0x04, 0, 0 };

    memcpy(event + 3, arg, 6);
    event[9] = 1; /* ACL */
    t70_bt_event(0x03, event, sizeof(event), 500);
}

static void t70_bt_command(uint16_t opcode, const uint8_t *p, unsigned n)
{
    T70Conn *c = &t70_conn;
    const T70BtCommand *command = NULL;
    uint8_t event[4 + 251] = { 1, opcode, opcode >> 8, 0 };
    uint8_t *r = event + 4;
    int64_t delay = t70_fault_delay(&c->fault, 1000);
    bool status_event = false;

    for (unsigned i = 0; i < ARRAY_SIZE(t70_bt_commands); i++) {
        if (t70_bt_commands[i].opcode == opcode) {
            command = &t70_bt_commands[i];
        }
    }
    if (delay < 0) {
        return;
    }
    if (!command) {
        /* Command Status: status, packets, opcode */
        uint8_t unknown[4] = { 0x01, 1, opcode, opcode >> 8 };

        t70_bt_event(0x0f, unknown, sizeof(unknown), delay);
        return;
    }
    if (command->var && !command->returns) {
        if (n < command->length) {
            event[3] = 0x12; /* invalid HCI command parameters */
        } else {
            memcpy(c->vars + command->var, p, command->length);
        }
    } else if (command->var) {
        memcpy(r, c->vars + command->var, command->length);
    }
    switch (opcode) {
    case 0x0401: /* Inquiry: LAP, length in 1.28 s, responses */
        status_event = true;
        if (n < 5 || !p[3]) {
            event[3] = 0x12;
        } else if (c->inquiry) {
            event[3] = 0x0c; /* command disallowed */
        } else {
            c->inquiry = true;
            t70_conn_after(640000, t70_bt_inquiry_result, NULL);
            t70_conn_after(p[3] * 1280000LL, t70_bt_inquiry_done, NULL);
        }
        break;
    case 0x0402:
        event[3] = c->inquiry ? 0 : 0x0c;
        c->inquiry = false;
        break;
    case 0x0405: /* Create Connection: nobody answers the page */
    case 0x0419: /* Remote Name Request */
        status_event = true;
        if (n < 6) {
            event[3] = 0x12;
        } else {
            t70_conn_after(opcode == 0x0419 ? 100000 :
                           lduw_le_p(c->vars + BT_PAGE_TIMEOUT) * 625LL,
                           opcode == 0x0419 ? t70_bt_name : t70_bt_page_timeout,
                           g_memdup2(p, 6));
        }
        break;
    case 0x0408: /* Create Connection Cancel */
    case 0x041a: /* Remote Name Request Cancel */
        event[3] = 0x02; /* unknown connection identifier */
        memcpy(r, p, MIN(n, 6));
        break;
    case 0x0c03: /* the address set by 0xfc1a stays: stock sets it first */
        t70_bt_reset();
        break;
    case 0x0c38:
        r[0] = 1;
        break;
    case 0x0c39: /* one access code: GIAC */
        memcpy(r, "\x01\x33\x8b\x9e", 4);
        break;
    case 0x0c58:
        r[0] = 4; /* dBm */
        break;
    case 0x1001: /* HCI 5.2, MediaTek (company 0x0046) */
        memcpy(r, "\x0b\x00\x00\x0b\x46\x00\x00\x00", 8);
        break;
    case 0x1002:
        for (unsigned i = 0; i < ARRAY_SIZE(t70_bt_commands); i++) {
            if (t70_bt_commands[i].opcode < 0xfc00) {
                r[t70_bt_commands[i].octet] |= 1U << t70_bt_commands[i].bit;
            }
        }
        break;
    case 0x1004: /* page, last page, features */
        r[0] = n ? p[0] : 0;
        r[1] = 1;
        if (r[0] == 0) {
            memcpy(r + 2, "\xff\xfe\x0f\xfe\xd8\x3f\x5b\x87", 8);
        } else if (r[0] == 1) { /* host features as written */
            r[2] = (c->vars[BT_SSP] & 1) | (c->vars[BT_LE_HOST] & 1) << 1 |
                   (c->vars[BT_SC] & 1) << 3;
        }
        break;
    case 0x1003: /* 3-slot, encryption, role switch, sniff, EDR, LE, SSP, EIR */
        memcpy(r, "\xff\xfe\x0f\xfe\xd8\x3f\x5b\x87", 8);
        break;
    case 0x1005: /* ACL 1021 bytes x 8, SCO 184 bytes x 1 */
        memcpy(r, "\xfd\x03\xb8\x08\x00\x01\x00", 7);
        break;
    case 0x1009:
        memcpy(r, c->address, 6);
        break;
    case 0x2002: /* LE ACL 251 bytes x 8 */
        memcpy(r, "\xfb\x00\x08", 3);
        break;
    case 0x2003: /* LE encryption */
        r[0] = 0x01;
        break;
    case 0x2007:
        r[0] = 0;
        break;
    case 0x200c: /* LE Set Scan Enable: enable, filter duplicates */
        t70_conn_cancel(t70_bt_le_report);
        c->le_scan = n >= 1 && p[0];
        c->le_all = n >= 2 && !p[1];
        if (c->le_scan) {
            t70_conn_after(100000, t70_bt_le_report, NULL);
        }
        break;
    case 0x200d: /* LE Create Connection: the peer never answers */
        status_event = true;
        c->le_connect = true;
        break;
    case 0x200e: /* cancel ends it with "unknown connection identifier" */
        if (c->le_connect) {
            static const uint8_t ended[19] = { 0x01, 0x02 };

            c->le_connect = false;
            t70_bt_event(0x3e, ended, sizeof(ended), delay + 500);
        } else {
            event[3] = 0x0c;
        }
        break;
    case 0x200f:
        r[0] = 8;
        break;
    case 0x2018:
        qemu_guest_getrandom_nofail(r, 8);
        break;
    case 0x201c: /* scanning, advertising and initiating states */
        memcpy(r, "\xff\xff\xff\x03\x00\x00\x00\x00", 8);
        break;
    case 0xfc1a: /* Set_Local_BD_Addr: the bytes as Read BD_ADDR returns them */
        if (n == 6) {
            memcpy(c->address, p, 6);
        } else {
            event[3] = 0x12;
        }
        break;
    default:
        break;
    }
    if (status_event) {
        uint8_t status[4] = { event[3], 1, opcode, opcode >> 8 };

        t70_bt_event(0x0f, status, sizeof(status), delay);
    } else {
        t70_bt_event(0x0e, event, 4 + command->returns, delay);
    }
}

/* H4 packets in the payloads of task 0, split and joined freely. */
static void t70_bt_receive(const uint8_t *data, unsigned n)
{
    T70Conn *c = &t70_conn;

    g_byte_array_append(c->h4, data, n);
    while (c->h4->len) {
        const uint8_t *p = c->h4->data;
        unsigned type = p[0], length;
        unsigned need = type == 1 || type == 3 ? 4 : type == 2 ? 5 : 0;

        if (!need) {
            t70_conn_refuse("HCI packet type %#x from the host", type);
            g_byte_array_set_size(c->h4, 0);
            return;
        }
        if (c->h4->len < need) {
            return;
        }
        length = type == 2 ? lduw_le_p(p + 3) : p[3];
        if (c->h4->len < need + length) {
            return;
        }
        if (type == 1) {
            t70_bt_command(lduw_le_p(p + 1), p + 4, length);
        } else {
            t70_conn_refuse("HCI data for handle %#x, no connection exists",
                            lduw_le_p(p + 1) & 0xfff);
        }
        g_byte_array_remove_range(c->h4, 0, need + length);
    }
}

/* ---- WMT (wmt_core.c, wmt_ic_soc.c) ---- */

static void t70_conn_assert(void);

static void t70_wmt_command(const uint8_t *p, unsigned n)
{
    T70Conn *c = &t70_conn;
    uint8_t event[32] = { 2, 0, 1, 0, 0 };
    unsigned length = 5, sub = n > 4 ? p[4] : 0;
    int64_t delay;
    bool to_full = false;

    if (n < 4 || p[0] != 1 || lduw_le_p(p + 2) != n - 4) {
        t70_conn_refuse("WMT command with a wrong header, %u bytes", n);
        return;
    }
    delay = t70_fault_delay(&c->fault, 300);
    if (delay < 0) {
        return;
    }
    event[1] = p[1];
    switch (p[1]) {
    case 0x02: /* test and query */
        if (sub == 0x12) { /* A-die: status, then the chip number */
            memcpy(event, "\x02\x02\x05\x00\x00\x00\x00", 7);
            stw_le_p(event + 7, CONN_ADIE);
            length = 9;
        } else if (sub >= 0x07 && sub <= 0x0c) { /* tests: no status byte */
            memcpy(event, "\x02\x02\x00\x00\x00", 5);
        }
        break;
    case 0x03: /* power saving: the event repeats the request */
        memcpy(event, "\x02\x03\x02\x00\x00", 5);
        event[5] = sub;
        length = 6;
        c->asleep = sub == 1;
        break;
    case 0x04: /* host interface */
        memcpy(event, "\x02\x04\x02\x00\x00", 5);
        event[5] = sub;
        length = 6;
        if (sub == 2) { /* baud rate 115200 */
            memcpy(event + 2, "\x06\x00\x00\x02\x00\xc2\x01\x00", 8);
            length = 10;
        } else if (sub == 4) { /* STP configuration as last set */
            memcpy(event, "\x02\x04\x06\x00\x00\x04", 6);
            memcpy(event + 6, c->config, 4);
            length = 10;
        } else if (sub == 3 && n == 9) {
            memcpy(c->config, p + 5, 4);
            to_full = p[5] == 0xdb; /* WMT_SET_STP_CMD on BTIF */
            if (!to_full) {
                t70_conn_refuse("STP options %02x %02x %02x %02x, stock sets "
                                "db 0e 68 01", p[5], p[6], p[7], p[8]);
            }
        }
        break;
    case 0x05: /* strap configuration */
    case 0x14: /* antenna swap, RF calibration */
        memcpy(event + 2, "\x02\x00\x00", 3);
        event[5] = sub;
        length = 6;
        if (p[1] == 0x14 && sub == 3) { /* calibration data to restore later */
            memcpy(event, "\x02\x14\x10\x00\x00\x03\x02\x00\x11\x22\x08", 11);
            length = 20;
        }
        break;
    case 0x12: /* crystal trim and efuse: the request comes back */
        memcpy(event + 2, "\x02\x00", 2);
        event[4] = sub;
        length = 6;
        break;
    case 0x06: /* function control: function, on */
        if (n == 6 && p[4] == 0) {
            /* Invented controller address until 0xfc1a sets the real one. */
            static const uint8_t address[6] = { 0x01, 0x53, 0x00, 0x5e, 0, 0 };

            event[4] = p[5] && !c->bt_rom; /* nothing to run without patch */
            c->bt_on = p[5] && c->bt_rom;
            g_byte_array_set_size(c->h4, 0);
            memcpy(c->address, address, 6);
            t70_bt_reset();
            delay = MAX(delay, 20000); /* the function starts */
        } else if (n == 6 && p[4] == 5 && p[5] == 2) { /* antenna RAM state */
            memcpy(event, "\x02\x06\x03\x00\x05\x02\x00", length = 7);
        }
        break;
    case 0x08: /* register access: 1 write or 2 read, count, address, value */
        if (n >= 20 && p[4] == 2) {
            uint32_t address = ldl_le_p(p + 8), value = 0;

            /* GEN_HVR, GEN_FVR and GEN_HCR, wmt_ic.h */
            if (address == 0x80000000 || address == 0x80000004) {
                value = 0x8a00;
            } else if (address == 0x80000008) {
                value = 0x6789;
            }
            memcpy(event, "\x02\x08\x0c\x00\x00\x00\x00\x01", 8);
            stl_le_p(event + 8, address);
            stl_le_p(event + 12, value);
            length = 16;
        } else {
            memcpy(event, "\x02\x08\x04\x00\x00\x00\x00", 7);
            event[7] = n > 7 ? p[7] : 1;
            length = 8;
        }
        break;
    case 0x11: /* thermal: control, or read a signed degree value */
        if (sub == 2) {
            memcpy(event, "\x02\x11\x02\x00\x00\x28", length = 6);
        }
        break;
    case 0xf0: /* UTC sync, blank status, firmware log control */
        memcpy(event, "\x02\xf0\x02\x00", 4);
        event[4] = sub;
        event[5] = 0;
        length = 6;
        break;
    default: /* coexistence, chip ID, patch and the rest: status only */
        break;
    }
    t70_stp_send(4, event, length, delay);
    if (to_full) {
        c->full = true; /* the event above still left in mandatory framing */
        c->seq = c->expect = 0;
    }
    if (p[1] == 0x02 && sub == 0x08) { /* WMT_ASSERT_CMD */
        t70_conn_assert();
    }
}

/* ---- STP (stp_core.c) ---- */

static uint16_t t70_stp_crc(const uint8_t *data, unsigned n)
{
    uint16_t crc = 0;

    while (n--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = crc & 1 ? (crc >> 1) ^ 0xa001 : crc >> 1;
        }
    }
    return crc;
}

static void t70_stp_header(uint8_t *h, unsigned type, unsigned n)
{
    T70Conn *c = &t70_conn;

    h[0] = c->full ? 0x80 | c->seq << 3 | ((c->expect - 1) & 7) : 0x80;
    h[1] = type << 4 | n >> 8;
    h[2] = n;
    h[3] = c->full ? h[0] + h[1] + h[2] : 0;
}

static void t70_stp_resend(void *arg)
{
    static const uint8_t sync[4] = { 0x7f, 0x7f, 0x7f, 0x7f };
    T70Conn *c = &t70_conn;

    if (!c->unacked->len || c->dead) {
        return;
    }
    if (++c->resends > 10) { /* MTKSTP_RETRY_LIMIT */
        t70_conn_refuse("the host acknowledged no STP frame in 10 resends");
        return;
    }
    t70_conn_chip_tx(sync, sizeof(sync), 0);
    for (unsigned i = 0; i < c->unacked->len; i++) {
        GByteArray *frame = g_ptr_array_index(c->unacked, i);

        t70_conn_chip_tx(frame->data, frame->len, 0);
    }
    t70_conn_after(180000, t70_stp_resend, NULL);
}

static void t70_stp_send(unsigned type, const uint8_t *data, unsigned n,
                         int64_t delay_us)
{
    T70Conn *c = &t70_conn;
    GByteArray *frame = g_byte_array_new();
    uint8_t header[4], crc[2] = { 0, 0 };

    if (c->full && c->unacked->len >= 7) { /* MTKSTP_WINSIZE */
        t70_conn_refuse("STP window full: the host acknowledges nothing");
        g_byte_array_unref(frame);
        return;
    }
    t70_stp_header(header, type, n);
    if (c->full) {
        stw_le_p(crc, t70_stp_crc(data, n));
    }
    g_byte_array_append(frame, header, 4);
    g_byte_array_append(frame, data, n);
    g_byte_array_append(frame, crc, 2);
    /* A sleeping chip wakes the host first (wmt_plat_bgf_eirq_cb). */
    c->bgf = c->bgf || c->asleep;
    t70_conn_chip_tx(frame->data, frame->len, delay_us);
    if (c->full) {
        c->seq = (c->seq + 1) & 7;
        if (!c->unacked->len) {
            c->resends = 0;
            t70_conn_cancel(t70_stp_resend);
            t70_conn_after(delay_us + 180000, t70_stp_resend, NULL);
        }
        g_ptr_array_add(c->unacked, frame);
    } else {
        g_byte_array_unref(frame);
    }
}

static void t70_stp_ack(void)
{
    uint8_t header[4];

    t70_stp_header(header, 0, 0);
    t70_conn_chip_tx(header, 4, 100);
}

/* The host has everything up to the sequence number in its header. */
static void t70_stp_acked(unsigned ack)
{
    T70Conn *c = &t70_conn;

    for (unsigned i = 0; i < c->unacked->len; i++) {
        GByteArray *frame = g_ptr_array_index(c->unacked, i);

        if (((frame->data[0] >> 3) & 7) == ack) {
            g_ptr_array_remove_range(c->unacked, 0, i + 1);
            c->resends = 0;
            t70_conn_cancel(t70_stp_resend);
            if (c->unacked->len) {
                t70_conn_after(180000, t70_stp_resend, NULL);
            }
            return;
        }
    }
}

static void t70_stp_payload(unsigned type, const uint8_t *data, unsigned n)
{
    T70Conn *c = &t70_conn;

    if (type == 4) {
        t70_wmt_command(data, n);
    } else if (type == 0 && c->bt_on) {
        t70_bt_receive(data, n);
    } else {
        t70_conn_refuse("STP task %u data, the function is off or has no model",
                        type);
    }
}

static void t70_stp_receive(const uint8_t *data, unsigned n)
{
    T70Conn *c = &t70_conn;

    g_byte_array_append(c->in, data, n);
    while (c->in->len) {
        const uint8_t *p = c->in->data;
        unsigned length, sum;

        if (p[0] == 0xff && c->asleep) { /* WMT_WAKEUP_CMD */
            c->asleep = false;
            t70_stp_send(4, (const uint8_t *)"\x02\x03\x02\x00\x00\x03", 6,
                         300);
            g_byte_array_remove_index(c->in, 0);
            continue;
        }
        if ((p[0] & 0x80) == 0) {
            if (p[0] != 0x7f) { /* not the resend prefix */
                t70_conn_refuse("byte %#x between STP frames", p[0]);
            }
            g_byte_array_remove_index(c->in, 0);
            continue;
        }
        if (c->in->len < 4) {
            return;
        }
        sum = c->full ? (p[0] + p[1] + p[2]) & 0xff : 0;
        if (p[3] != sum || (!c->full && p[0] != 0x80)) {
            t70_conn_refuse("STP header %02x %02x %02x %02x in %s mode",
                            p[0], p[1], p[2], p[3],
                            c->full ? "full" : "mandatory");
            g_byte_array_remove_index(c->in, 0);
            continue;
        }
        length = (p[1] & 0xf) << 8 | p[2];
        if (c->full) {
            t70_stp_acked(p[0] & 7);
            if (!length) { /* acknowledgement only */
                g_byte_array_remove_range(c->in, 0, 4);
                continue;
            }
        }
        if (c->in->len < length + 6) {
            return;
        }
        if (t70_fault_take(&c->fault, T70_FAULT_LOST)) {
            /* no acknowledgement, no answer */
        } else if (!c->full) {
            t70_stp_payload(p[1] >> 4, p + 4, length);
        } else if (lduw_le_p(p + 4 + length) != t70_stp_crc(p + 4, length)) {
            t70_conn_refuse("STP frame with a wrong CRC, %u bytes", length);
        } else if (((p[0] >> 3) & 7) != c->expect) {
            t70_stp_ack(); /* a repeat or a gap: say again what arrived */
        } else {
            c->expect = (c->expect + 1) & 7;
            t70_stp_ack();
            t70_stp_payload(p[1] >> 4, p + 4, length);
        }
        g_byte_array_remove_range(c->in, 0, length + 6);
    }
}

/* ---- MCU ---- */

static void t70_conn_mcu_stop(T70Test *s)
{
    T70Conn *c = &t70_conn;

    t70_conn_cancel(NULL);
    c->running = c->dead = c->bt_on = c->full = c->asleep = c->bgf = false;
    c->inquiry = c->le_scan = false;
    c->seq = c->expect = c->resends = 0;
    c->last_due = 0;
    memcpy(c->config, "\x11\x00\x00\x00", 4); /* WMT_QUERY_STP_EVT_DEFAULT */
    g_byte_array_set_size(c->rx, 0);
    g_byte_array_set_size(c->in, 0);
    g_byte_array_set_size(c->h4, 0);
    g_ptr_array_set_size(c->unacked, 0);
    stl_le_p(c->regs + CONN_READY, ldl_le_p(c->regs + CONN_READY) & ~6U);
    if (c->wifi) {
        c->wifi->mcu(false);
    }
}

/* SHA-256 of the patch bodies behind their 48-byte headers, 1d set. */
static const struct {
    uint32_t offset, bytes;
    const char *sha256;
} t70_conn_patches[] = {
    { 0x000000, 197964,
      "2692b45aadeaa65d631d392727ddbe1dc68aaeab767f020c426f2c7a9c630c32" },
    { 0x170000, 689792,
      "d3ffe0a8dbe1d36d4e7fc2e9eb45aebbe70752f9d1ca77cde5970a2e3b8ebdf8" },
    { 0x2a0000, 241632,
      "d151d8bb75e10b0f78f5b66ae1c26a9032a89f67b239ece1b9507ca03d6ad0f2" },
};

/* Whether the EMI window, where INFRACFG 0x380 points it, holds a patch. */
static bool t70_conn_patch(T70Test *s, unsigned index)
{
    uint64_t base = (uint64_t)(t70_reg(s, CONN_INFRA + 0x380) & 0xfffff) << 16;
    g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
    g_autofree uint8_t *block = g_malloc(0x10000);

    if (!base) {
        return false;
    }
    for (uint32_t done = 0; done < t70_conn_patches[index].bytes;) {
        uint32_t n = MIN(0x10000, t70_conn_patches[index].bytes - done);

        if (address_space_read(&address_space_memory,
                               base + t70_conn_patches[index].offset + done,
                               MEMTXATTRS_UNSPECIFIED, block, n) != MEMTX_OK) {
            return false;
        }
        g_checksum_update(sum, block, n);
        done += n;
    }
    return !strcmp(g_checksum_get_string(sum), t70_conn_patches[index].sha256);
}

/* Reset release: the ROM runs the MCU image at the start of the EMI window
 * (mtk_wcn_soc_rom_patch_dwn copies it there before, wmt_ic_soc.c). */
static void t70_conn_mcu_start(T70Test *s)
{
    T70Conn *c = &t70_conn;

    if (!t70_conn_patch(s, 0)) {
        t70_conn_refuse("MCU reset released without the stock MCU patch at "
                        "the start of the EMI window (remap %#x)",
                        t70_reg(s, CONN_INFRA + 0x380));
        return;
    }
    c->bt_rom = ldl_le_p(c->regs + 0x2504) == 0xf0170000 &&
                t70_conn_patch(s, 1);
    c->wifi_rom = ldl_le_p(c->regs + 0x2508) == 0xf02a0000 &&
                  t70_conn_patch(s, 2);
    c->running = true;
    c->idle_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + CONN_ROM_US * 1000;
    if (c->wifi) {
        c->wifi->mcu(true);
    }
}

/*
 * A firmware assert as the stock host sees it: a frame of task 5 with the
 * message (stp_core.c MTKSTP_FW_MSG starts the paged dump or the chip reset
 * on it), the BGF line wakes the host, and the firmware answers nothing more
 * until the chip is reset. The message has the markers of the MCU patch
 * ("<ASSERT> ", ", id=", ", isr=", ", irq=", ", rc=") in the order
 * stp_dbg_parser_assert_str reads them; file, line and numbers are invented.
 * The dump pages in EMI are not written.
 */
static void t70_conn_assert(void)
{
    static const char text[] = "<ASSERT> t70/conn-board.c #1 - fault, id=0x0, "
                               "isr=0x0, irq=0x0, rc=0x0";
    T70Conn *c = &t70_conn;

    if (!t70_conn_alive()) {
        return;
    }
    t70_stp_send(5, (const uint8_t *)text, strlen(text), 1000);
    c->dead = c->bgf = true;
    c->bt_on = false;
    t70_bt_reset();
    stl_le_p(c->regs + CONN_READY, ldl_le_p(c->regs + CONN_READY) & ~6U);
    if (c->wifi) {
        c->wifi->mcu(false);
    }
}

/* Follow the SoC registers, whoever stores them. */
static void t70_conn_sync(T70Test *s)
{
    T70Conn *c = &t70_conn;
    bool powered = t70_conn_powered(s);
    bool released = powered && !(t70_reg(s, CONN_RGU_RESET) & 0x1000);

    if (!powered && c->powered) {
        memset(c->regs, 0, CONN_SIZE);
    }
    if (released != c->released) {
        t70_conn_mcu_stop(s);
        if (released) {
            t70_conn_mcu_start(s);
        }
    }
    c->powered = powered;
    c->released = released;
}

static void t70_conn_reset_fixture(T70Test *s)
{
    T70Conn *c = &t70_conn;

    memset(c->regs, 0, CONN_SIZE);
    memset(s->registers + CONN_BTIF, 0, 0x1000);
    memset(s->registers + CONN_APDMA_TX, 0, 0x100);
    c->powered = c->released = c->wlan = false;
    c->fault = c->rx_flag = 0;
    c->tx_flag = false;
    t70_conn_mcu_stop(s);
    /* As LK leaves it: island off and protected, MCU in reset, clocks gated. */
    t70_put(s, CONN_SPM + 0x304, 0x12);
    t70_put(s, CONN_SPM + 0x16c, t70_reg(s, CONN_SPM + 0x16c) & ~2U);
    t70_put(s, CONN_SPM + 0x170, t70_reg(s, CONN_SPM + 0x170) & ~2U);
    t70_put(s, CONN_INFRA + 0x220, t70_reg(s, CONN_INFRA + 0x220) | 0x46000);
    t70_put(s, CONN_INFRA + 0x228, t70_reg(s, CONN_INFRA + 0x228) | 0x46000);
    t70_put(s, CONN_INFRA + 0x250, t70_reg(s, CONN_INFRA + 0x250) | 0x400);
    t70_put(s, CONN_INFRA + 0x258, t70_reg(s, CONN_INFRA + 0x258) | 0x400);
    t70_put(s, CONN_INFRA + 0xc8, t70_reg(s, CONN_INFRA + 0xc8) | 1U << 28);
    t70_put(s, CONN_INFRA + 0x90, t70_reg(s, CONN_INFRA + 0x90) | 1U << 31);
    t70_put(s, CONN_RGU_RESET, t70_reg(s, CONN_RGU_RESET) | 0x1000);
    t70_put(s, CONN_INFRA + 0xf00, t70_reg(s, CONN_INFRA + 0xf00) | 1U << 11);
    t70_conn_update_irqs(s);
}

static bool t70_conn_peripheral_read(T70Test *s, hwaddr off,
                                      unsigned size, uint64_t *value)
{
    T70Conn *c = &t70_conn;
    bool btif = off >= CONN_BTIF && off < CONN_BTIF + 0x1000;
    hwaddr ch = off & ~0x7fULL;

    if (!btif && (off < CONN_APDMA_TX || off >= CONN_APDMA_RX + 0x80)) {
        return false;
    }
    t70_conn_sync(s);
    if ((size != 4 && !(off == CONN_BTIF && size == 1)) || (off & 3)) {
        *value = UINT64_MAX;
    } else if (c->fault & T70_FAULT_REMOVED) {
        *value = UINT32_MAX;
    } else if (!t70_btif_clocked(s)) {
        t70_conn_refuse("read of %#" HWADDR_PRIx " with the BTIF clock gated",
                        0x10000000 + off);
        *value = 0;
    } else if (off == CONN_BTIF) { /* receive buffer */
        *value = c->rx->len ? c->rx->data[0] : 0;
        if (c->rx->len) {
            g_byte_array_remove_index(c->rx, 0);
        }
    } else if (off == CONN_BTIF + 8) { /* interrupt identification */
        uint32_t ier = t70_reg(s, CONN_BTIF + 4);

        *value = c->rx->len && (ier & 1) ? 4 : ier & 2 ? 2 : 1;
    } else if (off == CONN_BTIF + 0x14) { /* line status: TX empty, RX ready */
        *value = 0x60 | (c->rx->len ? 1 : 0);
    } else if (off == CONN_APDMA_TX) {
        *value = c->tx_flag;
    } else if (off == CONN_APDMA_RX) {
        *value = c->rx_flag;
    } else if (!btif && (off & 0x7f) == 0x3c) {
        *value = t70_vff_valid(s, ch);
    } else if (!btif && (off & 0x7f) == 0x40) {
        *value = t70_vff_length(s, ch) - t70_vff_valid(s, ch);
    } else {
        *value = t70_reg(s, off);
    }
    t70_conn_update_irqs(s);
    return true;
}

static bool t70_conn_soc_write(T70Test *s, hwaddr off, uint32_t value)
{
    hwaddr base;
    uint32_t n;

    switch (off) {
    case CONN_SPM + 0x304: /* each power switch has its own status register */
        t70_put(s, off, value);
        n = t70_reg(s, CONN_SPM + 0x16c) & ~2U;
        t70_put(s, CONN_SPM + 0x16c, n | ((value & 4) ? 2 : 0));
        n = t70_reg(s, CONN_SPM + 0x170) & ~2U;
        t70_put(s, CONN_SPM + 0x170, n | ((value & 8) ? 2 : 0));
        return true;
    case CONN_INFRA + 0x2a0:
    case CONN_INFRA + 0x2a4:
    case CONN_INFRA + 0x2a8:
    case CONN_INFRA + 0x2ac: /* bus protection: set, clear; ready at once */
        base = (off & 8) ? CONN_INFRA + 0x250 : CONN_INFRA + 0x220;
        n = t70_reg(s, base);
        n = (off & 4) ? n & ~value : n | value;
        t70_put(s, base, n);
        t70_put(s, base + 8, n);
        return true;
    case CONN_INFRA + 0x80:
    case CONN_INFRA + 0x84:
    case CONN_INFRA + 0xc0:
    case CONN_INFRA + 0xc4: /* clock gates: set, clear */
        base = (off & 0x40) ? CONN_INFRA + 0xc8 : CONN_INFRA + 0x90;
        n = t70_reg(s, base);
        t70_put(s, base, (off & 4) ? n & ~value : n | value);
        return true;
    case CONN_RGU_RESET:
        if ((value & 0xff000000U) == 0x88000000U) {
            t70_put(s, off, value & 0x00ffffffU);
        }
        return true;
    default:
        return false;
    }
}

static bool t70_conn_peripheral_write(T70Test *s, hwaddr off,
                                       uint32_t value, unsigned size)
{
    T70Conn *c = &t70_conn;
    bool btif = off >= CONN_BTIF && off < CONN_BTIF + 0x1000;
    hwaddr ch = off & ~0x7fULL;
    uint8_t byte = value;

    if (!btif && (off < CONN_APDMA_TX || off >= CONN_APDMA_RX + 0x80)) {
        if (size != 4 || !t70_conn_soc_write(s, off, value)) {
            return false;
        }
        t70_conn_sync(s);
        t70_conn_update_irqs(s);
        return true;
    }
    t70_conn_sync(s);
    if ((size != 4 && !(off == CONN_BTIF && size == 1)) || (off & 3) ||
        (c->fault & T70_FAULT_REMOVED)) {
        return true;
    }
    if (!t70_btif_clocked(s)) {
        t70_conn_refuse("write of %#" HWADDR_PRIx " with the BTIF clock gated",
                        0x10000000 + off);
        return true;
    }
    if (off == CONN_BTIF) { /* transmit holding register */
        t70_conn_chip_rx(&byte, 1);
    } else if (off == CONN_BTIF + 8) { /* FIFO control: bit 1 clears RX */
        if (value & 2) {
            g_byte_array_set_size(c->rx, 0);
        }
    } else if (btif) {
        if (off != CONN_BTIF + 0x14) {
            t70_put(s, off, value);
        }
    } else if (off == CONN_APDMA_RX) { /* flags: write one to clear */
        c->rx_flag &= ~value;
    } else if (off == CONN_APDMA_TX) { /* flag: write zero to clear */
        c->tx_flag = c->tx_flag && (value & 1);
    } else if ((off & 0x7f) == 0x0c) { /* warm reset, hard reset */
        if (value & 1) {
            t70_put(s, ch + 0x04, 0);
            t70_put(s, ch + 0x08, 0);
            t70_put(s, ch + 0x14, 0);
            t70_put(s, ch + 0x2c, 0);
            t70_put(s, ch + 0x30, 0);
            if (ch == CONN_APDMA_RX) {
                c->rx_flag = 0;
            } else {
                c->tx_flag = false;
            }
        }
        t70_put(s, off, value & 2);
    } else if ((off & 0x7f) == 0x10) { /* stop */
        if (value & 1) {
            t70_put(s, ch + 8, t70_reg(s, ch + 8) & ~1U);
        }
    } else if (off == CONN_APDMA_TX + 0x14) { /* flush: ends when empty */
        if (value & 1) {
            t70_put(s, off, t70_vff_valid(s, CONN_APDMA_TX) ? 1 : 0);
        }
    } else if ((off & 0x7f) != 0x3c && (off & 0x7f) != 0x40) {
        t70_put(s, off, value);
    }
    t70_btif_pump(s);
    t70_conn_update_irqs(s);
    return true;
}

static uint64_t t70_conn_read(void *opaque, hwaddr off, unsigned size)
{
    T70Test *s = opaque;
    T70Conn *c = &t70_conn;
    uint32_t value;

    t70_conn_sync(s);
    if (c->fault & T70_FAULT_REMOVED) {
        return UINT32_MAX;
    }
    if (!t70_conn_powered(s)) {
        t70_conn_refuse("read of %#" HWADDR_PRIx " with CONN off or protected",
                        CONN_BASE + off);
        return 0;
    }
    value = ldl_le_p(c->regs + off);
    if (c->wifi && c->wifi->read(off, &value)) {
        t70_conn_update_irqs(s);
        return value;
    }
    switch (off) {
    case 0x2000: /* hardware and firmware version, what WMT reads as GEN_HVR */
    case 0x2004:
        return 0x8a00;
    case 0x2008:
        return 0x6789;
    case 0x2600: /* the MCU reached its idle loop */
        return t70_conn_alive() ? 0x1d1e : 0;
    case 0xb1010: /* CONN IP version */
        return 0x100c0000;
    case 0xc6000: /* RF SPI: a transfer is over before the next access */
        return 0;
    default:
        return value;
    }
}

static void t70_conn_write(void *opaque, hwaddr off, uint64_t value,
                            unsigned size)
{
    T70Test *s = opaque;
    T70Conn *c = &t70_conn;

    t70_conn_sync(s);
    if (c->fault & T70_FAULT_REMOVED) {
        return;
    }
    if (!t70_conn_powered(s)) {
        t70_conn_refuse("write of %#" HWADDR_PRIx " with CONN off or protected",
                        CONN_BASE + off);
        return;
    }
    if (c->wifi && c->wifi->write(off, value)) {
        t70_conn_update_irqs(s);
        return;
    }
    if (off == 0xa2064) { /* wmt_plat_bgf_irq_isr acknowledges the wake line */
        c->bgf = c->bgf && !(value & 1);
    } else if (off == 0xc6054) {
        /* RF SPI transfer with the gate in TOP_MISC_ON 0x500 open: word
         * 0xb024 reads the part number of an MT6631 into the upper half. */
        stl_le_p(c->regs + 0xc6058, (ldl_le_p(c->regs + 0xc1500) & 1) &&
                 ldl_le_p(c->regs + 0xc6050) == 0xb024 ? CONN_ADIE << 16 : 0);
    } else if (off != 0xb1010 && off != 0x2600 && off != 0xc6058) {
        stl_le_p(c->regs + off, value);
    }
    t70_conn_update_irqs(s);
}

static const MemoryRegionOps t70_conn_ops = {
    .read = t70_conn_read, .write = t70_conn_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

static void t70_conn_get_u32(Object *obj, Visitor *v, const char *name,
                             void *opaque, Error **errp)
{
    visit_type_uint32(v, name, opaque, errp);
}

static void t70_conn_set_fault(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    T70Conn *c = &t70_conn;
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    c->fault = value;
    t70_conn_sync(c->board);
    if (t70_fault_take(&c->fault, T70_FAULT_ASSERT)) {
        t70_conn_assert();
    }
    if (t70_fault_take(&c->fault, T70_FAULT_RESET) && c->released) {
        t70_conn_mcu_stop(c->board);
        t70_conn_mcu_start(c->board);
    }
    t70_conn_update_irqs(c->board);
}

/* What the model refused since the last read, one line each. */
static char *t70_conn_get_report(Object *obj, Error **errp)
{
    T70Conn *c = &t70_conn;
    char *text = g_strdup(c->report->str);

    g_string_truncate(c->report, 0);
    return text;
}

static void t70_conn_init_fixture(T70Test *s, MachineState *machine,
                                  DeviceState *gic)
{
    static const unsigned gsiv[] = { 439, 441, 442, 222, 216, 217 };
    T70Conn *c = &t70_conn;

    c->board = s;
    c->regs = g_malloc0(CONN_SIZE);
    c->report = g_string_new(NULL);
    c->rx = g_byte_array_new();
    c->in = g_byte_array_new();
    c->h4 = g_byte_array_new();
    c->unacked = g_ptr_array_new_with_free_func(
        (GDestroyNotify)g_byte_array_unref);
    c->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, t70_conn_timer, s);
    for (unsigned i = 0; i < ARRAY_SIZE(gsiv); i++) {
        c->irq[i] = qdev_get_gpio_in(gic, gsiv[i] - 32);
    }
    memory_region_init_io(&c->window, OBJECT(machine), &t70_conn_ops, s,
                          "t70.conn", CONN_SIZE);
    memory_region_add_subregion(get_system_memory(), CONN_BASE, &c->window);
    object_property_add(OBJECT(machine), "conn-fault", "uint32",
                        t70_conn_get_u32, t70_conn_set_fault, NULL, &c->fault);
    object_property_add(OBJECT(machine), "conn-errors", "uint32",
                        t70_conn_get_u32, NULL, NULL, &c->errors);
    object_property_add(OBJECT(machine), "conn-lines", "uint32",
                        t70_conn_get_u32, NULL, NULL, &c->lines);
    object_property_add_str(OBJECT(machine), "conn-report",
                            t70_conn_get_report, NULL);
    t70_conn_reset_fixture(s);
}
