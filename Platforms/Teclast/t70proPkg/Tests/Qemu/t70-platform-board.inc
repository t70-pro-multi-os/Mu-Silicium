/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Platform devices of the Teclast T70 Pro (MT6789 with PMIC MT6366) for the
 * t70-test board: PMIC behind PWRAP, GPIO, EINT and keypad, the I2C
 * controllers with their chips, clock gates, bus protection and power domains,
 * ADC and thermal sensors, CPU frequency mailbox.
 *
 * Every device follows the stock driver, device tree or part datasheet named
 * next to it; reset is the state LK hands over. State that other models read
 * (SPM, INFRACFG_AO, TOPCKGEN) stays in s->registers at the real offsets.
 * Stimuli and fault switches are properties of the machine object: QMP
 * qom-set /machine <name>. A fault word is read as in t70-msdc.c: bits 7:0
 * kind (1 no answer, 2 late answer, 4 stuck interrupt, 8 NACK or error), bits
 * 15:8 how often (0 = until cleared), bits 31:16 delay in ms for "late".
 */
#include <math.h>
#include <libfdt.h>
#include "qemu/cutils.h"
#include "qemu/timer.h"
#include "system/rtc.h"
#include "system/runstate.h"
#include "system/watchdog.h"

bool t70_fault(uint32_t *fault, unsigned what);
int64_t t70_fault_late(uint32_t *fault);
void t70_msdc_set_power(DeviceState *dev, unsigned vmch_mv, unsigned vmc_mv);

enum { T70P_SILENT = 1, T70P_LATE = 2, T70P_STUCK = 4, T70P_NACK = 8 };
#define T70P_US 1000LL
#define T70P_MS 1000000LL
#define T70P_PINS 188
#define T70P_EINTS 160
#define T70P_BUSES 10

typedef struct T70pChip T70pChip;
struct T70pChip {
    uint8_t bus, addr;
    /* One message to the chip; false = no acknowledge. */
    bool (*write)(T70pChip *c, const uint8_t *data, unsigned n);
    bool (*read)(T70pChip *c, uint8_t *data, unsigned n);
    void (*reset)(T70pChip *c);
    uint8_t reg[256], pointer;
};

typedef struct {
    uint32_t reg[0x100 / 4], dma[0x80 / 4];
    uint8_t fifo[64];
    unsigned fifo_n, fifo_pos;
    uint32_t transfers, nacks;
} T70pI2c;

static struct {
    T70Test *s;
    DeviceState *gic;
    uint32_t epoch;
    /* PWRAP, PMIC */
    uint32_t pwrap_fsm, pwrap_rdata, pwrap_wdata;
    uint16_t rtc_shadow[31];
    uint32_t rtc_dirty;
    int64_t rtc_offset;
    bool sc_detected;
    QEMUTimer *rtc_tick, *scan, *wdt;
    uint32_t wdt_mode, wdt_length, wdt_sta, dvfsrc_fault;
    int32_t vcorefs;
    uint64_t trace_count;
    bool wdt_warned;
    /* GPIO, EINT, keypad */
    uint8_t pad[T70P_PINS];
    uint32_t eint_want[5], eint_in[5], eint_latch[5], eint_mask[5];
    uint32_t eint_sens[5], eint_pol[5], eint_soft[5], eint_dom[5];
    uint32_t eint_seq[T70P_EINTS];
    uint8_t eint_dbnc[T70P_EINTS];
    /* I2C */
    T70pI2c i2c[T70P_BUSES];
    /* stimuli */
    int32_t power_key, home_key, lid_closed, vbus_mv, typec, vbus_source;
    int32_t battery_mv, battery_ma, battery_dc, board_dc, soc_dc, pad_set;
    /* ADC, thermal controllers, MCUPM mailbox */
    uint32_t auxadc_con1, auxadc_dat[16], auxadc_busy, auxadc_misc;
    uint16_t board_mv[166]; /* -40 to 125 C, one sample per degree */
    uint8_t lvts_device[4][0x100];
    int64_t lvts_due[4];
    uint32_t csram[0x10000 / 4];
    /* fault switches */
    uint32_t pmic_fault, adc_fault, eint_fault, i2c_fault, i2c_fault_at;
    uint32_t spm_fault, thermal_fault, dvfs_fault;
    /* accesses nobody of this file answers */
    GHashTable *trace;
    char *trace_path;
} t70p;

static void t70p_eint_input(unsigned eint, bool level);
static void t70p_pad(unsigned pin, bool level);
static void t70p_charger_input(void);

static void t70p_irq(unsigned gsiv, bool level)
{
    qemu_set_irq(qdev_get_gpio_in(t70p.gic, gsiv - 32), level);
}

typedef struct {
    QEMUTimer *timer;
    void (*fn)(uint32_t a, uint32_t b);
    uint32_t a, b, epoch;
} T70pEvent;

static void t70p_event(void *opaque)
{
    T70pEvent *e = opaque;

    if (e->epoch == t70p.epoch) {
        e->fn(e->a, e->b);
    }
    timer_free(e->timer);
    g_free(e);
}

/* Hardware that takes time: fn runs later; a machine reset drops it. */
static void t70p_after(int64_t ns, void (*fn)(uint32_t, uint32_t), uint32_t a,
                       uint32_t b)
{
    T70pEvent *e = g_new(T70pEvent, 1);

    *e = (T70pEvent){ NULL, fn, a, b, t70p.epoch };
    e->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, t70p_event, e);
    timer_mod(e->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
}

/*
 * PMIC MT6366. Interrupt tree of stock mt6358-irq.c and mfd/mt6366/core.h:
 * per group enable registers (+2 set, +4 clear), mask registers, status
 * (write 1 clears) and raw status; TOP_INT_STATUS0 0x19e has one bit per
 * group; the INT pin is EINT 137, active high.
 */
static const struct {
    uint16_t en, sta;
    uint8_t regs, top, base;
} t70p_pmic_groups[] = {
    { 0x1318, 0x1324, 1, 0, 0 },   /* BUCK */
    { 0x1a50, 0x1a68, 2, 1, 16 },  /* LDO */
    { 0x0910, 0x091c, 1, 2, 48 },  /* PSC: keys, charger detect */
    { 0x052e, 0x053a, 1, 3, 64 },  /* SCK: RTC */
    { 0x0c32, 0x0c4a, 2, 4, 80 },  /* BM: gauge */
    { 0x0f92, 0x0f9e, 1, 5, 112 }, /* HK: AUXADC thresholds */
    { 0x2228, 0x2234, 1, 7, 128 }, /* AUD */
    { 0x0188, 0x0194, 1, 8, 144 }, /* MISC */
};

static void t70p_pmic_line(void)
{
    T70Test *s = t70p.s;
    unsigned top = 0;

    for (unsigned g = 0; g < ARRAY_SIZE(t70p_pmic_groups); g++) {
        unsigned n = t70p_pmic_groups[g].regs, en = t70p_pmic_groups[g].en;

        for (unsigned i = 0; i < n; i++) {
            if (s->pmic[t70p_pmic_groups[g].sta + 2 * i] &
                ~s->pmic[en + 6 * (n + i)]) {
                top |= 1U << t70p_pmic_groups[g].top;
            }
        }
    }
    s->pmic[0x19e] = top;
    t70p_eint_input(137, top || (t70p.pmic_fault & T70P_STUCK));
}

/* A source changes level: the raw bit follows, the status bit latches while
 * the source is enabled. */
static void t70p_pmic_event(unsigned irq, bool level)
{
    T70Test *s = t70p.s;

    for (unsigned g = 0; g < ARRAY_SIZE(t70p_pmic_groups); g++) {
        unsigned n = t70p_pmic_groups[g].regs;
        unsigned at = irq - t70p_pmic_groups[g].base;
        unsigned sta = t70p_pmic_groups[g].sta + at / 16 * 2;
        uint16_t bit = 1U << (at % 16);

        if (irq < t70p_pmic_groups[g].base || at >= 16 * n) {
            continue;
        }
        s->pmic[sta + 2 * n] = (s->pmic[sta + 2 * n] & ~bit) | (level ? bit : 0);
        if (level && (s->pmic[t70p_pmic_groups[g].en + at / 16 * 6] & bit)) {
            s->pmic[sta] |= bit;
        }
    }
    t70p_pmic_line();
}

static bool t70p_pmic_irq_write(unsigned reg, uint16_t value)
{
    T70Test *s = t70p.s;

    for (unsigned g = 0; g < ARRAY_SIZE(t70p_pmic_groups); g++) {
        unsigned n = t70p_pmic_groups[g].regs, en = t70p_pmic_groups[g].en;
        unsigned sta = t70p_pmic_groups[g].sta;

        if (reg >= en && reg < en + 12 * n) {
            unsigned alias = (reg - en) % 6, target = reg - alias;

            s->pmic[target] = alias == 2 ? s->pmic[target] | value :
                              alias == 4 ? s->pmic[target] & ~value : value;
        } else if (reg >= sta && reg < sta + 2 * n) {
            s->pmic[reg] &= ~value;
        } else if (reg < sta + 2 * n || reg >= sta + 4 * n) {
            continue;
        }
        t70p_pmic_line();
        return true;
    }
    return false;
}

/*
 * Regulators of stock mt6358-regulator.c with the MT6366 list: enable bit 0
 * of the first register, the rail reported in the second (bucks and SRAM
 * LDOs: DBG1 bit 0 and the live selector in DBG0, other LDOs: CON1 bit 15).
 */
static const struct {
    uint16_t en, sta, vsel;
    uint8_t bit, da;
} t70p_rails[] = {
    { 0x1388, 0x13a0, 0x13a6, 0, 0 },  /* VPROC11 */
    { 0x1408, 0x1420, 0x1426, 0, 0 },  /* VPROC12 */
    { 0x1488, 0x14a0, 0x14aa, 0, 0 },  /* VCORE */
    { 0x1508, 0x1520, 0x1526, 0, 0 },  /* VGPU */
    { 0x1588, 0x15a0, 0x15a6, 0, 0 },  /* VMODEM */
    { 0x1608, 0x1620, 0x1626, 0, 0 },  /* VDRAM1 */
    { 0x1688, 0x16a0, 0x16ae, 0, 0 },  /* VS1 */
    { 0x1708, 0x1720, 0x172e, 0, 0 },  /* VS2 */
    { 0x1788, 0x1794, 0x178a, 0, 0 },  /* VPA */
    { 0x1b46, 0x1b62, 0x1bee, 0, 8 },  /* VSRAM_PROC11 */
    { 0x1b88, 0x1ba4, 0x1bf0, 0, 8 },  /* VSRAM_PROC12 */
    { 0x1ba6, 0x1bc2, 0x1bf2, 0, 8 },  /* VSRAM_OTHERS */
    { 0x1bc8, 0x1be4, 0x1bf4, 0, 8 },  /* VSRAM_GPU */
    { 0x1c9c, 0x1cb8, 0x1bf8, 0, 8 },  /* VSRAM_CORE */
    { 0x1a88, 0x1a96, 0, 15 },         /* VXO22 */
    { 0x1a9c, 0x1aaa, 0, 15 },         /* VA12 */
    { 0x1ab0, 0x1abe, 0, 15 },         /* VAUX18 */
    { 0x1ac4, 0x1ad2, 0, 15 },         /* VAUD28 */
    { 0x1ad8, 0x1ae6, 0, 15 },         /* VIO28 */
    { 0x1aec, 0x1afa, 0, 15 },         /* VIO18 */
    { 0x1b08, 0x1b16, 0, 15 },         /* VDRAM2 */
    { 0x1b1c, 0x1b2a, 0, 15 },         /* VEMC */
    { 0x1b30, 0x1b40, 0, 15 },         /* VUSB */
    { 0x1c08, 0x1c16, 0, 15 },         /* VFE28 */
    { 0x1c1c, 0x1c2a, 0, 15 },         /* VRF18 */
    { 0x1c30, 0x1c3e, 0, 15 },         /* VRF12 */
    { 0x1c44, 0x1c52, 0, 15 },         /* VEFUSE */
    { 0x1c58, 0x1c66, 0, 15 },         /* VCN18 */
    { 0x1cc4, 0x1cd2, 0, 15 },         /* VMC */
    { 0x1cd8, 0x1ce6, 0, 15 },         /* VMCH */
    { 0x1d08, 0x1d16, 0, 15 },         /* VIBR */
    { 0x1d1c, 0x1d2c, 0, 15 },         /* VCN33, Bluetooth request */
    { 0x1d2a, 0x1d2c, 0, 15 },         /* VCN33, Wi-Fi request */
    { 0x1d48, 0x1d56, 0, 15 },         /* VSIM1 */
    { 0x1d5c, 0x1d6a, 0, 15 },         /* VSIM2 */
    { 0x1d88, 0x1d96, 0, 15 },         /* VCN28 */
    { 0x1d9e, 0x1dac, 0, 15 },         /* VBIF28 */
};

/* The rails follow their enable bits; the SD card gets VMCH and VMC with the
 * voltages of the stock tables vmch_voltages and vmc_voltages. */
static void t70p_rails_settle(uint32_t a, uint32_t b)
{
    static const uint16_t vmch[8] = { [2] = 2900, [3] = 3000, [5] = 3300 };
    static const uint16_t vmc[16] = { [4] = 1800, [10] = 2900, [11] = 3000,
                                      [13] = 3300 };
    T70Test *s = t70p.s;
    unsigned mch, mc;

    for (unsigned i = 0; i < ARRAY_SIZE(t70p_rails); i++) {
        s->pmic[t70p_rails[i].sta] &= ~(1U << t70p_rails[i].bit);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_rails); i++) {
        bool on = s->pmic[t70p_rails[i].en] & 1;

        if (on) {
            s->pmic[t70p_rails[i].sta] |= 1U << t70p_rails[i].bit;
        }
        if (t70p_rails[i].vsel) {
            unsigned dbg0 = t70p_rails[i].sta - 2;

            s->pmic[dbg0] = deposit32(s->pmic[dbg0], t70p_rails[i].da, 7,
                                      on ? s->pmic[t70p_rails[i].vsel] : 0);
        }
    }
    /* VMCH_EINT 0x1d70 (stock regulators vmch_eint_high and _low): with bit 0
     * the rail drops while the card-detect input has the level of bit 2. The
     * stock tree feeds the card from vmch_eint_low and reads the switch high
     * with a card (msdc1 vmmc-supply, cd-gpios). */
    if ((s->pmic[0x1d70] & 1) && !!(s->pmic[0x1d70] & 4) == t70p.pad[7]) {
        s->pmic[0x1ce6] &= 0x7fff;
    }
    mch = s->pmic[0x1ce6] >> 15 ? vmch[s->pmic[0x1e48] >> 8 & 7] : 0;
    mc = s->pmic[0x1cd2] >> 15 ? vmc[s->pmic[0x1e4c] >> 8 & 15] : 0;
    if (s->msdc) {
        t70_msdc_set_power(s->msdc, mch, mc ? mc + (s->pmic[0x1e4c] & 15) * 10
                                              : 0);
    }
}

/*
 * AUXADC of stock mt635x-auxadc.c: a bit in RQST0 0x1108 starts channel n,
 * the result appears in ADCn 0x1088 + 2n with bit 15 = ready. Channels 0, 7,
 * 9 and 10 have 15 bits, the others 12; full scale is 1.8 V.
 */
static unsigned t70p_adc_value(unsigned channel)
{
    /* Battery NTC 10 kOhm (B 3435) against 16.9 kOhm to VBIF28, read 2:1. */
    double ntc = 10000 * exp(3435 * (1 / (273.15 + t70p.battery_dc / 10.0) -
                                     1 / 298.15));

    switch (channel) {
    case 0:  /* battery, read 3:1 */
        return t70p.battery_mv * 32768 / 5400;
    case 2:  /* charger input behind 330 kOhm / 39 kOhm */
        return MIN(4095, t70p.vbus_mv * 39 / 369 * 4096 / 1800);
    case 3:
        return 2800 * ntc / (ntc + 16900) / 2 * 4096 / 1800;
    case 11: /* VBIF28, read 2:1 */
        return 1400 * 4096 / 1800;
    default:
        return channel == 7 || channel == 9 || channel == 10 ? 0x4000 : 0x800;
    }
}

static void t70p_adc_done(uint32_t channel, uint32_t b)
{
    t70p.s->pmic[0x1088 + 2 * channel] = 0x8000 | t70p_adc_value(channel);
}

static void t70p_adc_request(uint16_t value)
{
    for (unsigned n = 0; n < 12; n++) {
        bool wide = n == 0 || n == 7 || n == 9 || n == 10;
        int64_t late;

        if (!(value >> n & 1)) {
            continue;
        }
        t70p.s->pmic[0x1088 + 2 * n] &= 0x7fff;
        if (t70_fault(&t70p.adc_fault, T70P_SILENT)) {
            continue;
        }
        late = t70_fault_late(&t70p.adc_fault);
        t70p_after(late ?: (wide ? 1300 : 300) * T70P_US, t70p_adc_done, n, 0);
    }
}

/* Gauge latch of FGADC_CON1 0xd0a: SW_READ_PRE (bit 0) latches the counters
 * and raises LATCHDATA_ST (bit 15), SW_CLEAR (bit 3) drops it. The current in
 * 0xd8a counts 0.763 mA at the 5 mOhm shunt, positive while charging. */
static void t70p_gauge_latch(uint32_t set, uint32_t b)
{
    T70Test *s = t70p.s;

    if (set) {
        s->pmic[0xd8a] = (int16_t)(t70p.battery_ma * 1000 / 763);
    }
    s->pmic[0xd0a] = (s->pmic[0xd0a] & 0x7fff) | (set ? 0x8000 : 0);
}

/* OTP of stock mt6358-efuse: a toggle of the trigger 0x39a reads the word at
 * address 0x38a into 0x3a2; 0x3a4 bit 0 is busy meanwhile. The words are
 * those of an untrimmed part: no dump of the tablet's fuses exists. */
static void t70p_otp_done(uint32_t a, uint32_t b)
{
    t70p.s->pmic[0x3a2] = 0;
    t70p.s->pmic[0x3a4] &= ~1;
}

/*
 * RTC at 0x588 (stock rtc-mt6397.c, MT6358 layout): writes reach the clock
 * with WRTGR 0x5c2, BBPU bit 6 is busy for three 32 kHz cycles, BBPU takes a
 * write only with key 0x43. The time counts from -rtc base.
 */
enum { RTC_BBPU, RTC_IRQ_STA, RTC_IRQ_EN, RTC_CII_EN, RTC_AL_MASK, RTC_TC_SEC,
       RTC_AL_SEC = 12, RTC_WRTGR = 29 };

static time_t t70p_rtc_host(void)
{
    struct tm tm;

    qemu_get_timedate(&tm, 0);
    return mktimegm(&tm);
}

static void t70p_rtc_fields(time_t at, uint16_t *field)
{
    struct tm tm;

    gmtime_r(&at, &tm);
    field[0] = tm.tm_sec;
    field[1] = tm.tm_min;
    field[2] = tm.tm_hour;
    field[3] = tm.tm_mday;
    field[4] = tm.tm_wday;
    field[5] = tm.tm_mon + 1;
    field[6] = tm.tm_year - 68; /* years since 1968 */
}

static void t70p_rtc_busy_end(uint32_t a, uint32_t b)
{
    t70p.s->pmic[0x588] &= ~0x40;
}

static void t70p_rtc_arm(void)
{
    if (t70p.s->pmic[0x58c] & 1) {
        timer_mod(t70p.rtc_tick, (qemu_clock_get_ns(rtc_clock) /
                                  NANOSECONDS_PER_SECOND + 1) *
                                 NANOSECONDS_PER_SECOND);
    } else {
        timer_del(t70p.rtc_tick);
    }
}

static void t70p_rtc_second(void *opaque)
{
    static const uint16_t width[7] = { 0x3f, 0x3f, 0x1f, 0x1f, 7, 0xf, 0x7f };
    T70Test *s = t70p.s;
    uint16_t now[7];
    bool match = true;

    t70p_rtc_fields(t70p_rtc_host() + t70p.rtc_offset, now);
    for (unsigned i = 0; i < 7; i++) {
        if (!(s->pmic[0x590] >> i & 1) &&
            (s->pmic[0x5a0 + 2 * i] & width[i]) != now[i]) {
            match = false;
        }
    }
    if (match) {
        s->pmic[0x58a] |= 1;
        if (s->pmic[0x58c] & 4) { /* one shot */
            s->pmic[0x58c] &= ~1;
        }
        t70p_pmic_event(64, true);
        t70p_pmic_event(64, false);
    }
    t70p_rtc_arm();
}

static void t70p_rtc_write(unsigned index, uint16_t value)
{
    T70Test *s = t70p.s;

    if (index == RTC_IRQ_STA || (index == RTC_BBPU && value >> 8 != 0x43)) {
        return;
    }
    if (index != RTC_WRTGR) {
        t70p.rtc_shadow[index] = value;
        t70p.rtc_dirty |= 1U << index;
        return;
    }
    if (t70p.rtc_dirty & (0x7f << RTC_TC_SEC)) {
        uint16_t field[7];
        struct tm tm = { 0 };

        t70p_rtc_fields(t70p_rtc_host() + t70p.rtc_offset, field);
        for (unsigned i = 0; i < 7; i++) {
            if (t70p.rtc_dirty >> (RTC_TC_SEC + i) & 1) {
                field[i] = t70p.rtc_shadow[RTC_TC_SEC + i];
            }
        }
        tm.tm_sec = field[0];
        tm.tm_min = field[1];
        tm.tm_hour = field[2];
        tm.tm_mday = field[3];
        tm.tm_mon = field[5] - 1;
        tm.tm_year = field[6] + 68;
        t70p.rtc_offset = mktimegm(&tm) - t70p_rtc_host();
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p.rtc_shadow); i++) {
        if (!(t70p.rtc_dirty >> i & 1)) {
            continue;
        }
        if (i == RTC_BBPU) {
            /* RELOAD (bit 5) acts once; CBUSY is not writable. */
            s->pmic[0x588] = t70p.rtc_shadow[i] & 0x1f;
        } else if (i < RTC_TC_SEC || i >= RTC_AL_SEC) {
            s->pmic[0x588 + 2 * i] = t70p.rtc_shadow[i];
        }
    }
    t70p.rtc_dirty = 0;
    s->pmic[0x588] |= 0x40;
    t70p_after(92 * T70P_US, t70p_rtc_busy_end, 0, 0);
    t70p_rtc_arm();
}

/* Keys of stock mtk-pmic-keys.c: TOPSTATUS 0x28 bit 1 (power) and bit 3
 * (home) read 1 while released; press and release have their own source. */
static void t70p_key_settle(uint32_t key, uint32_t pressed)
{
    uint16_t bit = key ? 8 : 2;

    if (!(t70p.s->pmic[0x28] & bit) == !!pressed) {
        return;
    }
    t70p.s->pmic[0x28] = (t70p.s->pmic[0x28] & ~bit) | (pressed ? 0 : bit);
    t70p_pmic_event(48 + key, pressed);
    t70p_pmic_event(50 + key, !pressed);
}

static void t70p_keys_changed(void)
{
    /* Both keys pass the 32 ms debounce of the PMIC. */
    t70p_after(32 * T70P_MS, t70p_key_settle, 0, !!t70p.power_key);
    t70p_after(32 * T70P_MS, t70p_key_settle, 1, !!t70p.home_key);
}

static uint16_t t70p_pmic_read(unsigned reg)
{
    T70Test *s = t70p.s;
    uint16_t value = s->pmic[reg];

    if (reg >= 0x592 && reg <= 0x59e) {
        uint16_t field[7];

        t70p_rtc_fields(t70p_rtc_host() + t70p.rtc_offset, field);
        return field[(reg - 0x592) / 2];
    }
    if (reg == 0x58a) {
        s->pmic[reg] = 0; /* read clears */
    }
    return value;
}

static void t70p_pmic_write(unsigned reg, uint16_t value)
{
    T70Test *s = t70p.s;
    uint16_t old = s->pmic[reg];

    if (t70p_pmic_irq_write(reg, value)) {
        return;
    }
    if (reg >= 0x588 && reg <= 0x5c4) {
        t70p_rtc_write((reg - 0x588) / 2, value);
        return;
    }
    switch (reg) {
    case 0x1088 ... 0x109e: /* ADC results */
    case 0x3a2:
    case 0x3a4:
        return;
    case 0x1108:
        t70p_adc_request(value);
        return;
    case 0xd0a:
        s->pmic[reg] = (old & 0x8000) | (value & 0x7fff);
        if (value & 1) {
            t70p_after(100 * T70P_US, t70p_gauge_latch, 1, 0);
        }
        if (value & 8) {
            t70p_after(100 * T70P_US, t70p_gauge_latch, 0, 0);
        }
        return;
    case 0x39a:
        if ((old ^ value) & 1) {
            s->pmic[0x3a4] |= 1;
            t70p_after(100 * T70P_US, t70p_otp_done, 0, 0);
        }
        break;
    case 0x1726: /* VS2 voter: set, clear */
        s->pmic[0x1724] |= value;
        return;
    case 0x1728:
        s->pmic[0x1724] &= ~value;
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_rails); i++) {
        /* OP_EN and OP_CFG of a buck or LDO block, each with +2 set and +4
         * clear (stock mt6358-regulator.h). */
        unsigned span = t70p_rails[i].sta - t70p_rails[i].en;
        unsigned first = t70p_rails[i].en + (span == 0x18 ? 8 : 2);
        unsigned alias = (reg - first) % 6;

        if ((span == 0x18 || span == 0xe) && reg >= first && reg < first + 12 &&
            alias) {
            s->pmic[reg - alias] = alias == 2 ? s->pmic[reg - alias] | value
                                              : s->pmic[reg - alias] & ~value;
            return;
        }
    }
    s->pmic[reg] = value;
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_rails); i++) {
        if (reg == t70p_rails[i].en || reg == t70p_rails[i].vsel ||
            reg == 0x1e48 || reg == 0x1e4c || reg == 0x1d70) {
            /* Soft start of a rail, slew of a selector. */
            t70p_after(240 * T70P_US, t70p_rails_settle, 0, 0);
            break;
        }
    }
}

/* PWRAP: one command at a time, as stock pwrap_read16 and pwrap_write16
 * drive it (idle, request, wait for valid clear). INIT_DONE2 0x000 is set by
 * the boot loader; the stock probe starts the wrapper again without it. */
static void t70p_pwrap_done(uint32_t command, uint32_t data)
{
    unsigned reg = command & 0xfffe;

    if (command & (1U << 29)) {
        t70p_pmic_write(reg, data);
        t70p.pwrap_fsm = 0;
    } else {
        t70p.pwrap_rdata = t70p_pmic_read(reg);
        t70p.pwrap_fsm = 6;
    }
}

static bool t70p_pwrap_write(hwaddr off, uint64_t value)
{
    int64_t late;

    switch (off) {
    case 0x26884:
        t70p.pwrap_wdata = value;
        return true;
    case 0x26880:
        if (t70p.pwrap_fsm) {
            return true;
        }
        t70p.pwrap_fsm = 2;
        if (!t70_fault(&t70p.pmic_fault, T70P_SILENT)) {
            late = t70_fault_late(&t70p.pmic_fault);
            t70p_after(late ?: 20 * T70P_US, t70p_pwrap_done, value,
                       t70p.pwrap_wdata);
        }
        return true;
    case 0x268a4:
        if ((value & 1) && t70p.pwrap_fsm == 6) {
            t70p.pwrap_fsm = 0;
        }
        return true;
    case 0x26000:
        value &= 1;
        /* fall through */
    case 0x263e4:
    case 0x26450:
        t70_put(t70p.s, off, value);
        return true;
    }
    return false;
}

static bool t70p_pwrap_read(hwaddr off, uint64_t *value)
{
    if (off == 0x26894) {
        *value = t70p.pwrap_rdata;
    } else if (off == 0x268a8) {
        *value = (1U << 15) | (t70p.pwrap_fsm << 1);
    } else if (off == 0x26000 || off == 0x263e4 || off == 0x26450) {
        *value = t70_reg(t70p.s, off);
    } else {
        return false;
    }
    return true;
}

static void t70p_pmic_reset(void)
{
    /* What stays on after preloader and LK (regulator states of the running
     * stock system): selector of each rail, then its enable bit. */
    static const uint16_t on[][2] = {
        { 0x13a6, 0x2c }, { 0x1388, 1 }, { 0x1426, 0x23 }, { 0x1408, 1 },
        { 0x14aa, 0x24 }, { 0x1488, 1 }, { 0x1526, 0x32 }, { 0x1508, 1 },
        { 0x15a6, 0x34 }, { 0x1588, 1 }, { 0x1626, 0x64 }, { 0x1608, 1 },
        { 0x16ae, 0x50 }, { 0x1688, 1 }, { 0x172e, 0x44 }, { 0x1708, 1 },
        { 0x1bee, 0x3c }, { 0x1b46, 1 }, { 0x1bf0, 0x28 }, { 0x1b88, 1 },
        { 0x1bf2, 0x28 }, { 0x1ba6, 1 }, { 0x1bf4, 0x32 }, { 0x1bc8, 1 },
        { 0x1bf8, 0x2c }, { 0x1c9c, 1 }, { 0x1a88, 1 }, { 0x1a9c, 1 },
        { 0x1ab0, 1 }, { 0x1ac4, 1 }, { 0x1ad8, 1 }, { 0x1aec, 1 },
        { 0x1b08, 1 }, { 0x1b30, 1 }, { 0x1c58, 1 }, { 0x1d88, 1 },
        { 0x1d9e, 1 },
        { 0x1e48, 0x300 }, { 0x1e4c, 0xb00 }, /* SD rails off, 3.0 V */
        { 0x1a50, 0xe7ff }, { 0x1a56, 0x7fff }, /* LDO over-current sources */
        { 0x000a, 0x6620 },  /* SWCID: MT6366; the revision byte is assumed */
        { 0x0028, 0x000a },  /* keys released */
        { 0x091e, 0x000c },  /* raw: both keys released */
        { 0x0588, 0x0001 },  /* BBPU: PWREN */
        { 0x05b0, 0xa357 }, { 0x05b2, 0x67d2 }, /* RTC power keys */
    };
    T70Test *s = t70p.s;

    memset(s->pmic, 0, sizeof(s->pmic));
    for (unsigned i = 0; i < ARRAY_SIZE(on); i++) {
        s->pmic[on[i][0]] = on[i][1];
    }
    t70p.pwrap_fsm = t70p.rtc_dirty = 0;
    t70p.rtc_offset = 0;
    t70_put(s, 0x26000, 1);
    t70p_rails_settle(0, 0);
    /* Once more for what the board sets after this reset (UFS supply). */
    t70p_after(240 * T70P_US, t70p_rails_settle, 0, 0);
    t70p_rtc_arm();
}

/*
 * GPIO 0x10005000 (stock pinctrl-mt6789.c): DIR 0x000, DOUT 0x100, DIN 0x200
 * per 32 pins, MODE 0x300 per 8 pins; +4 sets, +8 clears, +0xc of MODE writes
 * a field where bit 3 of its nibble is set. A pin reads its own output when
 * it is a GPIO output, else what the board drives.
 */
static bool t70p_pin_level(unsigned pin)
{
    T70Test *s = t70p.s;
    unsigned bank = pin / 32 * 0x10, bit = pin % 32;
    unsigned mode = t70_reg(s, 0x5300 + pin / 8 * 0x10) >> (pin % 8 * 4) & 7;

    if (mode == 0 && (t70_reg(s, 0x5000 + bank) >> bit & 1)) {
        return t70_reg(s, 0x5100 + bank) >> bit & 1;
    }
    return t70p.pad[pin];
}

/* GPIO n is EINT n for the first 126 pins (stock pinctrl-mtk-mt6789.h). */
static void t70p_pins_changed(void)
{
    for (unsigned pin = 0; pin < 126; pin++) {
        t70p_eint_input(pin, t70p_pin_level(pin));
    }
}

static void t70p_pad(unsigned pin, bool level)
{
    t70p.pad[pin] = level;
    if (pin < 126) {
        t70p_eint_input(pin, t70p_pin_level(pin));
    }
}

static bool t70p_gpio_read(hwaddr off, uint64_t *value)
{
    unsigned bank = (off - 0x5200) / 0x10;

    if (off < 0x5200 || off >= 0x5260 || (off & 0xf)) {
        return false;
    }
    *value = 0;
    for (unsigned pin = bank * 32; pin < MIN(bank * 32 + 32, T70P_PINS); pin++) {
        *value |= (uint64_t)t70p_pin_level(pin) << (pin % 32);
    }
    return true;
}

static bool t70p_gpio_write(hwaddr off, uint64_t value)
{
    T70Test *s = t70p.s;
    hwaddr base = off & ~(hwaddr)0xf;
    unsigned alias = off & 0xf;
    uint32_t next = t70_reg(s, base);

    if (off >= 0x5200 && off < 0x5300) {
        return true; /* DIN is read-only */
    }
    if (off < 0x5000 || off >= 0x5480 || (alias == 0xc && off < 0x5300)) {
        return false;
    }
    if (alias == 0xc) {
        for (unsigned shift = 0; shift < 32; shift += 4) {
            if (value & (8U << shift)) {
                next = (next & ~(0xfU << shift)) | (value & (7U << shift));
            }
        }
    } else {
        next = alias == 4 ? next | value : alias == 8 ? next & ~value : value;
    }
    t70_put(s, base, next);
    t70p_pins_changed();
    return true;
}

/*
 * EINT 0x1000b000 (stock mtk-eint.c): per 32 inputs STA 0x000, ACK 0x040,
 * MASK 0x080 (+0x40 set, +0x80 clear), SENS 0x140, SOFT 0x200, POL 0x300 the
 * same way, D0_EN 0x400, debounce 0x500 (set 0x600, clear 0x700) with one
 * byte per input, RAW 0xa00. An input is active when its level equals POL;
 * edge inputs latch on becoming active, which a polarity change causes too
 * (the reason stock mtk_eint_set_type acknowledges afterwards). GSIV 276.
 */
static uint32_t t70p_eint_pending(unsigned word)
{
    uint32_t active = ~(t70p.eint_in[word] ^ t70p.eint_pol[word]);

    return (active & t70p.eint_sens[word]) | t70p.eint_latch[word] |
           t70p.eint_soft[word];
}

static void t70p_eint_line(void)
{
    bool on = t70p.eint_fault & T70P_STUCK;

    for (unsigned word = 0; word < 5; word++) {
        on |= t70p_eint_pending(word) & ~t70p.eint_mask[word] &
              t70p.eint_dom[word];
    }
    t70p_irq(276, on && !(t70p.eint_fault & T70P_SILENT));
}

/* Level and polarity as they are now; active edge inputs latch. */
static void t70p_eint_set(unsigned word, uint32_t in, uint32_t pol)
{
    uint32_t was = ~(t70p.eint_in[word] ^ t70p.eint_pol[word]);

    t70p.eint_in[word] = in;
    t70p.eint_pol[word] = pol;
    t70p.eint_latch[word] |= ~(in ^ pol) & ~was & ~t70p.eint_sens[word];
    t70p_eint_line();
}

static void t70p_eint_settle(uint32_t eint, uint32_t stamp)
{
    unsigned word = eint / 32;
    uint32_t bit = 1U << (eint % 32);

    if (stamp >> 1 != t70p.eint_seq[eint]) {
        return; /* bounced meanwhile */
    }
    t70p_eint_set(word, (t70p.eint_in[word] & ~bit) | (stamp & 1 ? bit : 0),
                  t70p.eint_pol[word]);
}

static void t70p_eint_input(unsigned eint, bool level)
{
    /* Prescaler steps of stock mtk-eint.c, debounce_time[]. */
    static const uint32_t us[] = { 156, 313, 625, 1250, 20000, 40000, 80000,
                                   160000, 320000, 640000 };
    unsigned word = eint / 32, step = t70p.eint_dbnc[eint] >> 4 & 7;
    uint32_t bit = 1U << (eint % 32);
    uint32_t stamp;

    if (!!(t70p.eint_want[word] & bit) == level) {
        return;
    }
    t70p.eint_want[word] ^= bit;
    stamp = ++t70p.eint_seq[eint] << 1 | level;
    if (t70p.eint_dbnc[eint] & 1) {
        t70p_after(us[step] * T70P_US, t70p_eint_settle, eint, stamp);
    } else {
        t70p_eint_settle(eint, stamp);
    }
}

static bool t70p_eint_read(hwaddr off, uint64_t *value)
{
    unsigned word = (off & 0x3f) / 4, at = off - 0xb000;

    if (at >= 0x500 && at <= 0x500 + T70P_EINTS - 4) {
        *value = ldl_le_p(t70p.eint_dbnc + (at - 0x500));
        return true;
    }
    if (word >= 5) {
        return false;
    }
    switch (at & ~0x3f) {
    case 0x000:
        *value = t70p_eint_pending(word) & ~t70p.eint_mask[word];
        break;
    case 0x080:
        *value = t70p.eint_mask[word];
        break;
    case 0x140:
        *value = t70p.eint_sens[word];
        break;
    case 0x200:
        *value = t70p.eint_soft[word];
        break;
    case 0x300:
        *value = t70p.eint_pol[word];
        break;
    case 0x400:
        *value = t70p.eint_dom[word];
        break;
    case 0xa00:
        *value = t70p_eint_pending(word);
        break;
    default:
        return false;
    }
    return true;
}

static bool t70p_eint_write(hwaddr off, uint64_t value)
{
    unsigned word = (off & 0x3f) / 4, at = off - 0xb000;
    uint32_t pol;

    if (at >= 0x600 && at < 0x800 && (at & 0xff) < T70P_EINTS) {
        /* Enable (bit 0) and prescaler stay; reset (bit 1) acts at once. */
        for (unsigned i = 0; i < 4; i++) {
            uint8_t *byte = &t70p.eint_dbnc[(at & 0xfc) + i], bits = value >> i * 8;

            *byte = at < 0x700 ? *byte | (bits & 0x71) : *byte & ~bits;
        }
        return true;
    }
    if (word >= 5) {
        return false;
    }
    pol = t70p.eint_pol[word];
    switch (at & ~0x3f) {
    case 0x040:
        t70p.eint_latch[word] &= ~value;
        break;
    case 0x0c0:
        t70p.eint_mask[word] |= value;
        break;
    case 0x100:
        t70p.eint_mask[word] &= ~value;
        break;
    case 0x180:
        t70p.eint_sens[word] |= value;
        break;
    case 0x1c0:
        t70p.eint_sens[word] &= ~value;
        break;
    case 0x240:
        t70p.eint_soft[word] |= value;
        break;
    case 0x280:
        t70p.eint_soft[word] &= ~value;
        break;
    case 0x340:
        pol |= value;
        break;
    case 0x380:
        pol &= ~value;
        break;
    case 0x400:
        t70p.eint_dom[word] = value;
        break;
    case 0x000: /* the read-only views */
    case 0x080:
    case 0x140:
    case 0x200:
    case 0x300:
    case 0xa00:
        return true;
    default:
        return false;
    }
    t70p_eint_set(word, t70p.eint_in[word], pol);
    return true;
}

/*
 * Keypad 0x10010000 (stock mt6779-keypad.c): KP_MEM 0x04..0x14 hold one bit
 * per key, 1 = released; a change that outlasts KP_DEBOUNCE 0x18 (1/32 ms)
 * raises GSIV 138 once. The stock tree (kp hw-init-map 0x73, 0x72) has
 * volume up on key 0 and volume down on key 1.
 */
static void t70p_kpd_settle(uint32_t key, uint32_t pressed)
{
    T70Test *s = t70p.s;
    hwaddr reg = 0x10004 + key / 16 * 4;

    t70_put(s, reg, (t70_reg(s, reg) & ~(1U << key % 16)) |
                    (pressed ? 0 : 1U << key % 16));
    qemu_irq_pulse(qdev_get_gpio_in(t70p.gic, 138 - 32));
}

static void t70p_kpd_key(unsigned key, bool down)
{
    unsigned debounce = t70_reg(t70p.s, 0x10018) & 0x3fff;

    t70p_after(debounce * T70P_MS / 32, t70p_kpd_settle, key, down);
}

/* Hall sensor MH248 on GPIO 0: low while the cover is away. */
static void t70p_lid_changed(void)
{
    t70p_pad(0, t70p.lid_closed);
}

/* The card-detect switch (GPIO 7, high with a card) is sampled, as is every
 * pad the outside world moves. */
static void t70p_scan(void *opaque)
{
    bool card = t70p.s->msdc && t70_msdc_inserted(t70p.s->msdc);

    if (card != t70p.pad[7]) {
        t70p_pad(7, card);
        t70p_rails_settle(0, 0);
    }
    timer_mod(t70p.scan, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 50 * T70P_MS);
}

/*
 * Pins at hand-off. gpio_init_default of the stock tree lists what the boot
 * loader gives every pin: function (bits 2:0), output (bit 3) and its level
 * (bit 4); bit 5 is a pull-up, which holds an undriven pad high. The input
 * buffers are on: IES words of the IOCFG blocks, from stock pinctrl-mt6789.c.
 */
static const uint8_t t70p_pin_boot[T70P_PINS] = {
    0x20, 0x00, 0x00, 0x08, 0x08, 0x20, 0x20, 0x20, 0x00, 0x20, 0x20, 0x20,
    0x20, 0x20, 0x20, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x21,
    0x21, 0x02, 0x02, 0x01, 0x21, 0x01, 0x01, 0x01, 0x01, 0x01, 0x08, 0x08,
    0x08, 0x08, 0x02, 0x02, 0x02, 0x02, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08,
    0x08, 0x08, 0x02, 0x02, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x21, 0x00, 0x20, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x21, 0x01, 0x01, 0x21, 0x01,
    0x01, 0x08, 0x08, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0x18, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x21, 0x21,
    0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21,
    0x21, 0x21, 0x21, 0x21, 0x22, 0x22, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08,
    0x08, 0x08, 0x08, 0x08, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x21,
};
static const uint32_t t70p_ies[][2] = {
    { 0x1c30030, 0x00000fff }, { 0x1d10020, 0x000003ff }, { 0x1d40010, 0x0000003f },
    { 0x1e200c0, 0xffffffff }, { 0x1e200d0, 0xffffffff }, { 0x1e200e0, 0x07ffffff },
    { 0x1e60050, 0x3fffffff }, { 0x1ea0070, 0xffffffff }, { 0x1ea0080, 0x0000007f },
};

/*
 * IOCFG pad words from MT6789 pinctrl (Windows/MtkGpio/PinMap.h). One bit
 * per 0x10-byte register group. Do not claim holes or unrelated peripherals.
 * MtkGpio enables a shared Schmitt input with SET and verifies the base word
 * before unmasking the EINT. Plain storage at base + 4 loses that write.
 */
static const struct {
    hwaddr base;
    uint32_t words;
} t70p_iocfg[] = {
    { 0x1c30000, 0x000000bf }, { 0x1d10000, 0x0000005d },
    { 0x1d40000, 0x0000013b }, { 0x1e20000, 0xe0fff37f },
    { 0x1e60000, 0x000037eb }, { 0x1ea0000, 0x0018ffaf },
};

static bool t70p_pad_word(hwaddr off)
{
    if (off < 0x1c30000 || off >= 0x1ea0200) {
        return false;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_iocfg); i++) {
        hwaddr at = off - t70p_iocfg[i].base;

        if (at < 0x200) {
            return (t70p_iocfg[i].words >> (at / 0x10)) & 1;
        }
    }
    return false;
}

static bool t70p_iocfg_write(hwaddr off, uint32_t value)
{
    hwaddr base = off & ~(hwaddr)0xf;
    unsigned alias = off & 0xf;

    if (alias == 0xc || !t70p_pad_word(base)) {
        return false;
    }
    if (alias == 4) {
        value |= t70_reg(t70p.s, base);
    } else if (alias == 8) {
        value = t70_reg(t70p.s, base) & ~value;
    }
    t70_put(t70p.s, base, value);
    return true;
}

static void t70p_gpio_reset(void)
{
    T70Test *s = t70p.s;

    memset(s->registers + 0x5000, 0, 0x480);
    for (unsigned pin = 0; pin < T70P_PINS; pin++) {
        uint8_t boot = t70p_pin_boot[pin];
        hwaddr mode = 0x5300 + pin / 8 * 0x10, bank = pin / 32 * 0x10;

        t70p.pad[pin] = boot >> 5 & 1;
        t70_put(s, mode, t70_reg(s, mode) | (boot & 7) << pin % 8 * 4);
        t70_put(s, 0x5000 + bank,
                t70_reg(s, 0x5000 + bank) | (boot >> 3 & 1) << pin % 32);
        t70_put(s, 0x5100 + bank,
                t70_reg(s, 0x5100 + bank) | (boot >> 4 & 1) << pin % 32);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_iocfg); i++) {
        for (unsigned bit = 0; bit < 32; bit++) {
            if (t70p_iocfg[i].words & (1U << bit)) {
                t70_put(s, t70p_iocfg[i].base + bit * 0x10, 0);
            }
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_ies); i++) {
        t70_put(s, t70p_ies[i][0], t70p_ies[i][1]);
    }
    /* LK lights the panel and leaves the touch controller out of reset: the
     * firmware's record of the hand-off has GPIO 152 driven high
     * (GpioPlatformDxe.c, ReadTouchGpioSnapshotWithLease). */
    t70_put(s, 0x5140, t70_reg(s, 0x5140) | 1U << 24);
    t70p.pad[7] = s->msdc && t70_msdc_inserted(s->msdc);
    for (unsigned word = 0; word < 5; word++) {
        t70p.eint_in[word] = t70p.eint_want[word] = 0;
        t70p.eint_latch[word] = t70p.eint_soft[word] = 0;
        t70p.eint_sens[word] = t70p.eint_pol[word] = t70p.eint_dom[word] = 0;
        t70p.eint_mask[word] = 0xffffffff;
    }
    memset(t70p.eint_dbnc, 0, sizeof(t70p.eint_dbnc));
    for (unsigned key = 0; key < 5; key++) {
        t70_put(s, 0x10004 + key * 4, key < 4 ? 0xffff : 0xff);
    }
    t70_put(s, 0x10018, 0x400); /* 32 ms */
    t70p.pad[0] = t70p.lid_closed;
    t70p_pins_changed();
}

/*
 * Chips with an eight-bit register pointer: the first byte of a write
 * message sets it, every further byte moves it on.
 */
typedef struct {
    T70pChip chip;
    void (*poke)(T70pChip *c, uint8_t reg, uint8_t value);
    uint8_t (*peek)(T70pChip *c, uint8_t reg);
} T70pFile;

static bool t70p_file_write(T70pChip *c, const uint8_t *data, unsigned n)
{
    T70pFile *f = container_of(c, T70pFile, chip);

    c->pointer = data[0];
    for (unsigned i = 1; i < n; i++) {
        f->poke(c, c->pointer++, data[i]);
    }
    return true;
}

static bool t70p_file_read(T70pChip *c, uint8_t *data, unsigned n)
{
    T70pFile *f = container_of(c, T70pFile, chip);

    for (unsigned i = 0; i < n; i++) {
        data[i] = f->peek ? f->peek(c, c->pointer) : c->reg[c->pointer];
        c->pointer++;
    }
    return true;
}

static T70pFile t70p_sc, t70p_tcpc;

static void t70p_pad_release(uint32_t pin, uint32_t b)
{
    t70p_pad(pin, true);
}

/*
 * Charger SC89890H at 0x6a on I2C6 (datasheet v1.0.0; power-on values of
 * the registers it shares with BQ25890H as there). REG0B and REG11 follow the
 * input, REG0C clears on read, REG14 bit 7 resets, a status change pulls INT
 * (GPIO 12) low for 256 us, OTG_CONFIG (REG03 bit 5) feeds VBUS from the
 * battery when nothing else does.
 */
static bool t70p_boost(void)
{
    return (t70p_sc.chip.reg[3] & 0x20) && t70p.vbus_mv < 3900;
}

static void t70p_tcpc_update(uint32_t a, uint32_t b);

static void t70p_sc_status(uint32_t detected, uint32_t b)
{
    uint8_t *reg = t70p_sc.chip.reg, status = 0;
    bool input = t70p.vbus_mv >= 3900 && !(reg[0] & 0x80);

    t70p.sc_detected = t70p.vbus_mv >= 3900 && (detected || t70p.sc_detected);
    detected = t70p.sc_detected;
    unsigned vreg = 3840 + (reg[6] >> 2) * 16;

    if (t70p_boost()) {
        status = 7 << 5;
    } else if (input && detected) {
        /* Power good with the input type of D+/D- detection: 3 = DCP. */
        status = 3 << 5 | 4;
        if (reg[3] & 0x10) {
            status |= (t70p.battery_mv < 3000 ? 1 :
                       t70p.battery_mv < vreg ? 2 : 3) << 3;
        }
    }
    if (t70p.battery_mv < 3000 + (reg[3] >> 1 & 7) * 100) {
        status |= 1; /* VSYS in regulation at SYS_MIN */
    }
    reg[0x11] = (input ? 0x80 : 0) |
                (t70p.vbus_mv >= 2600 ? MIN(127, (t70p.vbus_mv - 2600) / 100)
                                      : 0);
    t70p.vbus_source = t70p_boost();
    qemu_set_irq(t70p.s->usb_vbus, t70p.vbus_source);
    t70p_tcpc_update(0, 0);
    if (status != reg[0x0b]) {
        reg[0x0b] = status;
        t70p_pad(12, false);
        t70p_after(256 * T70P_US, t70p_pad_release, 12, 0);
    }
}

static void t70p_sc_convert(uint32_t a, uint32_t b)
{
    uint8_t *reg = t70p_sc.chip.reg;
    int charge = (reg[0x0b] >> 3 & 3) ? MAX(0, t70p.battery_ma) : 0;

    reg[0x0e] = MIN(127, MAX(0, t70p.battery_mv - 2304) / 20);
    reg[0x0f] = reg[0x0e];
    reg[0x10] = 0x40; /* TS at 51 % of REGN */
    reg[0x12] = MIN(127, charge / 50);
    reg[2] &= ~0x80;
}

static void t70p_sc_reset(T70pChip *c)
{
    static const uint8_t init[0x15] = {
        0x48, 0x06, 0x1d, 0x1a, 0x20, 0x13, 0x5e, 0x9d, 0x03, 0x44, 0x7b,
        [0x0d] = 0x12, [0x14] = 0x64,
    };

    memset(c->reg, 0, sizeof(c->reg));
    memcpy(c->reg, init, sizeof(init));
}

static void t70p_sc_poke(T70pChip *c, uint8_t reg, uint8_t value)
{
    if (reg == 0x14) {
        if (value & 0x80) {
            t70p_sc_reset(c);
        }
    } else if (reg < 0x0b || reg == 0x0d) {
        c->reg[reg] = reg == 3 ? value & ~0x40 : value; /* WD_RST clears */
        if (reg == 2 && (value & 0x80)) {
            t70p_after(8 * T70P_MS, t70p_sc_convert, 0, 0);
        }
    }
    t70p_sc_status(0, 0);
}

static uint8_t t70p_sc_peek(T70pChip *c, uint8_t reg)
{
    uint8_t value = c->reg[reg];

    if (reg == 0x0c) {
        c->reg[reg] = 0;
    }
    return value;
}

/*
 * Type-C port controller HUSB311 at 0x4e on I2C6: USB Type-C Port Controller
 * Interface 1.0 registers plus the vendor block of the datasheet Rev 2.6
 * (0x97 bit 1 VBUS below 0.8 V, 0x98 its event, write 1 clears, 0x99 mask,
 * 0xa0 bit 0 software reset). INT is GPIO 13, low while an unmasked alert is
 * set. The partner is the stimulus "typec": 1 a source, 2 a sink, +0x10 on
 * CC2; it answers no Power Delivery message.
 */
static void t70p_tcpc_line(void)
{
    uint8_t *reg = t70p_tcpc.chip.reg;

    t70p_pad(13, !((reg[0x10] & reg[0x12]) || (reg[0x11] & reg[0x13]) ||
                   (reg[0x98] & reg[0x99])));
}

static void t70p_tcpc_update(uint32_t a, uint32_t b)
{
    uint8_t *reg = t70p_tcpc.chip.reg, role = reg[0x1a], cc = 0, power;
    unsigned partner = t70p.typec & 3, shift = t70p.typec & 0x10 ? 2 : 0;
    bool vbus = t70p.vbus_mv >= 3500 || t70p_boost();
    bool drp = role & 0x40, looking = drp && (reg[0x1d] & 0x20);
    unsigned term = role >> shift & 3;

    if (looking && partner) {
        term = partner == 1 ? 2 : 1; /* toggling ends on the fitting side */
        looking = false;
    }
    if (!looking) {
        if (partner == 1 && term == 2) {
            cc = 1 << shift;         /* default USB current advertised */
        } else if (partner == 2 && term == 1) {
            cc = 2 << shift;         /* Rd seen */
        }
        cc |= term == 2 ? 0x10 : 0;
    }
    cc |= looking ? 0x20 : 0;
    power = (reg[0x1e] & 0x08) | (vbus && (reg[0x1e] & 0x08) ? 0x04 : 0);
    if (cc != reg[0x1d]) {
        reg[0x1d] = cc;
        reg[0x10] |= 0x01;
    }
    if (power != reg[0x1e]) {
        reg[0x10] |= (power ^ reg[0x1e]) & reg[0x14] ? 0x02 : 0;
        reg[0x1e] = power;
    }
    if ((vbus ? 0 : 2) != (reg[0x97] & 2)) {
        reg[0x97] ^= 2;
        reg[0x98] |= 2;
    }
    t70p_tcpc_line();
}

static void t70p_tcpc_sent(uint32_t type, uint32_t b)
{
    /* Nobody answers; a hard reset reports both results (TCPCI 4.4.15). */
    t70p_tcpc.chip.reg[0x10] |= type >= 5 ? 0x50 : 0x10;
    t70p_tcpc_line();
}

static void t70p_tcpc_reset(T70pChip *c)
{
    static const uint8_t init[0x20] = {
        0x99, 0x2e, 0x11, 0x03,              /* vendor 0x2e99, product 0x0311 */
        [0x12] = 0xff, 0x0f, 0xff, 0x7f,     /* alert, power, fault masks */
        [0x1a] = 0x0a, [0x1c] = 0x60, [0x1e] = 0x08, [0x1f] = 0x80,
    };

    memset(c->reg, 0, sizeof(c->reg));
    memcpy(c->reg, init, sizeof(init));
    c->reg[0x97] = 2;
}

static void t70p_tcpc_poke(T70pChip *c, uint8_t reg, uint8_t value)
{
    switch (reg) {
    case 0x00 ... 0x0b:
    case 0x1d:
    case 0x1e:
    case 0x97:
        return;
    case 0x10:
    case 0x11:
    case 0x1f:
    case 0x98:
        c->reg[reg] &= ~value;
        break;
    case 0x23:
        if (value == 0x99 && (c->reg[0x1a] & 0x40)) {
            c->reg[0x1d] = 0x20; /* Look4Connection */
        } else if (value == 0x33 || value == 0x22) {
            c->reg[0x1e] = (c->reg[0x1e] & ~8) | (value == 0x33 ? 8 : 0);
        }
        break;
    case 0x50:
        t70p_after(2 * T70P_MS, t70p_tcpc_sent, value & 7, 0);
        break;
    case 0xa0:
        if (value & 1) {
            t70p_tcpc_reset(c);
        }
        break;
    default:
        c->reg[reg] = value;
    }
    if (reg == 0x1a || reg == 0x23 || reg == 0xa0) {
        t70p_after(T70P_MS, t70p_tcpc_update, 0, 0); /* comparators settle */
    } else {
        t70p_tcpc_line();
    }
}

/* VBUS or the partner changed: the port controller and VBUS_GD follow at
 * once, the charger reports power good with the input type after its
 * poor-source test and D+/D- detection. */
static void t70p_charger_input(void)
{
    t70p_sc_status(0, 0);
    t70p_after(720 * T70P_MS, t70p_sc_status, 1, 0);
    t70p.s->pmic[0xa88] = (t70p.s->pmic[0xa88] & ~0x20) |
                          (t70p.vbus_mv >= 3900 ? 0x20 : 0);
    t70p_pmic_event(53, t70p.vbus_mv >= 3900);
}

#include "t70-himax-board.inc"

static T70pChip *const t70p_chips[] = {
    &t70p_sc.chip, &t70p_tcpc.chip, &t70_hx.chip
};

/*
 * I2C controllers (stock i2c-mt65xx.c, mt6983 register layout with 32-bit
 * access): mask 0x08, status 0x0c (write 1 clears; 1 done, 2 no acknowledge,
 * 0x10 repeated start), control 0x10, lengths 0x14, 0x18 and 0x44, start
 * 0x24, address 0x94, eight-bit data port 0x00. Transfers longer than the
 * FIFO go through the APDMA channel: memory addresses 0x1c and 0x20, upper
 * bits 0x54 and 0x58. A transfer takes its time on the wire (400 kHz).
 */
static const struct {
    uint32_t base, dma;
    uint16_t gsiv;
} t70p_i2c_map[T70P_BUSES] = {
    { 0x1e00000, 0x217080, 176 }, { 0x1e01000, 0x217100, 177 },
    { 0x1eb0000, 0x217180, 178 }, { 0x1015000, 0x217280, 179 },
    { 0x1eb1000, 0x217300, 180 }, { 0x1017000, 0x217400, 181 },
    { 0x101a000, 0x217480, 182 }, { 0x1f00000, 0x217500, 183 },
    { 0x1eb2000, 0x217600, 184 }, { 0x1eb3000, 0x217700, 185 },
};

enum { I2C_MASK = 2, I2C_STAT, I2C_CONTROL, I2C_LEN, I2C_COUNT, I2C_START = 9,
       I2C_AUX = 17, I2C_ADDR = 37 };

static bool t70p_i2c_faulty(unsigned bus, unsigned addr, unsigned kind)
{
    unsigned at = t70p.i2c_fault_at;

    if (at >> 8 && (at >> 8) - 1 != bus) {
        return false;
    }
    if (kind == T70P_STUCK) {
        return t70p.i2c_fault & kind; /* the interrupt line of the bus */
    }
    return (!(at & 0x7f) || (at & 0x7f) == addr) &&
           t70_fault(&t70p.i2c_fault, kind);
}

static void t70p_i2c_line(unsigned bus)
{
    T70pI2c *b = &t70p.i2c[bus];

    t70p_irq(t70p_i2c_map[bus].gsiv, (b->reg[I2C_STAT] & b->reg[I2C_MASK]) ||
             t70p_i2c_faulty(bus, 0, T70P_STUCK));
}

static void t70p_i2c_done(uint32_t bus, uint32_t status)
{
    T70pI2c *b = &t70p.i2c[bus];

    if (status >> 16 != (b->transfers & 0xffff)) {
        return; /* reset meanwhile */
    }
    b->reg[I2C_STAT] |= status & 0xff;
    if (!(status & 0x10)) {
        b->reg[I2C_START] = 0;
    }
    b->dma[2] &= ~1;
    t70p_i2c_line(bus);
}

static void t70p_i2c_start(unsigned bus)
{
    T70pI2c *b = &t70p.i2c[bus];
    unsigned addr = b->reg[I2C_ADDR] >> 1 & 0x7f, control = b->reg[I2C_CONTROL];
    unsigned len = b->reg[I2C_LEN] & 0xffff, count = b->reg[I2C_COUNT] & 0xff ?: 1;
    bool read = b->reg[I2C_ADDR] & 1, turn = control & 0x10, dma = control & 4;
    unsigned wn = read ? 0 : len * (turn ? 1 : count);
    unsigned rn = read ? len * count : turn ? b->reg[I2C_AUX] & 0xffff : 0;
    g_autofree uint8_t *w = g_malloc0(wn + 1), *r = g_malloc0(rn + 1);
    uint64_t tx = b->dma[7] | (uint64_t)(b->dma[21] & 0xf) << 32;
    uint64_t rx = b->dma[8] | (uint64_t)(b->dma[22] & 0xf) << 32;
    T70pChip *chip = NULL;
    bool ok = true;
    int64_t late;

    b->transfers++;
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_chips); i++) {
        if (t70p_chips[i]->bus == bus && t70p_chips[i]->addr == addr) {
            chip = t70p_chips[i];
        }
    }
    if (dma) {
        ok = address_space_read(&address_space_memory, tx,
                                MEMTXATTRS_UNSPECIFIED, w, wn) == MEMTX_OK;
    } else {
        memcpy(w, b->fifo + b->fifo_pos, MIN(wn, b->fifo_n - b->fifo_pos));
    }
    b->fifo_n = b->fifo_pos = 0;
    ok = ok && chip && !t70p_i2c_faulty(bus, addr, T70P_NACK) &&
         (!wn || chip->write(chip, w, wn)) && (!rn || chip->read(chip, r, rn));
    if (ok && dma) {
        address_space_write(&address_space_memory, rx, MEMTXATTRS_UNSPECIFIED,
                            r, rn);
    } else if (ok) {
        b->fifo_n = MIN(rn, sizeof(b->fifo));
        memcpy(b->fifo, r, b->fifo_n);
    }
    if (!ok) {
        b->nacks++;
    }
    if (t70p_i2c_faulty(bus, addr, T70P_SILENT)) {
        return;
    }
    late = (extract32(t70p.i2c_fault, 16, 16) ?: 700) * T70P_MS;
    late = t70p_i2c_faulty(bus, addr, T70P_LATE) ? late : 0;
    t70p_after(late ?: (wn + rn + 2) * 23 * T70P_US, t70p_i2c_done, bus,
               (b->transfers & 0xffff) << 16 |
               (!ok ? 3 : b->reg[I2C_START] & 0x8000 ? 0x10 : 1));
}

static int t70p_i2c_find(hwaddr off, bool *dma)
{
    for (unsigned bus = 0; bus < T70P_BUSES; bus++) {
        if (off >= t70p_i2c_map[bus].base && off < t70p_i2c_map[bus].base + 0x100) {
            *dma = false;
            return bus;
        }
        if (off >= t70p_i2c_map[bus].dma && off < t70p_i2c_map[bus].dma + 0x80) {
            *dma = true;
            return bus;
        }
    }
    return -1;
}

static bool t70p_i2c_read(hwaddr off, uint64_t *value)
{
    bool dma;
    int bus = t70p_i2c_find(off, &dma);
    T70pI2c *b = &t70p.i2c[MAX(bus, 0)];

    if (bus < 0) {
        return false;
    }
    if (dma) {
        *value = b->dma[(off & 0x7f) / 4];
    } else if ((off & 0xff) == 0) {
        *value = b->fifo_pos < b->fifo_n ? b->fifo[b->fifo_pos++] : 0;
    } else if ((off & 0xff) == 0xf4) {
        /* FIFO_STAT: bytes held in bits 7:4, bit 0 = empty. */
        *value = (b->fifo_n - b->fifo_pos) << 4 | (b->fifo_n == b->fifo_pos);
    } else {
        *value = b->reg[(off & 0xff) / 4];
    }
    return true;
}

static bool t70p_i2c_write(hwaddr off, uint64_t value)
{
    bool dma;
    int bus = t70p_i2c_find(off, &dma);
    T70pI2c *b = &t70p.i2c[MAX(bus, 0)];
    unsigned at = off & (dma ? 0x7f : 0xff);

    if (bus < 0) {
        return false;
    }
    if (dma) {
        /* RST 0x0c: warm (bit 0) clears itself, hard (bit 1) stays. */
        if (at == 0x0c && (value & 3)) {
            memset(b->dma, 0, sizeof(b->dma));
            value &= 2;
        }
        b->dma[at / 4] = value;
        return true;
    }
    switch (at) {
    case 0x00:
        if (b->fifo_pos == b->fifo_n) {
            b->fifo_n = b->fifo_pos = 0;
        }
        if (b->fifo_n < sizeof(b->fifo)) {
            b->fifo[b->fifo_n++] = value;
        }
        return true;
    case 0x0c:
        b->reg[I2C_STAT] &= ~value;
        break;
    case 0x38:
        b->fifo_n = b->fifo_pos = 0;
        return true;
    case 0x50:
        if (value & 1) {
            b->transfers++;
            b->reg[I2C_STAT] = b->reg[I2C_START] = 0;
            b->fifo_n = b->fifo_pos = 0;
        }
        break;
    case 0x24:
        b->reg[I2C_START] = value;
        if (value & 1) {
            t70p_i2c_start(bus);
        }
        return true;
    default:
        b->reg[at / 4] = value;
    }
    t70p_i2c_line(bus);
    return true;
}

static void t70p_i2c_reset(void)
{
    static bool wired;

    if (!wired) {
        t70p_sc = (T70pFile){ { 6, 0x6a, t70p_file_write, t70p_file_read,
                                t70p_sc_reset }, t70p_sc_poke, t70p_sc_peek };
        t70p_tcpc = (T70pFile){ { 6, 0x4e, t70p_file_write, t70p_file_read,
                                  t70p_tcpc_reset }, t70p_tcpc_poke, NULL };
        t70_hx.chip = (T70pChip){ 0, 0x48, t70_hx_write, t70_hx_read, t70_hx_reset };
        wired = true;
    }
    memset(t70p.i2c, 0, sizeof(t70p.i2c));
    t70p.sc_detected = false;
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_chips); i++) {
        t70p_chips[i]->pointer = 0;
        t70p_chips[i]->reset(t70p_chips[i]);
    }
    for (unsigned bus = 0; bus < T70P_BUSES; bus++) {
        t70p_i2c_line(bus);
    }
    t70p_charger_input();
}

/*
 * Clocks and power, kept in s->registers because the CONN and modem models
 * read them there.
 *
 * INFRACFG_AO 0x10001000 (stock clk-mt6789.c, mtk-scpsys-mt6789.c): clock
 * gates and bus protection have a set and a clear register; a protected bus
 * acknowledges in its status register once it is idle. TOPCKGEN 0x10000000:
 * CLK_CFG_n 0x10 + 0x10 n with +4 set and +8 clear, the update strobes 0x04
 * to 0x0c read back zero. The reset registers 0x140 to 0x154 of the modem
 * interfaces stay with the modem model. The I2C wrappers (clk-mt6789-i2c.c)
 * gate their buses at 0xe00 with clear 0xe04 and set 0xe08.
 */
static const uint32_t t70p_wrappers[] = { 0x101b000, 0x1e02000, 0x1eb4000,
                                          0x1f01000 };

static const uint16_t t70p_gates[][3] = {      /* set, clear, state */
    { 0x080, 0x084, 0x090 }, { 0x088, 0x08c, 0x094 }, { 0x0a4, 0x0a8, 0x0ac },
    { 0x0c0, 0x0c4, 0x0c8 }, { 0x0e0, 0x0e4, 0x0e8 }, { 0x0d0, 0x0d4, 0x0d8 },
    { 0x120, 0x124, 0x120 }, { 0x130, 0x134, 0x130 }, { 0x730, 0x734, 0x730 },
};
static const uint16_t t70p_protection[][4] = { /* set, clear, enable, ready */
    { 0x2a0, 0x2a4, 0x220, 0x228 }, { 0x2a8, 0x2ac, 0x250, 0x258 },
    { 0x714, 0x718, 0x710, 0x724 }, { 0xb84, 0xb88, 0xb80, 0xb90 },
    { 0xdcc, 0xdd0, 0xdc8, 0xdd8 }, { 0x2d4, 0x2d8, 0x2d0, 0x2ec },
};

static void t70p_protection_ack(uint32_t group, uint32_t b)
{
    t70_put(t70p.s, 0x1000 + t70p_protection[group][3],
            t70_reg(t70p.s, 0x1000 + t70p_protection[group][2]));
}

static bool t70p_infra_write(hwaddr off, uint64_t value)
{
    T70Test *s = t70p.s;
    unsigned at = off - 0x1000;

    for (unsigned i = 0; i < ARRAY_SIZE(t70p_gates); i++) {
        hwaddr state = 0x1000 + t70p_gates[i][2];

        if (at == t70p_gates[i][0]) {
            t70_put(s, state, t70_reg(s, state) | value);
        } else if (at == t70p_gates[i][1]) {
            t70_put(s, state, t70_reg(s, state) & ~value);
        } else {
            continue;
        }
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_protection); i++) {
        hwaddr enable = 0x1000 + t70p_protection[i][2];
        int64_t late;

        if (at == t70p_protection[i][0]) {
            t70_put(s, enable, t70_reg(s, enable) | value);
        } else if (at == t70p_protection[i][1]) {
            t70_put(s, enable, t70_reg(s, enable) & ~value);
        } else {
            continue;
        }
        if (!t70_fault(&t70p.spm_fault, T70P_SILENT)) {
            late = t70_fault_late(&t70p.spm_fault);
            t70p_after(late ?: 10 * T70P_US, t70p_protection_ack, i, 0);
        }
        return true;
    }
    return false;
}

static bool t70p_wrapper_write(hwaddr off, uint64_t value)
{
    T70Test *s = t70p.s;
    hwaddr state = (off & ~(hwaddr)0xfff) + 0xe00;

    for (unsigned i = 0; i < ARRAY_SIZE(t70p_wrappers); i++) {
        if (off == t70p_wrappers[i] + 0xe04) {
            t70_put(s, state, t70_reg(s, state) & ~value);
            return true;
        }
        if (off == t70p_wrappers[i] + 0xe08) {
            t70_put(s, state, t70_reg(s, state) | value);
            return true;
        }
    }
    return false;
}

static bool t70p_topck_write(hwaddr off, uint64_t value)
{
    T70Test *s = t70p.s;
    hwaddr base = off & ~0xf;

    if (off >= 0x04 && off <= 0x0c) {
        return true;
    }
    if (off < 0x10 || off >= 0x120 || (off & 0xf) == 0xc) {
        return false;
    }
    t70_put(s, base, (off & 0xf) == 4 ? t70_reg(s, base) | value :
                     (off & 0xf) == 8 ? t70_reg(s, base) & ~value : value);
    return true;
}

/*
 * SPM 0x10006000, power domains of stock mtk-scpsys-mt6789.c: in each control
 * register PWR_ON (bit 2) and PWR_ON_2ND (bit 3) show up in PWR_STATUS 0x16c
 * and PWR_STATUS_2ND 0x170 once the switches have settled, and SRAM_PDN (bits
 * 11:8) is acknowledged in bits 15:12.
 */
static const struct {
    uint16_t control;
    uint8_t bit;
} t70p_domains[] = {
    { 0x300, 0 },  /* MD1 */    { 0x304, 1 },  /* CONN */
    { 0x308, 2 },  /* MFG0 */   { 0x30c, 3 },  /* MFG1 */
    { 0x310, 4 },  /* MFG2 */   { 0x314, 5 },  /* MFG3 */
    { 0x334, 13 }, /* ISP */    { 0x33c, 15 }, /* IPE */
    { 0x340, 16 }, /* VDEC */   { 0x348, 18 }, /* VENC */
    { 0x354, 21 }, /* DISP */   { 0x358, 22 }, /* AUDIO */
    { 0x35c, 23 }, /* CAM */    { 0x360, 24 }, /* CAM_RAWA */
    { 0x364, 25 }, /* CAM_RAWB */
};

static void t70p_domains_settle(uint32_t a, uint32_t b)
{
    T70Test *s = t70p.s;
    uint32_t first = 0, second = 0;

    for (unsigned i = 0; i < ARRAY_SIZE(t70p_domains); i++) {
        hwaddr at = 0x6000 + t70p_domains[i].control;
        uint32_t control = t70_reg(s, at);

        first |= (control >> 2 & 1) << t70p_domains[i].bit;
        second |= (control >> 3 & 1) << t70p_domains[i].bit;
        t70_put(s, at, (control & ~0xf000) | (control & 0xf00) << 4);
    }
    t70_put(s, 0x616c, first);
    t70_put(s, 0x6170, second);
}

static bool t70p_spm_write(hwaddr off, uint64_t value)
{
    int64_t late;

    for (unsigned i = 0; i < ARRAY_SIZE(t70p_domains); i++) {
        if (off != 0x6000 + t70p_domains[i].control) {
            continue;
        }
        /* The acknowledge bits belong to the hardware. */
        t70_put(t70p.s, off, (value & ~0xf000) | (t70_reg(t70p.s, off) & 0xf000));
        if (!t70_fault(&t70p.spm_fault, T70P_SILENT)) {
            late = t70_fault_late(&t70p.spm_fault);
            t70p_after(late ?: 100 * T70P_US, t70p_domains_settle, 0, 0);
        }
        return true;
    }
    return off == 0x616c || off == 0x6170;
}

/* Registers of this part that live in s->registers. */
static bool t70p_stored(hwaddr off)
{
    unsigned at = off & 0xfff;

    switch (off >> 12) {
    case 0x00:
        return at >= 0x04 && at < 0x120;
    case 0x01:
        for (unsigned i = 0; i < ARRAY_SIZE(t70p_gates); i++) {
            if (at >= t70p_gates[i][0] && at <= t70p_gates[i][2] + 3U) {
                return true;
            }
        }
        for (unsigned i = 0; i < ARRAY_SIZE(t70p_protection); i++) {
            if ((at & ~3U) == t70p_protection[i][2] ||
                (at & ~3U) == t70p_protection[i][3]) {
                return true;
            }
        }
        return false;
    case 0x05:
        return at < 0x480;
    case 0x06:
        return at == 0x16c || at == 0x170 || (at >= 0x300 && at < 0x368) ||
               at == 0x4ac;
    case 0x07:
        return at == 0x20 || at == 0x24; /* NONRST words outlive a reset */
    case 0x12:
    case 0x3fbf:
        return true;
    case 0x10:
        return at < 0x28;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_wrappers); i++) {
        if ((off & ~(hwaddr)3) == t70p_wrappers[i] + 0xe00) {
            return true;
        }
    }
    return false;
}

static void t70p_soc_reset(void)
{
    T70Test *s = t70p.s;

    memset(s->registers + 0x04, 0, 0x11c);
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_gates); i++) {
        t70_put(s, 0x1000 + t70p_gates[i][2], 0);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_protection); i++) {
        t70_put(s, 0x1000 + t70p_protection[i][2], 0);
        t70_put(s, 0x1000 + t70p_protection[i][3], 0);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_wrappers); i++) {
        t70_put(s, t70p_wrappers[i] + 0xe00, 0);
    }
    t70_put(s, 0x6000, 0x0b160001); /* SPM register write key, set by LK */
    for (unsigned i = 0; i < ARRAY_SIZE(t70p_domains); i++) {
        /* Off: isolated, clock off, memories down; the display is on. */
        t70_put(s, 0x6000 + t70p_domains[i].control,
                t70p_domains[i].control == 0x354 ? 0x0d : 0x112);
    }
    t70p_domains_settle(0, 0);
}

/*
 * AUXADC 0x11001000 (stock mt6577_auxadc.c): a channel bit rising in CON1
 * 0x04 (+4 set, +8 clear) samples the channel, CON2 0x10 bit 0 is busy, the
 * result is DAT 0x14 + 4n with bit 12 = ready until the channel bit drops.
 * Nothing answers while its clock gate (INFRACFG_AO 0x94 bit 10) is closed.
 * Both board inputs use the same voltage curve on G3D1. Invert the
 * table from LK's device tree so board-dc denotes the temperature seen
 * by the guest, independent of its ACPI policy.
 */
static void t70p_board_curve(const char *path)
{
    g_autofree char *dt = NULL;
    gsize size;
    const fdt32_t *table;
    int node, length;

    if (!path || !g_file_get_contents(path, &dt, &size, NULL) ||
        fdt_check_full(dt, size)) {
        return;
    }
    node = fdt_path_offset(dt, "/thermal-ntc1");
    if (node < 0) {
        return;
    }
    table = fdt_getprop(dt, node, "temperature-lookup-table", &length);
    if (!table || length != 2 * ARRAY_SIZE(t70p.board_mv) * sizeof(*table)) {
        return;
    }
    /* Validate the entire curve before making it visible to the ADC. */
    for (int i = 0; i < ARRAY_SIZE(t70p.board_mv); i++) {
        uint32_t mv = fdt32_to_cpu(table[2 * i + 1]);

        if ((int32_t)fdt32_to_cpu(table[2 * i]) != (i - 40) * 1000 ||
            !mv || mv > 1800 || (i && mv >= fdt32_to_cpu(table[2 * i - 1]))) {
            return;
        }
    }
    for (int i = 0; i < ARRAY_SIZE(t70p.board_mv); i++) {
        t70p.board_mv[i] = fdt32_to_cpu(table[2 * i + 1]);
    }
}

static uint32_t t70p_board_adc(int32_t dc)
{
    int temp = CLAMP(dc, -400, 1250);
    unsigned mv;

    if (t70p.board_mv[0]) {
        unsigned i = (temp + 400) / 10;
        unsigned f = (temp + 400) % 10;

        mv = t70p.board_mv[i];
        if (f) {
            mv = (mv * (10 - f) + t70p.board_mv[i + 1] * f + 5) / 10;
        }
    } else {
        /* Without a DT (qtest), approximate the stock curve by a 4250 K
         * thermistor. The 25 C point is 900 mV, half the 1.8 V supply. */
        double ratio = exp(4250 * (1 / (273.15 + temp / 10.0) - 1 / 298.15));

        mv = (unsigned)(1800 * ratio / (ratio + 1) + 0.5);
    }
    /* The driver converts with floor(raw * 1500 / 4096). Take the first
     * code for this mV and saturate rather than wrapping in the cold. */
    return MIN(4095u, DIV_ROUND_UP(mv * 4096u, 1500u));
}

static void t70p_auxadc_done(uint32_t channel, uint32_t b)
{
    t70p.auxadc_busy--;
    if (t70p.auxadc_con1 >> channel & 1) {
        t70p.auxadc_dat[channel] = 0x1000 | t70p_board_adc(t70p.board_dc);
    }
}

static bool t70p_auxadc_write(unsigned at, uint64_t value)
{
    uint32_t next = t70p.auxadc_con1;
    int64_t late;

    if (at == 0x94) {
        t70p.auxadc_misc = value;
        return true;
    }
    if (at != 0x04 && at != 0x08 && at != 0x0c) {
        return false;
    }
    next = at == 0x08 ? next | value : at == 0x0c ? next & ~value : value;
    for (unsigned n = 0; n < 16; n++) {
        if (!((next ^ t70p.auxadc_con1) >> n & 1)) {
            continue;
        }
        t70p.auxadc_dat[n] &= ~0x1000;
        if ((next >> n & 1) && !t70_fault(&t70p.thermal_fault, T70P_SILENT)) {
            late = t70_fault_late(&t70p.thermal_fault);
            t70p.auxadc_busy++;
            t70p_after(late ?: 100 * T70P_US, t70p_auxadc_done, n, 0);
        }
    }
    t70p.auxadc_con1 = next;
    return true;
}

static bool t70p_auxadc_read(unsigned at, uint64_t *value)
{
    if (at == 0x04) {
        *value = t70p.auxadc_con1;
    } else if (at == 0x10) {
        *value = t70p.auxadc_busy != 0;
    } else if (at >= 0x14 && at < 0x54) {
        *value = t70p.auxadc_dat[(at - 0x14) / 4];
    } else if (at == 0x94) {
        *value = t70p.auxadc_misc;
    } else {
        return false;
    }
    return true;
}

/*
 * Thermal controllers LVTS 0x1100b000, four banks of 0x100 (stock
 * soc_temp_lvts.c, mt6789_tc_settings): a command in LVTS_CONFIG 0x50 runs
 * while bit 24 reads 1; a device read lands in LVTSRDATA0 0xb0, the device
 * identity 0x81 + bank in LVTS_ID 0x4c. LVTSMSRn 0x90 holds a sample with
 * bit 16 = valid while the controller clock (0xe4 bit 0) and the sensing
 * point (LVTSMONCTL0 bit n) are on: raw = (T - 500 golden - 250460) * 16384
 * / -250460 with the default golden temperature 60 of unprogrammed fuses.
 */
static void t70p_lvts_done(uint32_t bank, uint32_t command)
{
    T70Test *s = t70p.s;
    hwaddr base = 0x100b000 + bank * 0x100;
    uint8_t *device = t70p.lvts_device[bank];
    unsigned reg = command >> 8 & 0xff;

    if (!(command >> 16 & 1)) {
        t70_put(s, base + 0xb0, device[reg]);
    } else if (reg == 0xff) {
        /* RG_TSFM_RST; the RC counter reads the default count 2750. */
        memset(device, 0, 0x100);
        device[0x14] = 0xbe;
        device[0x15] = 0x0a;
    } else {
        device[reg] = command;
    }
    if (command >> 26 & 1) {
        t70_put(s, base + 0x4c, 0x81 + bank);
    }
    t70_put(s, base + 0x50, command & ~(1U << 24));
}

/* No interrupt is raised for a device command. Complete it on the next
 * register access once the virtual deadline has passed. With HVF, a vCPU
 * polling LVTS_CONFIG can exhaust the entire 200 us guest timeout before
 * the main loop dispatches a timer for the 60 us command. */
static void t70p_lvts_sync(unsigned bank)
{
    if (t70p.lvts_due[bank] &&
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= t70p.lvts_due[bank]) {
        hwaddr config = 0x100b050 + bank * 0x100;

        t70p.lvts_due[bank] = 0;
        t70p_lvts_done(bank, t70_reg(t70p.s, config));
    }
}

static bool t70p_lvts_write(hwaddr off, uint64_t value)
{
    unsigned bank = (off - 0x100b000) / 0x100;
    int64_t late;

    if (bank >= 4 || (off & 0xff) != 0x50) {
        return false;
    }
    t70p_lvts_sync(bank);
    t70p.lvts_due[bank] = 0;
    t70_put(t70p.s, off, value);
    if ((value >> 24 & 1) && !t70_fault(&t70p.thermal_fault, T70P_SILENT)) {
        late = t70_fault_late(&t70p.thermal_fault);
        t70p.lvts_due[bank] = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                              (late ?: 60 * T70P_US);
    }
    return true;
}

static bool t70p_lvts_read(hwaddr off, uint64_t *value)
{
    T70Test *s = t70p.s;
    hwaddr base = off & ~(hwaddr)0xff;
    unsigned at = off & 0xff, point = (at - 0x90) / 4;
    int64_t raw = ((int64_t)t70p.soc_dc * 100 - 30000 - 250460) * 16384 / -250460;

    if (off >= 0x100b400) {
        return false;
    }
    t70p_lvts_sync((off - 0x100b000) / 0x100);
    if (at == 0x50) {
        *value = t70_reg(s, off);
        return true;
    }
    if (at < 0x90 || at >= 0xa0) {
        return false;
    }
    *value = (t70_reg(s, base + 0xe4) & 1) && (t70_reg(s, base) >> point & 1) ?
             0x10000 | (raw & 0xffff) : 0;
    return true;
}

/*
 * CPU frequency mailbox of the MCUPM (stock mediatek-cpufreq-hw.c), one block
 * per cluster at 0x0011bc10 and 0x0011bd30: frequency table 0x00 (MHz in bits
 * 11:0, the last entry repeats), enable 0x84, requested index 0x88, state
 * 0x8c with bit 0 = frequency control and bit 1 = SVS running once the MCUPM
 * has taken the enable. The steps below are not a record of the tablet's
 * table; the two maxima are those of the SoC.
 */
static uint64_t t70p_cpufreq_read(void *opaque, hwaddr off, unsigned size)
{
    return t70p.csram[off / 4];
}

static void t70p_cpufreq_ready(uint32_t word, uint32_t b)
{
    t70p.csram[word] |= 3;
}

static void t70p_cpufreq_write(void *opaque, hwaddr off, uint64_t value,
                               unsigned size)
{
    unsigned at = off >= 0xbd30 ? off - 0xbd30 : off - 0xbc10;
    int64_t late;

    if (off < 0xbc10 || off >= 0xbd30 + 0x120 || at < 0x84 || at == 0x8c) {
        return; /* the tables belong to the MCUPM */
    }
    t70p.csram[off / 4] = value;
    if (at == 0x84 && (value & 1) &&
        !t70_fault(&t70p.dvfs_fault, T70P_SILENT)) {
        late = t70_fault_late(&t70p.dvfs_fault);
        t70p_after(late ?: T70P_MS, t70p_cpufreq_ready, off / 4 + 2, 0);
    }
}

static const MemoryRegionOps t70p_cpufreq_ops = {
    .read = t70p_cpufreq_read,
    .write = t70p_cpufreq_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

static void t70p_soc_init(void)
{
    MemoryRegion *csram = g_new(MemoryRegion, 1);

    memory_region_init_io(csram, NULL, &t70p_cpufreq_ops, NULL, "t70.mcupm-csram",
                          sizeof(t70p.csram));
    memory_region_add_subregion(get_system_memory(), 0x00110000, csram);
}

static void t70p_misc_reset(void)
{
    static const uint16_t mhz[2][16] = {
        { 2000, 1800, 1725, 1625, 1525, 1450, 1350, 1250, 1075, 1000, 925,
          850, 750, 675, 600, 500 },
        { 2200, 2100, 2000, 1900, 1800, 1700, 1600, 1500, 1400, 1300, 1200,
          1100, 1000, 900, 800, 725 },
    };

    memset(t70p.csram, 0, sizeof(t70p.csram));
    for (unsigned i = 0; i < 2 * 32; i++) {
        t70p.csram[((i < 32 ? 0xbc10 : 0xbd30) + i % 32 * 4) / 4] =
            mhz[i / 32][MIN(i % 32, 15)];
    }
    memset(t70p.auxadc_dat, 0, sizeof(t70p.auxadc_dat));
    t70p.auxadc_con1 = t70p.auxadc_busy = t70p.auxadc_misc = 0;
    memset(t70p.lvts_due, 0, sizeof(t70p.lvts_due));
    memset(t70p.lvts_device, 0, sizeof(t70p.lvts_device));
    for (unsigned bank = 0; bank < 4; bank++) {
        t70p.lvts_device[bank][0x14] = 0xbe;
        t70p.lvts_device[bank][0x15] = 0x0a;
    }
    memset(t70p.s->registers + 0x100b000, 0, 0x400);
}

static bool t70p_soc_read(hwaddr off, unsigned size, uint64_t *value)
{
    bool word = size == 4 && !(off & 3);
    bool gated = t70_reg(t70p.s, 0x1094) >> 10 & 1;

    switch (off >> 12) {
    case 0x1001:
        return word && !gated && t70p_auxadc_read(off & 0xfff, value);
    case 0x100b:
        return word && t70p_lvts_read(off, value);
    }
    return false;
}

static bool t70p_soc_write(hwaddr off, uint64_t value, unsigned size)
{
    bool word = size == 4 && !(off & 3);
    bool gated = t70_reg(t70p.s, 0x1094) >> 10 & 1;

    switch (off >> 12) {
    case 0x1001:
        return word && !gated && t70p_auxadc_write(off & 0xfff, value);
    case 0x100b:
        return word && t70p_lvts_write(off, value);
    }
    return false;
}

/*
 * TOPRGU watchdog 0x10007000 (stock mtk_wdt.c). MODE 0x00 takes a write only
 * with 0x22 in the top byte: bit 0 runs the counter, bit 3 turns the reset
 * into an interrupt and bit 6 lets the reset follow one period later. LENGTH
 * 0x04 (key 8) holds the period above bit 5 in units of 512 cycles of the
 * 32 kHz clock, RESTART 0x08 reloads on 0x1971, STATUS 0x0c tells the next
 * boot why the chip was reset (bit 31 the counter, bit 30 SWRST) and SWRST
 * 0x14 resets at once on 0x1209. The stock tree wires no interrupt. A reset
 * starts from the words of the board's hand-off table: LK leaves the counter
 * running, and the WDAT table gives it to Windows. SWSYSRST 0x18 belongs to
 * the connectivity model.
 */
static void t70p_wdt_arm(void)
{
    t70p.wdt_warned = false;
    if (t70p.wdt_mode & 1) {
        timer_mod(t70p.wdt, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)(t70p.wdt_length >> 5) * 15625 * T70P_US);
    } else {
        timer_del(t70p.wdt);
    }
}

static void t70p_wdt_reset(void)
{
    t70p.wdt_mode = t70_reg(t70p.s, 0x7000);
    t70p.wdt_length = t70_reg(t70p.s, 0x7004);
    t70p_wdt_arm();
}

static void t70p_wdt_expired(void *opaque)
{
    uint32_t mode = t70p.wdt_mode;

    if ((mode & 0x08) && !t70p.wdt_warned) {
        if (mode & 0x40) {
            t70p_wdt_arm();
            t70p.wdt_warned = true;
        }
        return;
    }
    t70p.wdt_sta = 1U << 31;
    watchdog_perform_action();
}

static bool t70p_wdt_write(hwaddr off, uint32_t value)
{
    switch (off) {
    case 0x7000:
        if (value >> 24 == 0x22) {
            bool ran = t70p.wdt_mode & 1;

            t70p.wdt_mode = value & 0xffffff;
            if (!ran || !(value & 1)) {
                t70p_wdt_arm();
            }
        }
        return true;
    case 0x7004:
        if ((value & 0x1f) == 8) {
            t70p.wdt_length = value & 0xffe0;
        }
        return true;
    case 0x7008:
        if (value == 0x1971) {
            t70p_wdt_arm();
        }
        return true;
    case 0x700c:
        return true;
    case 0x7014:
        if (value == 0x1209) {
            t70p.wdt_sta = 1U << 30;
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        }
        return true;
    }
    return false;
}

static bool t70p_wdt_read(hwaddr off, uint64_t *value)
{
    switch (off) {
    case 0x7000:
        *value = t70p.wdt_mode;
        return true;
    case 0x7004:
        *value = t70p.wdt_length;
        return true;
    case 0x7008:
    case 0x7014:
        *value = 0;
        return true;
    case 0x700c:
        *value = t70p.wdt_sta;
        return true;
    }
    return false;
}

/*
 * DVFSRC 0x10012000 (stock mtk-dvfsrc.c, the mt6873 layout serves MT6789).
 * SW_REQ 0x0c carries the kernel's votes, VCORE in bits 6:4 and DRAM in bits
 * 14:12; the word 0x10 has the secure monitor's in the same places (VCOREFS
 * INIT locks DRAM level 6 and START drops that, as the firmware's
 * DvfsrcStartup.c records of the stock BL31), VCORE_REQUEST 0x6c the SCP's
 * in bits 14:12. The block runs the lowest operating point that satisfies
 * every vote: LEVEL 0xd44 has one bit for it, bit 0 the highest, and
 * TARGET_LEVEL 0xd48 names the next one while the supplies move. SPM 0x4ac
 * bit 4 says that the block runs. Points: stock dvfsrc_opp_mt6873_lp4,
 * VCORE << 4 | DRAM.
 */
static const uint8_t t70p_opps[21] = {
    0x00, 0x10, 0x20, 0x30, 0x01, 0x11, 0x21, 0x31, 0x02, 0x12, 0x22,
    0x32, 0x13, 0x23, 0x33, 0x14, 0x24, 0x34, 0x25, 0x35, 0x36,
};

static void t70p_dvfsrc_reached(uint32_t level, uint32_t unused)
{
    T70Test *s = t70p.s;

    if (t70_reg(s, 0x12d48) == level) {
        t70_put(s, 0x12d44, level);
        t70_put(s, 0x12d48, 0);
    }
}

static void t70p_dvfsrc_settle(void)
{
    T70Test *s = t70p.s;
    uint32_t kernel = t70_reg(s, 0x1200c), secure = t70_reg(s, 0x12010);
    unsigned vcore = MAX(MAX(kernel >> 4 & 7, secure >> 4 & 7),
                         t70_reg(s, 0x1206c) >> 12 & 7);
    unsigned dram = MAX(kernel >> 12 & 7, secure >> 12 & 7), opp = 0;
    int64_t late = t70_fault_late(&t70p.dvfsrc_fault);
    uint32_t level;

    while (opp < 20 && ((t70p_opps[opp] >> 4) < vcore ||
                        (t70p_opps[opp] & 15) < dram)) {
        opp++;
    }
    level = 1U << (20 - opp);
    if (!(t70_reg(s, 0x64ac) & 0x10) || level == t70_reg(s, 0x12d44) ||
        t70_fault(&t70p.dvfsrc_fault, T70P_SILENT)) {
        return;
    }
    t70_put(s, 0x12d48, level);
    t70p_after(late ?: 300 * T70P_US, t70p_dvfsrc_reached, level, 0);
}

static bool t70p_dvfsrc_write(hwaddr off, uint32_t value)
{
    if (off != 0x12d44 && off != 0x12d48) {
        t70_put(t70p.s, off, value);
        t70p_dvfsrc_settle();
    }
    return true;
}

#include "t70-scp-board.inc"

/* The secure monitor's services that change this model's blocks; the board
 * keeps its answer for every other one. VCOREFS: 0 INIT, 1 START. */
#define T70_PLATFORM_SMC
static bool t70_platform_smc(T70Test *s, uint64_t *x)
{
    if (hub_smc(x)) {
        return true;
    }
    if ((x[0] & ~0x40000000ULL) != 0x82000506 || x[1] > 1) {
        return false;
    }
    t70_put(s, 0x64ac, t70_reg(s, 0x64ac) | 0x10);
    t70_put(s, 0x12010, x[1] ? 0 : 0x6000);
    t70p_dvfsrc_settle();
    x[0] = x[1] = 0; /* done; DRAM profile 0 */
    return true;
}

static void t70p_vcorefs(void)
{
    uint64_t x[8] = { 0xc2000506, t70p.vcorefs };

    t70_platform_smc(t70p.s, x);
}

/* MFG configuration 0x13fbf000 (stock clk-mt6789-mfgcfg.c): the clock gate
 * word 0x00 is changed through SET 0x04 and CLR 0x08. */
static bool t70p_mfg_write(hwaddr off, uint32_t value)
{
    T70Test *s = t70p.s;

    if (off == 0x3fbf004) {
        t70_put(s, 0x3fbf000, t70_reg(s, 0x3fbf000) | value);
    } else if (off == 0x3fbf008) {
        t70_put(s, 0x3fbf000, t70_reg(s, 0x3fbf000) & ~value);
    } else {
        t70_put(s, off, value);
    }
    return true;
}

static void t70p_misc2_reset(void)
{
    T70Test *s = t70p.s;

    memset(s->registers + 0x12000, 0, 0x1000);
    memset(s->registers + 0x3fbf000, 0, 0x1000);
    t70_put(s, 0x64ac, 0);
}

/*
 * With the machine property platform-trace=<file> every register access in
 * the board window is counted and written to the file at exit or when the
 * property is set again: offset, M = answered here, reads, writes, first and
 * last value written, and the place of its last access in the order of all
 * accesses. The list of what must answer is kept current with it.
 */
typedef struct {
    uint32_t reads, writes, first, last;
    uint64_t at;
    bool mine;
} T70pTouch;

static void t70p_note(hwaddr off, bool write, bool mine, uint64_t value)
{
    gpointer key = GUINT_TO_POINTER(off & ~(hwaddr)3);
    T70pTouch *t;

    if (!t70p.trace) {
        return;
    }
    t = g_hash_table_lookup(t70p.trace, key);
    if (!t) {
        t = g_new0(T70pTouch, 1);
        g_hash_table_insert(t70p.trace, key, t);
    }
    t->mine = mine;
    t->at = ++t70p.trace_count;
    if (!write) {
        t->reads++;
        return;
    }
    if (!t->writes++) {
        t->first = value;
    }
    t->last = value;
}

static int t70p_trace_order(const void *a, const void *b)
{
    return GPOINTER_TO_UINT(*(gpointer *)a) < GPOINTER_TO_UINT(*(gpointer *)b)
           ? -1 : 1;
}

static void t70p_trace_dump(void)
{
    guint count;
    g_autofree gpointer *keys = g_hash_table_get_keys_as_array(t70p.trace,
                                                               &count);
    FILE *f = fopen(t70p.trace_path, "w");

    if (!f) {
        return;
    }
    qsort(keys, count, sizeof(*keys), t70p_trace_order);
    for (guint i = 0; i < count; i++) {
        T70pTouch *t = g_hash_table_lookup(t70p.trace, keys[i]);

        fprintf(f, "%08x %c %u %u %08x %08x %" PRIu64 "\n",
                0x10000000 + GPOINTER_TO_UINT(keys[i]), t->mine ? 'M' : '-',
                t->reads, t->writes, t->first, t->last, t->at);
    }
    fclose(f);
}

static char *t70p_trace_get(Object *obj, Error **errp)
{
    return g_strdup(t70p.trace_path ?: "");
}

static void t70p_trace_set(Object *obj, const char *value, Error **errp)
{
    if (t70p.trace) {
        t70p_trace_dump();
    } else {
        t70p.trace = g_hash_table_new_full(NULL, NULL, NULL, g_free);
        atexit(t70p_trace_dump);
    }
    g_free(t70p.trace_path);
    t70p.trace_path = g_strdup(value);
}

static bool t70p_read(hwaddr off, unsigned size, uint64_t *value)
{
    bool word = size == 4 && !(off & 3);

    switch (off >> 12) {
    case 0x05:
        if (word && t70p_gpio_read(off, value)) {
            return true;
        }
        break;
    case 0x07:
        if (word && t70p_wdt_read(off, value)) {
            return true;
        }
        break;
    case 0x0b:
        return word && t70p_eint_read(off, value);
    case 0x26:
        return t70p_pwrap_read(off, value);
    }
    if (t70p_stored(off) || (word && !(off & 0xf) && t70p_pad_word(off))) {
        *value = 0;
        memcpy(value, t70p.s->registers + off, size);
        return true;
    }
    return t70p_i2c_read(off, value) || t70p_soc_read(off, size, value);
}

static bool t70p_write(hwaddr off, uint64_t value, unsigned size)
{
    bool word = size == 4 && !(off & 3);

    if (word && hub_write(off, value)) {
        return true;
    }

    switch (off >> 12) {
    case 0x00:
        return word && t70p_topck_write(off, value);
    case 0x01:
        return word && t70p_infra_write(off, value);
    case 0x05:
        return word && t70p_gpio_write(off, value);
    case 0x06:
        return word && t70p_spm_write(off, value);
    case 0x07:
        if (word && t70p_stored(off)) {
            t70_put(t70p.s, off, value);
            return true;
        }
        return word && t70p_wdt_write(off, value);
    case 0x0b:
        return word && t70p_eint_write(off, value);
    case 0x12:
        return word && t70p_dvfsrc_write(off, value);
    case 0x3fbf:
        return word && t70p_mfg_write(off, value);
    case 0x26:
        return t70p_pwrap_write(off, value);
    }
    return (word && t70p_iocfg_write(off, value)) || t70p_i2c_write(off, value) ||
           (word && t70p_wrapper_write(off, value)) || t70p_soc_write(off, value, size);
}

static bool t70_platform_read(T70Test *s, hwaddr off, unsigned size,
                              uint64_t *value)
{
    bool mine = t70p_read(off, size, value);

    t70p_note(off, false, mine, 0);
    return mine;
}

static bool t70_platform_write(T70Test *s, hwaddr off, uint64_t value,
                               unsigned size)
{
    bool mine = t70p_write(off, value, size);

    t70p_note(off, true, mine, value);
    return mine;
}

typedef struct {
    void *value;
    void (*changed)(void);
    bool fault;
} T70pProperty;

static void t70p_property_get(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    T70pProperty *p = opaque;

    if (p->fault) {
        visit_type_uint32(v, name, p->value, errp);
    } else {
        visit_type_int32(v, name, p->value, errp);
    }
}

static void t70p_property_set(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    T70pProperty *p = opaque;

    if ((p->fault ? visit_type_uint32(v, name, p->value, errp)
                  : visit_type_int32(v, name, p->value, errp)) && p->changed) {
        p->changed();
    }
}

static void t70p_lines(void)
{
    t70p_pmic_line();
    t70p_eint_line();
    for (unsigned bus = 0; bus < T70P_BUSES; bus++) {
        t70p_i2c_line(bus);
    }
}

static void t70p_pad_changed(void)
{
    if ((t70p.pad_set & 0xff) < T70P_PINS) {
        t70p_pad(t70p.pad_set & 0xff, t70p.pad_set >> 8 & 1);
    }
}

/* The board's key properties: 0 power (PMIC PWRKEY), 1 volume up, 2 volume
 * down (keypad). */
#define T70_PLATFORM_KEYS
static void t70_platform_key(T70Test *s, unsigned key, bool down)
{
    if (key) {
        t70p_kpd_key(key - 1, down);
    } else {
        t70p.power_key = down;
        t70p_keys_changed();
    }
}

static void t70_platform_init(T70Test *s, MachineState *machine,
                              DeviceState *gic)
{
    const struct {
        const char *name;
        void *value;
        void (*changed)(void);
        bool fault;
    } properties[] = {
        /* the PMIC's second key (stock tree: key code 0x2e8), 1 = held */
        { "home-key", &t70p.home_key, t70p_keys_changed },
        { "lid-closed", &t70p.lid_closed, t70p_lid_changed },
        /* any pad: pin number, +0x100 = high */
        { "pad", &t70p.pad_set, t70p_pad_changed },
        { "himax-present", &t70_hx.present, t70_hx_present },
        { "sensor-profile", &hub_profile, NULL },
        { "himax-contact0", &t70_hx.contact[0], t70_hx_changed },
        { "himax-contact1", &t70_hx.contact[1], t70_hx_changed },
        /* USB-C: input voltage; partner 1 source, 2 sink, +0x10 on CC2; reads
         * 1 while the tablet feeds VBUS, for a test that plugs the device */
        { "vbus-mv", &t70p.vbus_mv, t70p_charger_input },
        { "typec", &t70p.typec, t70p_charger_input },
        { "vbus-source", &t70p.vbus_source },
        /* battery: voltage, current into it, temperature in 0.1 degrees */
        { "battery-mv", &t70p.battery_mv },
        { "battery-ma", &t70p.battery_ma },
        { "battery-dc", &t70p.battery_dc },
        /* board thermistors and SoC sensors, 0.1 degrees */
        { "board-dc", &t70p.board_dc },
        { "soc-dc", &t70p.soc_dc },
        { "pmic-fault", &t70p.pmic_fault, t70p_lines, true },
        { "pmic-adc-fault", &t70p.adc_fault, NULL, true },
        { "eint-fault", &t70p.eint_fault, t70p_lines, true },
        { "i2c-fault", &t70p.i2c_fault, t70p_lines, true },
        /* which transfers: (bus + 1) << 8 | chip address, 0 = any */
        { "i2c-fault-at", &t70p.i2c_fault_at, t70p_lines, true },
        { "spm-fault", &t70p.spm_fault, NULL, true },
        { "adc-fault", &t70p.thermal_fault, NULL, true },
        { "dvfs-fault", &t70p.dvfs_fault, NULL, true },
        { "dvfsrc-fault", &t70p.dvfsrc_fault, NULL, true },
        /* a VCOREFS call of the secure monitor without a processor */
        { "vcorefs", &t70p.vcorefs, t70p_vcorefs },
    };

    t70p.s = s;
    t70p.gic = gic;
    t70p.battery_mv = 3900;
    t70p.battery_ma = -300;
    t70p.battery_dc = 250;
    t70p_board_curve(machine->dtb);
    t70p.board_dc = 300;
    t70p.soc_dc = 450;
    t70p.rtc_tick = timer_new_ns(rtc_clock, t70p_rtc_second, NULL);
    t70p.scan = timer_new_ns(QEMU_CLOCK_VIRTUAL, t70p_scan, NULL);
    t70p.wdt = timer_new_ns(QEMU_CLOCK_VIRTUAL, t70p_wdt_expired, NULL);
    for (unsigned i = 0; i < ARRAY_SIZE(properties); i++) {
        T70pProperty *p = g_new(T70pProperty, 1);

        *p = (T70pProperty){ properties[i].value, properties[i].changed,
                             properties[i].fault };
        object_property_add(OBJECT(machine), properties[i].name,
                            p->fault ? "uint32" : "int32", t70p_property_get,
                            t70p_property_set, NULL, p);
    }
    object_property_add_str(OBJECT(machine), "platform-trace", t70p_trace_get,
                            t70p_trace_set);
    t70p_soc_init();
}

static void t70_platform_reset(T70Test *s)
{
    t70p.epoch++;
    t70p_gpio_reset();
    t70p_soc_reset();
    hub_reset();
    t70p_misc_reset();
    t70p_pmic_reset();
    t70p_i2c_reset();
    t70p_wdt_reset();
    t70p_misc2_reset();
    for (unsigned word = 0; word < 5; word++) {
        t70p.eint_latch[word] = 0;
    }
    t70p_lines();
    timer_mod(t70p.scan, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 50 * T70P_MS);
}
