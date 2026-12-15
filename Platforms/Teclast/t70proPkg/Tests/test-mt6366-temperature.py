# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare the T70 Pro MT6366 temperature converter with stock ARM64 math."""
import ctypes as ct
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
from unicorn.arm64_const import (UC_ARM64_REG_X8, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22, UC_ARM64_REG_X23,
    UC_ARM64_REG_SP)


def check_channels(dtb, auxadc):
    digest = hashlib.sha256(auxadc).hexdigest()
    assert digest == '02c3afd41852241c4eaa0a0e304116d9887f0e69ca9dbd8cf88f01058ea6572d'

    def prop(path, key, kind='x'):
        raw = subprocess.check_output(['fdtget', '-t', kind, dtb, path, key], text=True)
        return raw.split() if kind == 's' else [int(x, 16) for x in raw.split()]

    base = '/soc/pwrap@10026000/mt6366/'
    adc = base + 'mt635x-auxadc'
    cell = base + 'mt6358-efuse/mt6366-e-data'
    temp = '/mt6366_temp'
    assert 'mediatek,mt6358-auxadc' in prop(adc, 'compatible', 's')
    assert prop(cell, 'reg') == [0x40, 12]
    assert prop(temp, 'nvmem-cells') == prop(cell, 'phandle')
    channels = prop(temp, 'io-channels')
    assert len(channels) == 8
    results = []
    for index, name in enumerate(('chip-temp', 'vcore-temp', 'vproc-temp', 'vgpu-temp')):
        zone = '/thermal-zones/pmic6366_' + ('pmu', 'bk1', 'bk2', 'bk3')[index]
        assert prop(zone, 'thermal-sensors') == prop(temp, 'phandle') + [index]
        chan = 5 + index
        assert prop(adc + '/' + name, 'channel') == [chan]
        assert channels[2*index:2*index+2] == prop(adc, 'phandle') + [chan]
        # auxadc_chans and mt6358_auxadc_regs_tbl in the pinned vendor module.
        assert auxadc[0x40 + chan * 64 + 25] == 12
        request, bit, data = struct.unpack_from('<III', auxadc, 0x4068 + 0x4c0 + 12 * chan)
        assert (request, bit, data) == ((0x1108, 4, 0x1090), (0x110a, 8, 0x10d4),
                                        (0x110a, 9, 0x10d6), (0x110a, 10, 0x10d8))[index]
        results.append(dict(zone=zone, input=name, channel=chan, request=hex(request),
                            bit=bit, sample=hex(data)))
    return dict(auxadc_sha256=digest, channels=results)


def compare(convert, image, refs):
    # Offsets refer only to the checked module. Run pure arithmetic blocks
    # with synthetic nvmem and processed inputs. No Linux I/O is executed.
    digest = hashlib.sha256(image).hexdigest()
    assert digest == 'b9e16f411c41d6299c64eb09d12b94979c7764feb4070bdbc118d27055d24f1f'
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    code, config, cell, stack = 0x10000, 0x12000, 0x13000, 0x14000
    sites = config + 48
    cpu.mem_map(code, 0x5000)
    cpu.mem_write(code, image[0x1000:0x25b8])
    cpu.reg_write(UC_ARM64_REG_SP, stack)
    rng = random.Random(6366)
    cases = [[0] * 6]
    for golden in (0, 37, 38, 50, 60, 61, 63):
        for slope in (0, 1, 63, 257, 319):
            for enable in (0, 16):
                cases.append([0x100 | golden, 1600, slope, 1700 << 5 | enable, 1500, 1400])
    cases.extend([[rng.randrange(65536) for _ in range(6)] for _ in range(64)])
    words = ct.c_ushort * 6
    result = ct.c_int(123)
    convert.argtypes = [ct.POINTER(ct.c_ushort), ct.c_uint, ct.c_uint, ct.POINTER(ct.c_int)]
    for trim, index, mv, out in ((None, 0, 0, result), (words(), 4, 500, result),
                                 (words(), 0, 1801, result), (words(), 0, 500, None)):
        assert not convert(trim, index, mv, out) and result.value == 123
    checked = 0
    for trim in cases:
        cpu.mem_write(config, image[0x1e0:0x2b0])
        cpu.mem_write(config + 32, struct.pack('<Q', sites))
        cpu.mem_write(cell, struct.pack('<6H', *trim))
        cpu.reg_write(UC_ARM64_REG_X20, config)
        cpu.reg_write(UC_ARM64_REG_X21, cell)
        cpu.reg_write(UC_ARM64_REG_X23, sites)
        cpu.emu_start(code + 0x60c, code + 0x6a0)
        cpu.reg_write(UC_ARM64_REG_X21, config)
        cpu.emu_start(code + 0x1400, code + 0x14b8)
        cpu.reg_write(UC_ARM64_REG_X22, sites)
        cpu.reg_write(UC_ARM64_REG_X19, stack + 16)
        for index in range(4):
            for mv in (0, 1, 500, 703, 704, 900, 1799, 1800, rng.randrange(1801)):
                cpu.mem_write(stack + 4, struct.pack('<i', mv))
                cpu.reg_write(UC_ARM64_REG_X8, index)
                cpu.emu_start(code + 0x60, code + 0x88)
                expected, = struct.unpack('<i', cpu.mem_read(stack + 16, 4))
                assert convert(words(*trim), index, mv, result)
                assert result.value == expected, (trim, index, mv, result.value, expected)
                checked += 1
    print(json.dumps(dict(**refs, status='pass', stock_sha256=digest, comparisons=checked,
                          scope='MT6366 calibration and conversion only, no ADC or firmware I/O')))


if __name__ == '__main__':
    pkg = Path(__file__).resolve().parents[4] / 'Silicon/MediaTek/MediaTekPkg'
    with tempfile.TemporaryDirectory() as tmp:
        library = Path(tmp) / 'thermal.so'
        subprocess.run(['cc', '-shared', '-fPIC', '-Wall', '-Werror', '-I', pkg / 'Include',
                        pkg / 'Library/StockPowerCoreLib/MtkThermalCore.c', '-o', library], check=True)
        pmic, aux, dtb = map(Path, sys.argv[1:])
        compare(ct.CDLL(str(library)).MtkThermalPmicConvert, pmic.read_bytes(),
                check_channels(dtb, aux.read_bytes()))
