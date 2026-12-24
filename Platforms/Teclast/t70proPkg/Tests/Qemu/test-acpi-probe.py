#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Replay a successful verify-qemu run and require damaged inputs to fail."""
import argparse
import json
import shutil
import struct
import tempfile
from pathlib import Path

from firmware_probe import Probe, compiled_tables


class Capture:
    """Read a QEMU pmemsave with optional in-memory table substitutions."""
    def __init__(self, path):
        self.path = path
        self.tables = {}

    def memory(self, address, size):
        if address in self.tables:
            data = self.tables[address][:size]
        else:
            with self.path.open("rb") as stream:
                stream.seek(address - 0x44400000)
                data = stream.read(size)
        assert len(data) == size, ("short QEMU capture", hex(address))
        return data


def reject(reason, fn):
    try:
        fn()
    except AssertionError as error:
        assert reason in str(error), (reason, str(error))
    else:
        raise AssertionError("accepted invalid input: " + reason)


def checksum(table):
    table[9] = 0
    table[9] = -sum(table) & 255
    return bytes(table)


def check_build(build, tmp):
    manifest = Path(__file__).resolve().parents[5]/"Silicium-ACPI/Platforms/Teclast/t70pro/AcpiTables.inf"
    output = build/"AARCH64/t70pro/AcpiTables/OUTPUT"
    for name, data in compiled_tables(output, manifest).values():
        (tmp/name).parent.mkdir(parents=True, exist_ok=True)
        (tmp/name).write_bytes(data)
    inf = tmp/"T70ProAcpiTables.inf"
    shutil.copyfile(output/inf.name, inf)
    read = lambda: compiled_tables(tmp, manifest)
    read()
    original = inf.read_text()
    entry = next(line for line in original.splitlines() if line.strip() == "ACPI|TPM2.acpi")
    for replacement, reason in (("", "ACPI INF mismatch"), (entry+"\n"+entry, "duplicate ACPI binary"),
                                ("ASL|TPM2.acpi", "ACPI INF mismatch")):
        inf.write_text(original.replace(entry, replacement))
        reject(reason, read)
    inf.write_text(original)
    wdat = tmp/"MT6789/WDAT.acpi"
    raw = wdat.read_bytes()
    wdat.unlink()
    reject("ACPI build output mismatch", read)
    wdat.write_bytes(raw)
    extra = tmp/"MT6789/Extra.aml"
    extra.write_bytes((tmp/"Tpm.aml").read_bytes())
    reject("ACPI build output mismatch", read)
    extra.unlink()
    wdat.write_bytes(raw[:-1])
    reject("compiled ACPI length", read)
    wdat.write_bytes(raw[:-1]+bytes([raw[-1] ^ 1]))
    reject("compiled ACPI checksum", read)
    wdat.write_bytes(checksum(bytearray(b"TEST"+raw[4:])))
    reject("compiled ACPI signature", read)


def replay(build, run, tmp):
    report = json.loads((run/"execution.json").read_text())
    assert report["status"] == "passed" and not report["physical_hardware_validated"]
    remote = Capture(run/"loaded-memory.raw")
    probe = Probe(remote, None, build, tmp)
    probe.images = {name: int(addr, 16) for name, addr in report["loaded_modules"].items()}
    devinfo = report.get("devinfo_fixture") == "valid"

    def read_tables():
        return probe.acpi_tables(devinfo)

    result = read_tables()
    assert json.loads(json.dumps(result["tables"])) == report["installed_acpi"]["tables"]
    tables = result["tables"]

    def address(name):
        return int(tables[name]["address"], 16)

    def change(location, data, reason):
        remote.tables[location] = bytes(data)
        reject(reason, read_tables)
        remote.tables.clear()

    reject("installed ACPI table set", lambda: probe.acpi_tables(not devinfo))
    hub = bytearray(remote.memory(address("T7SC"), tables["T7SC"]["bytes"]))
    hub[36:40] = bytes(4)
    change(address("T7SC"), checksum(hub), "T7SC startup state")
    hub[10] ^= 1
    change(address("T7SC"), checksum(hub), "T7SC header")
    if devinfo:
        key = "SSDT-T70DVINF"
        words = bytearray(remote.memory(address(key), tables[key]["bytes"]))
        words[-1] ^= 1
        change(address(key), checksum(words), "installed ACPI differs from current build")

    xsdt = probe.read64(int(result["rsdp"], 16)+24)
    directory = bytearray(remote.memory(xsdt, int.from_bytes(remote.memory(xsdt, 8)[4:8], "little")))
    entry = struct.pack("<Q", address("CSRT"))
    entries = [directory[i:i+8] for i in range(36, len(directory), 8)]
    entries.remove(entry)
    for extra, reason in ((b"", "installed ACPI table set"),
                          (entry*2, "duplicate ACPI table")):
        data = directory[:36] + b"".join(entries) + extra
        struct.pack_into("<I", data, 4, len(data))
        change(xsdt, checksum(data), reason)

    # Add a distinct, well-formed table. This must fail even though all
    # declared tables and checksums remain valid.
    extra = bytearray(remote.memory(address("CSRT"), tables["CSRT"]["bytes"]))
    extra[:4] = b"TEST"
    remote.tables[0x12340000] = checksum(extra)
    enlarged = directory + struct.pack("<Q", 0x12340000)
    struct.pack_into("<I", enlarged, 4, len(enlarged))
    change(xsdt, checksum(enlarged), "unexpected")
    for name in ("TPM2", "WDAT", "CSRT", "FACP"):
        data = bytearray(remote.memory(address(name), tables[name]["bytes"]))
        data[-1] ^= 1
        change(address(name), data, "ACPI checksum")
        change(address(name), checksum(data), "installed ACPI differs")
    table = bytearray(remote.memory(address("CSRT"), tables["CSRT"]["bytes"]))
    table[:4] = b"TEST"
    change(address("CSRT"), checksum(table), "unexpected")
    prm = bytearray(remote.memory(address("PRMT"), tables["PRMT"]["bytes"]))
    broken = prm.copy()
    struct.pack_into("<I", broken, 56, 1)
    change(address("PRMT"), checksum(broken), "PRMT module array")
    broken = prm.copy()
    broken[64] ^= 1
    change(address("PRMT"), checksum(broken), "unexpected PRMT module")
    for handler in tables["PRMT"]["handlers"]:
        at = prm.index(struct.pack("<Q", int(handler["address"], 16)))
        broken = prm.copy()
        broken[at] ^= 4
        change(address("PRMT"), checksum(broken), "PRMT exported handler address")
        if "acpi_parameter_buffer" in handler:
            broken = prm.copy()
            struct.pack_into("<Q", broken, at+16, 0)
            change(address("PRMT"), checksum(broken), "unaligned RTC AML page")
            # A different page is aligned but does not belong to this handler.
            other = int(handler["acpi_parameter_buffer"], 16) + 0x1000
            struct.pack_into("<Q", broken, at+16, other)
            change(address("PRMT"), checksum(broken), "PRMT RTC AML parameter address")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--run", type=Path, required=True, help="completed verify-qemu output")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        check_build(args.build_dir, Path(tmp))
        replay(args.build_dir, args.run, Path(tmp))
    print("ACPI build, live capture and negative checks passed")
