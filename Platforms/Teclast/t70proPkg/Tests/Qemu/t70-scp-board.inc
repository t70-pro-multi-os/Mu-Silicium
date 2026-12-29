/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Opt-in MT6789 sensor SCP model. The product firmware performs its own
 * oscillator calibration, mailbox startup and handoff. No sensor image is
 * executed. Profile 1 uses the 18 types observed on G3D1, profile 2 also
 * has ALS/PS, and 3 has an invalid LIST reply. Model names and data below
 * are synthetic test inputs, never a hardware inventory. */
#define HUB_BOX1 0x7fc000
#define HUB_BOX2 0x7fd000
#define HUB_BOX3 0x7fe000
#define HUB_RX (1u << 14)
#define HUB_ACK (1u << 13)
static int32_t hub_profile;
static struct {
    bool awake, released, started, oscillator, extended;
    uint32_t bases[6];
    uint32_t enabled[3];
    uint8_t seq;
    QEMUTimer *timer;
} hub;

static const struct {
    uint8_t type;
    const char *model;
    uint32_t gain;
    int32_t values[4];
} hub_inputs[] = {
    { 1, "qmi8658", 1000, { 80, -53, 9800 } },
    { 2, "qmc6308", 100, { 1922, 414, -3695 } },
    { 3, "orientation", 100, { 8800, 300, 200 } },
    { 4, "qmi8658", 10000, { 50, -120, 400 } },
    { 9, "gravity", 1000, { 0, 0, 9807 } },
    { 10, "linear_accel", 1000, { 80, -53, -7 } },
    { 11, "rotation", 1000000, { 0, 0, 0, 1000000 } },
    { 14, "mag_uncal", 100 }, { 15, "game_rotation", 1000000 },
    { 16, "gyro_uncal", 10000 }, { 17, "motion", 1, { 1 } },
    { 18, "step_detect", 1, { 1 } }, { 19, "step_count", 1, { 1234 } },
    { 20, "geo_rotation", 1000000 }, { 22, "tilt", 1, { 1 } },
    { 23, "wake", 1, { 1 } }, { 27, "dev_ori", 1, { 2 } },
    { 35, "accel_uncal", 1000 },
    { 5, "stk3x1x", 10, { 4230 } }, { 8, "stk3x1x", 1, { 1 } },
};

static unsigned hub_count(void)
{
    return ARRAY_SIZE(hub_inputs) - (hub_profile == 2 ? 0 : 2);
}

static uint8_t hub_crc(const uint8_t *p)
{
    uint8_t v = 0;

    for (unsigned i = 0; i < 4; i++) {
        v ^= p[i];
        for (unsigned n = 0; n < 8; n++) {
            v = (v >> 1) ^ ((v & 1) ? 0x8c : 0);
        }
    }
    return v;
}

static void hub_reply(uint8_t command, uint32_t write, uint64_t ns)
{
    uint8_t *frame = t70p.s->registers + HUB_BOX2 + 14 * 8;
    uint32_t pending = t70_reg(t70p.s, HUB_BOX2 + 0x10c);

    if (pending & HUB_RX) {
        return;
    }
    memset(frame, 0, 28);
    frame[0] = ++hub.seq;
    frame[2] = command;
    frame[3] = command == 4 ? 0 : 20;
    frame[4] = hub_crc(frame);
    if (command == 5 && hub_profile == 3) {
        frame[4] ^= 1;
    }
    stl_le_p(frame + 8, write);
    stq_le_p(frame + 12, ns);
    stq_le_p(frame + 20, ns * 13 / 1000);
    t70_put(t70p.s, HUB_BOX2 + 0x10c, pending | HUB_RX);
}

/* Limit all simulated bus-master access to the guest's LK scp_share area. */
static uint8_t *hub_window(unsigned id, uint32_t stride, uint32_t *length)
{
    uint32_t addr = hub.bases[id];
    uint64_t limit = MIN((uint64_t)0x8f6f0000, T70_RAM + memory_region_size(t70p.s->ram));
    uint8_t *p;

    if (addr < 0x8f000000 || addr + 16ULL > limit) {
        return NULL;
    }
    p = (uint8_t *)memory_region_get_ram_ptr(t70p.s->ram) + (addr - T70_RAM);
    *length = ldl_le_p(p + 8);
    if (!*length || *length % stride || addr + 16ULL + *length > limit ||
        ldl_le_p(p + 12) != stride) {
        return NULL;
    }
    return p;
}

static void hub_list(void)
{
    uint32_t length, bytes = hub_count() * 40;
    uint8_t *p = hub_window(2, 40, &length);

    if (!p || bytes >= length) {
        return;
    }
    for (unsigned i = 0; i < hub_count(); i++) {
        uint8_t *entry = p + 16 + i * 40;
        memset(entry, 0, 40);
        entry[0] = hub_inputs[i].type;
        stl_le_p(entry + 4, hub_inputs[i].gain);
        pstrcpy((char *)entry + 8, 16, hub_inputs[i].model);
        pstrcpy((char *)entry + 24, 16, "QEMU");
    }
    stl_le_p(p + 4, bytes);
    hub_reply(5, bytes, 0);
}

static void hub_tick(void *opaque)
{
    int64_t ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t length, stride = hub.extended ? 76 : 36;
    uint8_t *p;
    unsigned written = 0;

    if (!hub_profile || !hub.started) {
        return;
    }
    timer_mod(hub.timer, ns + 20 * T70P_MS);
    if (t70_reg(t70p.s, HUB_BOX2 + 0x10c) & HUB_RX) {
        return;
    }
    p = hub_window(hub.extended, stride, &length);
    if (!p) {
        return;
    }
    uint32_t pos = ldl_le_p(p + 4);
    if (pos >= length || pos % stride) {
        return;
    }
    for (unsigned i = 0; i < hub_count(); i++) {
        unsigned type = hub_inputs[i].type;
        uint32_t next = (pos + stride) % length;
        if ((type == 27) != hub.extended ||
            !(hub.enabled[type / 32] & (1u << (type % 32))) ||
            next == ldl_le_p(p)) {
            continue;
        }
        uint8_t *record = p + 16 + pos;
        memset(record, 0, stride);
        record[0] = type;
        record[2] = 3;
        stq_le_p(record + 4, ns);
        for (unsigned j = 0; j < 4; ++j) {
            stl_le_p(record + 12 + j * 4, hub_inputs[i].values[j]);
        }
        pos = next;
        written++;
    }
    if (written) {
        stl_le_p(p + 4, pos);
        hub_reply(hub.extended ? 2 : 0, pos, ns);
    }
    hub.extended = !hub.extended;
}

static void hub_control(void)
{
    uint8_t *frame = t70p.s->registers + HUB_BOX2;
    uint8_t *ack = frame + 13 * 8;
    unsigned type = frame[1], command = frame[2];
    uint32_t pending = t70_reg(t70p.s, HUB_BOX2 + 0x10c);
    bool accepted = false;

    if ((pending & HUB_ACK) || frame[4] != hub_crc(frame)) {
        return;
    }
    if (!type && command == 11 && frame[3] == 36 && frame[8] <= 4) {
        accepted = true;
        for (unsigned i = 0; i < frame[8]; ++i) {
            unsigned id = frame[9 + i * 8];
            if (id >= ARRAY_SIZE(hub.bases)) {
                accepted = false;
                break;
            }
            hub.bases[id] = ldl_le_p(frame + 13 + i * 8);
        }
    } else if (!type && command == 10 && frame[3] == 48) {
        accepted = true;
    } else if (type && ((command == 1 && frame[3] == 16) ||
                        (command == 0 && !frame[3]))) {
        for (unsigned i = 0; i < hub_count(); i++) {
            if (hub_inputs[i].type == type) {
                uint32_t bit = 1u << (type % 32);
                if (command) {
                    hub.enabled[type / 32] |= bit;
                    timer_mod(hub.timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 10 * T70P_MS);
                } else {
                    hub.enabled[type / 32] &= ~bit;
                }
                accepted = true;
                break;
            }
        }
    }
    memset(ack, 0, 8);
    memcpy(ack, frame, 3);
    ack[3] = accepted ? 0 : 0xff;
    ack[4] = hub_crc(ack);
    t70_put(t70p.s, HUB_BOX2 + 0x10c, pending | HUB_ACK);
}

static bool hub_smc(uint64_t *x)
{
    unsigned function = x[0] & ~0x40000000ULL;
    if (!hub_profile) {
        return false;
    }
    if (function == 0x82000232) {
        if (x[1] == 2 || x[1] == 3) {
            hub.oscillator = x[1] == 2;
        }
        x[0] = x[1] = 0;
        return true;
    }
    if (function != 0x82000528) {
        return false;
    }
    if (x[1] == 10 && x[2] == 3) {
        x[0] = 0xc0000;
    } else if (x[1] == 3) {
        hub.released = true;
        t70_put(t70p.s, HUB_BOX3 + 15 * 8, 0xc0000);
        t70_put(t70p.s, HUB_BOX3 + 0x10c, 1u << 15);
        x[0] = 0;
    } else if (x[1] == 12) {
        hub.started = hub.released;
        x[0] = 0;
    } else {
        return false;
    }
    return true;
}

static bool hub_write(hwaddr off, uint32_t value)
{
    T70Test *s = t70p.s;
    if (!hub_profile) {
        return false;
    }
    switch (off) {
    case 0x220:
        if (value == 0x9010 && hub.oscillator &&
            ((t70_reg(s, 0x17c) >> 16) & 127) == 0x24 &&
            (t70_reg(s, 0x140) >> 24) == 3) {
            uint32_t con = t70_reg(s, 0xc2c0), khz = 0;
            switch (con & ~127u) {
            case 0x0038a900: khz = 250000; break;
            case 0x0052a900: khz = 330000; break;
            case 0x005ea900: khz = 400000; break;
            }
            khz = khz * (600 + (con & 127) * 800 / 140) / 1000;
            t70_put(s, 0x224, khz / 4 * 1024 / 26000);
            t70_put(s, off, value & ~16u);
            return true;
        }
        return false;
    case 0x1b14:
        hub.awake = value == 0xa1;
        t70_put(s, off, value & ~3u);
        return true;
    case 0x1b18:
        t70_put(s, 0x1b14, 0);
        return true;
    case HUB_BOX1 + 0x10c:
    case HUB_BOX2 + 0x10c:
    case HUB_BOX3 + 0x10c:
        t70_put(s, off, t70_reg(s, off) & ~value);
        return true;
    case HUB_BOX1 + 0x100:
        if (hub.released && hub.awake && value == 4) {
            t70_put(s, HUB_BOX1 + 0x10c, 1u << 21);
        }
        return true;
    case HUB_BOX2 + 0x100:
        if (hub.awake && value == 256) {
            uint8_t *notify = s->registers + HUB_BOX2 + 64;
            if (hub_crc(notify) == notify[4]) {
                if (notify[2] == 4) {
                    hub_reply(4, 0, 0);
                } else if (notify[2] == 5 && hub.started) {
                    hub_list();
                }
            }
        } else if (hub.awake && hub.started && value == 1) {
            hub_control();
        }
        return true;
    default:
        return false;
    }
}

static void hub_reset(void)
{
    if (hub.timer) {
        timer_del(hub.timer);
        timer_free(hub.timer);
    }
    memset(&hub, 0, sizeof(hub));
    hub.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hub_tick, NULL);
    if (hub_profile) {
        memset(t70p.s->registers + HUB_BOX1, 0, 0x3000);
    }
}
