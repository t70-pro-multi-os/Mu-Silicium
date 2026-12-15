#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify the primary charger cooler against the T70 shipping module and DT."""
import argparse
import ctypes
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dtb', type=Path)
    parser.add_argument('module', type=Path)
    args = parser.parse_args()

    def prop(path, key, kind="s"):
        return subprocess.check_output(["fdtget", "-t", kind, args.dtb, path, key], text=True).strip()

    assert prop("/charger-cooler", "compatible") == "mediatek,mt6375-charger-cooler"
    assert prop("/charger-cooler", "#cooling-cells", "u") == "2"
    assert prop("/mtk-ctd", "chg-name-port0") == "primary_chg"
    image = args.module.read_bytes()
    digest = hashlib.sha256(image).hexdigest()
    assert digest == "7e5aa41661d786474bc4519432bb2bf602ace02bf4d1a086d74459461f8eecf3"
    # cooling_state_to_charger_limit_v1 indexes 15 entries in the primary
    # table and passes the chosen entry to power_supply_set_property.
    reloc = subprocess.check_output(["readelf", "-Wr", args.module], text=True)
    assert re.search(r"^0+50\s+\S+\s+R_AARCH64_ADR_PREL_PG_HI21\s+\S+\s+\.rodata.str4.4 \+ 0$", reloc, re.M)
    assert re.search(r"^0+68\s+\S+\s+R_AARCH64_CALL26\s+\S+\s+power_supply_set_property \+ 0$", reloc, re.M)
    assert struct.unpack_from("<I", image, 0x1048)[0] == 0xf1003d1f
    assert struct.unpack_from("<I", image, 0x105c)[0] == 0xb8687a88
    current = struct.unpack_from("<15I", image, 0x1f34)
    assert current[0] == 0x10000000 and current[-1] == 0
    assert all(x >= y for x, y in zip(current, current[1:]))
    root = Path(__file__).resolve().parents[4]
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "limit.c"
        src.write_text('#include "ChargerCore.c"\n'
                       'uint32_t apply(uint32_t ma, uint8_t r) {return SkinChargeLimit(ma,r);}\n')
        lib = Path(tmp) / "limit.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-Wall", "-Werror",
                        "-I", root/"Windows/MtkBattery", "-I", root/"Silicon/MediaTek/MediaTekPkg/Include",
                        src, "-o", lib], check=True)
        limit = ctypes.CDLL(str(lib)).apply
        limit.argtypes = [ctypes.c_uint32, ctypes.c_uint8]
        limit.restype = ctypes.c_uint32
        results = []
        for percent in range(101):
            reduction = 100 - percent
            level = 14 if not percent else (reduction * 13 + 99) // 100
            for ma in (0, 60, 500, 1500, 2000, 2050, 3000, 3600, 5040):
                expected = min(ma * percent // 100, current[level] // 1000)
                assert limit(ma, reduction) == expected
            results.append(dict(percent=percent, state=level, pd_charge_ma=limit(3600, reduction)//60*60))
    print(json.dumps(dict(status="pass", module_sha256=digest, raw_microamps=current,
                          samples=results, checks=909, scope="software mapping, no battery I/O"), indent=2))


if __name__ == "__main__":
    main()
