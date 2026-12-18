/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional MT6789 radio control-plane fixture. No RF, firmware execution,
 * Wi-Fi DMA, HCI protocol or Windows PRM is emulated here. */
#define CONN_BASE 0x18000000
#define CONN_SIZE 0x00100000
#define BTIF_OFF 0x0100c000
#define APDMA_TX_OFF 0x00217b00
#define APDMA_RX_OFF 0x00217b80
#define SPM_OFF 0x6000
#define INFRA_OFF 0x1000
#define RGU_RESET_OFF 0x7018
#define CONN_WLAN_STATUS 0x4200
#define CONN_WLAN_MASK 0x4204
#define CONN_SCO_MASK (INFRA_OFF + 0xf00)
#define CONN_STIM_BASE 0x1f000000
#define CONN_POWER_FIELD 0x1f
#define BTIF_GATE (1U << 31)

static bool t70_conn_powered(T70Test *s)
{
    return (t70_reg(s, SPM_OFF + 0x304) & CONN_POWER_FIELD) == 0x0d &&
           !(t70_reg(s, INFRA_OFF + 0x220) & 0x46000) &&
           !(t70_reg(s, INFRA_OFF + 0x250) & 0x400) &&
           !(t70_reg(s, INFRA_OFF + 0x0c8) & (1U << 28));
}

static bool t70_bt_access(T70Test *s)
{
    return t70_conn_powered(s) &&
           !(t70_reg(s, INFRA_OFF + 0x90) & BTIF_GATE);
}

static void t70_conn_update_irqs(T70Test *s)
{
    bool on = t70_conn_powered(s), bt = t70_bt_access(s);
    qemu_set_irq(s->radio_irq[0], on && s->sco_pending &&
                 !(t70_reg(s, CONN_SCO_MASK) & (1U << 11))); /* GSIV439 */
    qemu_set_irq(s->radio_irq[1], on && (s->wlan_pending & s->wlan_mask));
    qemu_set_irq(s->radio_irq[2], on && s->bgf_pending);
    qemu_set_irq(s->radio_irq[3], bt && ((s->btif_rx_valid && (t70_reg(s, BTIF_OFF + 4) & 1U)) ||
                        (t70_reg(s, BTIF_OFF + 4) & 2U))); /* GSIV222 */
    qemu_set_irq(s->radio_irq[4], bt && (t70_reg(s, APDMA_TX_OFF) &
                 t70_reg(s, APDMA_TX_OFF + 4) & 1U));
    qemu_set_irq(s->radio_irq[5], bt && (t70_reg(s, APDMA_RX_OFF) &
                 t70_reg(s, APDMA_RX_OFF + 4) & 1U));
}

static void t70_conn_reset_fixture(T70Test *s)
{
    memset(s->conn_regs, 0, CONN_SIZE);
    memset(s->registers + BTIF_OFF, 0, 0x1000);
    memset(s->registers + APDMA_TX_OFF, 0, 0x100);
    s->wlan_mask = s->wlan_pending = 0;
    s->sco_pending = s->bgf_pending = s->btif_rx_valid = false;
    s->btif_tx_count = s->btif_tx_last = 0;
    t70_put(s, SPM_OFF + 0x304, 0x12); /* isolation + clock disable */
    t70_put(s, SPM_OFF + 0x16c, 0);
    t70_put(s, SPM_OFF + 0x170, 0);
    t70_put(s, INFRA_OFF + 0x220, 0x46000);
    t70_put(s, INFRA_OFF + 0x228, 0x46000);
    t70_put(s, INFRA_OFF + 0x250, 0x400);
    t70_put(s, INFRA_OFF + 0x258, 0x400);
    t70_put(s, INFRA_OFF + 0xc8, 1U << 28);
    t70_put(s, INFRA_OFF + 0x90, BTIF_GATE);
    t70_put(s, INFRA_OFF + 0x380, 0);
    t70_put(s, INFRA_OFF + 0x388, 0);
    t70_put(s, RGU_RESET_OFF, 0x1000);
    t70_put(s, CONN_SCO_MASK, 1U << 11);
    t70_conn_update_irqs(s);
}

static bool t70_conn_peripheral_read(T70Test *s, hwaddr off,
                                      unsigned size, uint64_t *value)
{
    if ((size != 4 && !(off == BTIF_OFF && size == 1)) || (off & 3)) {
        bool radio = (off >= BTIF_OFF && off < BTIF_OFF + 0x1000) ||
                     (off >= APDMA_TX_OFF && off < APDMA_RX_OFF + 0x80);
        *value = UINT64_MAX;
        return radio;
    }
    if (off >= BTIF_OFF && off < BTIF_OFF + 0x1000) {
        if (!t70_bt_access(s)) {
            *value = UINT32_MAX;
        } else if (off == BTIF_OFF + 0x14) {
            *value = 0x60 | s->btif_rx_valid;
        } else if (off == BTIF_OFF + 8) {
            uint32_t ier = t70_reg(s, BTIF_OFF + 4);
            *value = ((s->btif_rx_valid && (ier & 1U)) ? 4U : 0U) |
                     ((ier & 2U) ? 2U : 0U);
        } else if (off == BTIF_OFF) {
            *value = s->btif_rx_valid ? s->btif_rx : 0;
            s->btif_rx_valid = false;
            t70_conn_update_irqs(s);
        } else {
            *value = t70_reg(s, off);
        }
        return true;
    }
    if (off >= APDMA_TX_OFF && off < APDMA_RX_OFF + 0x80) {
        *value = t70_bt_access(s) ? t70_reg(s, off) : UINT32_MAX;
        return true;
    }
    return false;
}

static bool t70_conn_peripheral_write(T70Test *s, hwaddr off,
                                       uint32_t value, unsigned size)
{
    uint32_t n;
    hwaddr base;
    if ((size != 4 && !(off == BTIF_OFF && size == 1)) || (off & 3)) {
        bool radio = (off >= BTIF_OFF && off < BTIF_OFF + 0x1000) ||
                     (off >= APDMA_TX_OFF && off < APDMA_RX_OFF + 0x80);
        return radio; /* never fall through to generic register storage */
    }
    switch (off) {
    case SPM_OFF + 0x304:
        if ((value & 8U) && !(value & 4U) &&
            !(t70_reg(s, off) & 8U)) {
            return true; /* second assertion requires the primary request */
        }
        t70_put(s, off, value);
        t70_put(s, SPM_OFF + 0x16c, (value & 4U) ? 2U : 0);
        t70_put(s, SPM_OFF + 0x170, (value & 8U) ? 2U : 0);
        break;
    case SPM_OFF + 0x16c:
    case SPM_OFF + 0x170:
    case INFRA_OFF + 0x220:
    case INFRA_OFF + 0x228:
    case INFRA_OFF + 0x250:
    case INFRA_OFF + 0x258:
    case INFRA_OFF + 0xc8:
    case INFRA_OFF + 0x90:
        return true; /* acknowledgement/status cannot be written directly */
    case INFRA_OFF + 0x2a0:
    case INFRA_OFF + 0x2a4:
    case INFRA_OFF + 0x2a8:
    case INFRA_OFF + 0x2ac:
        base = (off & 8) ? INFRA_OFF + 0x250 : INFRA_OFF + 0x220;
        n = t70_reg(s, base);
        n = (off & 4) ? n & ~value : n | value;
        t70_put(s, base, n);
        t70_put(s, base + 8, n);
        break;
    case INFRA_OFF + 0xc0:
    case INFRA_OFF + 0xc4:
    case INFRA_OFF + 0x80:
    case INFRA_OFF + 0x84:
        base = (off & 0x40) ? INFRA_OFF + 0xc8 : INFRA_OFF + 0x90;
        n = t70_reg(s, base);
        t70_put(s, base, (off & 4) ? n & ~value : n | value);
        break;
    case RGU_RESET_OFF:
        if ((value & 0xff000000U) == 0x88000000U) {
            t70_put(s, off, value & 0x00ffffffU);
        }
        break;
    case CONN_SCO_MASK:
        t70_put(s, off, value);
        break;
    default:
        if (off >= BTIF_OFF && off < BTIF_OFF + 0x1000) {
            if (!t70_bt_access(s)) {
                return true;
            }
            if (off == BTIF_OFF) {
                s->btif_tx_count++;
                s->btif_tx_last = value & 0xff;
            } else if (off != BTIF_OFF + 0x14) {
                t70_put(s, off, value);
            }
        } else if (off >= APDMA_TX_OFF && off < APDMA_RX_OFF + 0x80) {
            if (!t70_bt_access(s)) {
                return true;
            }
            if (off == APDMA_TX_OFF || off == APDMA_RX_OFF) {
                t70_put(s, off, t70_reg(s, off) & value); /* write zero clears */
            } else {
                t70_put(s, off, value);
            }
        } else {
            return false;
        }
        break;
    }
    t70_conn_update_irqs(s);
    return true;
}

static uint64_t t70_conn_read(void *opaque, hwaddr off, unsigned size)
{
    T70Test *s = opaque;
    if (size != 4 || (off & 3) || !t70_conn_powered(s)) {
        return UINT32_MAX;
    }
    if (off == 0xb1010) {
        return (t70_reg(s, RGU_RESET_OFF) & 0x1000) ? 0 : 0x100c0000;
    }
    if (off == CONN_WLAN_STATUS) {
        return s->wlan_pending;
    }
    if (off == CONN_WLAN_MASK) {
        return s->wlan_mask;
    }
    return ldl_le_p(s->conn_regs + off);
}

static void t70_conn_write(void *opaque, hwaddr off, uint64_t value,
                            unsigned size)
{
    T70Test *s = opaque;
    if (size != 4 || (off & 3) || !t70_conn_powered(s)) {
        return;
    }
    if (off == CONN_WLAN_STATUS) {
        s->wlan_pending &= ~value; /* WPDMA status is write-one-to-clear */
    } else if (off == CONN_WLAN_MASK) {
        s->wlan_mask = value;
    } else if (off != 0xb1010) {
        stl_le_p(s->conn_regs + off, value);
    }
    t70_conn_update_irqs(s);
}

/* Test stimulus outside the guest's real register windows; only present
 * when explicitly selected. It cannot assert an IRQ through a closed gate. */
static uint64_t t70_conn_stim_read(void *opaque, hwaddr off, unsigned size)
{
    T70Test *s = opaque;
    switch (off) {
    case 0: return 0x5437434e; /* T7CN model marker */
    case 0x20: return s->btif_tx_count;
    case 0x24: return s->btif_tx_last;
    default: return 0;
    }
}

static void t70_conn_stim_write(void *opaque, hwaddr off, uint64_t value,
                                 unsigned size)
{
    T70Test *s = opaque;
    switch (off) {
    case 4: s->wlan_pending |= value; break;
    case 8:
        if (t70_bt_access(s) && !s->btif_rx_valid) {
            s->btif_rx = value & 0xff;
            s->btif_rx_valid = true;
        }
        break;
    case 12: s->sco_pending = value & 1; s->bgf_pending = value & 2; break;
    case 16: t70_put(s, APDMA_TX_OFF, value & 1); break;
    case 20: t70_put(s, APDMA_RX_OFF, value & 1); break;
    default: return;
    }
    t70_conn_update_irqs(s);
}

static const MemoryRegionOps t70_conn_ops = {
    .read = t70_conn_read, .write = t70_conn_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

static const MemoryRegionOps t70_conn_stim_ops = {
    .read = t70_conn_stim_read, .write = t70_conn_stim_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
    .impl.min_access_size = 4, .impl.max_access_size = 4,
};

static void t70_conn_init_fixture(T70Test *s, MachineState *machine,
                                  DeviceState *gic)
{
    const unsigned gsiv[] = {439, 441, 442, 222, 216, 217};
    s->conn_regs = g_malloc0(CONN_SIZE);
    for (unsigned i = 0; i < ARRAY_SIZE(gsiv); i++) {
        s->radio_irq[i] = qdev_get_gpio_in(gic, gsiv[i] - 32);
    }
    memory_region_init_io(&s->conn_window, OBJECT(machine), &t70_conn_ops, s,
                          "t70.conn", CONN_SIZE);
    memory_region_add_subregion(get_system_memory(), CONN_BASE, &s->conn_window);
    memory_region_init_io(&s->conn_stim, OBJECT(machine), &t70_conn_stim_ops, s,
                          "t70.conn-stimulus", 0x1000);
    memory_region_add_subregion(get_system_memory(), CONN_STIM_BASE, &s->conn_stim);
    t70_conn_reset_fixture(s);
}
