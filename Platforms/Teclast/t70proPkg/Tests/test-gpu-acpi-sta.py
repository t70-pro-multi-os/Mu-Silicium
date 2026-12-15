#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Execute GPU0._STA with firmware record values, without touching hardware.

Only the GPHR SystemMemory field is replaced by named integers in a temporary
copy of the board ASL. The original _STA method is compiled and evaluated.
"""
import re
import subprocess
import tempfile
from pathlib import Path

source_path = Path(__file__).resolve().parents[4] / 'Silicium-ACPI/Platforms/Teclast/t70pro/DSDT.asl'
source = source_path.read_text()
region = (r'OperationRegion \(GPHR, SystemMemory, 0x43F7F500, 0x60\)\s*'
          r'Field \(GPHR, DWordAcc, NoLock, Preserve\)\s*\{[^}]*\}')
assert len(re.findall(region, source)) == 1
cases = [
    (0, 0, 0, 0, 'missing firmware record'),
    (0x47303754, 0, 0, 15, 'survey; driver brings up GPU'),
    (0x47303754, 0x8B, 0, 15, 'firmware failure handed to driver'),
    (0x47303754, 1, 0x90930000, 15, 'powered Mali-G57'),
    (0x47303754, 1, 0x00000000, 0, 'wrong powered GPU ID'),
]
with tempfile.TemporaryDirectory(prefix='gpu-sta-') as temp:
    for index, (magic, result, gpu_id, expected, label) in enumerate(cases):
        fixture = '\n'.join(f'Name ({name}, 0x{value:08X})' for name, value in
                            (('GMAG', magic), ('GRES', result), ('GGID', gpu_id)))
        text, count = re.subn(region, fixture, source)
        assert count == 1
        path = Path(temp) / f'DSDT-{index}.asl'
        path.write_text(text)
        prefix = Path(temp) / f'DSDT-{index}'
        subprocess.run(['iasl', '-I', str(source_path.parent), '-p', str(prefix), str(path)],
                       check=True, capture_output=True, text=True)
        output = subprocess.check_output(['acpiexec', '-b', r'evaluate \_SB.GPU0._STA', str(prefix) + '.aml'],
                                         text=True, stderr=subprocess.STDOUT)
        values = re.findall(r'\[Integer\] = ([0-9A-F]+)', output)
        assert values and int(values[-1], 16) == expected, (label, values, output)
print('GPU0._STA firmware-record cases passed')
