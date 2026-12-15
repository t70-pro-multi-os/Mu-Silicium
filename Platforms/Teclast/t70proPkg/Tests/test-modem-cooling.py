#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check T70 MT6295 passive cooling with stock ARM64 blocks and the host ring."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
from unicorn.arm64_const import (UC_ARM64_REG_X0, UC_ARM64_REG_X8, UC_ARM64_REG_X19,
                                UC_ARM64_REG_LR, UC_ARM64_REG_PC)


def pinned(path, sha):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != sha:
        raise ValueError(f"unexpected module {path.name}")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dtb', type=Path)
    parser.add_argument('vendor_dlkm', type=Path)
    parser.add_argument('kernel_reference', type=Path)
    args = parser.parse_args()

    def dt(*params):
        return subprocess.check_output(['fdtget', *params[:1], args.dtb, *params[1:]], text=True).strip()

    assert dt('-l', '/md-cooler') == 'pa1'
    assert dt('-l', '/md-cooler/pa1') == 'mutt-pa1'
    assert dt('-tu', '/md-cooler/pa1/mutt-pa1', '#cooling-cells') == '2'
    trip = '/thermal-zones/ltepa_ntc/trips/ltepa-ntc-cri'
    assert dt('-ts', trip, 'type') == 'passive' and dt('-tu', trip, 'temperature') == '113500'
    root = args.vendor_dlkm
    cooler = pinned(root/'md_cooling_all.ko',
                    '5d30b3d1ad070663db664474eea9a1b73281a91359dd53cd13bdee54beb9d879')
    ccci = pinned(root/'ccci_md_all.ko',
                  'c7a0435c27c27d1efdd5076ee3d656b383141c6252417e1975ed6d0550e0762b')
    limit, = struct.unpack_from('<I', cooler, 0x2e60 + 0x328)
    assert limit == 9
    code = cooler[0x1000:0x2a78]
    assert struct.unpack_from('<II', code, 0x880) == (0x52800060, 0x52800082)
    reloc = subprocess.check_output(['readelf', '-Wr', root/'md_cooling_all.ko'], text=True)
    assert re.search(r'^0+890\s+\S+\s+R_AARCH64_CALL26\s+\S+\s+exec_ccci_kern_func\s+\+ 0$', reloc, re.M)
    # ID 3 in the original dispatcher selects channel 3, MD_THROTTLING.
    assert 0x9b44 + struct.unpack_from('<i', ccci, 0x70b30 + 0x748 + 3*4)[0] == 0x9e1c
    for pc, insn in ((0x9e24, 0x52800061), (0x9e2c, 0x52802242),
                     (0x75e4, 0x12800008), (0x75ec, 0x29005408), (0x75f0, 0xb9000c14)):
        assert struct.unpack_from('<I', ccci, 0x19000 + pc)[0] == insn
    cfg = subprocess.check_output(['git', '-C', args.kernel_reference, 'show',
        'HEAD:mindone/modules/ccci_md_all/port/port_cfg.c'], text=True)
    queues = re.findall(r'\{CCCI_SYSTEM_TX,\s*CCCI_SYSTEM_RX,\s*(\d+),\s*(\d+),', cfg)
    assert queues and all(pair == ('0', '0') for pair in queues)

    # Run just the vendor level and payload calculations with PA ordinal 0.
    # No modem, radio or kernel services are accessed.
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    cpu.mem_map(0x10000, 0x4000)
    cpu.mem_write(0x10000, code)
    cpu.reg_write(UC_ARM64_REG_X19, 0x13000)
    messages = []
    for state in range(limit - 1):
        cpu.reg_write(UC_ARM64_REG_X0, state)
        cpu.reg_write(UC_ARM64_REG_LR, 0x13500)
        cpu.emu_start(0x10604, 0x13500, count=4)
        assert cpu.reg_read(UC_ARM64_REG_PC) == 0x13500
        cpu.emu_start(0x10854 if state else 0x10824, 0x10868, count=6)
        assert cpu.reg_read(UC_ARM64_REG_PC) == 0x10868
        messages.append(cpu.reg_read(UC_ARM64_REG_X8))

    port = Path(__file__).resolve().parents[4]/'Windows/MtkWwan'
    with tempfile.TemporaryDirectory() as tmp:
        harness = Path(tmp)/'thermal.c'
        harness.write_text(r'''
#define main original_main
#include "Tests/CcifHifTest.c"
#undef main
int main(void) {
  for (unsigned i = 0; i <= 100; ++i) {
    MTK_MD_COOLING c = {0};
    if (MtkCcifHifInitialize(&Hif, NormalMemory, NORMAL_BYTES, ExceptionMemory,
                              EXCEPTION_BYTES) != MtkCcifHifOk) return 1;
    if (!i) c.SentState = 1;
    ApBlock.Regs[1] = 0;
    if (MtkCcifThermalUpdate(&Hif, &Ap, &c, i) != MtkCcifHifOk ||
        Hif.TxPackets != 1 || ApBlock.LastChannel != 0) return 2;
    const uint8_t *p = Hif.Normal.View[0].Shared->Buffer + 80 * 1024 + 8;
    if (fwrite(p, 1, 16, stdout) != 16) return 3;
  }
  return 0;
}
''')
        binary = Path(tmp)/'compare'
        subprocess.run(['cc', '-std=c11', '-DMTK_CCCI_HOST_TEST', '-I', port, harness,
                        port/'CcifHif.c', port/'CcciRing.c', port/'CcciCcifCore.c', '-o', binary], check=True)
        raw = subprocess.check_output([binary])
    assert len(raw) == 101 * 16
    for reduction in range(101):
        header = struct.unpack_from('<4I', raw, 16*reduction)
        state = (7*reduction+99)//100
        assert header == (0xffffffff, 0x112, 0x80000003, messages[state])
    print(json.dumps(dict(status='pass', passive_mC=113500, pa=0, queue=0, messages=messages,
                          percentages=101, excluded_states=[8, 9],
                          scope='host ring and vendor calculations, no physical link'), indent=2))


if __name__ == '__main__':
    main()
