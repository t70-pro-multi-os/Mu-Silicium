# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Export the T70 Pro's boot buses from the verified, overlaid stock FDT."""
import struct

from unixnu.devicetree import FdtNode, hardware_properties, node, physical, registers
from xnu_adt import with_iokit_phandle


# Keep controller identities even when several instances share a compatible.
# The firmware hands over MSDC1, not the other MMC interface.
CONTROLLERS = {
    "scpsys": ("power-controller@10006000", "mediatek,mt6789-scpsys"),
    "gpio": ("soc/pinctrl", "mediatek,mt6789-pinctrl"),
    "eint": ("soc/apirq@1000b000", "mediatek,mt6983-eint"),
    "keypad": ("soc/kp@10010000", "mediatek,kp"),
    "pwrap": ("soc/pwrap@10026000", "mediatek,mt6789-pwrap"),
    "scp": ("soc/scp@10500000", "mediatek,scp"),
    "auxadc": ("soc/auxadc@11001000", "mediatek,mt6765-auxadc"),
    "lvts": ("soc/lvts@1100B000", "mediatek,mt6789-lvts"),
    "usb0": ("soc/usb0@11200000", "mediatek,mt6789-usb20"),
    "msdc1": ("soc/mmc@11240000", "mediatek,mt6789-mmc"),
    "ufs": ("soc/ufshci@11270000", "mediatek,mt8183-ufshci"),
    "gpu": ("soc/mali@13000000", "mediatek,mali"),
    "rdma0": ("soc/disp_rdma0@14007000", "mediatek,disp_rdma0"),
    "dsi0": ("soc/dsi@14013000", "mediatek,dsi0"),
}


def child(parent, name, compatible):
    entries = [e for e in parent.children if e.name == name and e.enabled()]
    if len(entries) != 1 or compatible not in entries[0].strings("compatible"):
        raise ValueError(f"Missing or ambiguous stock device {name} ({compatible})")
    return entries[0]


def controllers(stock):
    soc = child(stock, "soc", "simple-bus")
    devices = {}
    for name, (path, compatible) in CONTROLLERS.items():
        parent = soc if path.startswith("soc/") else stock
        devices[name] = child(parent, path.split("/")[-1], compatible)
    aliases, = [n for n in stock.children if n.name == "aliases"]
    for index in range(10):
        name = f"i2c{index}"
        path, = aliases.strings(name)
        if not path.startswith("/soc/i2c@"):
            raise ValueError(f"Unexpected {name} alias: {path}")
        devices[name] = child(soc, path.removeprefix("/soc/"), "mediatek,mt6983-i2c")
    if len({entry.name for entry in devices.values()}) != len(devices):
        raise ValueError("Duplicate controller in the stock FDT")

    if devices["msdc1"].scalar("host-index") != 1:
        raise ValueError("External SD slot is not MSDC1")
    if devices["gpio"].scalar("mediatek,eint") != devices["eint"].scalar("phandle"):
        raise ValueError("GPIO interrupt parent differs from the EINT controller")
    if devices["gpio"].cells("gpio-ranges") != [devices["gpio"].scalar("phandle"), 0, 0, 188]:
        raise ValueError("Unexpected MT6789 GPIO range")
    scp = devices["scp"]
    banks = dict(zip(scp.strings("reg-names"), registers(scp), strict=True))
    if any(banks.get(key) != pair for key, pair in (
            ("scp_cfgreg", (0x10724000, 4096)), ("mbox2_base", (0x107fd000, 256)),
            ("mbox2_set", (0x107fd100, 4)), ("mbox2_clr", (0x107fd10c, 4)))):
        raise ValueError("Unexpected sensor mailbox resources")
    interrupt = scp.strings("interrupt-names").index("mbox2") * 4
    if scp.cells("interrupts")[interrupt:interrupt + 4] != [0, 470, 4, 0]:
        raise ValueError("Invalid sensor mailbox interrupt")
    for key, width, required in (("send-table", 3, [[29, 2, 16], [31, 2, 7]]),
                                 ("recv-table", 4, [[30, 2, 2, 0], [32, 2, 7, 0]])):
        cells = scp.cells(key)
        rows = [cells[i:i+width] for i in range(0, len(cells), width)]
        if len(cells) % width or any(rows.count(row) != 1 for row in required):
            raise ValueError(f"Invalid MT6789 SCP {key}")
    infra = child(stock, "syscon@10001000", "mediatek,mt6789-infracfg_ao")
    if registers(infra) != [(0x10001000, 4096)]:
        raise ValueError("Unexpected INFRACFG_AO window")
    adc = devices["auxadc"]
    curves = []
    for index in range(2):
        ntc = child(stock, f"thermal-ntc{index+1}", "generic-adc-thermal")
        if ntc.cells("io-channels") != [adc.scalar("phandle"), index]:
            raise ValueError("Wrong thermistor channel")
        curves.append(ntc.cells("temperature-lookup-table"))
    if len(curves[0]) != 332 or curves[0] != curves[1]:
        raise ValueError("Unexpected AP and LTE thermistor curves")
    return devices


def cell_properties(entry, keys):
    result = []
    for key in keys:
        if key in entry.properties:
            cells = entry.cells(key)
            result.append((key, struct.pack(f"<{len(cells)}I", *cells)))
    return result


def gpio_client(entry, gpio):
    if entry.scalar("interrupt-parent") != gpio.scalar("phandle"):
        raise ValueError(f"{entry.name}: expected a GPIO interrupt")
    return [("compatible", entry.properties["compatible"]),
            *cell_properties(entry, ["interrupt-parent", "interrupts"])]


def bus_children(name, entry, gpio):
    if name == "gpio":
        odm, = [n for n in gpio.parent.children if n.name == "odm" and n.enabled()]
        hall, = [n for n in odm.children if n.name == "hall_para" and n.enabled()]
        if (hall.strings("hall_name") != ["MH248"] or hall.scalar("hall_far_gpvalue") != 0 or
                hall.cells("hall_int_port") != [gpio.scalar("phandle"), 0, 1] or
                hall.properties.get("wakeup-source") != b""):
            raise ValueError("Invalid MH248 cover sensor route")
        return [node("hall", [("model", hall.properties["hall_name"]),
                              *cell_properties(hall, ["hall_int_port", "hall_far_gpvalue"])])]
    if name == "i2c0":
        panel = child(entry, "himax_ts@48", "himax,hxcommon")
        if (panel.scalar("reg") != 0x48 or entry.scalar("clock-frequency") != 400000 or
                panel.cells("interrupts") != [9, 2, 9, 0] or
                panel.cells("himax,irq-gpio") != [gpio.scalar("phandle"), 9, 0] or
                panel.cells("himax,rst-gpio") != [gpio.scalar("phandle"), 152, 0]):
            raise ValueError("Unexpected Himax bus, interrupt or reset route")
        # The I2C slave address is one cell on this bus, never an MMIO range.
        props = gpio_client(panel, gpio) + cell_properties(panel, [
            "reg", "report_type", "himax,irq-gpio", "himax,rst-gpio",
            "himax,display-coords", "himax,panel-coords"])
        return [node("himax", props)]
    if name == "i2c6":
        children = []
        for key, compatible, address in (("husb311@4e", "hynetek,husb311", 0x4e),
                                         ("sc8989x@6A", "southchip,sc89890h", 0x6a)):
            device = child(entry, key, compatible)
            if device.scalar("reg") != address:
                raise ValueError(f"Wrong bus address for {key}")
            props = [("compatible", device.properties["compatible"]), *cell_properties(device, ["reg"])]
            children.append(node(key.split("@")[0], props))
        return children
    if name == "pwrap":
        pmic = child(entry, "mt6366", "mediatek,mt6366")
        children = []
        for key, compatible in (("mt6358rtc", "mediatek,mt6358-rtc"), ("mtk-gauge", "mediatek,mt6358-gauge")):
            device = child(pmic, key, compatible)
            children.append(node(key, [("compatible", device.properties["compatible"])]))
        return [node("mt6366", gpio_client(pmic, gpio), children)]
    return []


def export_devices(stock, devices, gic, base):
    stock_gic = child(stock, "interrupt-controller", "arm,gic-v3")
    if registers(stock_gic) != registers(gic) or stock_gic.scalar("#interrupt-cells") != gic.scalar("#interrupt-cells"):
        raise ValueError("Stock and generated GIC resources differ")
    handles = {gic.scalar("phandle"): gic}
    result = []
    for name, entry in devices.items():
        # Only forward references whose targets are present in the Apple tree.
        props = {key: entry.properties[key] for key in
                 ("reg", "reg-names", "compatible", "interrupts", "interrupt-names", "clock-frequency",
                  "interrupt-controller", "#interrupt-cells", "phandle") if key in entry.properties}
        if "interrupts" in props:
            parent = entry
            while parent and "interrupt-parent" not in parent.properties:
                parent = parent.parent
            if parent is None or parent.scalar("interrupt-parent") != stock_gic.scalar("phandle"):
                raise ValueError(f"{name}: interrupt is not routed to the stock GIC")
            props["interrupt-parent"] = gic.properties["phandle"]
        exported = FdtNode(entry.name, entry.parent, props)
        values = hardware_properties(exported, handles, base)
        if name in ("scp", "auxadc"):
            infra = child(stock, "syscon@10001000", "mediatek,mt6789-infracfg_ao")
            values.append(("infracfg-ao", struct.pack("<QQ", *registers(infra)[0])))
        if name == "scp":
            values.extend(cell_properties(entry, ["send-table", "recv-table", "scp-mem-tbl"]))
        values.extend(cell_properties(entry, ["#power-domain-cells", "host-index", "#gpio-cells",
                                               "gpio-ranges", "mediatek,eint"]))
        if name.startswith("i2c"):
            values.extend([("#address-cells", struct.pack("<I", 1)), ("#size-cells", struct.pack("<I", 0))])
        if "gpio-controller" in entry.properties:
            values.append(("gpio-controller", b""))
        result.append(node(name, with_iokit_phandle(values), bus_children(name, entry, devices["gpio"])))
    return result


def verify_resources(nodes, devices):
    bus = "/device-tree/arm-io"
    child_base, physical_base, size = struct.unpack("<QQQ", nodes[bus]["ranges"])
    resources = {}
    for name, entry in devices.items():
        values = nodes[f"{bus}/{name}"]
        ranges = list(struct.iter_unpack("<QQ", values["reg"]))
        resolved = []
        for offset, length in ranges:
            if length == 0 or offset < child_base or offset + length > child_base + size:
                raise ValueError(f"{name}: registers escape arm-io")
            resolved.append((physical_base + offset - child_base, length))
        stock = [(physical(entry.parent, at, length), length) for at, length in registers(entry)]
        if resolved != stock or values["compatible"] != entry.properties["compatible"]:
            raise ValueError(f"{name}: ADT resources differ from the stock FDT")
        resources[name] = {"stock_node": entry.name, "physical_ranges": resolved}
    return resources
