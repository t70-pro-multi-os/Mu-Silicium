/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The virtual T70 Pro. CPUs, MMU, GIC and timers are QEMU's (TCG, or HVF on a
 * Mac), laid out as the tablet's MADT and GTDT say; the hardware models are
 * the t70-* files. A register that no model owns is plain storage, and the
 * machine property "unmodelled" lists every such page that the guest touched.
 *
 * -kernel and -dtb play LK: -kernel is the Android boot image that LK starts
 * (header v4, LZ4 legacy kernel, unpacked to 0x40000000) and -dtb the device
 * tree as LK hands it over at 0x47c80000 (virtual-tablet.py writes it). CPU 0
 * enters at EL1 with x0 pointing to the tree, as below GenieZone, and the
 * registers hold what LK leaves behind. Without -kernel, or with tablet=off,
 * it is the bare board of the firmware probes: no model unless switched on,
 * no monitor services, no LK state.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/guest-random.h"
#include "qemu/log.h"
#include "exec/ramlist.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/boards.h"
#include "crypto/hmac.h"
#include "crypto/random.h"
#include "hw/arm/boot.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/cpu.h"
#include "hw/intc/arm_gicv3_common.h"
#include "hw/loader.h"
#include "hw/qdev-properties.h"
#include "hw/irq.h"
#include "hw/sysbus.h"
#include "hw/pci-host/gpex.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_host.h"
#include "hw/ufs/ufs.h"
#include "migration/blocker.h"
#include "qobject/qlist.h"
#include "system/address-spaces.h"
#include "system/hvf.h"
#include "system/reset.h"
#include "system/system.h"
#include "system/tcg.h"
#include "qemu/module.h"
#include "target/arm/cpu.h"
#include "target/arm/gtimer.h"
#include "target/arm/internals.h"
#include "ui/console.h"

#define T70_RAM 0x40000000
#define T70_LK_DTB 0x47c80000 /* first address that BootShim.S accepts */
#define T70_CPUS 8
#define T70_GIC_IRQS 640      /* stock DTB: GSIV up to 566 */
#define T70_IO 0x10000000
#define T70_IO_SIZE 0x30000000
#define T70_SOC_SIZE 0x05000000 /* the part the model hooks see */

bool t70_msdc_inserted(DeviceState *dev);

typedef struct {
    MemoryRegion mmio;
    MemoryRegion ufs_window;
    DeviceState *msdc;
    DeviceState *ufs;
    qemu_irq usb_vbus;
    MemoryRegion *ram;
    uint8_t *registers;
    uint16_t pmic[0x10000];
    uint32_t pwrap_data, pwrap_write, pwrap_fsm;
    bool usb_board;
    bool usb_board_cold_attach;
    uint8_t i2c_fifo[32], tcpc[256], sc[256], pointer[128];
    unsigned fifo_n, fifo_pos;
    uint32_t i2c_starts, chip_writes, i2c_nacks, bad_i2c_width;
    uint32_t tcpc98_event_reads, tcpc98_ack_writes, tcpc98_confirm_reads;
    uint32_t sc03_boost_on_writes, sc03_boost_off_writes;
    uint8_t sc0a_at_boost;
    uint32_t tcpc1a_open_writes, tcpc1a_source_writes;
    uint32_t tcpc_power_present_transitions;
    uint32_t tcpc_vsafe0_clear_transitions, tcpc_vsafe0_reassert_transitions;
    uint32_t tcpc1e_safe_reads, tcpc1e_present_reads;
    uint32_t tcpc97_safe_reads, tcpc97_clear_reads, sc03_boost_on_reads;
    uint32_t sc0b_reads, sc14_reads;
    uint8_t tcpc98_first_event_value, tcpc98_last_ack_value;
    uint8_t tcpc98_last_confirm_value;
    uint8_t sc14_last_read;
} T70Test;

#include "t70-usb-board.inc"
#include "t70-conn-board.inc"
#if __has_include("t70-platform-board.inc")
#include "t70-platform-board.inc"
#define T70_PLATFORM_BOARD
#endif
#if __has_include("t70-wifi-board.inc")
#include "t70-wifi-board.inc"
#define T70_WIFI_BOARD
#endif
#if __has_include("t70-modem-board.inc")
#include "t70-modem-board.inc"
#define T70_MODEM_BOARD
#endif

static bool t70_conn_write_hook(T70Test *s, hwaddr off, uint64_t value,
                                unsigned size)
{
    return t70_conn_peripheral_write(s, off, value, size);
}

/* Hardware models, asked in this order. Offsets count from 0x10000000. */
static const struct {
    const char *name;
    void (*init)(T70Test *s, MachineState *machine, DeviceState *gic);
    void (*reset)(T70Test *s);
    bool (*read)(T70Test *s, hwaddr off, unsigned size, uint64_t *value);
    bool (*write)(T70Test *s, hwaddr off, uint64_t value, unsigned size);
} t70_models[] = {
#ifdef T70_PLATFORM_BOARD
    { "platform-board", t70_platform_init, t70_platform_reset,
      t70_platform_read, t70_platform_write },
#endif
    { "conn-board", t70_conn_init_fixture, t70_conn_reset_fixture,
      t70_conn_peripheral_read, t70_conn_write_hook },
#ifdef T70_WIFI_BOARD
    { "wifi-board", t70_wifi_init, t70_wifi_reset,
      t70_wifi_read, t70_wifi_write },
#endif
#ifdef T70_MODEM_BOARD
    { "modem-board", t70_modem_init, t70_modem_reset,
      t70_modem_read, t70_modem_write },
#endif
};

#include "t70-pauth.inc"

enum { T70_UNSET, T70_OFF, T70_ON };

typedef struct {
    MachineState parent_obj;
    uint8_t ufs, usb_board, usb_board_active, usb_board_cold_attach;
    uint8_t virtualization, tablet, pauth, models[ARRAY_SIZE(t70_models)];
    T70PauthState *pac;
    Error *pac_migration_blocker;
    ARMCPU *cpus[T70_CPUS];
    T70Test *board;
    QemuConsole *console;
    uint32_t scanout[4];
    uint32_t (*touched)[2]; /* per page of plain storage: reads, writes */
} T70MachineState;

static T70MachineState *t70_machine;

/* The tablet is what LK starts: on with -kernel, unless tablet= says otherwise. */
static bool t70_tablet(void)
{
    return t70_machine->tablet == T70_UNSET ?
           !!MACHINE(t70_machine)->kernel_filename :
           t70_machine->tablet == T70_ON;
}

/* A switch that was not given follows the tablet. */
static bool t70_on(uint8_t flag)
{
    return flag == T70_UNSET ? t70_tablet() : flag == T70_ON;
}

static bool t70_model_on(unsigned i)
{
    return t70_on(t70_machine->models[i]);
}

static uint64_t t70_read(void *opaque, hwaddr off, unsigned size)
{
    T70Test *s = opaque;
    uint64_t value = 0;
    for (unsigned i = 0; off < T70_SOC_SIZE && i < ARRAY_SIZE(t70_models); i++) {
        if (t70_model_on(i) && t70_models[i].read(s, off, size, &value)) {
            return value;
        }
    }
    if (s->usb_board && t70_usb_board_read(s, off, size, &value)) {
        return value;
    }
    if (off == 0x5200) {
        /* GPIO7, active high, is driven by real QEMU card media presence. */
        memcpy(&value, s->registers + off, size);
        return (value & ~(1U << 7)) |
               ((uint32_t)t70_msdc_inserted(s->msdc) << 7);
    }
    if (off == 0xf000 && tcg_enabled() && !t70_tablet()) {
        /* Test-only observational counter: count and clear written FB pages.
         * Rewriting identical pixels still counts, unlike frame hashes. */
        const hwaddr base = 0x09000000, length = 0xc08000;
        DirtyBitmapSnapshot *snap = memory_region_snapshot_and_clear_dirty(
            s->ram, base, length, DIRTY_MEMORY_VGA);
        for (hwaddr at = base; at < base + length; at += 4096) {
            value += memory_region_snapshot_get_dirty(s->ram, snap, at, 4096);
        }
        g_free(snap);
        return value;
    }
    if (off == 0x268a8) {
        return (1u << 15) | (s->pwrap_fsm << 1); /* AP SWINF2 init done */
    }
    if (off == 0x26894) {
        return s->pwrap_data;
    }
    t70_machine->touched[off >> 12][0]++;
    memcpy(&value, s->registers + off, size);
    return value;
}

static void t70_write(void *opaque, hwaddr off, uint64_t value, unsigned size)
{
    T70Test *s = opaque;
    for (unsigned i = 0; off < T70_SOC_SIZE && i < ARRAY_SIZE(t70_models); i++) {
        if (t70_model_on(i) && t70_models[i].write(s, off, value, size)) {
            return;
        }
    }
    if (t70_gpio_write(s, off, value, size)) {
        return;
    }
    if (s->usb_board && t70_usb_board_write(s, off, value, size)) {
        return;
    }
    memcpy(s->registers + off, &value, size);
    if (off == 0x26ff0 && size == 4 && !t70_tablet()) {
        /* Test-only injection into PMIC IRQ status. The high half holds PSC
         * key flags, the low bit indicates an expired RTC alarm. */
        s->pmic[0x91c] = value >> 16;
        s->pmic[0x53a] = value & 1;
        s->pmic[0x58a] = value & 1;
        s->pmic[0x19e] = (s->pmic[0x91c] ? 4 : 0) |
                         ((s->pmic[0x53a] & s->pmic[0x52e] & 1) ? 8 : 0);
    } else if (off == 0x26884) {
        s->pwrap_write = value;
    } else if (off == 0x268a4) {
        s->pwrap_fsm = 0;
    } else if (off == 0x26880) {
        unsigned reg = value & 0xffff;
        if (value & (1U << 29)) {
            if (reg == 0x53a) {
                s->pmic[reg] &= ~s->pwrap_write; /* PMIC SCK status is W1C. */
                if (!s->pmic[reg]) {
                    s->pmic[0x19e] &= ~8U;
                }
            } else {
                s->pmic[reg] = s->pwrap_write;
                if (reg == 0x52e) {
                    s->pmic[0x19e] &= ~8U;
                    if (s->pmic[0x53a] & s->pmic[0x52e] & 1) {
                        s->pmic[0x19e] |= 8U;
                    }
                }
            }
            s->pwrap_fsm = 0;
        } else {
            s->pwrap_data = s->pmic[reg];
            if (reg == 0x58a) {
                s->pmic[reg] = 0; /* RTC child status is read-clear. */
            }
            s->pwrap_fsm = 6;
        }
    } else {
        t70_machine->touched[off >> 12][1]++;
    }
}

/* The pages of plain storage that the guest used: address, reads, writes. */
static char *t70_get_unmodelled(Object *obj, Error **errp)
{
    T70MachineState *m = (T70MachineState *)obj;
    GString *text = g_string_new(NULL);

    for (unsigned page = 0; m->touched && page < T70_IO_SIZE >> 12; page++) {
        if (m->touched[page][0] || m->touched[page][1]) {
            g_string_append_printf(text, "%#x %u %u\n", T70_IO + (page << 12),
                                   m->touched[page][0], m->touched[page][1]);
        }
    }
    return g_string_free(text, false);
}

static const MemoryRegionOps t70_ops = {
    .read = t70_read,
    .write = t70_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/*
 * SiP services of the stock BL31 (tee.img V1.08, table at 0x4822c000). Both
 * the SMC32 and the SMC64 number select a service. The platform and the modem
 * model answer the services of their blocks. An unknown one returns false and
 * gets NOT_SUPPORTED.
 */
static bool t70_sip_call(CPUARMState *env)
{
    uint64_t *x = env->xregs;

    if (t70_pauth_call(t70_machine->pac, env)) {
        return true;
    }
#ifdef T70_PLATFORM_SMC
    if (t70_model_on(0) && /* the platform is first */
        t70_platform_smc(t70_machine->board, x)) {
        return true;
    }
#endif
    switch (x[0] & ~0x40000000ULL) {
    case 0x82000232: /* SCP_DVFS: resource request, ULPOSC2 calibration */
    case 0x82000273: /* MMC */
    case 0x82000276: /* UFS: reference clock, device power, VCC notice */
    case 0x82000517: /* AUDIO: INIT, DRAM request */
        x[0] = 0;
        return true;
    case 0x8200026a: /* GET_RANDOM, tag "trng": four words */
        if (x[1] != 0x74726e67) {
            return false;
        }
        for (unsigned i = 0; i < 4; i++) {
            uint32_t word;

            qemu_guest_getrandom_nofail(&word, sizeof(word));
            x[i] = word;
        }
        return true;
    case 0x82000505: /* CCCI: modem power, state and clocks */
#ifdef T70_MODEM_SMC
        if (t70_model_on(ARRAY_SIZE(t70_models) - 1)) { /* the modem is last */
            return t70_modem_smc(t70_machine->board, x);
        }
#endif
        return false;
    case 0x82000506: /* VCOREFS: INIT returns the DRAM profile in x1 */
        x[0] = x[1] = 0;
        return true;
    case 0x8200050b: /* EMIDBG 0x482187ec: only commands 4 and 5 exist */
        x[0] = x[1] == 4 || x[1] == 5 ? 0 : -2ULL;
        return true;
    case 0x82000528: /* TINYSYS_SCP: LK loaded no image, so its size is 0 */
        x[0] = 0;
        return true;
    default:
        return false;
    }
}

static void t70_ufs_init(MachineState *machine, T70Test *s, DeviceState *gic)
{
    DeviceState *bridge = qdev_new(TYPE_GPEX_HOST);
    DeviceState *ufs = qdev_new("ufs");

    sysbus_realize_and_unref(SYS_BUS_DEVICE(bridge), &error_fatal);
    sysbus_connect_irq(SYS_BUS_DEVICE(bridge), 0,
                      qdev_get_gpio_in(gic, 169 - 32));
    ufs->id = g_strdup("ufs0");
    qdev_prop_set_bit(ufs, "mcq", false);
    qdev_prop_set_int32(ufs, "addr", PCI_DEVFN(1, 0));
    qdev_realize_and_unref(ufs, BUS(PCI_HOST_BRIDGE(bridge)->bus), &error_fatal);
    s->ufs = ufs;
    /* PCI is only QEMU's transport plumbing. The unchanged firmware sees
     * its stock non-PCI UFS MMIO address and uses its actual HC protocol. */
    memory_region_init_alias(&s->ufs_window, OBJECT(machine),
        "t70.ufs-standard-registers",
        sysbus_mmio_get_region(SYS_BUS_DEVICE(bridge), 1), 0x11270000, 0x1000);
    memory_region_add_subregion_overlap(get_system_memory(), 0x11270000,
                                       &s->ufs_window, 1);
}

static void t70_ufs_reset(T70Test *s)
{
    PCIDevice *pci;
    uint32_t value;
    /* Stock T70 geometry: two boot LUs plus an HPB-enabled user LU.
     * Configure the virtual descriptors before guest execution; no HPB cache
     * or MediaTek-specific hardware behavior is emulated. */
    UfsHc *ufs = UFS(s->ufs);
    /* The T70 handoff is defined for the board's UFSHCI 2.x register set. */
    ufs->reg.ver = 0x0210;
    for (unsigned lun = 0; lun < 3; lun++) {
        if (ufs->lus[lun]) {
            ufs->lus[lun]->unit_desc.lu_enable = lun == 2 ? 2 : 1;
            ufs->lus[lun]->unit_desc.boot_lun_id = lun < 2 ? lun + 1 : 0;
        }
    }
    pci = PCI_DEVICE(s->ufs);
    pci_default_write_config(pci, PCI_BASE_ADDRESS_0, 0x11270000, 4);
    pci_default_write_config(pci, PCI_COMMAND,
                             PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER, 2);
    /* Explicit inherited-clock/VEMC/link fixtures. This does not emulate
     * MediaTek PHY, secure monitor or physical cold power sequencing. */
    s->pmic[0x1b1c] = 1;
    s->pmic[0x1e38] = 0x500;
    value = cpu_to_le32(0x10000000);
    memcpy(s->registers + 0x1272240, &value, sizeof(value));
    value = cpu_to_le32(1);
    address_space_write(&address_space_memory, 0x11270034,
                         MEMTXATTRS_UNSPECIFIED, &value, sizeof(value));
    value = cpu_to_le32(0x16); /* standard UIC DME_LINK_STARTUP */
    address_space_write(&address_space_memory, 0x11270090,
                         MEMTXATTRS_UNSPECIFIED, &value, sizeof(value));
    value = cpu_to_le32(0xffffffff);
    address_space_write(&address_space_memory, 0x11270020,
                         MEMTXATTRS_UNSPECIFIED, &value, sizeof(value));
}

/*
 * Registers as LK leaves them. The overlay, RDMA size and DSI size words were
 * read back on the tablet (Tests/Display/LkDisplayFixture.h, RAM trial 18);
 * the rest of the lit video-mode path follows that file's model of LK's
 * display driver. Watchdog: the last step of LK re-arms it for 30 s
 * (Tests/LkKernelHandoffTest.py: LENGTH 0xf008, RESTART), so it is enabled;
 * its other mode bits are not known. LK 0x44050 leaves CONN in reset through
 * SWSYSRST bit 12.
 */
static const uint32_t t70_lk_registers[][2] = {
    { 0x400500c, 0x400001 }, { 0x4005020, 0x057808c0 }, { 0x4005024, 0x07000005 },
    { 0x400502c, 2 }, { 0x4005050, 0x21ff }, { 0x4005058, 0x057808c0 },
    { 0x4005060, 0x100000 }, { 0x4005064, 0x2300 }, { 0x40050e0, 0x5a0001 },
    { 0x4005f60, 0xfe648000 },
    { 0x4007010, 1 }, { 0x4007014, 2240 }, { 0x4007018, 1400 },
    { 0x4013000, 1 }, { 0x4013014, 1 }, { 0x4013018, 0x3c },
    { 0x401301c, 0x30000 | 2240 * 3 }, { 0x4013020, 8 }, { 0x4013024, 32 },
    { 0x4013028, 230 }, { 0x401302c, 1400 }, { 0x4013038, 0x057808c0 },
    { 0x4013050, 16 }, { 0x4013054, 88 }, { 0x4013058, 108 },
    { 0x4000f18, 1 },
    { 0x000616c, 0x200000 }, { 0x0006170, 0x200000 }, { 0x0006354, 0xd },
    { 0x0007000, 1 }, { 0x0007004, 0xf000 }, { 0x0007018, 0x1000 },
};

static void t70_reset(MachineState *machine, ResetType type)
{
    T70MachineState *m = (T70MachineState *)machine;
    T70Test *s = m->board;

    qemu_devices_reset(type);
    if (type == RESET_TYPE_SNAPSHOT_LOAD) {
        return;
    }
    if (m->pac) {
        t70_pauth_reset(m->pac);
    }
    if (machine->kernel_filename && t70_tablet()) {
        for (unsigned i = 0; i < ARRAY_SIZE(t70_lk_registers); i++) {
            stl_le_p(s->registers + t70_lk_registers[i][0],
                     t70_lk_registers[i][1]);
        }
    }
    if (s->usb_board) {
        t70_usb_board_reset(s);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70_models); i++) {
        if (t70_model_on(i)) {
            t70_models[i].reset(s);
        }
    }
    if (s->ufs) {
        t70_ufs_reset(s);
    }
    if (!machine->kernel_filename) {
        return;
    }
    /* LK jumps to the image with the MMU off; PSCI holds the other CPUs. */
    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        cpu_reset(CPU(m->cpus[i]));
    }
    arm_emulate_firmware_reset(CPU(m->cpus[0]),
                               m->virtualization == T70_ON ? 2 : 1);
    cpu_set_pc(CPU(m->cpus[0]), T70_RAM);
    m->cpus[0]->env.xregs[0] = T70_LK_DTB;
    if (tcg_enabled()) {
        arm_rebuild_hflags(&m->cpus[0]->env);
    }
}

/* CPUs and GIC as in the MADT and GTDT of the tablet. */
static DeviceState *t70_cpus_init(MachineState *machine)
{
    static const struct { int timer, ppi; } timers[] = {
        { GTIMER_PHYS, 30 }, { GTIMER_VIRT, 27 }, { GTIMER_HYP, 26 },
        { GTIMER_SEC, 29 }, { GTIMER_HYPVIRT, 28 },
        { GTIMER_S_EL2_PHYS, 20 }, { GTIMER_S_EL2_VIRT, 19 },
    };
    static const int inputs[] = {
        ARM_CPU_IRQ, ARM_CPU_FIQ, ARM_CPU_VIRQ, ARM_CPU_VFIQ, ARM_CPU_NMI,
        ARM_CPU_VINMI,
    };
    T70MachineState *m = (T70MachineState *)machine;
    unsigned n = machine->smp.cpus;
    DeviceState *gic = qdev_new("arm-gicv3");
    SysBusDevice *gicbus = SYS_BUS_DEVICE(gic);
    QList *redists = qlist_new();
    Error *err = NULL;

    for (unsigned i = 0; i < n; i++) {
        const char *type = machine->cpu_type;
        Object *cpu;

        if (m->pac) {
            type = ARM_CPU_TYPE_NAME("cortex-a710");
        } else if (hvf_enabled()) {
            type = ARM_CPU_TYPE_NAME("host");
        } else if (t70_tablet() && i < 6) {
            type = ARM_CPU_TYPE_NAME("cortex-a55");
        }
        cpu = object_new(type);
        m->cpus[i] = ARM_CPU(cpu);
        if (m->pac) {
            object_property_set_bool(cpu, "pauth", true, &error_fatal);
        }
        object_property_set_int(cpu, "mp-affinity", i << ARM_AFF1_SHIFT,
                                &error_fatal);
        if (object_property_find(cpu, "has_el3")) {
            object_property_set_bool(cpu, "has_el3", false, &error_fatal);
        }
        if (object_property_find(cpu, "has_el2")) {
            /* A test that sets the registers itself may enter at EL2. */
            object_property_set_bool(cpu, "has_el2", machine->kernel_filename ?
                                     m->virtualization == T70_ON : true,
                                     &error_fatal);
        }
        object_property_set_int(cpu, "psci-conduit", QEMU_PSCI_CONDUIT_SMC,
                                &error_fatal);
        object_property_set_bool(cpu, "start-powered-off", i > 0,
                                 &error_fatal);
        if (!hvf_enabled()) {
            object_property_set_int(cpu, "cntfrq", 13000000, &error_fatal);
        }
        if (!qdev_realize_and_unref(DEVICE(cpu), NULL, &err)) {
            error_report_err(err);
            exit(1);
        }
        if (m->pac) {
            arm_register_el_change_hook(m->cpus[i], t70_pauth_select_keys, m->pac);
        }
    }

    qdev_prop_set_uint32(gic, "revision", 3);
    qdev_prop_set_uint32(gic, "num-cpu", n);
    qdev_prop_set_uint32(gic, "num-irq", T70_GIC_IRQS);
    qdev_prop_set_bit(gic, "has-security-extensions", false);
    qlist_append_int(redists, n);
    qdev_prop_set_array(gic, "redist-region-count", redists);
    sysbus_realize_and_unref(gicbus, &error_fatal);
    sysbus_mmio_map(gicbus, 0, 0x0c000000);
    sysbus_mmio_map(gicbus, 1, 0x0c040000);
    for (unsigned i = 0; i < n; i++) {
        DeviceState *cpu = DEVICE(m->cpus[i]);
        int ppi = T70_GIC_IRQS - GIC_INTERNAL + i * GIC_INTERNAL;

        for (unsigned t = 0; t < ARRAY_SIZE(timers); t++) {
            qdev_connect_gpio_out(cpu, timers[t].timer,
                                  qdev_get_gpio_in(gic, ppi + timers[t].ppi));
        }
        qdev_connect_gpio_out_named(cpu, "gicv3-maintenance-interrupt", 0,
                                    qdev_get_gpio_in(gic, ppi + 25));
        qdev_connect_gpio_out_named(cpu, "pmu-interrupt", 0,
                                    qdev_get_gpio_in(gic, ppi + 23));
        for (unsigned k = 0; k < ARRAY_SIZE(inputs); k++) {
            sysbus_connect_irq(gicbus, i + k * n,
                               qdev_get_gpio_in(cpu, inputs[k]));
        }
    }
    return gic;
}

/*
 * The panel shows what DISP_OVL0 scans out of guest memory: its lowest enabled
 * layer in the format LK and the firmware use (Ln_CON format 2 without swap,
 * blue first). Registers per layer n, + 0x20 * n: CON 0x30, SRC_SIZE 0x38,
 * PITCH 0x44, ADDR 0xf40 (stock mtk_disp_ovl.c).
 */
static void t70_display_update(void *opaque)
{
    T70MachineState *m = opaque;
    const uint8_t *ovl = m->board->registers + 0x4005000;
    uint32_t layers = ldl_le_p(ovl + 0xc) & 1 ? ldl_le_p(ovl + 0x2c) & 15 : 0;
    unsigned n = layers ? ctz32(layers) * 0x20 : 0;
    uint32_t scanout[4] = {
        ldl_le_p(ovl + 0xf40 + n), ldl_le_p(ovl + 0x38 + n),
        ldl_le_p(ovl + 0x44 + n) & 0xffff,
        layers ? ldl_le_p(ovl + 0x30 + n) & 0x0100f000 : 0,
    };
    unsigned width = scanout[1] & 0x1fff, height = scanout[1] >> 16 & 0x1fff;
    uint64_t at = (uint64_t)scanout[0] - T70_RAM;

    if (memcmp(scanout, m->scanout, sizeof(scanout))) {
        memcpy(m->scanout, scanout, sizeof(scanout));
        if (scanout[3] == 0x2000 && width && height &&
            scanout[2] >= width * 4 && scanout[0] >= T70_RAM &&
            at + (uint64_t)scanout[2] * height <= current_machine->ram_size) {
            dpy_gfx_replace_surface(m->console, qemu_create_displaysurface_from(
                width, height, PIXMAN_x8r8g8b8, scanout[2],
                (uint8_t *)memory_region_get_ram_ptr(m->board->ram) + at));
        } else {
            dpy_gfx_replace_surface(m->console,
                                    qemu_create_displaysurface(2240, 1400));
        }
    }
    dpy_gfx_update_full(m->console);
}

/* LZ4 legacy frame ("lz4 -l", magic 0x184c2102): blocks of 4-byte size + data. */
static size_t t70_lz4(const uint8_t *in, size_t n, uint8_t *out, size_t room)
{
    size_t ip = 4, op = 0;

    while (ip + 4 <= n) {
        size_t end = ip + 4 + ldl_le_p(in + ip);

        ip += 4;
        if (end > n) {
            return 0;
        }
        while (ip < end) {
            unsigned token = in[ip++], byte;
            size_t length = token >> 4, back;

            for (byte = length == 15 ? 255 : 0; byte == 255 && ip < end;) {
                length += byte = in[ip++];
            }
            if (length > end - ip || length > room - op) {
                return 0;
            }
            memcpy(out + op, in + ip, length);
            ip += length;
            op += length;
            if (ip == end) {
                break; /* the last sequence of a block has literals only */
            }
            if (end - ip < 2) {
                return 0;
            }
            back = lduw_le_p(in + ip);
            ip += 2;
            length = token & 15;
            for (byte = length == 15 ? 255 : 0; byte == 255 && ip < end;) {
                length += byte = in[ip++];
            }
            length += 4;
            if (!back || back > op || length > room - op) {
                return 0;
            }
            for (; length; length--, op++) {
                out[op] = out[op - back];
            }
        }
    }
    return op;
}

/*
 * What LK does with the boot partition and its device tree: the kernel of an
 * Android boot image (header v4: size at 8, version at 40, kernel on the
 * second 4 KiB page) is unpacked to the start of RAM and the tree copied to
 * 0x47c80000. Both come back at every reset, as LK runs again.
 */
static void t70_lk_load(MachineState *machine)
{
    g_autofree char *image = NULL;
    g_autofree uint8_t *kernel = g_malloc(T70_LK_DTB - T70_RAM);
    gsize size, n = 0;

    if (g_file_get_contents(machine->kernel_filename, &image, &size, NULL) &&
        size > 0x1004 && !memcmp(image, "ANDROID!", 8) &&
        ldl_le_p(image + 40) == 4 && ldl_le_p(image + 8) <= size - 0x1000) {
        const uint8_t *packed = (uint8_t *)image + 0x1000;

        n = ldl_le_p(image + 8);
        if (ldl_le_p(packed) == 0x184c2102) {
            n = t70_lz4(packed, n, kernel, T70_LK_DTB - T70_RAM);
        } else if (n <= T70_LK_DTB - T70_RAM) {
            memcpy(kernel, packed, n);
        } else {
            n = 0;
        }
    }
    if (!n || !machine->dtb ||
        rom_add_file_fixed(machine->dtb, T70_LK_DTB, -1) < 0) {
        error_report("-kernel needs an Android boot image (header v4) "
                     "and -dtb the device tree of LK");
        exit(1);
    }
    rom_add_blob_fixed("t70.lk-kernel", kernel, n, T70_RAM);
}

static void t70_init(MachineState *machine)
{
    static const GraphicHwOps display = { .gfx_update = t70_display_update };
    T70MachineState *m = (T70MachineState *)machine;
    MemoryRegion *sysmem = get_system_memory();
    T70Test *s = g_new0(T70Test, 1);
    DeviceState *gic;

    t70_machine = m;
    m->board = s;
    s->usb_board = t70_on(m->usb_board);
    s->usb_board_cold_attach = m->usb_board_cold_attach == T70_ON;
    if (machine->ram_size < 256 * MiB) {
        error_report("The firmware needs 256 MiB of memory");
        exit(1);
    }
    if (m->pauth == T70_ON) {
        if (!tcg_enabled() || (t70_tablet() && m->virtualization != T70_ON)) {
            error_report("T70 PAuth requires TCG and EL2 for the tablet boot path");
            exit(1);
        }
        m->pac = g_new0(T70PauthState, 1);
        error_setg(&m->pac_migration_blocker, "T70 PAuth keys are private to this VM");
        migrate_add_blocker(&m->pac_migration_blocker, &error_fatal);
    }
    gic = t70_cpus_init(machine);
    if (t70_tablet() || m->pac) {
        arm_sip_call = t70_sip_call;
    }

    memory_region_add_subregion(sysmem, T70_RAM, machine->ram);
    s->ram = machine->ram;
    if (tcg_enabled()) {
        memory_region_set_log(s->ram, true, DIRTY_MEMORY_VGA);
    }
    if (machine->kernel_filename) {
        t70_lk_load(machine);
    }

    /* Storage up to the start of RAM; everything mapped later lies above it. */
    s->registers = g_malloc0(T70_IO_SIZE);
    m->touched = g_malloc0(sizeof(*m->touched) * (T70_IO_SIZE >> 12));
    m->console = graphic_console_init(NULL, 0, &display, m);
    s->pmic[0x28] = 0xa;     /* PMIC presence fixture */
    /* Valid 3.3-V selectors, rails initially disabled. The actual PMIC
     * driver still reads, configures and enables these modeled registers. */
    s->pmic[0x1e48] = 0x500; /* VMCH */
    s->pmic[0x1e4c] = 0xd00; /* VMC */
    memset(s->registers + 0x10004, 0xff, 10); /* all keypad keys released */
    memory_region_init_io(&s->mmio, OBJECT(machine), &t70_ops, s,
                          "t70.registers", T70_IO_SIZE);
    memory_region_add_subregion_overlap(sysmem, T70_IO, &s->mmio, -1);
    for (unsigned i = 0; i < ARRAY_SIZE(t70_models); i++) {
        if (t70_model_on(i)) {
            t70_models[i].init(s, machine, gic);
        }
    }
    if (t70_on(m->ufs)) {
        t70_ufs_init(machine, s, gic);
    }
    s->msdc = qdev_new("t70-msdc");
    sysbus_realize_and_unref(SYS_BUS_DEVICE(s->msdc), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(s->msdc), 0, 0x11240000, 1);
    sysbus_connect_irq(SYS_BUS_DEVICE(s->msdc), 0,
                       qdev_get_gpio_in(gic, 167 - 32));
    DeviceState *musb = qdev_new("t70-musb");
    qdev_prop_set_bit(musb, "inherited-quiescent", s->usb_board &&
                      m->usb_board_active != T70_ON);
    if (m->usb_board_active == T70_ON) {
        qdev_prop_set_bit(musb, "hold-intrusbe", true);
    }
    qdev_prop_set_bit(musb, "cold-attach", s->usb_board_cold_attach);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(musb), &error_fatal);
    s->usb_vbus = qdev_get_gpio_in_named(musb, "vbus", 0);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(musb), 0, 0x11200000, 1);
    sysbus_connect_irq(SYS_BUS_DEVICE(musb), 0, qdev_get_gpio_in(gic, 160 - 32));
}

/* Switches of the machine; the opaque value is the offset of the flag. */
static void t70_get_flag(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    bool value = *((uint8_t *)obj + (uintptr_t)opaque) == T70_ON;

    visit_type_bool(v, name, &value, errp);
}

static void t70_set_flag(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    bool value;

    if (visit_type_bool(v, name, &value, errp)) {
        *((uint8_t *)obj + (uintptr_t)opaque) = value ? T70_ON : T70_OFF;
    }
}

#ifdef T70_PLATFORM_KEYS
/* The keys of the tablet, held down while the property is true (qom-set). */
static const char *const t70_keys[] = { "power-key", "volume-up", "volume-down" };

static void t70_set_key(Object *obj, Visitor *v, const char *name,
                        void *opaque, Error **errp)
{
    bool down;

    if (visit_type_bool(v, name, &down, errp)) {
        t70_platform_key(t70_machine->board, (uintptr_t)opaque, down);
    }
}
#endif

static void t70_machine_init(MachineClass *mc)
{
    static const struct { const char *name; size_t offset; } flags[] = {
        { "ufs", offsetof(T70MachineState, ufs) },
        { "usb-board", offsetof(T70MachineState, usb_board) },
        { "usb-board-active", offsetof(T70MachineState, usb_board_active) },
        { "usb-board-cold-attach",
          offsetof(T70MachineState, usb_board_cold_attach) },
        { "virtualization", offsetof(T70MachineState, virtualization) },
        { "pauth", offsetof(T70MachineState, pauth) },
        { "tablet", offsetof(T70MachineState, tablet) },
    };

    mc->desc = "Virtual T70 Pro (without -kernel: bare board of the firmware probes)";
    mc->init = t70_init;
    mc->reset = t70_reset;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a76");
    mc->default_ram_id = "t70.test.ram";
    mc->default_ram_size = 256 * MiB;
    mc->max_cpus = T70_CPUS;
    for (unsigned i = 0; i < ARRAY_SIZE(flags); i++) {
        object_class_property_add(OBJECT_CLASS(mc), flags[i].name, "bool",
                                  t70_get_flag, t70_set_flag, NULL,
                                  (void *)flags[i].offset);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t70_models); i++) {
        object_class_property_add(OBJECT_CLASS(mc), t70_models[i].name, "bool",
                                  t70_get_flag, t70_set_flag, NULL,
                                  (void *)(offsetof(T70MachineState, models) + i));
    }
    object_class_property_add_str(OBJECT_CLASS(mc), "unmodelled",
                                  t70_get_unmodelled, NULL);
#ifdef T70_PLATFORM_KEYS
    for (uintptr_t i = 0; i < ARRAY_SIZE(t70_keys); i++) {
        object_class_property_add(OBJECT_CLASS(mc), t70_keys[i], "bool", NULL,
                                  t70_set_key, NULL, (void *)i);
    }
#endif
}
DEFINE_MACHINE_EXTENDED("t70-test", MACHINE, T70MachineState,
                        t70_machine_init, false, aarch64_machine_interfaces)
