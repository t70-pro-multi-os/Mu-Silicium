#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Execute the production wireless SSDTs in ACPICA (no hardware/Windows claim)."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[5]
SOURCES = ROOT / "Silicium-ACPI/Platforms/Teclast/t70pro"
TABLES = ("Connectivity", "RadioWlan", "RadioBtif", "WirelessReady")
PROVIDERS = r"""
DefinitionBlock ("", "DSDT", 2, "T70LAB", "T70STUB", 1)
{
    Scope (\_SB)
    {
        Device (SPM0) { Name (_HID, "LAB0001") Name (_STA, 0x0F) }
        Device (GPO0) { Name (_HID, "LAB0002") Name (_STA, 0x0F) }
    }
}
"""


def run():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--iasl", default="iasl")
    ap.add_argument("--acpiexec", default="acpiexec")
    ap.add_argument("--output", type=Path, required=True, help="A new output directory")
    ap.add_argument("--product-aml-dir", type=Path,
                    help="Optionally check byte-for-byte AML bodies against a firmware build")
    a = ap.parse_args()
    out = a.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    provider = out / "LabProviders.asl"
    provider.write_text(PROVIDERS, encoding="ascii")
    files = []
    for source in [provider] + [SOURCES / (n + ".asl") for n in TABLES]:
        base = out / source.stem
        result = subprocess.run([a.iasl, "-we", "-p", str(base), str(source)],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (out / (source.stem + "-compile.txt")).write_text(result.stdout)
        result.check_returncode()
        aml = base.with_suffix(".aml")
        body = aml.read_bytes()
        assert len(body) >= 36 and sum(body) & 0xff == 0, aml
        print(source.stem, hashlib.sha256(body[36:]).hexdigest(), flush=True)
        if a.product_aml_dir and source != provider:
            assert body[36:] == (a.product_aml_dir / aml.name).read_bytes()[36:], aml
        files.append(str(aml))
    sta = [r"execute \_SB.WLN0._STA", r"execute \_SB.BTI0._STA"]
    gate = r"execute \_SB.WCN0.WLRD "
    for first, second, ready, notify in (
        (1, 2, [15, 0], ["WLN0", "BTI0"]),
        (2, 1, [0, 15], ["BTI0", "WLN0"]),
    ):
        ops = [r"execute \_SB.WCN0._STA", *sta, gate + "4", *sta,
               gate + str(first), *sta, gate + str(first),
               gate + str(second), *sta, gate + "0", *sta]
        result = subprocess.run([a.acpiexec, "-b", "; ".join(ops), *files],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (out / f"aml-order-{first}.txt").write_text(result.stdout)
        result.check_returncode()
        seen = [int(v, 16) for v in re.findall(r"\[Integer\]\s*=\s*([0-9a-fA-F]+)", result.stdout)]
        want = [15, 0, 0, (1 << 64) - 1, 0, 0, first, *ready, first, 3, 15, 15, 3, 15, 15]
        notices = re.findall(r"Received a System Notify on \[(WLN0|BTI0)\].*?Value 0x01",
                             result.stdout)
        assert seen == want, (first, seen, want)
        assert notices == notify, (first, notices, notify)
        print(f"PASS order {first},{second}: one Device Check for each newly ready device")


if __name__ == "__main__":
    run()

