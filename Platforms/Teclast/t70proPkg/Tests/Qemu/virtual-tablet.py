#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The virtual T70 Pro in one command: build the product firmware image from the
current tree (in a scratch copy on the builder), write what LK hands over, and
start the image on the t70-test board with every hardware model on.

    virtual-tablet.py --build --run DIR [--sd CARD] [--seconds N]

DIR gets T70Pro-UEFI-boot.img, built/ (the ACPI tables of that build), lk.dtb, the
memory LK fills (lk-*.bin), board.json (the QEMU arguments, for other runners) and,
after a start, screen-*.png, unmodelled.txt (registers the guest used that no model
answers), tables/ and tables.txt (the ACPI tables the firmware installed, compared
byte for byte with built/). Without --build the image already in DIR, or
--firmware, is taken; without --seconds nothing is started. QEMU is the one of
prepare-qemu.py (--qemu; HVF on a Mac, else TCG).

    virtual-tablet.py --run DIR --windows-tables acpi.reg

compares what Windows got (reg export of HKLM/HARDWARE/ACPI, or a folder of table
files) with built/ in the same way.

The hand-off follows the stock LK (t70pro-lk, 00-lk.bin): mblock_fdt_reserved_append
at 0x15928 writes /memory and one /reserved-memory node "mblock-<n>-<name>" per
reservation, 0x44050 the CONN and Wi-Fi memory. Where LK put its reservations on
the tablet is taken from the memory map Windows got there (RESERVED below)."""
import argparse, importlib.util, json, os, shutil, socket, struct, subprocess, sys, time
from pathlib import Path

TESTS = Path(__file__).resolve().parent
PROJECT = TESTS.parents[5]                    # holds Mu-Silicium, t70pro-lk, analysis, tools
RAM, LK_DTB = 0x40000000, 0x47C80000

# Holes of the tablet's Windows memory map above the device tree (minidumps of
# 12-21 and 12-22, the same in both): base, size, LK's name for the reservation.
# A name is given where LK's code, the stock tree or the firmware fixes the owner;
# "inferred" marks an owner concluded from the size alone.
RESERVED = [
    (0x48080000, 0x10000, "aee_debug_kinfo"),          # MemoryMapLib.c: follows the tree
    (0x48090000, 0xF0000, None),
    (0x48200000, 0x200000, None),                      # BL31 runs here
    (0x50700000, 0x800000, None),
    (0x7F000000, 0x500000, "consys_emi_reserved"),     # LK 0x44050
    (0x7FEB0000, 0x150000, None),
    (0x8C000000, 0x16A0000, "ap_md_c_smem"),           # inferred: CCB + 0x40000 + 0x60000
    (0x8E000000, 0xE20000, "ap_md_nc_smem"),           # base recorded on the tablet
    (0x8F000000, 0x6F0000, "reserve-memory-scp_share"),  # stock tree: scp-mem-key
    (0x9F560000, 0xAA0000, None),
    (0xBE000000, 0x600000, "shared-dma-pool_wifi-reserve-memory_dma"),  # LK 0x44050
    (0xBF200000, 0x2A0000, "SCP-reserved"),            # inferred: LK 0x33c54, 2 MiB + twice the SCP DRAM size
    (0xBF5F0000, 0xA10000, None),
    (0xDA000000, 0x8000000, None),                     # inferred: the modem image
    (0xFB000000, 0x100000, None),
    (0xFB800000, 0x2200000, None),
    (0xFDA40000, 0x25B0000, "framebuffer"),            # LK 0x543d4; scanout at +0xc08000
    (0x13FFF0000, 0x10000, None),
    (0x23FFF0000, 0x10000, None),
]
MEMORY_REGION = {"shared-dma-pool_wifi-reserve-memory_dma": "/soc/wifi"}  # LK 0x14834


# ---- flattened device tree: [name, {property: bytes}, [children]] ----------
def fdt_read(blob):
    magic, _, off_struct, off_strings, off_reserve = struct.unpack_from(">5I", blob)
    assert magic == 0xD00DFEED
    reserve, at = [], off_reserve
    while any(struct.unpack_from(">QQ", blob, at)):
        reserve.append(struct.unpack_from(">QQ", blob, at)); at += 16
    at, stack, root = off_struct, [], None
    while True:
        tag, = struct.unpack_from(">I", blob, at); at += 4
        if tag == 1:
            end = blob.index(b"\0", at)
            node = [blob[at:end].decode(), {}, []]; at = (end + 4) & ~3
            if stack: stack[-1][2].append(node)
            else: root = node
            stack.append(node)
        elif tag == 2: stack.pop()
        elif tag == 3:
            size, name = struct.unpack_from(">II", blob, at); at += 8
            end = blob.index(b"\0", off_strings + name)
            stack[-1][1][blob[off_strings + name:end].decode()] = blob[at:at + size]
            at = (at + size + 3) & ~3
        elif tag == 9: return root, reserve


def fdt_write(root, reserve):
    strings, offsets = bytearray(), {}

    def node(item):
        out = struct.pack(">I", 1) + item[0].encode() + b"\0"
        out += bytes(-len(out) % 4)
        for name, value in item[1].items():
            if name not in offsets:
                offsets[name] = len(strings); strings.extend(name.encode() + b"\0")
            out += struct.pack(">III", 3, len(value), offsets[name]) + value + bytes(-len(value) % 4)
        return out + b"".join(map(node, item[2])) + struct.pack(">I", 2)
    body = node(root) + struct.pack(">I", 9)
    table = b"".join(struct.pack(">QQ", *r) for r in reserve) + bytes(16)
    total = 40 + len(table) + len(body) + len(strings)
    return struct.pack(">10I", 0xD00DFEED, total, 40 + len(table), 40 + len(table) + len(body), 40,
                       17, 16, 0, len(strings), len(body)) + table + body + bytes(strings)


def find(root, path):
    """libfdt's rule: a path component without unit address matches name@address."""
    node = root
    for part in filter(None, path.split("/")):
        node = next(c for c in node[2] if c[0] == part or c[0].split("@")[0] == part)
    return node


def cells(*values): return struct.pack(">%dI" % len(values), *values)
def reg(base, size): return cells(base >> 32, base & 0xFFFFFFFF, size >> 32, size & 0xFFFFFFFF)


# ---- the modem hand-off (LK ccci: tag block + ccci,modem_info_v2) ----------
def modem_handoff(lk):
    """LK's modem hand-off (tag block and its property) from the generator of the
    modem model's test; its blocks must lie in the reservations above."""
    spec = importlib.util.spec_from_file_location("modem", TESTS / "test-modem-board.py")
    module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module)
    handoff = module.handoff(lk)
    for base, size in (handoff["shared"], handoff["cached"], handoff["image"]):
        assert any(b <= base and base + size <= b + n for b, n, _ in RESERVED), f"modem block {base:#x} is not reserved"
    return handoff


# ---- the eFuse words of the tablet -----------------------------------------
# The LVTS trim as the tablet's stock kernel module printed it on 12/25/2026: golden
# temperature, count_r of 13 sensors and count_rc of 4 controllers. The other words
# of the 220 were never recorded and read zero, as on a chip without those fuses.
COUNT_R = (35210, 35267, 35231, 35197, 35281, 35243, 35263, 35235, 35380, 35419, 35347, 35395, 35343, 0)
DEVINFO = {109: 60 << 24, **{110 + n: COUNT_R[2 * n + 1] << 16 | COUNT_R[2 * n] for n in range(7)},
           117: 2715, 118: 2733, 119: 2702, 190: 2738}
# The register LK reads each of them from (stock LK, table at 0xb2100). None is at the
# device tree's offset, which counts bytes of LK's array, not of the eFuse block.
EFUSE = {**{word: 0x11C101A4 + 4 * (word - 109) for word in range(109, 120)}, 190: 0x11C101D0}


# ---- what LK hands over ----------------------------------------------------
def lk_handoff(stock, lk, ram):
    """stock tree + LK's changes -> (tree, [(address, memory content)])"""
    root, reserve = fdt_read(stock)
    modem = modem_handoff(lk)
    find(root, "/memory")[1]["reg"] = reg(RAM, ram)
    reserved = find(root, "/reserved-memory")
    phandle = max(struct.unpack(">I", n[1]["phandle"])[0] for n in walk(root) if "phandle" in n[1])
    index = 0
    for base, size, name in RESERVED:
        if base + size > RAM + ram: continue
        index += 1
        name = name or "unidentified"
        node = ["mblock-%d-%s" % (index, name), {}, []]
        node[1]["compatible"] = (b"shared-dma-pool" if "shared-dma-pool" in name else b"mediatek," + name.encode()) + b"\0"
        node[1]["no-map"] = b""
        node[1]["reg"] = reg(base, size)
        if name in MEMORY_REGION:
            phandle += 1
            node[1]["phandle"] = cells(phandle)
            find(root, MEMORY_REGION[name])[1]["memory-region"] = cells(phandle)
        reserved[2].append(node)
    place = {name: base for base, _, name in RESERVED}
    find(root, "/soc/consys")[1]["emi-addr"] = cells(place["consys_emi_reserved"])
    find(root, "/soc/wifi")[1]["emi-addr"] = cells(place["shared-dma-pool_wifi-reserve-memory_dma"])
    # LK 0x33a70 makes the size of the SCP image's part tinysys-scp-RV55_A_dram, rounded
    # up to 64 KiB, the SCP's DRAM size and 0x745b4 writes it: 0x45d40 bytes in scp.img V1.08.
    find(root, "/soc/scp")[1]["scp-dram-size"] = cells(0x50000)
    chosen = find(root, "/chosen")[1]
    video = next(r for r in RESERVED if r[2] == "framebuffer")
    chosen["atag,videolfb-fb_base_h"] = cells(video[0] >> 32)
    chosen["atag,videolfb-fb_base_l"] = cells(video[0] & 0xFFFFFFFF)
    chosen["atag,videolfb-vramSize"] = cells(video[1])
    chosen["atag,boot"] = struct.pack("<4I", 16, 0x41000802, 0, 2)   # normal boot from UFS
    # With this property the firmware installs \_SB.DVIF.
    chosen["atag,devinfo"] = struct.pack("<221I", 220, *(DEVINFO.get(n, 0) for n in range(220)))
    chosen["ccci,modem_info_v2"] = modem["info"]
    return fdt_write(root, reserve), modem["loads"]


def walk(node):
    yield node
    for child in node[2]: yield from walk(child)


# ---- build -----------------------------------------------------------------
BUILD = r"""set -euo pipefail
O=%(project)s; S=~/scratch/%(scratch)s
mkdir -p $S/fw/Mu-Silicium
rsync -a --delete --exclude=.git --exclude=/Build --exclude=/Windows --exclude=__pycache__ $O/Mu-Silicium/ $S/fw/Mu-Silicium/
for d in tools tpm-sources xnu-sources analysis .venv; do ln -sfn $O/$d $S/fw/$d; done
cd $S/fw/Mu-Silicium
sed -i 's/ -n 6 / -n 4 /g' Platforms/Teclast/t70proPkg/build.sh
export PYTHON_COMMAND=$O/.venv/bin/python T70_BUILD_OUTPUT=$S/fwout
bash Platforms/Teclast/t70proPkg/build.sh --locked firmware >$S/fw-build.log 2>&1 || { tail -40 $S/fw-build.log; exit 1; }
"""
TABLES = "AARCH64/t70pro/AcpiTables/OUTPUT"


def builder(path=PROJECT):
    """(machine, path there) when this tree is an OrbStack machine's seen from the Mac"""
    parts = Path(path).parts
    if sys.platform == "darwin" and "OrbStack" in parts:
        at = parts.index("OrbStack")
        return parts[at + 1], "/" + "/".join(parts[at + 2:])
    return None, str(path)


def build(scratch):
    """Copy the working tree as it is now into the scratch folder (never the tree's
    own Build folder) and build the product image there with 4 jobs."""
    machine, project = builder()
    script = BUILD % dict(project=project, scratch=scratch)
    subprocess.run((["orb", "-m", machine] if machine else []) + ["bash", "-s"], input=script.encode(), check=True)
    return PROJECT.parent / "scratch" / scratch / "fwout/RELEASE_CLANGPDB"


# ---- ACPI tables -----------------------------------------------------------
def table_key(table): return (table[:4] + b"-" + table[16:24].rstrip(b" \0")).decode()


def installed_tables(memory):
    """The tables behind the root pointer; memory(address, size) reads the guest."""
    low = memory(RAM, LK_DTB + 0x400000 - RAM)
    at = low.find(b"RSD PTR ")
    while sum(low[at:at + 20]) % 256: at = low.index(b"RSD PTR ", at + 1)
    def table(address):
        return memory(address, struct.unpack("<I", memory(address + 4, 4))[0])
    xsdt = table(struct.unpack_from("<Q", low, at + 24)[0])
    tables = [table(a) for a, in struct.iter_unpack("<Q", xsdt[36:])]
    fadt = next(t for t in tables if t[:4] == b"FACP")
    return tables + [table(struct.unpack_from("<Q", fadt, 140)[0])]


def windows_tables(path):
    """A reg export of HKLM/HARDWARE/ACPI (every "00000000"=hex: value), or table files."""
    if path.is_dir(): return [f.read_bytes() for f in sorted(path.iterdir()) if f.is_file()]
    raw = path.read_bytes()
    text = raw.decode("utf-16") if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else raw.decode()
    values = text.replace("\\\r\n", "").replace("\\\n", "").split('"=hex:')[1:]
    return [bytes.fromhex(v.splitlines()[0].replace(",", " ")) for v in values]


def compare_tables(tables, built):
    """One line per table: the same bytes as the build made, or what differs. The
    FADT gets its DSDT and FACS addresses (and so its checksum) when it is installed."""
    made = {table_key(f.read_bytes()): f.read_bytes() for f in sorted(built.rglob("*")) if f.suffix in (".aml", ".acpi")}
    lines = []
    for table in tables:
        key, want = table_key(table), made.pop(table_key(table), None)
        if want is None or key == "SSDT-T70DVINF": verdict = "made by the firmware at run time"
        elif table == want: verdict = "same as built"
        else:
            differ = [i for i in range(min(len(table), len(want))) if table[i] != want[i]]
            fixed = key.startswith("FACP") and all(i == 9 or 36 <= i < 44 or 132 <= i < 148 for i in differ)
            verdict = ("same as built but for the DSDT and FACS addresses" if fixed and len(table) == len(want) else
                       f"DIFFERS from built: {len(differ)} bytes from offset {differ[0] if differ else min(len(table), len(want))}, "
                       f"length {len(table)} against {len(want)}")
        lines.append(f"{key:14} {len(table):6} {verdict}")
    return lines + [f"{key:14} {len(table):6} MISSING: built but not installed" for key, table in made.items()
                    if key != "SSDT-T70DVINF"]


# ---- start -----------------------------------------------------------------
class Qmp:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX); self.s.connect(str(path)); self.f = self.s.makefile("rwb")
        self.read(); self("qmp_capabilities")

    def read(self):
        while True:
            line = json.loads(self.f.readline())
            if "event" not in line: return line

    def __call__(self, command, **arguments):
        self.f.write(json.dumps(dict(execute=command, arguments=arguments)).encode() + b"\n"); self.f.flush()
        return self.read().get("return")

    def memory(self, address, size, scratch=Path("/tmp") / f"t70-{os.getpid()}.memory"):
        self("pmemsave", val=address, size=size, filename=str(scratch))
        try: return scratch.read_bytes()
        finally: scratch.unlink()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", type=Path, required=True, help="folder for the hand-off and the results")
    ap.add_argument("--build", action="store_true", help="build the firmware image from the tree as it is now")
    ap.add_argument("--scratch", default="virtual-tablet", help="name of the build folder below ~/scratch of the builder")
    ap.add_argument("--firmware", type=Path, help="T70Pro-UEFI-boot.img to take instead")
    ap.add_argument("--ram", type=int, default=4, help="GiB of memory: 4 is the first rank of the tablet, 8 all of it")
    ap.add_argument("--cpus", type=int, default=8, help="Windows stops (0xA0) when it cannot start a processor of the MADT")
    ap.add_argument("--qemu", type=Path, default=PROJECT / "tools/t70-qemu/build/qemu-system-aarch64")
    ap.add_argument("--sd", type=Path, help="SD card image (raw or qcow2) behind MSDC1")
    ap.add_argument("--machine", default="", help="more machine properties, such as modem-board=off")
    ap.add_argument("--seconds", type=int, default=0, help="start and stop after this time, or when the guest powers off")
    ap.add_argument("--windows-tables", type=Path, help="compare these tables from Windows with built/ and stop")
    a = ap.parse_args()
    run = a.run.resolve(); run.mkdir(parents=True, exist_ok=True)
    image, built = run / "T70Pro-UEFI-boot.img", run / "built"
    if a.windows_tables:
        print("\n".join(compare_tables(windows_tables(a.windows_tables), built)))
        return
    if a.build:
        output = build(a.scratch)
        a.firmware = output / image.name
        shutil.rmtree(built, ignore_errors=True)
        shutil.copytree(output / TABLES, built, ignore=lambda folder, names: [n for n in names if not (
            n.endswith((".aml", ".acpi")) or (Path(folder) / n).is_dir())])
    if a.firmware: image.write_bytes(a.firmware.read_bytes())
    tree, loads = lk_handoff((PROJECT / "analysis/stock-fdt/effective.dtb").read_bytes(),
                             (PROJECT / "t70pro-lk/out/stock/00-lk.bin").read_bytes(), a.ram << 30)
    (run / "lk.dtb").write_bytes(tree)
    board = ["-M", "t70-test" + ("," + a.machine if a.machine else ""), "-smp", str(a.cpus), "-m", f"{a.ram}G",
             "-kernel", str(image), "-dtb", str(run / "lk.dtb")]
    for address, content in loads:
        (run / f"lk-{address:x}.bin").write_bytes(content)
        board += ["-device", f"loader,file={run}/lk-{address:x}.bin,addr={address:#x},force-raw=on"]
    for word, address in EFUSE.items():
        board += ["-device", f"loader,addr={address:#x},data={DEVINFO[word]:#x},data-len=4"]
    (run / "board.json").write_text(json.dumps(board, indent=1) + "\n")
    print(f"hand-off in {run}: lk.dtb {len(tree)} bytes, " + ", ".join(f"lk-{x:x}.bin" for x, _ in loads), flush=True)
    if not a.seconds: return
    assert image.exists(), "no firmware image: --build or --firmware"
    socket_path = Path("/tmp") / f"t70-{os.getpid()}.qmp"   # short: socket paths are limited
    cmd = [str(a.qemu), *board, "-accel", "hvf" if sys.platform == "darwin" else "tcg,thread=multi",
           "-display", "none", "-nodefaults", "-nic", "none", "-no-shutdown",   # a guest that powers off stays readable
           "-qmp", f"unix:{socket_path},server=on,wait=off"]
    if a.sd:
        cmd += ["-drive", f"if=none,id=sdmedium,file={a.sd},format={'qcow2' if a.sd.suffix == '.qcow2' else 'raw'},cache=unsafe",
                "-device", "sd-card,id=sd,drive=sdmedium,bus=sd-bus"]
    vm = subprocess.Popen(cmd, stdout=(run / "qemu.log").open("wb"), stderr=subprocess.STDOUT)
    try:
        for _ in range(50):
            if socket_path.exists() or vm.poll() is not None: break
            time.sleep(0.1)
        qmp, start, shot = Qmp(socket_path), time.time(), 0
        end = start + a.seconds
        while time.time() < end and vm.poll() is None and qmp("query-status")["status"] == "running":
            time.sleep(min(10, max(0, end - time.time())))
            if qmp("screendump", filename=str(run / f"screen-{shot}.png"), format="png") is None:
                qmp("screendump", filename=str(run / f"screen-{shot}.ppm"))   # the Linux build has no libpng
            shot += 1
        (run / "unmodelled.txt").write_text(qmp("qom-get", path="/machine", property="unmodelled"))
        print(f"{qmp('query-status')['status']} after {time.time() - start:.0f} s, {shot} screenshots, "
              f"{len((run / 'unmodelled.txt').read_text().splitlines())} pages of unmodelled registers used", flush=True)
        qmp("stop")
        tables = installed_tables(qmp.memory)
        shutil.rmtree(run / "tables", ignore_errors=True); (run / "tables").mkdir()
        for table in tables: (run / "tables" / (table_key(table) + ".bin")).write_bytes(table)
        (run / "tables.txt").write_text("\n".join(compare_tables(tables, built)) + "\n")
        print((run / "tables.txt").read_text(), end="", flush=True)
    finally:
        vm.kill(); vm.wait(); socket_path.unlink(missing_ok=True)


if __name__ == "__main__": main()
