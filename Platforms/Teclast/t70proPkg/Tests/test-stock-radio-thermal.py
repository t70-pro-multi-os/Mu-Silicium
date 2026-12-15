# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check T70 vendor thermal contracts using pinned ARM64 modules, offline."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import struct
import subprocess

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_X22, UC_ARM64_REG_X23


def module(path, digest):
    image = path.read_bytes()
    if hashlib.sha256(image).hexdigest() != digest:
        raise ValueError("unexpected vendor module: " + path.name)
    return image


def wmt(image, path):
    relocs = subprocess.check_output(['readelf', '-Wr', path], text=True)
    calls = {int(pc, 16) for pc in re.findall(
        r'^([0-9a-f]+)\s+\S+\s+R_AARCH64_CALL26\s+\S+\s+mtk_wcn_wmt_therm_ctrl\s+\+ 0$', relocs, re.M)}
    # .data WMT_THERM_CMD, WMT_THERM_CTRL_EVT and WMT_THERM_READ_EVT.
    data = image[0xc88:]
    assert data[0x31d:0x322] == bytes([1, 0x11, 1, 0, 0])
    assert data[0x324:0x329] == bytes([2, 0x11, 1, 0, 0])
    assert data[0x32c:0x332] == bytes([2, 0x11, 2, 0, 0, 0])
    text = image[0x18000:]
    # wmt_dev_tm_temp_query calls mtk_wcn_wmt_therm_ctrl three times.
    for i, pc in enumerate((0x4d500, 0x4d508, 0x4d514), 1):
        mov, call = struct.unpack_from('<II', text, pc)
        assert mov == 0x52800000 | i << 5
        assert call == 0x94000000 and pc + 4 in calls
    # Execute the vendor sign/magnitude decoding block without any radio I/O.
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    cpu.mem_map(0x10000, 0x1000)
    cpu.mem_write(0x10000, text[0x4d650:0x4d664])
    cpu.reg_write(UC_ARM64_REG_X23, 0x10800)
    for raw in range(256):
        cpu.reg_write(UC_ARM64_REG_X22, raw if raw < 128 else raw - 256)
        cpu.emu_start(0x10000, 0x10014)
        value = cpu.reg_read(UC_ARM64_REG_X0)
        assert value == ((raw if raw < 128 else 128 - raw) & ((1 << 64) - 1))
    return dict(opcode=17, operations=[1, 2, 3], signed_values=256)


def camera(image):
    # Get_Camera_Temperature passes feature 3063 to the chosen driver.
    text = image[0x8000:]
    rodata = image[0x2f320:]
    assert struct.unpack_from('<I', text, 0xc4c)[0] == 0x52800001 | 3063 << 5
    dispatch = [(0xfbb8, 0x1d20, 0xfc24), (0x11028, 0x1ed2, 0x11074),
                (0x12548, 0x24bc, 0x125b0), (0x14944, 0x26b0, 0x14998),
                (0x1c114, 0x2a90, 0x1c19c), (0x1fe98, 0x35a8, 0x1fee8),
                (0x24068, 0x3af8, 0x240bc)]
    cases = {}
    for fn, table, base in dispatch:
        target = base + 4 * struct.unpack_from('<H', rodata, table + 2 * (3063 - 3002))[0]
        if target in (0x14ea0, 0x202f8):
            # Both store a literal 20, even after OV13B10 reads the sensor.
            pc = 0x20368 if target == 0x202f8 else target
            assert struct.unpack_from('<I', text, pc)[0] == 0x52800288
            store = 0x20370 if target == 0x202f8 else 0x15048
            assert struct.unpack_from('<I', text, store)[0] in (0xb9000288, 0xb9000028)
            cases[hex(fn)] = 'fixed 20 C'
        else:
            # Default epilogue reads the stack guard, no measurement.
            assert target in (0x10578, 0x116dc, 0x126e0, 0x1c3f4, 0x24ce8)
            assert struct.unpack_from('<I', text, target)[0] == 0xd5384108
            cases[hex(fn)] = 'no sample'
    return cases


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor_dlkm', type=Path)
    parser.add_argument('dtb', type=Path)
    args = parser.parse_args()
    root = args.vendor_dlkm
    stock = module(root / 'wmt_drv.ko', 'd395f5249bdeb2b5f6134f70c64e156bd682ba895a6da2d4c2544836a27b91e3')
    sensors = module(root / 'imgsensor_isp6s.ko', '8d6d174c981292abb0e257ae31b2b991bd82d61fb5c1c2009d2bfc52b0f5fb42')
    def prop(path, key):
        return subprocess.check_output(['fdtget', '-t', 'x', args.dtb, path, key], text=True).strip()
    assert prop('/thermal-zones/consys', 'thermal-sensors') == prop('/soc/consys@18002000', 'phandle')
    print(json.dumps(dict(status='pass', wmt=wmt(stock, root / 'wmt_drv.ko'), camera=camera(sensors)), indent=2))
