#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile and execute the camera DMA SSDT with ACPICA, without hardware."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def run(command):
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"command failed ({result.returncode}): {command}\n{result.stdout}{result.stderr}")
    return result.stdout + result.stderr


def compile_asl(iasl, source, output):
    run([iasl, "-p", str(output), str(source)])
    return output.with_suffix(".aml")


def buffers(output):
    result = []
    for match in re.finditer(r"\[Buffer\] Length ([0-9A-F]+) =", output):
        following = output[match.end():]
        lines = re.findall(r"^ *[0-9A-F]{4}: ([0-9A-F ]+) +//", following, re.MULTILINE)
        data = bytes.fromhex(" ".join(lines))
        assert len(data) == int(match.group(1), 16), output
        result.append(data)
    return result


def main():
    package = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iasl", default="iasl")
    parser.add_argument("--acpiexec", default="acpiexec")
    args = parser.parse_args()

    fixture = package / "Tests/CameraDmaAcpiTest.asl"
    template = package / "Drivers/CameraDmaAcpiDxe/CameraDmaSsdt.asl"
    with tempfile.TemporaryDirectory(prefix="t70-camera-dma-acpi-") as directory:
        root = Path(directory)
        dsdt = compile_asl(args.iasl, fixture, root / "CameraDmaTest")
        ssdt = compile_asl(args.iasl, template, root / "CameraDmaSsdt")
        output = run([
            args.acpiexec,
            "-b",
            r"evaluate \_SB.CDMR._HID;evaluate \_SB.CDMR._UID;"
            r"evaluate \_SB.CDMR._CRS;evaluate \_SB.CAMS.CDMA",
            str(dsdt),
            str(ssdt),
        ])
        assert not re.search(r"\bAE_[A-Z_]+\b", output), output
        hid = re.findall(r"\[Integer\] = ([0-9A-F]+)", output)
        assert hid == ["00000000020CD041"], (hid, output)
        assert "T70CameraDma" in output, output
        values = buffers(output)
        assert len(values) == 2, output
        assert values[0] == values[1], (values[0].hex(), values[1].hex())
        resource = values[0]
        assert len(resource) == 14 and resource[:4] == b"\x86\x09\x00\x01", resource.hex()
        assert int.from_bytes(resource[4:8], "little") == 0xA5A5A5A5, resource.hex()
        assert int.from_bytes(resource[8:12], "little") == 0x01000000, resource.hex()
        assert resource[12] == 0x79, resource.hex()
    print("camera DMA AML: CDMA returns the PNP0C02 _CRS buffer")


if __name__ == "__main__":
    main()
