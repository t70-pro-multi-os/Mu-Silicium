#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the real AC adapter methods against read-only charger samples."""
from pathlib import Path
import argparse
from itertools import count
import re
import subprocess
import tempfile


def test(source_path):
    source = source_path.read_text()
    charger = source.index("        Device (ACAD)")
    start = source.index("            Field (SCIO,", charger)
    end = source.index("            Method (_REG", start)
    # Replace only the bus fields. The real AML validates the status,
    # register contents and notifications.
    mock = r"""
            Name (MNOW, Zero)
            Method (ACTM, 1, Serialized) { Store (Arg0, MNOW) }
            Name (APID, Buffer (3) {0, 0, 0x20})
            Name (ASTB, Buffer (3) {0, 0, 0})
            Name (AVGD, Buffer (3) {0, 0, 0})
            Name (AOTG, Buffer (3) {0, 0, 0})
            Method (ASET, 5, Serialized)
            {
                Store (Arg0, Index (ASTB, 2))
                Store (Arg1, Index (AVGD, 2))
                Store (Arg2, Index (AOTG, 2))
                Store (Arg3, Index (APID, 2))
                Store (Arg4, Index (AVGD, 0))
            }
            Method (AERD, 0, Serialized)
            {
                Store (One, \_SB.PARD)
                Store (One, \_SB.GREV)
                Store (One, \_SB.GRAD)
                Store (188, \_SB.GPIN)
                Store (126, \_SB.GIRQ)
            }
            Method (ABUS, 1, Serialized)
            {
                Store (Arg0, \_SB.IRAD)
                Store (One, \_SB.IREV)
                Store (26000000, \_SB.ICL6)
                Store (Zero, \_SB.PARD)
            }
"""
    with tempfile.TemporaryDirectory(prefix="ac-adapter-") as tmp:
        path = Path(tmp) / "DSDT.asl"
        effective = source[:start] + mock + source[end:]
        # Use a deterministic ACPI Timer value for the report's expiry tests.
        effective = effective.replace("Store (Timer (), Local2)", "Store (MNOW, Local2)")
        path.write_text(effective)
        build = subprocess.run(["iasl", "-I", str(source_path.parent), "-p",
                                str(path.with_suffix("")), str(path)],
                               capture_output=True, text=True)
        assert build.returncode == 0, build.stderr
        def run(steps, expected, notifications):
            cmd = ";".join("evaluate \\_SB." + s for s in steps)
            out = subprocess.check_output(["acpiexec", "-b", cmd, str(path.with_suffix(".aml"))],
                                          text=True, stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b", out), out
            values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == expected, (steps, values, expected)
            assert out.count("Received a Device Notify on [ACAD]") == notifications, out
        base = ["ACAD._REG 9 0", "ACAD.ABUS 2", "ACAD._REG 9 1"]
        run(["ACAD.ABUS 0", "ACAD._STA", "BAT0.ACST", "ACAD._PSR"], [0, 2, 0], 0)
        # A working bus can answer ACST even without the wake interrupt.
        run(base + ["ACAD._STA","ACAD.PRDY","ACAD._PSR"], [15,0,0], 1)
        cases = [
            # status, VBUS good, boost, part, ADC error, ACST
            (0, 0, 0, 32, 0, 0),
            (4, 0, 0, 32, 0, 1),
            (0, 128, 0, 32, 0, 1),
            (32, 128, 0, 32, 0, 1),
            (36, 0, 0, 32, 0, 1),
            (36, 0, 0, 0, 0, 2),
            (228, 128, 0, 32, 0, 0),   # confirmed boost
            (228, 128, 32, 32, 0, 0),
            (100, 128, 32, 32, 0, 1),  # DCP with OTG configured
            (0, 0, 32, 32, 0, 0),     # OTG configured, no power
            (0, 128, 32, 32, 0, 2),   # role is not classified
            (0, 128, 0, 32, 1, 2),
        ]
        for st, vbus, otg, part, error, answer in cases:
            values = f"ACAD.ASET {st} {vbus} {otg} {part} {error}"
            run(base + [values, "ACAD._PSR","BAT0.ACST","BAT0.ACST"],
                [int(answer == 1),answer,answer], 1)
        run(base + ["ACAD._PSR","ACAD.ASET 4 0 0 32 0","BAT0.ACST","BAT0.ACST","ACAD._PSR",
                    "ACAD.ASET 0 0 0 32 0","BAT0.ACST","BAT0.ACST","ACAD._PSR"],
            [0,1,1,1,0,0,0], 3)
        run(base + ["ACAD.ASET 4 0 0 32 0","ACAD._PSR","ACAD._REG 9 0",
                    "ACAD._REG 9 0","BAT0.ACST","ACAD._PSR"], [1,2,0], 2)
        invalid = "ACAD.ASET 0 128 0 32 1"
        connected = "ACAD.ASET 4 0 0 32 0"
        disconnected = "ACAD.ASET 0 0 0 32 0"
        # A short I2C fault must not look like an unplug to _PSR. The battery
        # path still receives Unknown, and a valid unplug takes effect at once.
        run(base + [connected, "ACAD._PSR", "ACAD.ACTM 10000000", invalid,
                    "BAT0.ACST", "ACAD._PSR", disconnected, "ACAD._PSR",
                    invalid, "ACAD._PSR"], [1,2,1,0,0], 1)
        # Unknown data never refreshes the last valid reading. Expiry announces
        # the offline state once through BAT0's polling route.
        run(base + [connected, "ACAD._PSR", "ACAD.ACTM 19999999", invalid,
                    "ACAD._PSR", "ACAD.ACTM 20000000", "BAT0.ACST",
                    "ACAD._PSR", "BAT0.ACST", connected, "BAT0.ACST"],
            [1,1,2,0,2,1], 3)
        # A Timer value earlier than the recorded sample invalidates the cache.
        run(base + ["ACAD.ACTM 50000000", connected, "ACAD._PSR",
                    "ACAD.ACTM 0", invalid, "ACAD._PSR"], [1,0], 1)
        # A real charger interrupt invalidates any cached state before _PSR
        # is reevaluated. Active charger drivers may not call ACST afterward.
        run(base + [connected, "ACAD._PSR", "ACAD.ACTM 10000000", invalid,
                    "ACAD._PSR", "ACAD.AERD", "GPO0._EVT 12", "ACAD._PSR",
                    "BAT0.ACST", connected, "BAT0.ACST"], [1,1,0,2,1], 3)
        # A transition that happens between status and the ADC sample must
        # not be turned into an "external input present" notification.
        # An event can arrive before the I2C controller is ready to
        # handle the next query. The previously confirmed AC still expires.
        run(base + [connected, "ACAD._PSR", "ACAD.ABUS 0", "ACAD.AERD",
                    "GPO0._EVT 12", "ACAD.ABUS 2", invalid, "BAT0.ACST", "ACAD._PSR"],
            [1, 2, 0], 2)

        variants = count()
        def split_sample(sample, transition, request, expected, notifications=1):
            nonlocal path
            # Keep each compiled variant distinct across the shared filesystem.
            path = Path(tmp) / f"split-{next(variants)}.asl"
            assert effective.count(sample) == 1
            modified = effective.replace(sample, sample + "\n                " + transition)
            path.write_text(modified)
            subprocess.run(["iasl", "-I", str(source_path.parent), "-p",
                            str(path.with_suffix("")), str(path)],
                           capture_output=True, text=True, check=True)
            run(base + request, expected, notifications)

        boost_sample = "Store (SBRD (AOTG), Local2)"
        # The power-good fast path must also reject a detach while reading
        # the charger. A newly enabled or disabled boost changes the role.
        split_sample(boost_sample, "Store (Zero, Index (ASTB, 2))",
                     [connected, "BAT0.ACST", "ACAD._PSR"], [2, 0])
        split_sample(boost_sample, "Store (32, Index (AOTG, 2))",
                     [connected, "BAT0.ACST", "ACAD._PSR"], [2, 0])
        split_sample(boost_sample, "Store (Zero, Index (AOTG, 2))",
                     ["ACAD.ASET 4 0 32 32 0", "BAT0.ACST"], [2])

        adc_sample = "Store (SBRD (AVGD), Local3)"
        adc_online = "ACAD.ASET 0 128 0 32 0"
        split_sample(adc_sample, "Store (0xE4, Index (ASTB, 2))",
                     [adc_online, "BAT0.ACST", "ACAD._PSR"], [2, 0])
        split_sample(adc_sample, "Store (Zero, Index (AVGD, 2))",
                     [adc_online, "BAT0.ACST", "ACAD._PSR"], [2, 0])
        # The lower ADC measurement bits may vary while VBUS_GD stays high.
        split_sample(adc_sample, "Store (129, Index (AVGD, 2))",
                     [adc_online, "BAT0.ACST", "ACAD._PSR"], [1, 1], 2)
        print(f"Power source checks passed: {len(cases)+15} cases")



if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dsdt", type=Path, default=Path(__file__).resolve().parents[4] /
                        "Silicium-ACPI/Platforms/Teclast/t70pro/DSDT.asl")
    test(parser.parse_args().dsdt)
