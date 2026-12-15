#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline T70 sensor catalog and sample conversion checks. No hardware I/O."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import runpy
import struct

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
from unicorn.arm64_const import (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
    UC_ARM64_REG_LR, UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_TPIDR_EL0)


BASE, DATA, RETURN = 0x100000, 0x200000, 0x300000
HERE = Path(__file__).resolve().parent
SENSORS = HERE.parents[3] / 'Windows/MtkSensors'


def checked(path, sha):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != sha:
        raise ValueError("unexpected T70 stock file " + path.name)
    return data


def machine(image):
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    cpu.mem_map(BASE, 0x40000)
    cpu.mem_write(BASE, image)
    cpu.mem_map(DATA, 0x10000)
    cpu.reg_write(UC_ARM64_REG_TPIDR_EL0, DATA)
    cpu.reg_write(UC_ARM64_REG_SP, DATA + 0xff00)
    cpu.reg_write(UC_ARM64_REG_LR, RETURN)
    cpu.reg_write(UC_ARM64_REG_X0, DATA + 0x1000)
    return cpu


def catalog(image):
    # SensorListV2::initSensorList. Preallocate its sensor_t vector so
    # the original code never needs an allocator or Android services.
    cpu = machine(image)
    cpu.mem_write(DATA + 0x1008, struct.pack('<QQQ', DATA+0x2000, DATA+0x2000, DATA+0x8000))
    cpu.emu_start(BASE + 0x14d50, RETURN, count=30000)
    assert cpu.reg_read(UC_ARM64_REG_PC) == RETURN
    start, end, cap = struct.unpack('<QQQ', cpu.mem_read(DATA+0x1008, 24))
    assert start == DATA+0x2000 and end == start+69*104 and end <= cap
    rows = []
    for addr in range(start, end, 104):
        item = cpu.mem_read(addr, 104)

        def string(offset):
            ptr, = struct.unpack_from('<Q', item, offset)
            return cpu.mem_read(ptr, 64).split(b'\0')[0].decode()

        handle, sensor, limit, step = struct.unpack_from('<iiff', item, 20)
        rows.append(dict(name=string(0), handle=handle, type=sensor, android=string(56),
                         maximum=limit, resolution=step, min_us=struct.unpack_from('<i', item, 40)[0]))
    return rows


def convert(image, handle, sensor):
    # HfLooper::eventConvertAll, gain 100 and six synthetic values.
    cpu = machine(image)
    cpu.reg_write(UC_ARM64_REG_X1, DATA+0x2000)
    cpu.reg_write(UC_ARM64_REG_X2, DATA+0x3000)
    cpu.mem_write(DATA+0x1000+40*handle+36, struct.pack('<I', 100))
    cpu.mem_write(DATA+0x3000, struct.pack('<QBBBB6i', 10000000, handle, 3, 0, 0,
                                          12300, 23400, 34500, 45600, 56700, 67800))
    cpu.emu_start(BASE+0xaca0, RETURN, count=1000)
    assert cpu.reg_read(UC_ARM64_REG_PC) == RETURN
    out = cpu.mem_read(DATA+0x2000, 56)
    assert struct.unpack_from('<II', out, 4) == (handle, sensor)
    values = struct.unpack_from('<6f', out, 24)
    assert values == ((123., 0., 0., 0., 0., 0.) if handle == 6 else
                      (123., 234., 345., 456., 567., 678.))
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor_lib64', type=Path)
    parser.add_argument('sensorhub_ko', type=Path)
    args = parser.parse_args()
    hal = checked(args.vendor_lib64/'hw/sensors.mediatek.V2.0.so',
                  '47e5b24a8afe1e7033df4ecb1a4a7cda0fde966673a552d34231a50b098f73b4')
    manager = checked(args.vendor_lib64/'libhfmanager.so',
                      '491d2b20b6ec65796527de5735130deb0afd148e8ebb4450a7451f92f5971b38')
    hub = checked(args.sensorhub_ko, '5bb8c309d0de02750f3d7fa32330a3f2e00dc2f22173bad5eafcc44546a6cf28')
    # sensor_list_get_list rejects unsigned type-1 > 67. The duplicate
    # Android wake-up step detector handle 218 is not a new wire type.
    assert struct.unpack_from('<III', hub, 0x3000+0x16f8) == (0x51000509, 0x71010d3f, 0x54000448)
    # transceiver_thread advances the super buffer by 76, reads the
    # timestamp at byte 4 and copies the first six values at 12, 20, 28.
    for pc, word in ((0x23dc, 0x910132f7), (0x23fc, 0xf84042fa),
                     (0x2454, 0xf840c2e9), (0x245c, 0xf84142e8), (0x2464, 0xf841c2e9)):
        assert struct.unpack_from('<I', hub, 0x3000+pc)[0] == word
    rows = catalog(hal)
    handles = {r['handle']: r['type'] for r in rows}
    assert handles.pop(218) == handles[18] == 18
    header = (SENSORS/'ScpHub.h').read_text()
    driver = (SENSORS/'Driver.c').read_text()
    ids = dict(re.findall(r'(MtkHub\w+) = (\d+),', header))
    names = re.findall(r'\[MtkWin\w+\] = \{ (MtkHub\w+), &GUID_SensorType_', driver)
    mapped = [int(ids[k]) for k in names]
    assert len(mapped) == len(set(mapped)) == 29 and set(mapped) == set(handles)
    decoder = runpy.run_path(str(HERE.parent/'Tools/decode-sensors-diag.py'))
    assert set(mapped) == set(decoder['HUB_TYPES']) and len(decoder['SENSORS']) == len(mapped)
    assert mapped == decoder['HUB_BY_KIND']
    enum = (SENSORS/'SensorReport.h').read_text().split('MtkWinSensorCount')[0]
    assert re.findall(r'^    (MtkWin\w+)', enum, re.M) == re.findall(
        r'\[(MtkWin\w+)\] = \{ MtkHub\w+, &GUID_SensorType_', driver)
    assert all('"'+r['name']+'"' in driver for r in rows if r['handle'] in (55, 56, 57))
    samples = {handle: convert(manager, handle, handles[handle])
               for handle in (6, 24, 25, 29, 30, 36, 55, 56, 57)}
    print(json.dumps(dict(status='pass', catalog=rows, hub_ids=mapped, simulated=samples, super_stride=76,
                          scope='Stock HAL candidates, no assertion of hardware population'), indent=2))


if __name__ == '__main__':
    main()
