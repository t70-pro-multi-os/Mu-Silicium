/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Retained HX83132 on MT6789 I2C0. Model the running firmware register
 * window and contact FIFO used by GpioPlatformDxe, HimaxTouchDxe and XNU.
 * The board's existing I2C controller performs the actual PIO / APDMA work.
 */
static struct {
    T70pChip chip;
    int32_t present;
    int32_t contact[2]; /* zero = up; bit 24 down, bits 23:12 X, 11:0 Y */
    uint32_t window;
    bool pending, reading, sensing;
} t70_hx;

static void t70_hx_reset(T70pChip *chip)
{
    memset(chip->reg, 0, sizeof(chip->reg));
    chip->pointer = 0;
    t70_hx.window = 0;
    t70_hx.reading = false;
    t70_hx.sensing = false;
    t70_hx.pending = false;
    memset(t70_hx.contact, 0, sizeof(t70_hx.contact));
    if (t70_hx.present) {
        t70p_pad(9, true);
    }
}

static void t70_hx_present(void)
{
    t70_hx_reset(&t70_hx.chip);
    t70p_pad(9, true);
}

static void t70_hx_changed(void)
{
    if (t70_hx.present && t70_hx.sensing && t70p_pin_level(152)) {
        t70_hx.pending = true;
        t70p_pad(9, false);
    }
}

static bool t70_hx_write(T70pChip *chip, const uint8_t *data, unsigned n)
{
    if (!t70_hx.present || !t70p_pin_level(152) || !n) {
        return false;
    }
    chip->pointer = data[0];
    if (n == 1) {
        return true;
    }
    switch (data[0]) {
    case 0x13:
    case 0x0d:
        if (n != 2) {
            return false;
        }
        chip->reg[data[0]] = data[1];
        return true;
    case 0:
        if ((n != 5 && n != 9) || chip->reg[0x13] != 0x31 ||
            chip->reg[0x0d] != 0x10) {
            return false;
        }
        t70_hx.window = ldl_le_p(data + 1);
        t70_hx.reading = false;
        return n == 5 || (t70_hx.window == 0x9000005c &&
                          ldl_le_p(data + 5) == 0);
    case 0x0c:
        t70_hx.reading = n == 2 && data[1] == 0;
        return t70_hx.reading;
    case 0x31:
        t70_hx.sensing = n == 2 && data[1] == 0 && t70_hx.window == 0x9000005c;
        return t70_hx.sensing;
    default:
        return false;
    }
}

static bool t70_hx_read(T70pChip *chip, uint8_t *data, unsigned n)
{
    if (!t70_hx.present || !t70p_pin_level(152)) {
        return false;
    }
    if ((chip->pointer == 0x13 || chip->pointer == 0x0d) && n == 1) {
        data[0] = chip->reg[chip->pointer];
        return true;
    }
    if (chip->pointer == 0x08 && n == 4 && t70_hx.reading) {
        switch (t70_hx.window) {
        case 0x900000d0:
            stl_le_p(data, 0x83132a00);
            return true;
        case 0x900000a8:
            stl_le_p(data, 5);
            return true;
        default:
            return false;
        }
    }
    if (chip->pointer != 0x30 || (n != 56 && n != 68) ||
        !t70_hx.sensing || !t70_hx.pending) {
        return false;
    }
    /* Ten coordinate slots, a pressure byte per slot, and a count at 52.
     * No pen. The last byte balances the complete frame checksum. */
    memset(data, 0, n);
    memset(data, 0xff, 40);
    for (unsigned i = 0; i < ARRAY_SIZE(t70_hx.contact); ++i) {
        uint32_t point = t70_hx.contact[i];
        if (point & (1u << 24)) {
            stw_be_p(data + i * 4, (point >> 12) & 4095);
            stw_be_p(data + i * 4 + 2, point & 4095);
            data[40 + i] = 80;
            data[52]++;
        }
    }
    for (unsigned i = 0; i < 55; ++i) {
        data[55] -= data[i];
    }
    t70_hx.pending = false;
    t70p_pad(9, true);
    return true;
}
