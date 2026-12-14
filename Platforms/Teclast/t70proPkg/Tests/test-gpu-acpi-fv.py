#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Negative fixtures for GPU0's firmware-volume visibility gate."""
import runpy
import tempfile
import uuid
from pathlib import Path

check = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'verify-acpi-fv.py'))['verify_gpu_power_driver']
guid = 'f98d2f01-9acc-418d-a230-53ac3ff7288c'
depex = b'\x02' + uuid.UUID('13a3f0f6-264a-3ef0-f2e0-dec512342f34').bytes_le + b'\x08'


def section(kind, data):
    size = len(data) + 4
    return size.to_bytes(3, 'little') + bytes([kind]) + data + b'\0' * (-size % 4)


def rejected(packaged, build):
    try:
        check(packaged, build)
    except (AssertionError, KeyError, FileNotFoundError):
        return
    raise AssertionError('GPU0 would enumerate without its matching GpuPowerDxe')


with tempfile.TemporaryDirectory(prefix='gpu-fv-') as temp:
    build = Path(temp)
    (build / 'AARCH64').mkdir()
    (build / 'AARCH64/GpuPowerDxe.efi').write_bytes(b'matching ARM64 image')
    image = section(0x13, depex) + section(0x10, b'matching ARM64 image')
    assert check({guid: image}, build)['module'] == 'GpuPowerDxe'
    rejected({}, build)
    rejected({guid: section(0x10, b'matching ARM64 image')}, build)
    rejected({guid: section(0x13, depex) + section(0x10, b'wrong image')}, build)
    rejected({guid: section(0x13, b'\x06\x08') + section(0x10, b'matching ARM64 image')}, build)
    pe = bytearray(128)
    pe[:2] = b'MZ'
    pe[0x3c] = 64
    pe[64:70] = b'PE\0\0\x64\xaa'
    assert check({guid: section(0x13, depex) + section(0x10, bytes(pe))})['embedded_pe_matches_build'] is False
    rejected({guid: section(0x13, depex) + section(0x10, b'not an ARM64 PE')}, None)
print('GPU firmware-volume visibility fixtures passed')
