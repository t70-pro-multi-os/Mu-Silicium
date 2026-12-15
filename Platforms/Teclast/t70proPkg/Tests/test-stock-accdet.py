#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the stock T70 ACCDET attachment and button routines in memory. No hardware I/O."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import runpy
import struct

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import (UC_ARM64_REG_X23, UC_ARM64_REG_X10, UC_ARM64_REG_X11,
                                UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_X0,
                                UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                                UC_ARM64_REG_X19,
                                UC_ARM64_REG_X8, UC_ARM64_REG_X9, UC_ARM64_REG_X20, UC_ARM64_REG_X21)

BASE, DATA, STACK = 0x100000, 0x200000, 0x300000
MODULE = '9970c71e2bc239bfd011e6001b7bd967082447eb1d85c0bfbb19cd50651aca8c'
DT = 'a3dd45e28ee284f1995374091eca9634f68c88dfddc5ecd27a37cdcc877dd391'


def attach(code, lr, mic, sample, offset):
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    for addr in (BASE, DATA, STACK):
        cpu.mem_map(addr, 0x10000)
    cpu.mem_write(BASE, code)
    cpu.reg_write(UC_ARM64_REG_SP, STACK + 0x8000)
    cpu.reg_write(UC_ARM64_REG_X8, DATA + 0x4000)  # synthetic thread state for stack canary
    cpu.mem_write(DATA + 0x10, struct.pack('<Q', DATA + 0x1000))
    cpu.mem_write(DATA + 0x108, struct.pack('<II', lr, mic))
    cpu.mem_write(DATA + 0x14ac, struct.pack('<i', offset))
    events = []
    # Resolve only the .bss references and external calls of the pinned
    # routine. Leave calibration arithmetic, branches and GPIO levels to it.
    refs = {0x1e50: (UC_ARM64_REG_X20, 0x10), 0x1e54: (UC_ARM64_REG_X9, 0x108),
            0x1f90: (UC_ARM64_REG_X8, 0x10c)}

    def hook(uc, address, size, _):
        pc = address - BASE
        if pc in refs:
            reg, target = refs[pc]
            uc.reg_write(reg, DATA + target)
        elif pc in (0x1e70, 0x1f98):
            pass  # gpio_to_desc: use the pin number as a mock descriptor
        elif pc in (0x1e78, 0x1fa0):
            events.append(('gpio', uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        elif pc == 0x1e90:
            events.append(('read', uc.reg_read(UC_ARM64_REG_X1)))
            uc.reg_write(UC_ARM64_REG_X0, 0)
        elif pc == 0x1eb4:
            events.append(('update', uc.reg_read(UC_ARM64_REG_X1),
                           uc.reg_read(UC_ARM64_REG_X2), uc.reg_read(UC_ARM64_REG_X3)))
            uc.reg_write(UC_ARM64_REG_X0, 0)
        elif pc == 0x1ec4:
            events.append(('wait_us', uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        elif pc == 0x1ee8:
            events.append(('adc', sample))
            if sample is not None:
                uc.mem_write(uc.reg_read(UC_ARM64_REG_X1), struct.pack('<i', sample))
            uc.reg_write(UC_ARM64_REG_X0, 0 if sample is not None else 0xfffffffb)
        elif pc in (0x1f08, 0x1f20, 0x1f4c, 0x1f78, 0x1f84):
            pass  # printk
        else:
            return
        uc.reg_write(UC_ARM64_REG_PC, address + size)

    cpu.hook_add(UC_HOOK_CODE, hook)
    # Start after the SP_EL0 read and stop before the timer arm.
    cpu.emu_start(BASE + 0x1e50, BASE + 0x1fa4, count=180)
    assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + 0x1fa4
    return events


def button_cases(image, props):
    # In this exact module a missing headset-key-mode selects cap bit 8.
    # The comparison table is copied from three-key-threshold[1:4].
    assert 'headset-key-mode' not in props
    cells = struct.unpack('>4I', props['headset-three-key-threshold'])
    assert cells == (0, 80, 220, 400)
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    for addr in (BASE, DATA, STACK):
        cpu.mem_map(addr, 0x10000)
    cpu.mem_write(BASE, image[0x1000:0x5ea0])
    cpu.reg_write(UC_ARM64_REG_SP, STACK + 0x8000)
    cpu.reg_write(UC_ARM64_REG_X8, DATA + 0x4000)
    cpu.mem_write(DATA + 0x10, struct.pack('<Q', DATA + 0x1000))
    cpu.mem_write(DATA + 0x1400, struct.pack('<Q', DATA + 0x2000))
    cpu.mem_write(DATA + 0xc4, struct.pack('<III', *cells[1:]))
    cpu.mem_write(DATA + 0x3000, image[0x7544:0x7564])  # .rodata.cst32
    # Emulate the probe's missing-property return (-EINVAL).
    cpu.reg_write(UC_ARM64_REG_X23, DATA + 0x10)
    cpu.reg_write(UC_ARM64_REG_X0, 0xffffffea)
    cpu.emu_start(BASE + 0x23a4, BASE + 0x23ec, count=16)
    assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + 0x23ec
    assert struct.unpack('<I', cpu.mem_read(DATA + 0x2000, 4))[0] == 0x100
    refs = {0x3bd4: (UC_ARM64_REG_X20, 0x10), 0x3bf8: (UC_ARM64_REG_X10, 0xc8),
            0x3c14: (UC_ARM64_REG_X11, 0xc4), 0x3d2c: (UC_ARM64_REG_X10, 0x3000)}
    reports = []
    waits = []

    def hook(uc, address, size, _):
        pc = address - BASE
        if pc in refs:
            reg, target = refs[pc]
            uc.reg_write(reg, DATA + target)
        elif pc == 0x3ccc:
            waits.append((uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        elif pc == 0x3cf0:
            assert uc.reg_read(UC_ARM64_REG_X1) == 0x2520
            uc.mem_write(uc.reg_read(UC_ARM64_REG_X2), struct.pack('<I', irq))
            uc.reg_write(UC_ARM64_REG_X0, 0)
        elif pc == 0x3d44:
            reports.append((uc.reg_read(UC_ARM64_REG_X1), uc.reg_read(UC_ARM64_REG_X2)))
        else:
            return
        uc.reg_write(UC_ARM64_REG_PC, address + size)

    cpu.hook_add(UC_HOOK_CODE, hook)
    selected = []
    cases = [(v, 0, 1) for v in range(601)] + [(100, 4, 1), (100, 8, 1), (100, 0, 0)]
    for value, irq, attached in cases:
        cpu.mem_write(DATA + 0x1490, struct.pack('<I', attached))
        cpu.mem_write(DATA + 0x14a8, struct.pack('<I', value))
        reports.clear()
        waits.clear()
        for ab in (0, 1):
            cpu.reg_write(UC_ARM64_REG_X0, ab)
            cpu.reg_write(UC_ARM64_REG_X8, DATA + 0x4000)
            cpu.emu_start(BASE + 0x3bd0, BASE + 0x3d5c, count=100)
            assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + 0x3d5c
        assert waits == [(10000, 12000)] * 2
        mask = 0x4000 if value < 80 else 0x1000 if value < 220 else 0x2000 if value < 400 else 0
        expected = [(mask, mask), (0, mask)] if mask and attached and not irq else []
        assert reports == expected, (value, irq, attached, reports, expected)
        if value in (0, 79, 80, 219, 220, 399, 400, 600) or irq or not attached:
            selected.append(dict(value=value, irq=irq, attached=attached, reports=list(reports)))
    return dict(mode=0, thresholds=cells, samples=len(cases), boundaries=selected)


def adc_evidence(module, image, nodes, adc, channel):
    # Pinned mt635x-auxadc.ko: auxadc_chans (64-byte records) and
    # mt6358_auxadc_regs_tbl (three u32 fields per logical channel).
    blob = module.read_bytes()
    digest = hashlib.sha256(blob).hexdigest()
    assert digest == '02c3afd41852241c4eaa0a0e304116d9887f0e69ca9dbd8cf88f01058ea6572d'
    physical, bits = struct.unpack_from('<BB', blob, 0x40 + 64*channel + 24)
    request, shift, output = struct.unpack_from('<III', blob, 0x4068 + 0x4c0 + 12*channel)
    assert (physical, bits, request, shift, output) == (5, 12, 0x1108, 5, 0x1092)
    node = nodes[adc + '/accdet']['properties']
    assert node['channel'] == struct.pack('>I', channel)
    assert 'resistance-ratio' not in node and 'avg-num' not in node
    # Execute the stock byte-to-offset conversion after the nvmem call.
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    for addr in (BASE, DATA, STACK):
        cpu.mem_map(addr, 0x10000)
    cpu.mem_write(BASE, image[0x1000:0x5ea0])
    cpu.reg_write(UC_ARM64_REG_SP, STACK + 0x8000)
    cpu.mem_write(DATA + 0x10, struct.pack('<Q', DATA + 0x1000))
    # The pinned module chooses between two 5-word tables before its first
    # nvmem_device_read. Feed the actual DT selector into that branch.
    props = nodes['/soc/pwrap@10026000/mt6366/accdet']['properties']
    selector, = struct.unpack('>I', props['mediatek,accdet-pmic'])
    assert selector == 0x66
    table = 0x5fd0 + 0x4f0
    cpu.mem_write(DATA + 0x3000, image[table:table + 40])
    refs = {0x2b60: (UC_ARM64_REG_X10, 0x3000), 0x2b6c: (UC_ARM64_REG_X20, 0x10),
            0x2b7c: (UC_ARM64_REG_X8, 0x114)}

    def relocate(uc, address, size, _):
        if address - BASE in refs:
            reg, target = refs[address - BASE]
            uc.reg_write(reg, DATA + target)
            uc.reg_write(UC_ARM64_REG_PC, address + size)

    cpu.hook_add(UC_HOOK_CODE, relocate, begin=BASE + 0x2b5c, end=BASE + 0x2ba4)
    for variant, expected in ((0, 220), (selector, 230)):
        cpu.reg_write(UC_ARM64_REG_X8, DATA + 0x4000)
        cpu.mem_write(DATA + 0x114, struct.pack('<I', variant))
        cpu.emu_start(BASE + 0x2b5c, BASE + 0x2ba4, count=32)
        assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + 0x2ba4
        assert cpu.reg_read(UC_ARM64_REG_X1) == expected and cpu.reg_read(UC_ARM64_REG_X2) == 2
    trim_offset = cpu.reg_read(UC_ARM64_REG_X1)
    for trim in range(256):
        cpu.mem_write(STACK + 0x8004, bytes([trim]))
        cpu.emu_start(BASE + 0x2ba8, BASE + 0x2bd0, count=16)
        assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + 0x2bd0
        correction, = struct.unpack('<i', cpu.mem_read(DATA + 0x14ac, 4))
        assert correction == (trim if trim <= 128 else trim - 256) // 2
    return dict(sha256=digest, physical=physical, bits=bits, request=hex(request),
                bit=shift, output=hex(output), pmic=hex(selector), trim_offset=trim_offset, trim_cases=256)


def codec_init_field(path):
    image = path.read_bytes()
    sha256 = hashlib.sha256(image).hexdigest()
    assert sha256 == '45707a9123f13792057766577b395ada6f125b66096783e183d15383146ba2f4'
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    cpu.mem_map(BASE, 0x10000)
    cpu.mem_map(DATA, 0x1000)
    # The pinned codec binary's mt6358_codec_probe programs CON13.
    start, end = 0x95cc, 0x95e8
    cpu.mem_write(BASE + start, image[0x2000 + start:0x2000 + end])
    cpu.reg_write(UC_ARM64_REG_X21, DATA)
    cpu.emu_start(BASE + start, BASE + end, count=8)
    assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + end
    addr, mask, value = [cpu.reg_read(reg) for reg in (UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3)]
    assert (addr, mask, value) == (0x2522, 0xffff, 0x700e)
    return addr, value, sha256


def init_evidence(image, props, codec):
    """Execute the stock late-init and attached EINT work register writes."""
    for name in ('headset-use-ap-eint', 'headset-eint-num', 'headset-eint-trig-mode', 'headset-key-mode'):
        assert name not in props  # defaults select PMIC EINT0, GPIO polarity and three keys
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    for addr in (BASE, DATA, STACK):
        cpu.mem_map(addr, 0x10000)
    cpu.mem_write(BASE, image[0x1000:0x5ea0])
    cpu.reg_write(UC_ARM64_REG_SP, STACK + 0x8000)
    cpu.reg_write(UC_ARM64_REG_X8, DATA + 0x4000)
    cpu.mem_write(DATA, struct.pack('<QQ', DATA + 0x1000, DATA + 0x3000))
    cpu.mem_write(DATA + 0x1400, struct.pack('<Q', DATA + 0x2000))
    cpu.mem_write(DATA + 0x2000, struct.pack('<I', 0x125))
    setting = struct.unpack('>16I', props['headset-mode-setting'])
    cpu.mem_write(DATA + 0x3000, struct.pack('<16I', *setting))
    for offset, name in [(0x78, 'accdet-mic-vol'), (0x7c, 'accdet-mic-mode'), (0x84, 'headset-eint-level-pol')]:
        value, = struct.unpack('>I', props[name])
        cpu.mem_write(DATA + offset, struct.pack('<I', value))

    registers, changes, delays = {}, [], []
    refs = {
        0x16f4: (UC_ARM64_REG_X20, DATA),
        0x1748: (UC_ARM64_REG_X19, DATA + 8),
        0x17b8: (UC_ARM64_REG_X8, DATA + 0x78),
        0x17fc: (UC_ARM64_REG_X8, DATA + 0x7c),
        0x1888: (UC_ARM64_REG_X19, DATA + 0x84),
        0x34a0: (UC_ARM64_REG_X19, DATA + 8),
    }
    read = {0x17b4, 0x17f8, 0x18ac, 0x18d0, 0x1ac8, 0x1af8, 0x1b2c}
    write = {0x1764, 0x1780, 0x179c, 0x17e0, 0x1844, 0x1860, 0x18e8,
             0x1ae0, 0x1b48, 0x34b8, 0x34d0, 0x34e8, 0x3500}
    update = {0x1720, 0x1744, 0x1884, 0x1924, 0x1948, 0x196c, 0x1990,
              0x19b4, 0x19d8, 0x19fc, 0x1a20, 0x1a44, 0x1a68, 0x1a8c, 0x1ab0,
              0x3458, 0x348c, 0x3550, 0x358c, 0x3664, 0x3688, 0x36ac}

    def hook(uc, address, size, _):
        def reg(n):
            return uc.reg_read(n) & 0xffffffff
        pc = address - BASE
        addr = reg(UC_ARM64_REG_X1)
        if pc in refs:
            target, value = refs[pc]
            uc.reg_write(target, value)
        elif pc in read:
            uc.mem_write(uc.reg_read(UC_ARM64_REG_X2), struct.pack('<I', registers.get(addr, 0)))
        elif pc in write or pc in update:
            mask = 0xffff if pc in write else reg(UC_ARM64_REG_X2)
            value = reg(UC_ARM64_REG_X2 if pc in write else UC_ARM64_REG_X3)
            assert not value & ~mask
            registers[addr] = (registers.get(addr, 0) & ~mask) | value
            changes.append((addr, mask, value))
        elif pc in (0x3468, 0x349c):
            delays.append((reg(UC_ARM64_REG_X0), reg(UC_ARM64_REG_X1)))
        elif pc not in (0x1b14, 0x3518, 0x352c):  # no printk
            return
        uc.reg_write(UC_ARM64_REG_PC, address + size)

    cpu.hook_add(UC_HOOK_CODE, hook)
    for start, end in [(0x16f4, 0x1b4c), (0x3438, 0x36b0)]:
        cpu.emu_start(BASE + start, BASE + end, count=600)
        assert cpu.reg_read(UC_ARM64_REG_PC) == BASE + end
    assert delays == [(2000, 3000), (1000, 1500)]
    assert [v for a, _, v in changes if a == 0x250a] == [2, 0, 1]

    # The Windows broker also switches the immediate ACCDET clock on and
    # masks the parent ACCDET IRQ fields for CC/AB polling. Those two
    # platform controls have their own masked-write broker tests.
    root = Path(__file__).resolve().parents[4]
    header = (root / 'Silicon/MediaTek/MediaTekPkg/Include/Library/MtkPmicBroker.h').read_text()
    table = re.findall(r'{(0x[0-9A-F]+)U, (0x[0-9A-F]+)U, (0x[0-9A-F]+)U}', header)
    codec_hash = None
    if codec:
        addr, value, codec_hash = codec_init_field(codec)
        registers[addr] = value
    compared = {}
    for row in table:
        address, mask, value = map(lambda x: int(x, 16), row)
        if address in (0x2228, 0x220c) or (address == 0x2522 and not codec):
            continue
        assert registers[address] & mask == value, (hex(address), hex(registers[address]), value)
        compared[hex(address)] = {'mask': hex(mask), 'value': hex(value)}
    assert len(compared) == (13 if codec else 12)
    return {'profile_fields': compared, 'stock_codec_sha256': codec_hash, 'stock_init_delays_us': delays,
            'stock_control_values': [v for a, _, v in changes if a == 0x250a]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dtb', type=Path)
    parser.add_argument('module', type=Path)
    parser.add_argument('--auxadc', type=Path, help='stock mt635x-auxadc.ko')
    parser.add_argument('--codec', type=Path, help='stock snd-soc-mt6366.ko')
    args = parser.parse_args()
    dtb, image = args.dtb.read_bytes(), args.module.read_bytes()
    assert hashlib.sha256(image).hexdigest() == MODULE and hashlib.sha256(dtb).hexdigest() == DT
    reader = runpy.run_path(str(Path(__file__).resolve().parents[1]/'Linux/platform-modules.py'))
    nodes, _ = reader['tree'](dtb)
    path = '/soc/pwrap@10026000/mt6366/accdet'
    tcpc = '/soc/i2c@1101a000/husb311@4e'
    props = nodes[path]['properties']
    assert nodes[path]['enabled'] and nodes[tcpc]['enabled']
    assert props['tcpc'] == nodes[tcpc]['properties']['tcpc,name'] == b'type_c_port0\0'
    assert props['io-channel-names'] == b'pmic_accdet\0'
    pins = reader['cells'](nodes['/soc/pinctrl']['properties']['phandle'])[0]
    lr, mic = [reader['cells'](props[name]) for name in ('headset-lr-en-gpio', 'headset-mic-sw-gpio')]
    assert lr == [pins, 46, 0] and mic == [pins, 47, 0]
    provider, channel = reader['cells'](props['io-channels'])
    adc, = [p for p, n in nodes.items() if n['properties'].get('phandle') == struct.pack('>I', provider)]
    assert channel == 9 and nodes[adc]['enabled']
    traces = []
    for raw, correction in [(0, 0), (399, 0), (400, 0), (410, 11), (410, 10), (0, 12), (420, -5), (None, 0)]:
        trace = attach(image[0x1000:0x5ea0], lr[1], mic[1], raw, correction)
        expected = [('gpio', 46, 1), ('read', 0x250a), ('update', 0x250a, 4, 0),
                    ('wait_us', 2000, 3000), ('adc', raw)]
        if raw is not None and max(raw - correction, 0) < 400:
            expected.append(('gpio', 47, 1))
        assert trace == expected, (raw, correction, trace)
        traces.append(dict(raw=raw, correction=correction, events=trace))
    print(json.dumps(dict(status='pass', dtb_sha256=DT, module_sha256=MODULE, tcpc=tcpc,
                          adc=adc, channel=channel, cases=traces, buttons=button_cases(image, props),
                          initialization=init_evidence(image, props, args.codec),
                          adc_evidence=adc_evidence(args.auxadc, image, nodes, adc, channel) if args.auxadc else None,
                          scope='Stock initialization, attachment and keys with synthetic GPIO, PMIC, clocks and ADC.'), indent=2))


if __name__ == '__main__':
    main()
