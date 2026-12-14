#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""EDID 1.4 base block of the internal panel, returned by the DSDT's GPU0.EDID.

The DSI panel has no DDC. The display miniport reads GPU0.EDID for the
monitor's name, physical size and preferred timing, so the block is built
here from the panel's stock timing and kept in DSDT.asl as a literal buffer.

  panel-edid.py                       print the 128 bytes as hex
  panel-edid.py --asl                 print the ASL Buffer for DSDT.asl
  panel-edid.py --stock-module FILE   also compare with the stock panel driver

Every run decodes the block again, checks each field against PANEL, and
checks PANEL's timing against the stock LK get_params values that
MtkDsiCore pins. verify-acpi.py compares GPU0.EDID with build_edid().

Sources of PANEL:
- Active size, porches and sync widths: stock LK get_params for the
  along_cyx panel, which MtkDsiCoreBuildAlongCyxConfigShadow accepts only
  with these values (sync-pulse video mode, four lanes, RGB888).
- Pixel clock and physical size: the stock kernel's panel driver
  panel-along_cyx_cv101wu_lh1038b.ko, bound by the stock DT panel1@0
  ("cyx,cv101wu_lh1038b"): default_mode.clock 232464 kHz, which is
  2320 x 1670 x 60 Hz, and get_modes' display_info 302 x 188 mm.
"""
import argparse
import hashlib
from pathlib import Path
import re
import struct

PANEL = {
    "hactive": 2240, "hfront": 40, "hsync": 8, "hback": 32,
    "vactive": 1400, "vfront": 230, "vsync": 8, "vback": 32,
    "clock_khz": 232464, "width_mm": 302, "height_mm": 188,
}
# Not in the PNP vendor registry; the same letters as the DSDT's HANA IDs.
MANUFACTURER = "HNA"
PRODUCT = 0x0001
NAME = "Internal LCD"
# The panel's date is not known; week 0 marks it unspecified. EDID 1.4
# needs a year from 2006 on.
YEAR = 2026
# Digital, 8 bits per colour (the DSI stream is RGB888), no interface
# type for DSI. sRGB default colour space; the preferred timing is native.
VIDEO_INPUT = 0x80 | 0x20
FEATURES = 0x04 | 0x02
# The detailed timing descriptor holds the vertical sync offset in 6 bits.
# The panel's front porch (230 lines) does not fit, so the descriptor keeps
# the blanking, the sync width and therefore the totals and the refresh,
# and places the sync at the largest offset it can hold.
DTD_VFRONT_MAX = 63
# DSI has no sync polarity; the stock mode sets no polarity flag.
DTD_FLAGS = 0x18
STOCK_MODULE_SHA256 = "28a4c73d1929f1bf53891c6a92340fe8b9904d7c3bda89f21be63c28e45056f3"
SRGB = ((0.640, 0.330), (0.300, 0.600), (0.150, 0.060), (0.3127, 0.3290))


def chromaticity():
    values = [round(c * 1024) for point in SRGB for c in point]
    low = [0, 0]
    for i, value in enumerate(values):
        low[i // 4] |= (value & 3) << (6 - 2 * (i % 4))
    return bytes(low) + bytes(v >> 2 for v in values)


def descriptor(tag, text=b""):
    body = text[:13]
    if len(body) < 13 and text:
        body += b"\n"
    body += b" " * (13 - len(body)) if text else bytes(13 - len(body))
    return bytes((0, 0, 0, tag, 0)) + body


def detailed_timing(p):
    hblank = p["hfront"] + p["hsync"] + p["hback"]
    vblank = p["vfront"] + p["vsync"] + p["vback"]
    vfront = min(p["vfront"], DTD_VFRONT_MAX)
    clock = round(p["clock_khz"] / 10)
    assert 0 < clock <= 0xFFFF and p["hfront"] < 1024 and p["hsync"] < 1024 and p["vsync"] < 64
    assert p["hactive"] < 4096 and hblank < 4096 and p["vactive"] < 4096 and vblank < 4096
    assert p["width_mm"] < 4096 and p["height_mm"] < 4096
    return struct.pack(
        "<H16B", clock,
        p["hactive"] & 0xFF, hblank & 0xFF, (p["hactive"] >> 8) << 4 | hblank >> 8,
        p["vactive"] & 0xFF, vblank & 0xFF, (p["vactive"] >> 8) << 4 | vblank >> 8,
        p["hfront"] & 0xFF, p["hsync"] & 0xFF,
        (vfront & 0xF) << 4 | (p["vsync"] & 0xF),
        (p["hfront"] >> 8) << 6 | (p["hsync"] >> 8) << 4 | (vfront >> 4) << 2 | p["vsync"] >> 4,
        p["width_mm"] & 0xFF, p["height_mm"] & 0xFF,
        (p["width_mm"] >> 8) << 4 | p["height_mm"] >> 8,
        0, 0, DTD_FLAGS)


def build_edid(p=PANEL):
    letters = [ord(c) - ord("A") + 1 for c in MANUFACTURER]
    assert len(letters) == 3 and all(1 <= n <= 26 for n in letters)
    block = bytearray(b"\x00\xff\xff\xff\xff\xff\xff\x00")
    block += struct.pack(">H", letters[0] << 10 | letters[1] << 5 | letters[2])
    block += struct.pack("<HIBB", PRODUCT, 0, 0, YEAR - 1990)
    block += bytes((1, 4, VIDEO_INPUT, round(p["width_mm"] / 10), round(p["height_mm"] / 10), 120, FEATURES))
    block += chromaticity()
    block += bytes(3) + b"\x01\x01" * 8
    block += detailed_timing(p)
    block += descriptor(0xFC, NAME.encode("ascii"))
    block += descriptor(0x10) + descriptor(0x10)
    block += b"\x00"
    block.append(-sum(block) & 0xFF)
    assert len(block) == 128
    return bytes(block)


def decode(block):
    """Decode the fields this block uses, independently of build_edid."""
    assert len(block) == 128 and sum(block) % 256 == 0, "length or checksum"
    assert block[:8] == b"\x00\xff\xff\xff\xff\xff\xff\x00", "header"
    vendor = struct.unpack_from(">H", block, 8)[0]
    d = block[54:72]
    hactive, hblank = d[2] | (d[4] >> 4) << 8, d[3] | (d[4] & 0xF) << 8
    vactive, vblank = d[5] | (d[7] >> 4) << 8, d[6] | (d[7] & 0xF) << 8
    return {
        "manufacturer": "".join(chr(ord("A") - 1 + (vendor >> s & 31)) for s in (10, 5, 0)),
        "product": struct.unpack_from("<H", block, 10)[0],
        "serial": struct.unpack_from("<I", block, 12)[0],
        "week": block[16], "year": 1990 + block[17], "version": (block[18], block[19]),
        "video_input": block[20], "size_cm": (block[21], block[22]),
        "gamma": (block[23] + 100) / 100, "features": block[24], "chromaticity": block[25:35],
        "established": block[35:38], "standard": block[38:54],
        "clock_10khz": struct.unpack_from("<H", d, 0)[0],
        "hactive": hactive, "hblank": hblank, "vactive": vactive, "vblank": vblank,
        "hfront": d[8] | (d[11] >> 6) << 8, "hsync": d[9] | (d[11] >> 4 & 3) << 8,
        "vfront": d[10] >> 4 | (d[11] >> 2 & 3) << 4, "vsync": d[10] & 0xF | (d[11] & 3) << 4,
        "width_mm": d[12] | (d[14] >> 4) << 8, "height_mm": d[13] | (d[14] & 0xF) << 8,
        "border": (d[15], d[16]), "flags": d[17],
        "descriptors": [block[o:o + 18] for o in (72, 90, 108)],
        "extensions": block[126],
    }


def check(block, p=PANEL):
    f = decode(block)
    hblank = p["hfront"] + p["hsync"] + p["hback"]
    vblank = p["vfront"] + p["vsync"] + p["vback"]
    assert (f["manufacturer"], f["product"], f["serial"]) == (MANUFACTURER, PRODUCT, 0), f
    assert (f["week"], f["year"], f["version"]) == (0, YEAR, (1, 4)), f
    assert f["video_input"] == 0xA0 and f["size_cm"] == (30, 19) and f["gamma"] == 2.2, f
    assert f["features"] == 0x06 and f["chromaticity"] == bytes.fromhex("ee91a3544c99260f5054"), f
    assert f["established"] == bytes(3) and f["standard"] == b"\x01\x01" * 8, f
    assert (f["hactive"], f["hblank"], f["vactive"], f["vblank"]) == (p["hactive"], hblank, p["vactive"], vblank), f
    assert (f["hfront"], f["hsync"], f["vsync"]) == (p["hfront"], p["hsync"], p["vsync"]), f
    assert f["vfront"] == min(p["vfront"], DTD_VFRONT_MAX) and f["vfront"] + f["vsync"] < f["vblank"], f
    assert (f["width_mm"], f["height_mm"], f["border"], f["flags"]) == (p["width_mm"], p["height_mm"], (0, 0), 0x18), f
    assert f["flags"] & 0x80 == 0, "interlaced"
    assert f["descriptors"][0] == bytes((0, 0, 0, 0xFC, 0)) + b"Internal LCD\n", f["descriptors"][0]
    assert f["descriptors"][1] == f["descriptors"][2] == bytes((0, 0, 0, 0x10)) + bytes(14)
    assert f["extensions"] == 0
    htotal, vtotal = f["hactive"] + f["hblank"], f["vactive"] + f["vblank"]
    assert (htotal, vtotal) == (2320, 1670) and f["clock_10khz"] == 23246, f
    refresh = f["clock_10khz"] * 10000 / (htotal * vtotal)
    assert abs(refresh - 60) < 0.01 and htotal * vtotal * 60 == p["clock_khz"] * 1000
    return f, refresh


def check_dsi_core(repo, p=PANEL):
    """PANEL's timing is the get_params set MtkDsiCore accepts."""
    lib = repo / "Silicon/MediaTek/MediaTekPkg"
    header = (lib / "Include/Library/MtkDsiCore.h").read_text()
    names = {m[0]: int(m[1]) for m in re.findall(r"#define (MTK_DSI_LK_\w+)\s+(\d+)U", header)}
    source = (lib / "Library/FramebufferCoreLib/MtkDsiCore.c").read_text()
    pinned = {}
    for offset, value in re.findall(r"ReadLe32 \(Raw, (0x[0-9A-F]+)U\) != (\w+?)U?\)", source):
        pinned[int(offset, 16)] = names[value] if value in names else int(value, 0)
    expected = {0x170: 1, 0x184: 4, 0x194: 2, 0x1B0: p["vsync"], 0x1B4: p["vback"],
                0x1B8: p["vfront"], 0x1C0: p["vactive"], 0x1C4: p["hsync"],
                0x1C8: p["hback"], 0x1CC: p["hfront"], 0x1D4: p["hactive"], 0x1D8: 0}
    for offset, value in expected.items():
        assert pinned.get(offset) == value, ("MtkDsiCore get_params", hex(offset), pinned.get(offset), value)
    return {hex(k): v for k, v in expected.items()}


def check_stock_module(path, p=PANEL):
    """Compare with default_mode and get_modes in the stock panel driver."""
    data = path.read_bytes()
    assert hashlib.sha256(data).hexdigest() == STOCK_MODULE_SHA256, "not the stock panel driver"
    assert data[:5] == b"\x7fELF\x02"
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    symtab = next(s for s in sections if s[1] == 2)
    strtab = sections[symtab[6]]
    symbols = {}
    for o in range(symtab[4], symtab[4] + symtab[5], 24):
        name, info, other, index, value, size = struct.unpack_from("<IBBHQQ", data, o)
        end = data.index(b"\0", strtab[4] + name)
        symbols[data[strtab[4] + name:end].decode()] = (index, value, size)
    index, value, size = symbols["default_mode"]
    mode = data[sections[index][4] + value:][:size]
    clock, = struct.unpack_from("<i", mode, 0)
    h, v = struct.unpack_from("<4H", mode, 4), struct.unpack_from("<4H", mode, 14)
    assert clock == p["clock_khz"], clock
    assert h == (p["hactive"], p["hactive"] + p["hfront"], p["hactive"] + p["hfront"] + p["hsync"],
                 p["hactive"] + p["hfront"] + p["hsync"] + p["hback"]), h
    assert v == (p["vactive"], p["vactive"] + p["vfront"], p["vactive"] + p["vfront"] + p["vsync"],
                 p["vactive"] + p["vfront"] + p["vsync"] + p["vback"]), v
    # get_modes stores width_mm and height_mm with one 64-bit store of
    # MOVZ x, #width / MOVK x, #height, LSL #32.
    index, value, size = symbols["jdi_get_modes"]
    code = data[sections[index][4] + value:][:size]
    words = struct.unpack("<%dI" % (len(code) // 4), code)
    sizes, movz = [], {}
    for word in words:
        if (word & 0xFFE00000) == 0xD2800000:
            movz[word & 31] = word >> 5 & 0xFFFF
        elif (word & 0xFFE00000) == 0xF2C00000 and word & 31 in movz:
            sizes.append((movz.pop(word & 31), word >> 5 & 0xFFFF))
    assert sizes == [(p["width_mm"], p["height_mm"])], sizes
    return {"clock_khz": clock, "h": h, "v": v, "size_mm": sizes[0]}


def asl(block):
    lines = ["Buffer (0x%02X)" % len(block), "{"]
    for o in range(0, len(block), 8):
        tail = "," if o + 8 < len(block) else ""
        lines.append("    /* %04X */  %s%s" % (o, ", ".join("0x%02X" % b for b in block[o:o + 8]), tail))
    return "\n".join(lines + ["}"])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--asl", action="store_true", help="print the ASL Buffer")
    parser.add_argument("--stock-module", type=Path, help="stock panel-along_cyx_cv101wu_lh1038b.ko")
    args = parser.parse_args()
    block = build_edid()
    fields, refresh = check(block)
    check_dsi_core(Path(__file__).resolve().parents[4])
    if args.stock_module:
        check_stock_module(args.stock_module)
    print(asl(block) if args.asl else block.hex())


if __name__ == "__main__":
    main()
