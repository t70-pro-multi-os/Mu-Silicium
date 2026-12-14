#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that the ACPI tables and the memory map repeat EmuTpm/Layout.h.

Compares the region base and size, the device and store _CRS ranges, the
mailbox address and field offsets, the mailbox magic and state values,
the PRM handler GUIDs (strings, C initialisers and ASL), the TPM2 control
area, the memory map reservation, and the firmware volume PCR0 measures
(EmuTpm/Measurements.h against t70pro.fdf).
"""
from pathlib import Path
import re
import sys
import uuid

HERE = Path(__file__).resolve().parent
PKG = HERE.parent
REPO = next(p for p in HERE.parents if (p / "Mu_Basecore").exists() and (p / "Platforms").is_dir())
LAYOUT = PKG / "Include/EmuTpm/Layout.h"
ACPI = REPO / "Silicium-ACPI/Platforms/Teclast/t70pro"
MEMORY_MAP = PKG.parent / "Library/MemoryMapLib/MemoryMapLib.c"
MEASUREMENTS = PKG / "Include/EmuTpm/Measurements.h"
FDF = PKG.parent / "t70pro.fdf"
# ASL mailbox field -> Layout.h offset name
FIELDS = {"MSIG": "SIGNATURE", "MVER": "VERSION", "PREQ": "PPI_REQUEST", "PPAR": "PPI_PARAMETER",
          "PLST": "PPI_LAST", "PRSP": "PPI_RESPONSE", "MMOR": "MOR", "MNTF": "NOTIFY", "MSTA": "STATE"}
ERRORS = []


def expect(name, actual, wanted):
    if actual != wanted:
        ERRORS.append(f"{name}: {actual!r} != {wanted!r}")


def initialisers(text, pattern):
    guids = {}
    for name, body in re.findall(r"#define (" + pattern + r") \\\n\s*\{(.*)\}", text):
        numbers = [int(n, 16) for n in re.findall(r"0x([0-9A-Fa-f]+)", body)]
        packed = numbers[0].to_bytes(4, "little") + numbers[1].to_bytes(2, "little") + \
            numbers[2].to_bytes(2, "little") + bytes(numbers[3:])
        guids[name] = str(uuid.UUID(bytes_le=packed))
    return guids


def measured_volume():
    text = MEASUREMENTS.read_text()
    strings = dict(re.findall(r'#define (EMU_TPM_FV_MAIN_\w+_STR) "([^"]+)"', text))
    guids = initialisers(text, r"EMU_TPM_FV_MAIN_\w+")
    fdf = FDF.read_text()
    fvmain = re.search(r"^\[FV\.FVMAIN\]\s*\nFvNameGuid\s*=\s*([0-9A-Fa-f-]{36})", fdf, re.M)
    compact = fdf[fdf.index("[FV.FVMAIN_COMPACT]"):]
    carrier = re.search(r"FILE FV_IMAGE = ([0-9A-Fa-f-]{36}) \{[^}]*?SECTION FV_IMAGE = FVMAIN\b", compact, re.S)
    expect("FVMAIN name in t70pro.fdf", bool(fvmain), True)
    expect("FVMAIN carrier in t70pro.fdf", bool(carrier), True)
    if fvmain and carrier:
        for name, wanted in (("NAME", fvmain.group(1)), ("FILE", carrier.group(1))):
            expect(f"FV_MAIN_{name} string", strings.get(f"EMU_TPM_FV_MAIN_{name}_STR", "").upper(), wanted.upper())
            expect(f"FV_MAIN_{name} initialiser", guids.get(f"EMU_TPM_FV_MAIN_{name}", ""), wanted.lower())


def layout():
    text = LAYOUT.read_text()
    values = {}
    for name, value in re.findall(r"#define (EMU_TPM_\w+)[ \t]+([^/\n]+)", text):
        value = value.strip()
        if value.startswith('"'):
            values[name] = value.strip('"')
        elif value.startswith(("{", "\\")):
            continue
        else:
            expression = re.sub(r"(0x[0-9A-Fa-f]+|\d+)U?L*L?", r"\1", value)
            expression = re.sub(r"EMU_TPM_\w+", lambda m: str(values[m.group(0)]), expression)
            values[name] = eval(expression, {"__builtins__": {}})  # noqa: S307 - own header
    return values, initialisers(text, r"EMU_TPM_PRM_\w+_GUID")


def main():
    values, guids = layout()
    measured_volume()
    base = values["EMU_TPM_REGION_BASE"]
    for name in ("START", "SYNC"):
        expect(f"{name} GUID initialiser", guids[f"EMU_TPM_PRM_{name}_GUID"],
               values[f"EMU_TPM_PRM_{name}_GUID_STR"].lower())

    asl = (ACPI / "Tpm.asl").read_text()
    ranges = re.findall(r"Memory32Fixed \((?:ReadWrite|ReadOnly), (0x[0-9A-F]+), (0x[0-9A-F]+)\)", asl)
    expect("TPM _CRS", [int(a, 16) for a in ranges[0]],
           [base + values["EMU_TPM_DEVICE_CRS_OFFSET"], values["EMU_TPM_DEVICE_CRS_SIZE"]])
    expect("store _CRS", [int(a, 16) for a in ranges[1]],
           [base + values["EMU_TPM_STORE_CRS_OFFSET"], values["EMU_TPM_STORE_CRS_SIZE"]])
    region = re.search(r"OperationRegion \(TMBX, SystemMemory, (0x[0-9A-F]+), (0x[0-9A-F]+)\)", asl)
    expect("mailbox address", int(region.group(1), 16), base + values["EMU_TPM_MAILBOX_OFFSET"])
    field = re.search(r"Field \(TMBX, DWordAcc, NoLock, Preserve\)\s*\{(.*?)\}", asl, re.S).group(1)
    offset = 0
    for name, bits in re.findall(r"(\w{4}), (\d+)", field):
        expect(f"mailbox field {name}", offset, values[f"EMU_TPM_MB_{FIELDS[name]}"])
        offset += int(bits) // 8
    expect("mailbox field end", offset <= int(region.group(2), 16), True)
    expect("magic in _STA", f"0x{values['EMU_TPM_MB_MAGIC']:08X}" in asl, True)
    expect("layout in _STA", values["EMU_TPM_MB_LAYOUT"], 1)
    expect("ready/failure states", (values["EMU_TPM_STATE_READY"], values["EMU_TPM_STATE_FAILURE"]), (1, 2))
    asl_guids = {g.lower() for g in re.findall(r'ToUUID \("([0-9a-fA-F-]{36})"\)', asl)}
    for name in ("START", "SYNC"):
        expect(f"{name} GUID in ASL", values[f"EMU_TPM_PRM_{name}_GUID_STR"].lower() in asl_guids, True)
    start = re.search(r'If \(LEqual \(Arg2, One\)\)\s*\{\s*Return \(PRMC \(ToUUID \("([0-9a-f-]+)"\)\)\)', asl)
    expect("start _DSM handler", start.group(1), values["EMU_TPM_PRM_START_GUID_STR"].lower())

    table = (ACPI / "TPM2.aslc").read_text()
    control = re.search(r"\.AddressOfControlArea = (0x[0-9A-Fa-f]+)", table)
    expect("TPM2 control area", int(control.group(1), 16), base + values["EMU_TPM_CRB_OFFSET"])
    expect("TPM2 start method", "EFI_TPM2_ACPI_TABLE_START_METHOD_ACPI" in table, True)
    inf = (ACPI / "AcpiTables.inf").read_text().split()
    expect("ACPI sources", ("TPM2.aslc" in inf, "Tpm.asl" in inf), (True, True))

    memory = re.search(r'\{"Emulated TPM",\s*(0x[0-9A-F]+),\s*(0x[0-9A-F]+),\s*AddMem,\s*MEM_RES,\s*'
                       r'UNCACHEABLE,\s*Reserv,\s*UNCACHED_UNBUFFERED_XN\}', MEMORY_MAP.read_text())
    expect("memory map entry", memory and [int(memory.group(1), 16), int(memory.group(2), 16)],
           [base, values["EMU_TPM_REGION_SIZE"]])
    expect("slots fit the region", values["EMU_TPM_SLOT_END"] <= values["EMU_TPM_REGION_SIZE"], True)

    if ERRORS:
        sys.exit("layout mismatch:\n  " + "\n  ".join(ERRORS))
    print("layout: ACPI tables and memory map match EmuTpm/Layout.h")


if __name__ == "__main__":
    main()
