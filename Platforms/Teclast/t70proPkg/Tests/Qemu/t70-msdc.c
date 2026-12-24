/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Test-only MSDC1 host in front of QEMU's independent SD card model.
 * Register bits, descriptors and the order of events come from the stock
 * drivers/mmc/host/mtk-mmc.{h,c}: commands, PIO FIFO, basic and descriptor
 * DMA, auto CMD12/CMD23, the bits that clear themselves, DAT0 busy. Times
 * follow the programmed divider and bus width. Signal quality, CRC words and
 * pad tuning are not modelled: every tuning command succeeds.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/fifo8.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/sd/sd.h"
#include "qemu/module.h"
#include "system/address-spaces.h"

#define TYPE_T70_MSDC "t70-msdc"
#define TYPE_T70_SD_BUS "t70-sd-bus"
OBJECT_DECLARE_SIMPLE_TYPE(T70Msdc, T70_MSDC)

enum {
    MSDC_CFG = 0x00, MSDC_PS = 0x08, MSDC_INT = 0x0c, MSDC_INTEN = 0x10,
    MSDC_FIFOCS = 0x14, MSDC_TXDATA = 0x18, MSDC_RXDATA = 0x1c,
    SDC_CFG = 0x30, SDC_CMD = 0x34, SDC_ARG = 0x38, SDC_STS = 0x3c,
    SDC_RESP0 = 0x40, SDC_BLK_NUM = 0x50, SDC_ACMD_RESP = 0x80,
    DMA_SA_H4BIT = 0x8c, MSDC_DMA_SA = 0x90, MSDC_DMA_CA = 0x94,
    MSDC_DMA_CTRL = 0x98, MSDC_DMA_CFG = 0x9c, MSDC_DMA_LEN = 0xa8,
    MSDC_PATCH_BIT1 = 0xb4, MSDC_PATCH_BIT2 = 0xb8, T70_STATS = 0xf00,
};
#define CFG_CKPDN       (1U << 1)
#define CFG_RST         (1U << 2)
#define CFG_PIO         (1U << 3)
#define CFG_CKSTB       (1U << 7)
#define CFG_CLOCK       0x003fff00U     /* CKDIV and CKMOD, 12-bit divider */
#define INT_ACMDRDY     (1U << 3)
#define INT_ACMDTMO     (1U << 4)
#define INT_DMAQ_EMPTY  (1U << 6)
#define INT_CMDRDY      (1U << 8)
#define INT_CMDTMO      (1U << 9)
#define INT_RSPCRCERR   (1U << 10)
#define INT_XFER_COMPL  (1U << 12)
#define INT_DXFER_DONE  (1U << 13)
#define INT_DATTMO      (1U << 14)
#define INT_DATCRCERR   (1U << 15)
#define INT_BDCSERR     (1U << 17)
#define INT_GPDCSERR    (1U << 18)
#define INT_PROTECT     (1U << 19)
#define FIFOCS_CLR      (1U << 31)
#define CMD_DATA        (3U << 11)
#define CMD_WRITE       (1U << 13)
#define CMD_STOP        (1U << 14)
#define DMA_START       (1U << 0)
#define DMA_STOP        (1U << 1)
#define DMA_RESUME      (1U << 2)
#define DMA_DESCRIPTORS (1U << 8)
#define DMA_LASTBUF     (1U << 10)
#define DMA_CHECKSUM    (1U << 1)       /* MSDC_DMA_CFG_DECSEN */
#define DESC_HWO        (1U << 0)       /* GPD */
#define DESC_BDP        (1U << 1)       /* GPD */
#define DESC_EOL        (1U << 0)       /* BD */
#define PB1_BUSY_CHECK  (1U << 7)
#define PB2_SUPPORT_64G (1U << 1)

#define FIFO_BYTES      128
#define CHUNK_BYTES     (64 * KiB)
#define SETTLE_NS       1000            /* reset, FIFO clear, DMA stop */
#define CLOCK_NS        10000           /* divider change to CKSTB */
#define PROGRAM_NS      300000          /* card busy after a write */

/* Fault property: bits 7:0 what, 15:8 how often (0: until cleared), 31:16
 * the delay of a late answer in ms (0: 700). Shared with the board models. */
enum {
    T70_FAULT_SILENT = 1, T70_FAULT_LATE = 2, T70_FAULT_STUCK_IRQ = 4,
    T70_FAULT_ERROR = 8, T70_FAULT_LOST = 16, T70_FAULT_STUCK_STOP = 32,
    T70_FAULT_NO_DATA = 64,
};
bool t70_fault(uint32_t *fault, unsigned what);
int64_t t70_fault_late(uint32_t *fault);
bool t70_msdc_inserted(DeviceState *dev);
void t70_msdc_set_power(DeviceState *dev, unsigned vmch_mv, unsigned vmc_mv);

struct T70Msdc {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    SDBus sdbus;
    qemu_irq irq;
    QEMUTimer *command, *data;
    uint32_t regs[0x1000 / 4];
    uint32_t commands, bytes_read, errors, last_cmd, bytes_written;
    enum { CMD_IDLE, CMD_SENT, CMD_BUSY, CMD_AUTO12 } phase;
    /* data phase */
    uint32_t left;
    bool write, no_data, stalled;
    Fifo8 fifo;
    uint8_t chunk[CHUNK_BYTES];
    /* DMA engine */
    bool dma, bd, eol;
    uint64_t desc, gpd, gpd_next, buf;
    uint32_t buf_n;
    /* virtual time at which the bit changes back */
    int64_t stable, reset, stopped, cleared, busy, clock_off;
    int64_t bus;                        /* the data lines are done up to here */
    /* card supply and signalling */
    unsigned vmch_mv, vmc_mv;
    uint32_t erase[2];
    bool app, s18a, switching, low_voltage, dead;
    /* properties */
    uint32_t fault, speed, source_hz;
    bool uhs;
};

bool t70_fault(uint32_t *fault, unsigned what)
{
    unsigned count = extract32(*fault, 8, 8);

    if (!(*fault & what)) {
        return false;
    }
    if (count) {
        *fault = count == 1 ? 0 : deposit32(*fault, 8, 8, count - 1);
    }
    return true;
}

int64_t t70_fault_late(uint32_t *fault)
{
    int64_t ms = extract32(*fault, 16, 16) ?: 700;

    return t70_fault(fault, T70_FAULT_LATE) ? ms * SCALE_MS : 0;
}

bool t70_msdc_inserted(DeviceState *dev)
{
    return sdbus_get_inserted(&T70_MSDC(dev)->sdbus);
}

static int64_t t70_msdc_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* msdc_set_mclk: CKMOD 1 passes the source, else source / 2 or / (4 * div). */
static int64_t t70_msdc_ns(T70Msdc *s, uint64_t clocks)
{
    unsigned div = extract32(s->regs[MSDC_CFG / 4], 8, 12);
    uint64_t hz = extract32(s->regs[MSDC_CFG / 4], 20, 2) == 1 ? s->source_hz :
                  s->source_hz / (div ? 4 * div : 2);

    return clocks * NANOSECONDS_PER_SECOND / (hz * s->speed) + 1;
}

static int64_t t70_msdc_data_ns(T70Msdc *s, uint32_t bytes)
{
    return t70_msdc_ns(s, (uint64_t)bytes * 8 >> MIN(2, 2 * extract32(s->regs[SDC_CFG / 4], 16, 2)));
}

static void t70_msdc_raise(T70Msdc *s, uint32_t events)
{
    s->regs[MSDC_INT / 4] |= events;
    qemu_set_irq(s->irq, !!(s->regs[MSDC_INT / 4] & s->regs[MSDC_INTEN / 4]));
}

static void t70_msdc_error(T70Msdc *s, uint32_t events, const char *what)
{
    qemu_log_mask(LOG_GUEST_ERROR, "t70-msdc: CMD%u: %s\n", s->last_cmd, what);
    s->errors++;
    t70_msdc_raise(s, events);
}

/* A card loses its state and returns to 3.3 V signalling with its supply. */
void t70_msdc_set_power(DeviceState *dev, unsigned vmch_mv, unsigned vmc_mv)
{
    T70Msdc *s = T70_MSDC(dev);
    BusChild *card = QTAILQ_FIRST(&BUS(&s->sdbus)->children);

    if (s->vmch_mv && !vmch_mv && card) {
        device_cold_reset(card->child);
        s->app = s->s18a = s->switching = s->low_voltage = s->dead = false;
    }
    s->vmch_mv = vmch_mv;
    s->vmc_mv = vmc_mv;
}

static bool t70_msdc_card_answers(T70Msdc *s)
{
    return s->vmch_mv >= 2700 && !s->dead && !s->switching &&
           (s->low_voltage ? s->vmc_mv >= 1700 && s->vmc_mv <= 1950 : s->vmc_mv >= 2700);
}

/*
 * One command to the card. QEMU's card has no CMD11, so the UHS-I voltage
 * switch is added here (SD Physical Layer 3.01, 4.2.4): S18A only for a card
 * still at 3.3 V, then the card holds CMD and DAT low until its clock returns.
 */
static size_t t70_msdc_send(T70Msdc *s, SDRequest *req, uint8_t *response)
{
    bool app = s->app;
    size_t len;

    s->app = false;
    if (!t70_msdc_card_answers(s) || t70_fault(&s->fault, T70_FAULT_SILENT)) {
        return 0;
    }
    if (req->cmd == 11 && !app && s->s18a) {
        s->s18a = false;
        s->switching = true;
        s->clock_off = s->regs[MSDC_CFG / 4] & CFG_CKPDN ? 0 : t70_msdc_now();
        stl_be_p(response, 0x300);      /* state ready, READY_FOR_DATA */
        return 4;
    }
    if (req->cmd == 21) {
        req->cmd = 19;                  /* the tuning block of a 4-bit bus */
    } else if (req->cmd == 32 || req->cmd == 33) {
        s->erase[req->cmd - 32] = req->arg;
    } else if (req->cmd == 38 && s->erase[1] - s->erase[0] > 2048) {
        /* QEMU fills the range block by block, which takes hours for a trim
         * of a whole card and would unsparse its file: erase the start only. */
        SDRequest end = { .cmd = 33, .arg = s->erase[0] + 2048 };

        sdbus_do_command(&s->sdbus, &end, response, 16);
    }
    len = sdbus_do_command(&s->sdbus, req, response, 16);
    s->app = req->cmd == 55 && len == 4;
    if (app && req->cmd == 41 && len == 4) {
        uint32_t ocr = ldl_be_p(response);

        s->s18a = s->uhs && !s->low_voltage && (ocr & (1U << 31)) && (req->arg & (1U << 24));
        stl_be_p(response, deposit32(ocr, 24, 1, s->s18a));
    } else if (!s->app && req->cmd != 13) {
        s->s18a = false;
    }
    return len;
}

/* The next buffer: descriptor mode walks struct mt_gpdma_desc and the
 * struct mt_bdma_desc list behind it, basic mode has MSDC_DMA_LEN bytes. */
static void t70_msdc_dma_next(T70Msdc *s)
{
    bool high = s->regs[MSDC_PATCH_BIT2 / 4] & PB2_SUPPORT_64G;
    uint32_t d[4];
    uint8_t sum = 0;

    for (unsigned i = 0; i < 1024 && s->dma && !s->buf_n &&
         (s->regs[MSDC_DMA_CTRL / 4] & DMA_DESCRIPTORS); i++) {
        if (address_space_read(&address_space_memory, s->desc, MEMTXATTRS_UNSPECIFIED, d, 16)) {
            s->dma = false;
            t70_msdc_error(s, INT_PROTECT, "descriptor outside memory");
            return;
        }
        if (!s->bd && !(le32_to_cpu(d[0]) & DESC_HWO)) {
            s->dma = false;             /* a descriptor software still owns */
            t70_msdc_raise(s, INT_DMAQ_EMPTY);
            return;
        }
        for (unsigned n = 0; n < 16; n++) {
            sum += ((uint8_t *)d)[n];
        }
        if ((s->regs[MSDC_DMA_CFG / 4] & DMA_CHECKSUM) && sum != 0xff) {
            s->dma = false;
            t70_msdc_error(s, s->bd ? INT_BDCSERR : INT_GPDCSERR, "descriptor checksum");
            return;
        }
        sum = 0;
        for (unsigned n = 0; n < 4; n++) {
            le32_to_cpus(&d[n]);
        }
        uint64_t next = d[1] | (high ? (uint64_t)extract32(d[0], 24, 4) << 32 : 0);
        uint64_t ptr = d[2] | (high ? (uint64_t)extract32(d[0], 28, 4) << 32 : 0);
        if (s->bd) {
            s->buf = ptr;
            s->buf_n = d[3] & (high ? 0xffffff : 0xffff);
            s->eol = d[0] & DESC_EOL;
            s->desc = s->eol ? s->gpd_next : next;
            s->bd = !s->eol;
        } else {
            s->gpd = s->desc;
            s->gpd_next = next;
            s->eol = !(d[0] & DESC_BDP);
            s->bd = !s->eol;
            s->desc = s->bd ? ptr : next;
            if (s->eol) {
                s->buf = ptr;
                s->buf_n = d[3] & 0xffff;
            }
        }
    }
}

/* Bytes of one buffer moved; the last one returns the GPD to software. */
static void t70_msdc_dma_advance(T70Msdc *s, uint32_t n)
{
    s->buf += n;
    s->buf_n -= n;
    if (s->buf_n) {
        return;
    }
    if (s->regs[MSDC_DMA_CTRL / 4] & DMA_DESCRIPTORS) {
        if (s->eol) {
            uint32_t info;

            address_space_read(&address_space_memory, s->gpd, MEMTXATTRS_UNSPECIFIED, &info, 4);
            info &= cpu_to_le32(~DESC_HWO);
            address_space_write(&address_space_memory, s->gpd, MEMTXATTRS_UNSPECIFIED, &info, 4);
        }
        t70_msdc_dma_next(s);
    } else if (s->regs[MSDC_DMA_CTRL / 4] & DMA_LASTBUF) {
        s->dma = false;
    } else {
        t70_msdc_raise(s, INT_DMAQ_EMPTY);      /* waits for RESUME */
    }
}

/* How many bytes can cross the bus now; 0 while the FIFO or DMA stalls it. */
static uint32_t t70_msdc_ready(T70Msdc *s)
{
    if (!(s->regs[MSDC_CFG / 4] & CFG_PIO)) {
        return s->dma ? MIN(s->left, MIN(s->buf_n, CHUNK_BYTES)) : 0;
    }
    return MIN(s->left, s->write ? fifo8_num_used(&s->fifo) : fifo8_num_free(&s->fifo));
}

static void t70_msdc_kick(T70Msdc *s)
{
    uint32_t n = s->left && !s->no_data ? t70_msdc_ready(s) : 0;

    if (n && !timer_pending(s->data)) {
        if (s->stalled) {
            s->bus = t70_msdc_now();
        }
        timer_mod(s->data, s->bus + t70_msdc_data_ns(s, n));
    }
    s->stalled = !n;
}

/* The host gives up on the data; a card ends a single block by itself. */
static void t70_msdc_drop_data(T70Msdc *s)
{
    SDRequest stop = { .cmd = 12 };
    uint8_t response[16];

    if (s->left && extract32(s->regs[SDC_CMD / 4], 11, 2) == 1) {
        sdbus_do_command(&s->sdbus, &stop, response, sizeof(response));
    }
    s->left = 0;
}

static void t70_msdc_abort(T70Msdc *s)
{
    timer_del(s->command);
    timer_del(s->data);
    s->phase = CMD_IDLE;
    t70_msdc_drop_data(s);
    s->buf_n = 0;
    s->dma = s->no_data = false;
    fifo8_reset(&s->fifo);
}

static void t70_msdc_move(T70Msdc *s, uint32_t n)
{
    bool pio = s->regs[MSDC_CFG / 4] & CFG_PIO;
    MemTxResult bad = MEMTX_OK;

    if (t70_fault(&s->fault, T70_FAULT_ERROR)) {
        t70_msdc_drop_data(s);
        t70_msdc_error(s, INT_DATCRCERR, "injected data CRC error");
        return;
    }
    if (s->write) {
        if (pio) {
            fifo8_pop_buf(&s->fifo, s->chunk, n);
        } else {
            bad = address_space_read(&address_space_memory, s->buf, MEMTXATTRS_UNSPECIFIED, s->chunk, n);
        }
        if (!bad) {
            sdbus_write_data(&s->sdbus, s->chunk, n);
            s->bytes_written += n;
        }
    } else {
        sdbus_read_data(&s->sdbus, s->chunk, n);
        if ((s->last_cmd == 19 || s->last_cmd == 21) && s->left == 64) {
            stw_le_p(s->chunk + 4, 0xccff);     /* wrong in QEMU, see the kernel's
                                                 * tuning_blk_pattern_4bit */
        }
        s->bytes_read += n;
        if (pio) {
            fifo8_push_all(&s->fifo, s->chunk, n);
        } else {
            bad = address_space_write(&address_space_memory, s->buf, MEMTXATTRS_UNSPECIFIED, s->chunk, n);
        }
    }
    if (bad) {
        s->dma = false;
        t70_msdc_error(s, INT_PROTECT, "data buffer outside memory");
        return;
    }
    s->left -= n;
    s->bus += t70_msdc_data_ns(s, n);
    if (!pio) {
        t70_msdc_dma_advance(s, n);
    }
    if (s->left) {
        t70_msdc_kick(s);
        return;
    }
    if (s->write) {
        s->busy = t70_msdc_now() + PROGRAM_NS;
    }
    if (extract32(s->regs[SDC_CMD / 4], 28, 2) == 1) {
        s->phase = CMD_AUTO12;
        timer_mod(s->command, t70_msdc_now() + t70_msdc_ns(s, 104));
    }
    if (!t70_fault(&s->fault, T70_FAULT_LOST)) {
        t70_msdc_raise(s, INT_XFER_COMPL | (pio ? 0 : INT_DXFER_DONE));
    }
}

/* The timer at the end of a FIFO load, of a buffer or of the data timeout. */
static void t70_msdc_data(void *opaque)
{
    T70Msdc *s = opaque;
    uint32_t n = t70_msdc_ready(s);

    if (s->no_data) {
        t70_msdc_drop_data(s);
        t70_msdc_error(s, INT_DATTMO, "no data from the card");
    } else if (n) {
        t70_msdc_move(s, n);
    }
}

/* PIO software polls faster than timers fire: what crossed the bus by now. */
static void t70_msdc_pio(T70Msdc *s)
{
    uint32_t n;

    if (!(s->regs[MSDC_CFG / 4] & CFG_PIO) || s->no_data || !timer_pending(s->data)) {
        return;
    }
    n = MIN(t70_msdc_ready(s), (t70_msdc_now() - s->bus) * FIFO_BYTES /
                               t70_msdc_data_ns(s, FIFO_BYTES)) & ~3;
    if (n) {
        timer_del(s->data);
        t70_msdc_move(s, n);
    }
}

/* The end of a command on the CMD line, one frame and its answer later. */
static void t70_msdc_answer(void *opaque)
{
    T70Msdc *s = opaque;
    uint32_t raw = s->regs[SDC_CMD / 4];
    SDRequest req = { .cmd = raw & 0x3f, .arg = s->regs[SDC_ARG / 4] };
    unsigned rsp = extract32(raw, 7, 3), app = s->app;
    uint8_t response[16] = {0};
    size_t len;

    if (s->phase == CMD_AUTO12) {
        s->phase = CMD_IDLE;
        req = (SDRequest){ .cmd = 12 };
        len = t70_msdc_send(s, &req, response);
        s->regs[SDC_ACMD_RESP / 4] = ldl_be_p(response);
        t70_msdc_raise(s, len == 4 ? INT_ACMDRDY : INT_ACMDTMO);
        return;
    }
    if (s->phase == CMD_BUSY) {
        s->phase = CMD_IDLE;
        t70_msdc_raise(s, INT_CMDRDY);
        return;
    }
    s->phase = CMD_IDLE;
    if (extract32(raw, 28, 2) == 2) {   /* auto CMD23 */
        SDRequest count = { .cmd = 23, .arg = s->regs[SDC_BLK_NUM / 4] };

        len = t70_msdc_send(s, &count, response);
        s->regs[SDC_ACMD_RESP / 4] = ldl_be_p(response);
        t70_msdc_raise(s, len == 4 ? INT_ACMDRDY : INT_ACMDTMO);
    }
    if (raw & CMD_STOP) {
        s->left = 0;
        timer_del(s->data);
    }
    len = t70_msdc_send(s, &req, response);
    if (rsp && len != (rsp == 2 ? 16 : 4)) {
        t70_msdc_error(s, len ? INT_RSPCRCERR : INT_CMDTMO, len ? "response length" : "no response");
        return;
    }
    if (len == 16) {
        for (unsigned i = 0; i < 4; i++) {      /* RESP3 has bits 127:96 */
            s->regs[SDC_RESP0 / 4 + i] = ldl_be_p(response + (3 - i) * 4);
        }
    } else if (len == 4) {
        s->regs[SDC_RESP0 / 4] = ldl_be_p(response);
    }
    /* Only the R3 answer of ACMD41 has no CRC. */
    if (rsp && rsp != 2 && (rsp == 3) != (app && req.cmd == 41)) {
        t70_msdc_error(s, INT_RSPCRCERR, "response type");
        return;
    }
    if (!(raw & CMD_DATA) && t70_fault(&s->fault, T70_FAULT_ERROR)) {
        t70_msdc_error(s, INT_RSPCRCERR, "injected response CRC error");
        return;
    }
    if (rsp == 7 && req.cmd != 7) {     /* an erase: 1 ms for each 4 MiB */
        s->busy = t70_msdc_now() + PROGRAM_NS +
                  (req.cmd == 38 ? MIN((s->erase[1] - s->erase[0]) >> 13, 250) * SCALE_MS : 0);
    }
    if (raw & CMD_DATA) {
        s->write = raw & CMD_WRITE;
        s->left = extract32(raw, 16, 12) * s->regs[SDC_BLK_NUM / 4];
        s->no_data = t70_fault(&s->fault, T70_FAULT_NO_DATA) ||
                     !(s->write ? sdbus_receive_ready(&s->sdbus) : sdbus_data_ready(&s->sdbus));
        fifo8_reset(&s->fifo);
        s->stalled = true;
        if (s->no_data) {               /* SDC_CFG_DTOC, units of 2^20 clocks */
            timer_mod(s->data, t70_msdc_now() + t70_msdc_ns(s,
                      (uint64_t)(extract32(s->regs[SDC_CFG / 4], 24, 8) + 1) << 20));
        }
        t70_msdc_kick(s);
    }
    if (rsp == 7 && (s->regs[MSDC_PATCH_BIT1 / 4] & PB1_BUSY_CHECK) && s->busy > t70_msdc_now()) {
        s->phase = CMD_BUSY;            /* CMDRDY waits for DAT0 */
        timer_mod(s->command, s->busy);
        return;
    }
    if ((raw & CMD_DATA) || !t70_fault(&s->fault, T70_FAULT_LOST)) {
        t70_msdc_raise(s, INT_CMDRDY);
    }
}

static void t70_msdc_command(T70Msdc *s, uint32_t raw)
{
    int64_t delay = t70_msdc_ns(s, extract32(raw, 7, 3) == 2 ? 200 : 112) +
                    t70_fault_late(&s->fault);

    if (s->phase != CMD_IDLE) {
        t70_msdc_error(s, 0, "issued over a running command");
    }
    s->commands++;
    s->last_cmd = raw & 0x3f;
    s->phase = CMD_SENT;
    timer_mod(s->command, t70_msdc_now() + delay);
}

static void t70_msdc_config(T70Msdc *s, uint32_t value)
{
    uint32_t old = s->regs[MSDC_CFG / 4];
    int64_t now = t70_msdc_now();

    if (value & CFG_RST) {
        t70_msdc_abort(s);
        s->reset = now + SETTLE_NS;
        s->stopped = 0;
    }
    if ((old ^ value) & CFG_CLOCK) {
        s->stable = now + CLOCK_NS;
    }
    if (s->switching && ((old ^ value) & CFG_CKPDN)) {
        if (!(value & CFG_CKPDN)) {
            s->clock_off = now;
        } else {                        /* 5 ms without clock, then 1.8 V */
            s->switching = false;
            s->low_voltage = true;
            s->dead = !s->clock_off || now - s->clock_off < 5 * SCALE_MS ||
                      s->vmc_mv < 1700 || s->vmc_mv > 1950;
            s->busy = now + SCALE_MS / 2;
        }
    }
    s->regs[MSDC_CFG / 4] = value & ~(CFG_RST | CFG_CKSTB);
    t70_msdc_kick(s);
}

static uint64_t t70_msdc_read(void *opaque, hwaddr off, unsigned size)
{
    T70Msdc *s = opaque;
    const uint32_t stats[] = { s->commands, s->bytes_read, s->errors, s->last_cmd,
                               s->left, s->bytes_written };
    int64_t now = t70_msdc_now();
    uint32_t value = s->regs[off / 4];

    if (off >= T70_STATS) {
        return off - T70_STATS < sizeof(stats) ? stats[(off - T70_STATS) / 4] : 0;
    }
    t70_msdc_pio(s);
    switch (off & ~3) {
    case MSDC_CFG:
        value |= (now < s->reset ? CFG_RST : 0) | (now >= s->stable ? CFG_CKSTB : 0);
        break;
    case MSDC_PS:
        value = s->switching || s->dead || !s->vmch_mv || !s->vmc_mv ? 0 :
                (uint32_t)sdbus_get_cmd_line(&s->sdbus) << 24 |
                (sdbus_get_dat_lines(&s->sdbus) & (now < s->busy ? 0xe : 0xf)) << 16;
        break;
    case MSDC_FIFOCS:
        value = fifo8_num_used(&s->fifo);
        if (!(s->regs[MSDC_CFG / 4] & CFG_PIO)) {
            value = s->write || s->no_data ? 0 : MIN(s->left, FIFO_BYTES);
        }
        value = (s->write ? value << 16 : value) | (now < s->cleared ? FIFOCS_CLR : 0);
        break;
    case MSDC_RXDATA:
        value = 0;
        for (unsigned i = 0; i < size && !fifo8_is_empty(&s->fifo); i++) {
            value |= (uint32_t)fifo8_pop(&s->fifo) << (i * 8);
        }
        t70_msdc_kick(s);
        return value;
    case SDC_STS:
        value = (value & (1U << 30)) | (s->phase == CMD_SENT || s->phase == CMD_AUTO12) << 1 |
                (s->phase != CMD_IDLE || s->left || now < s->busy);
        break;
    case MSDC_DMA_CA:
        value = s->buf;
        break;
    case MSDC_DMA_CTRL:
        value |= now < s->stopped ? DMA_STOP : 0;
        break;
    case MSDC_DMA_CFG:
        value |= s->dma;
        break;
    }
    return extract32(value, (off & 3) * 8, size * 8);
}

static void t70_msdc_write(void *opaque, hwaddr off, uint64_t value, unsigned size)
{
    T70Msdc *s = opaque;
    uint32_t *reg = &s->regs[off / 4];

    if ((off & ~3) == MSDC_TXDATA) {
        for (unsigned i = 0; i < size && !fifo8_is_full(&s->fifo); i++) {
            fifo8_push(&s->fifo, value >> (i * 8));
        }
        t70_msdc_kick(s);
        return;
    }
    value = deposit32(*reg, (off & 3) * 8, size * 8, value);
    switch (off & ~3) {
    case MSDC_CFG:
        t70_msdc_config(s, value);
        return;
    case MSDC_INT:                      /* write one to clear */
        if (!(s->fault & T70_FAULT_STUCK_IRQ)) {
            *reg &= ~value;
        }
        t70_msdc_raise(s, 0);
        return;
    case MSDC_FIFOCS:
        if (value & FIFOCS_CLR) {
            fifo8_reset(&s->fifo);
            s->cleared = t70_msdc_now() + SETTLE_NS;
        }
        return;
    case MSDC_DMA_CTRL:
        *reg = value & ~(DMA_START | DMA_STOP | DMA_RESUME);
        if (value & DMA_STOP) {
            s->dma = false;
            s->buf_n = 0;
            if (!s->no_data) {
                timer_del(s->data);
            }
            s->stopped = t70_fault(&s->fault, T70_FAULT_STUCK_STOP) ? INT64_MAX :
                         t70_msdc_now() + SETTLE_NS;
        } else if (value & (DMA_START | DMA_RESUME)) {
            s->dma = true;
            s->desc = s->buf = s->regs[MSDC_DMA_SA / 4] | (uint64_t)(s->regs[DMA_SA_H4BIT / 4] & 0xf) << 32;
            s->buf_n = value & DMA_DESCRIPTORS ? 0 : s->regs[MSDC_DMA_LEN / 4];
            s->bd = false;
            t70_msdc_dma_next(s);
            t70_msdc_kick(s);
        }
        return;
    case MSDC_DMA_CFG:
        value &= ~1U;
        break;
    }
    *reg = value;
    if ((off & ~3) == SDC_CMD) {
        t70_msdc_command(s, value);
    }
    t70_msdc_raise(s, 0);
}

static const MemoryRegionOps t70_msdc_ops = {
    .read = t70_msdc_read,
    .write = t70_msdc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static void t70_msdc_reset(DeviceState *dev)
{
    T70Msdc *s = T70_MSDC(dev);

    t70_msdc_abort(s);
    memset(s->regs, 0, sizeof(s->regs));
    s->stable = s->reset = s->stopped = s->cleared = s->busy = 0;
    s->app = s->s18a = s->switching = s->low_voltage = s->dead = false;
    t70_msdc_raise(s, 0);
}

static void t70_msdc_init(Object *obj)
{
    T70Msdc *s = T70_MSDC(obj);

    memory_region_init_io(&s->mmio, obj, &t70_msdc_ops, s, TYPE_T70_MSDC, 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    qbus_init(&s->sdbus, sizeof(s->sdbus), TYPE_T70_SD_BUS, DEVICE(obj), "sd-bus");
    object_property_add_uint32_ptr(obj, "fault", &s->fault, OBJ_PROP_FLAG_READWRITE);
    fifo8_create(&s->fifo, FIFO_BYTES);
    s->command = timer_new_ns(QEMU_CLOCK_VIRTUAL, t70_msdc_answer, s);
    s->data = timer_new_ns(QEMU_CLOCK_VIRTUAL, t70_msdc_data, s);
    s->vmch_mv = s->vmc_mv = 3300;      /* until a PMIC model says otherwise */
}

static const Property t70_msdc_properties[] = {
    DEFINE_PROP_UINT32("source-hz", T70Msdc, source_hz, 200000000),
    DEFINE_PROP_UINT32("speed", T70Msdc, speed, 1),     /* times real time */
    DEFINE_PROP_BOOL("uhs", T70Msdc, uhs, true),
};

static void t70_msdc_class_init(ObjectClass *klass, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), t70_msdc_reset);
    device_class_set_props(DEVICE_CLASS(klass), t70_msdc_properties);
}

static const TypeInfo t70_msdc_types[] = {
    {
        .name = TYPE_T70_MSDC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(T70Msdc),
        .instance_init = t70_msdc_init,
        .class_init = t70_msdc_class_init,
    },
    {
        .name = TYPE_T70_SD_BUS,
        .parent = TYPE_SD_BUS,
        .instance_size = sizeof(SDBus),
    },
};
DEFINE_TYPES(t70_msdc_types)
