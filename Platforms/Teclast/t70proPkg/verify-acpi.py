#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the built T70Pro ACPI resources against a supplied stock device tree."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import sys
import runpy
import uuid

def verify_platform_osc(acpiexec, dsdt):
    """Run both PRM negotiation passes against the shipped system bus."""
    platform = uuid.UUID("0811B06E-4A27-44F9-8D60-3CBBC22E7B48").bytes_le
    prm = 1 << 21
    cases = [
        # UUID, revision, count, input DWORDs, expected DWORDs
        (platform, 1, 2, (1, prm), (1, prm)),
        (platform, 1, 2, (0, prm), (0, prm)),
        (platform, 1, 2, (1, 0xffffffff), (0x11, prm)),
        (platform, 1, 2, (0, 0x10), (0x10, 0)),
        (platform, 1, 2, (0, 0), (0, 0)),
        (bytes(16), 1, 2, (0, prm), (4, 0)),
        (platform, 2, 2, (1, prm), (9, 0)),
        (platform, 1, 1, (0,), (2,)),
        (platform, 1, 2, (1,), (3,)),
    ]
    commands = []
    expected = []
    for guid, revision, count, source, result in cases:
        data = struct.pack(f"<{len(source)}I", *source)
        commands.append(rf"evaluate \_SB._OSC ({guid.hex(' ')}) {revision} {count} ({data.hex(' ')})")
        expected.append(struct.pack(f"<{len(result)}I", *result))
    output = subprocess.check_output([acpiexec, "-b", ";".join(commands), str(dsdt)],
                                     text=True, stderr=subprocess.STDOUT)
    actual = [bytes.fromhex(row) for row in re.findall(r"0000:\s*([0-9A-F ]+)\s*//", output)]
    assert actual == expected, output
    return {"prm_support_bit": 21, "cases": len(cases)}


def verify_rtc_timer_aml(acpiexec, iasl, rtc_aml, fixture, directory):
    """Verify the handoff on actual AML and substitute its PRM store for protocol tests."""
    group = r"\_SB.RTC0"
    handoff = [r"evaluate \_SB.RCFG 0x54523754 0x20 0x48000000",
               r"evaluate \_SB.RTIR 1", r"evaluate \_SB.RTAB 1"]

    def evaluate(aml, commands):
        output = subprocess.check_output([acpiexec, "-b", ";".join(commands), str(aml), str(fixture)],
                                         text=True, stderr=subprocess.STDOUT)
        assert not re.search(r"\bAE_[A-Z_]+\b|PRM Write invoked", output), output
        integers = [int(value, 16) for value in re.findall(r"\[Integer\] = ([0-9A-F]+)", output)]
        buffers = [bytes.fromhex(row) for row in re.findall(
            r"\b0000:\s*((?:[0-9A-F]{2}[ \t]+){15}[0-9A-F]{2})\b", output)]
        return integers, buffers

    def methods(*names):
        return [f"evaluate {group}.{name}" for name in names]

    disabled = 0xFFFFFFFF
    off, _ = evaluate(rtc_aml, handoff + methods(
        "_REG 0x0B 0", "_GCP", "_STV 0 1", "_TIV 0", "_STP 0 1", "_TIP 0", "_GWS 0", "_CWS 0"))
    assert off == [4, 1, disabled, 1, disabled, 0, 1], off

    # Disassemble the shipped AML. The mock substitutes only the transport
    # edge and leaves the serialization, validation and byte layout intact.
    disassembled = directory / "RtcDisassembled"
    subprocess.run([iasl, "-p", str(disassembled), "-d", str(rtc_aml)], capture_output=True, check=True)
    asl = disassembled.with_suffix(".dsl").read_text()
    assert "Method (RCAL, 2, Serialized)" in asl
    assert "OperationRegion (RHOF, SystemMemory, 0x43F7F880, 0x20)" in asl
    assert re.search(r"Offset \(0x18\),\s*TABI,\s*32", asl)
    store = re.compile(r"(?m)^(\s*)Local1 = (?:\(PRMF = Local0\)|PRMF = Local0)\s*$")
    asl, count = store.subn(lambda match: match[1] + r"Local1 = \_SB.RPMK (Local0)", asl)
    assert count == 1, "Expected one RTC PRM transport store"
    body = asl.index("{", asl.index("DefinitionBlock")) + 1
    asl = asl[:body] + "\n" + r"    External (\_SB.RPMK, MethodObj)" + "\n" + asl[body:]
    mock = directory / "RtcWithMockPrm"
    mock.with_suffix(".asl").write_text(asl)
    compile_mock = subprocess.run([iasl, "-p", str(mock), str(mock.with_suffix(".asl"))],
                                  capture_output=True, text=True)
    assert compile_mock.returncode == 0, compile_mock.stdout + compile_mock.stderr
    mock = mock.with_suffix(".aml")

    connected = handoff + methods("_REG 0x0B 1")
    authorizations = (
        (r"evaluate \_SB.RTIR 0", 4, 0),
        (r"evaluate \_SB.RTIR 2", 4, 0),
        (r"evaluate \_SB.RTIR 0x100000001", 4, 0),
        (r"evaluate \_SB.RTAB 0", 4, 0),
        (r"evaluate \_SB.RTAB 2", 4, 0),
        (r"evaluate \_SB.RCFG 0 0x20 0x48000000", 4, 0),
        (r"evaluate \_SB.RMPB 0 0", 4, 1),
        (r"evaluate \_SB.RMPB 2 0", 4, 1),
        (r"evaluate \_SB.RMPB 1 1", 4, 1),
        (r"evaluate \_SB.RMPB 1 2", 4, 1),
        (r"evaluate \_SB.RMPB 1 3", 4, 1),
        (r"evaluate \_SB.RMPB 1 4", 4, 1),
        (r"evaluate \_SB.RMPB 1 0", 5, 1),
    )
    for setup, capability, probes in authorizations:
        values, buffers = evaluate(mock, connected + [setup] + methods("_GCP") +
                                   [r"evaluate \_SB.RMCN", r"evaluate \_SB.RMPN", r"evaluate \_SB.RMAP"])
        assert values == [capability, probes, probes] and buffers == [bytes(16)], (setup, values, buffers)

    invalid, _ = evaluate(mock, connected + methods(
        "_STV 1 1", "_STV (00) 1", "_STV 0 (00)", "_STV 0 0x100000000",
        "_STP 0 0xFFFFFFFFFFFFFFFF", "_TIV 1", "_TIP 1", "_GWS 1", "_CWS 1") + [r"evaluate \_SB.RMCN"])
    assert invalid == [1, 1, 1, 1, 1, disabled, disabled, 0, 1, 0], invalid

    old, _ = evaluate(mock, connected + [r"evaluate \_SB.RMPB 1 2"] + methods(
        "_STV 0 1", "_TIV 0", "_GWS 0") + [r"evaluate \_SB.RMCN", r"evaluate \_SB.RMPN",
                                             r"evaluate \_SB.RMCM"])
    assert old == [1, disabled, 0, 3, 3, 0], old

    def transaction(method, command, request, expected, response=0, error=0):
        probes = int(command > 2)
        values, buffers = evaluate(mock, connected + [rf"evaluate \_SB.RMRP {response:#x} {error}"] +
                                   methods(method) + [r"evaluate \_SB.RMCN", r"evaluate \_SB.RMPN",
                                                      r"evaluate \_SB.RMCM", r"evaluate \_SB.RREQ"])
        if isinstance(expected, bytes):
            assert values == [1, 0, command] and buffers == [expected, request], (method, values, buffers)
        else:
            assert values == [expected, 1 + probes, probes, command] and buffers == [request], (
                method, values, buffers)

    def timer_payload(value=0):
        return struct.pack("<I", value) + bytes(12)

    transaction("_GRT", 1, bytes(16), bytes.fromhex("EA 07 02 1C 03 04 05 01") + bytes(8))
    calendar = bytes.fromhex("EA 07 02 1C 03 04 05 00") + bytes(8)
    transaction(f"_SRT ({calendar.hex(' ')})", 2, calendar, 0, response=0x12345678)
    for value in (0, 0x92345678, disabled):
        transaction(f"_STV 0 {value:#x}", 13, timer_payload(value), 0, response=7)
    transaction("_TIV 0", 14, timer_payload(), 0x92345678, response=0x92345678)
    for value in (0, 0xFFFFFFFE, disabled):
        transaction(f"_STP 0 {value:#x}", 15, timer_payload(value), 0, response=7)
    transaction("_TIP 0", 16, timer_payload(), 0x12345678, response=0x12345678)
    for state, expected in ((0, 0), (1, 1), (3, 3), (0x80000001, 0)):
        transaction("_GWS 0", 17, timer_payload(), expected, response=state)
    transaction("_CWS 0", 18, timer_payload(), 0, response=7)
    for error in (1, 2, 3, 4):
        transaction("_STV 0 1", 13, timer_payload(1), 1, error=error)
        transaction("_TIV 0", 14, timer_payload(), disabled, response=7, error=error)
    transaction("_STP 0 1", 15, timer_payload(1), 1, error=2)
    transaction("_TIP 0", 16, timer_payload(), disabled, response=7, error=2)
    transaction("_GWS 0", 17, timer_payload(), 0, response=3, error=2)
    transaction("_CWS 0", 18, timer_payload(), 1, error=2)
    # A request that the firmware never finishes ends after RCAL's five seconds.
    stuck, buffers = evaluate(mock, connected + [r"evaluate \_SB.RMRP 0 5"] + methods("_GRT") +
                              [r"evaluate \_SB.RMCN"])
    assert stuck == [0] and buffers == [bytes(16)], (stuck, buffers)

    return {"capabilities": {"calendar": 4, "qualified_timer": 5}, "timer_id": 0,
            "handoff_timer_offset": 0x18, "abi_command": 20, "abi_gate_cases": len(authorizations),
            "commands": {"set_timer": 13, "get_timer": 14, "set_policy": 15, "get_policy": 16,
                         "get_status": 17, "clear_status": 18},
            "scope": "actual AML handoff and shared buffer methods, with simulated PRM transport"}


def verify_rtc_aml(acpiexec, iasl, rtc_aml):
    '''Check the calendar device and its handoff with the PRM transport disconnected.'''
    handler_guid = uuid.UUID("6731b020-ba75-4daf-a88a-7be25ca4feaa")
    assert handler_guid.bytes_le in rtc_aml.read_bytes(), "wrong RTC PRM handler"
    with tempfile.TemporaryDirectory(prefix="acpi-rtc-") as temp:
        fixture = Path(temp) / "RtcAcpiTest"
        source = Path(__file__).resolve().parent / "Tests/RtcAcpiTest.asl"
        subprocess.run([iasl, "-p", str(fixture), str(source)], capture_output=True, text=True, check=True)
        group = r"\_SB.RTC0"
        commands = [
            f"evaluate {group}._REG 0x0B 0", f"evaluate {group}._HID", f"evaluate {group}._GCP",
            f"evaluate {group}._STA", f"evaluate {group}._GRT",
            r"evaluate \_SB.RCFG 0x54523754 0x1F 0x48000000", f"evaluate {group}._STA",
            r"evaluate \_SB.RCFG 0x54523754 0x20 0x48000001", f"evaluate {group}._STA",
            r"evaluate \_SB.RCFG 0x54523754 0x20 0x48000004", f"evaluate {group}._STA",
            r"evaluate \_SB.RCFG 0x54523754 0x20 0x48000000", f"evaluate {group}._STA",
            f"evaluate {group}._GRT",
            f"evaluate {group}._SRT (00)",
            f"evaluate {group}._SRT (EA 07 02 1C 03 04 05 00 00 00 00 00 00 00 00 00)",
        ]
        output = subprocess.check_output([acpiexec, "-b", ";".join(commands), str(rtc_aml),
                                          str(fixture.with_suffix(".aml"))],
                                         text=True, stderr=subprocess.STDOUT)
        timer = verify_rtc_timer_aml(acpiexec, iasl, rtc_aml, fixture.with_suffix(".aml"), Path(temp))
    assert re.findall(r'\[String\].* = "([^"]+)"', output) == ["ACPI000E"], output
    values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", output)]
    assert values == [4, 0, 0, 0, 0, 15, 0xFFFFFFFF, 0xFFFFFFFF], output
    assert output.count("[Buffer] Length 10") == 2, output
    assert re.findall(r"0000: ((?:00 ){15}00)", output) == ["00 " * 15 + "00"] * 2, output
    assert "PRM Write invoked" not in output and not re.search(r"\bAE_[A-Z_]+\b", output), output
    return {"hid": "ACPI000E", "capabilities": values[0], "handoff_statuses": values[1:6],
            "disconnected_get_valid": 0, "invalid_or_disconnected_set": values[6:], "timer": timer}


def verify_pmic_wake_aml(acpiexec, iasl, dsdt, rtc_aml, wake_aml):
    """Run the compiled consumer against the actual GPIO and RTC providers."""
    group = r"\_SB.PWK0"
    fixtures = Path(__file__).resolve().parent / "Tests"
    expected_resource = bytes.fromhex(
        "8c20000100010010000000000000170000190023000000bc005c5f53422e47504f30007900"
    )
    cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-pmic-wake-") as temp:
        overlays = []
        for fixture in ("RtcAcpiTest", "GpioAcpiTest"):
            output = Path(temp) / fixture
            subprocess.run([iasl, "-p", str(output), str(fixtures / (fixture + ".asl"))],
                           capture_output=True, text=True, check=True)
            overlays.append(output.with_suffix(".aml"))

        def run(steps):
            return subprocess.check_output(
                [acpiexec, "-b", ";".join(steps), str(dsdt), str(rtc_aml), str(wake_aml),
                 *[str(p) for p in overlays]], text=True, stderr=subprocess.STDOUT)

        def integers(output):
            return [int(value, 16) for value in re.findall(r"\[Integer\] = ([0-9A-F]+)", output)]

        identity = run([f"evaluate {group}.{name}" for name in ("_HID", "_UID", "_DEP", "_S0W", "_CRS")])
        assert not re.search(r"\bAE_[A-Z_]+\b", identity), identity
        assert re.findall(r'\[String\].* = "([^"]+)"', identity) == ["HANA67C9"], identity
        assert re.findall(r"Name (\w+) Device", identity) == ["GPO0", "KPD0"], identity
        assert integers(identity) == [0, 3], identity
        rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)", identity, re.M)
        assert bytes.fromhex("".join(rows)) == expected_resource, identity

        no_sx = run([f"evaluate {group}._PRW"])
        assert re.findall(r"\bAE_[A-Z_]+\b", no_sx) == ["AE_NOT_FOUND"], no_sx

        for rtc_signature, gpio_pin, route, expected in (
            (0, 188, 1, 0),
            (0x54523754, 187, 1, 0),
            (0x54523754, 188, 0, 0),
            (0x54523754, 188, 2, 0),
            (0x54523754, 188, 1, 15),
        ):
            output = run([
                rf"evaluate \_SB.RCFG {rtc_signature:#x} 0x20 0x48000000",
                rf"evaluate \_SB.RTIR {route}",
                rf"evaluate \_SB.GSET 1 {gpio_pin} 126 1",
                f"evaluate {group}._STA", f"evaluate {group}.PNTF 1",
            ])
            assert not re.search(r"\bAE_[A-Z_]+\b", output), output
            assert integers(output) == [expected, 0 if expected else 0xFFFFFFFF], output
            notifications = re.findall(r"Received a System Notify on \[RTC0\].*Value 0x0?2", output)
            assert len(notifications) == int(bool(expected)), output
            cases.append({"rtc_signature": rtc_signature, "gpio_handoff_pin": gpio_pin, "route": route,
                          "sta": expected, "rtc_device_wake_notifications": len(notifications)})

        duplicate = run([
            r"evaluate \_SB.RCFG 0x54523754 0x20 0x48000000",
            r"evaluate \_SB.RTIR 1", r"evaluate \_SB.GSET 1 188 126 1",
            *[f"evaluate {group}.PNTF {generation:#x}" for generation in (1, 1, 0, 1, 0x80000000, 2, 1)],
        ])
        assert not re.search(r"\bAE_[A-Z_]+\b", duplicate), duplicate
        assert integers(duplicate) == [0, 0, 0, 0, 0xFFFFFFFF, 0, 0], duplicate
        assert len(re.findall(r"Received a System Notify on \[RTC0\].*Value 0x0?2", duplicate)) == 3, duplicate

    return {"hid": "HANA67C9", "consumer": "\\_SB.PWK0", "gpio": 188, "s0w": 3,
            "resource_bytes": expected_resource.hex(), "readiness_cases": cases,
            "scope": "actual AML namespace and notifications under ACPICA; no device wake execution"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dtb", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--python-dtb", action="store_true", help="use the existing bounded supplier scanner instead of fdtget")
    parser.add_argument("--acpica-bin", type=Path, help="use ACPICA tools from this directory")
    args = parser.parse_args()
    acpiexec = str((args.acpica_bin / "acpiexec").resolve()) if args.acpica_bin else "acpiexec"
    iasl = str((args.acpica_bin / "iasl").resolve()) if args.acpica_bin else "iasl"
    if args.acpica_bin:
        for tool in (acpiexec, iasl):
            if not Path(tool).is_file():
                parser.error("ACPICA executable is missing: " + tool)
    dt_reader = runpy.run_path(str(Path(__file__).resolve().parent/"Linux/platform-modules.py")) if args.python_dtb else None
    dt_nodes = dt_reader["tree"](args.dtb.read_bytes())[0] if dt_reader else None

    def cells(node, prop):
        if dt_reader:
            return dt_reader["cells"](dt_nodes[node]["properties"][prop])
        result = subprocess.check_output(
            ["fdtget", "-t", "x", str(args.dtb), node, prop], text=True)
        return [int(x, 16) for x in result.split()]

    def raw_property(node, prop):
        if dt_reader:
            return dt_nodes[node]["properties"][prop]
        result = subprocess.check_output(
            ["fdtget", "-t", "bx", str(args.dtb), node, prop], text=True)
        return bytes(int(value, 16) for value in result.split())

    def children(node):
        if dt_reader:
            return [p.rsplit("/",1)[-1] for p,v in dt_nodes.items() if v["parent"] == node]
        return subprocess.check_output(
            ["fdtget", "-l", str(args.dtb), node], text=True).splitlines()

    def has_property(node, prop):
        if dt_reader:
            return prop in dt_nodes[node]["properties"]
        return subprocess.run(["fdtget", str(args.dtb), node, prop],
                              capture_output=True).returncode == 0

    def irq(node, index=0):
        values = cells(node, "interrupts")
        kind, number, flags, unused = values[index*4:index*4+4]
        assert kind in (0, 1) and flags == 4 and unused == 0
        return number + (32 if kind == 0 else 16)

    tables = {}
    paths = {}
    ssdts = {}
    required = {"APIC", "GTDT", "FACP", "PPTT", "DSDT", "WDAT", "CSRT"}
    optional = {"TPM2"}  # EmuTpmPkg; checked by EmuTpmPkg/Tests/check-layout.py
    for p in sorted(args.build_dir.rglob("*")):
        if p.suffix not in (".acpi", ".aml"):
            continue
        data = p.read_bytes()
        assert len(data) >= 36, p
        signature = data[:4].decode("ascii")
        table_id = data[16:24].decode("ascii").rstrip("\x00 ") if signature == "SSDT" else signature
        if (table_id == "T70DVINF" and p.stem == "DevinfoSsdt"
                and "DevinfoAcpiDxe" in p.relative_to(args.build_dir).parts):
            # A firmware driver installs this template after validating LK data.
            # It is outside AcpiTables.inf and its runtime installation is tested separately.
            assert struct.unpack_from("<I", data, 4)[0] == len(data), p
            assert sum(data) % 256 == 0 and data.count(b"\xa5" * 884) == 1, p
            continue
        assert table_id not in tables, ("Duplicate table", table_id)
        if signature == "SSDT":
            assert table_id and table_id not in required, (table_id, p)
            ssdts[table_id] = str(p)
        else:
            assert signature in required | optional, (signature, p)
        assert struct.unpack_from("<I", data, 4)[0] == len(data), p
        assert sum(data) % 256 == 0, ("Invalid checksum", p)
        tables[table_id], paths[table_id] = data, p
    assert required <= tables.keys(), tables.keys()

    # GenFds packs the RAW sections of AcpiTables.inf sorted by file name and
    # AcpiPlatformDxe installs them in section order, so the OS loads the DSDT
    # and then the SSDTs in file-name order (verify-acpi-fv.py checks this on
    # the built FV). An object a table declares External must already be
    # defined by the DSDT or an earlier SSDT, so no _DEP or method reference
    # depends on how the OS resolves forward references between tables.
    board = Path(__file__).resolve().parents[3]/"Silicium-ACPI/Platforms/Teclast/t70pro"
    sources = (board/"AcpiTables.inf").read_text().split("[Sources]", 1)[1].split("\n[", 1)[0]
    asl_stems = [Path(line.partition("#")[0].strip()).stem for line in sources.splitlines()
                 if line.partition("#")[0].strip().endswith(".asl")]
    assert "DSDT" in asl_stems and len(set(asl_stems)) == len(asl_stems), asl_stems
    load_order = ["DSDT"] + sorted(stem for stem in asl_stems if stem != "DSDT")
    stem_table = {paths[t].stem: t for t in tables if t == "DSDT" or t in ssdts}
    assert set(stem_table) <= set(load_order), (sorted(stem_table), load_order)
    # The reverse too: a table AcpiTables.inf lists but the build lacks would
    # otherwise skip every check of that table and still pass.
    assert set(load_order) <= set(stem_table), ("missing tables", sorted(set(load_order) - set(stem_table)))
    table_order = []
    with tempfile.TemporaryDirectory(prefix="acpi-order-") as temp:
        defined = set()
        for stem in load_order:
            if stem not in stem_table:
                continue
            table_id = stem_table[stem]
            target = Path(temp)/(stem + ".aml")
            target.write_bytes(tables[table_id])
            subprocess.run([iasl, "-d", str(target)], capture_output=True, text=True, check=True)
            listing = target.with_suffix(".dsl").read_text()
            def canonical(path, scope=""):
                path = path.strip()
                if not path.startswith("\\"):
                    path = (scope + "." if scope else "") + path
                return ".".join(part.rstrip("_") or "_" for part in path.lstrip("\\").split("."))
            externals = [canonical(name) for name in
                         re.findall(r"^\s*External \(([^,)]+),", listing, re.M)]
            stack, pending, local = [], None, set()
            for line in listing.splitlines():
                code = line.split("//", 1)[0]
                header = re.match(r"\s*(Scope|Device|Method|Name|PowerResource|ThermalZone|Processor|Mutex|Event|OperationRegion)\s*\(([^,)\s]+)", code)
                scope = next((opened for opened in reversed(stack) if opened is not None), "")
                if header:
                    full = canonical(header.group(2), scope)
                    if header.group(1) != "Scope":
                        local.add(full)
                    if header.group(1) in ("Scope", "Device", "Method", "PowerResource", "ThermalZone", "Processor"):
                        pending = full
                for char in code:
                    if char == "{":
                        stack.append(pending)
                        pending = None
                    elif char == "}":
                        stack.pop()
            assert not stack, (stem, "unbalanced disassembly")
            # DevinfoAcpiDxe may publish DVIF at EndOfDxe. Allow only the
            # guarded methods with runtime coverage below. iASL can shorten
            # a NamePath and infer a second external for it.
            dynamic = set()
            if stem in ("DSDT", "Camera"):
                dynamic = {"_SB.DVIF", "DVIF"}
                assert "_SB.DVIF" in externals and not local.intersection(dynamic)
                body = re.sub(r"(?m)^\s*External \(.*$|//.*$|/\*.*?\*/", "", listing)
                if stem == "DSDT":
                    guard = (r"Method\s*\(DVIN,\s*0,\s*NotSerialized\)\s*\{\s*"
                             r"If\s*\(CondRefOf\s*\(\\_SB_?\.DVIF\)\)\s*\{\s*"
                             r"Return\s*\((?:\\_SB_?\.)?DVIF\)\s*\}")
                    guarded_methods = 3
                else:
                    guard = (r"(?ms)^(?P<indent>[ \t]*)Method\s*\(CTRM,\s*0,\s*Serialized\)\s*\{\s*"
                             r"If\s*\(!CondRefOf\s*\(\\_SB_?\.DVIF\)\)\s*\{\s*"
                             r"Return\s*\(Buffer\s*\(Zero\)\s*\{\s*\}\)\s*\}"
                             r".*?^(?P=indent)\}")
                    guarded_methods = 1
                remaining, count = re.subn(guard, "", body)
                assert count == guarded_methods and "DVIF" not in remaining, (stem, "unguarded devinfo access")
            if stem == "WirelessReady" and "WRDY" in externals:
                # Stand-alone iASL disassembly may infer an additional
                # unqualified external for a shortened AML NameSeg.
                # Resolve it only with the explicit WCN0.WRDY declaration;
                # the runtime test below still checks both latch paths.
                assert "_SB.WCN0.WRDY" in externals
                externals = ["_SB.WCN0.WRDY" if name == "WRDY" else name
                             for name in externals]
            missing = [name for name in externals if name not in defined | dynamic]
            assert not missing, ("forward reference to a later table", stem, missing)
            defined |= local
            table_order.append({"table": table_id, "source": stem + ".asl",
                                "external_references": externals,
                                "guarded_external_references": sorted(dynamic.intersection(externals))})

    cpu_nodes = [n for n in children("/cpus") if n.startswith("cpu@")]
    affinities = [cells("/cpus/"+n, "reg")[0] for n in cpu_nodes]
    assert len(affinities) == 8 and len(set(affinities)) == 8
    cpu_phandles = [cells("/cpus/"+n, "phandle")[0] for n in cpu_nodes]
    cpu_uid = {phandle: uid for uid, phandle in enumerate(cpu_phandles)}

    madt = tables["APIC"]
    assert struct.unpack_from("<II", madt, 36) == (0, 0)
    entries = []
    pos = 44
    while pos < len(madt):
        kind, size = struct.unpack_from("<BB", madt, pos)
        assert size >= 2 and pos+size <= len(madt)
        entries.append((kind, madt[pos:pos+size]))
        pos += size
    gicc = [data for kind, data in entries if kind == 11]
    assert len(gicc) == len(affinities)
    efficiency_classes = {b"arm,cortex-a55": 0, b"arm,cortex-a76": 1}
    for uid, (data, affinity) in enumerate(zip(gicc, affinities)):
        assert struct.unpack_from("<III", data, 4) == (0, uid, 1)
        assert struct.unpack_from("<I", data, 20)[0] == irq("/soc/pmu")
        assert struct.unpack_from("<4Q", data, 24) == (0, 0, 0, 0)
        assert struct.unpack_from("<I", data, 56)[0] == irq("/interrupt-controller")
        assert struct.unpack_from("<Q", data, 60)[0] == 0
        assert struct.unpack_from("<Q", data, 68)[0] == affinity
        core = raw_property("/cpus/" + cpu_nodes[uid], "compatible").split(b"\x00", 1)[0]
        assert data[76] == efficiency_classes[core], ("GICC efficiency class", uid, core, data[76])
    gic_reg = cells("/interrupt-controller", "reg")
    gicd = [data for kind, data in entries if kind == 12]
    gicr = [data for kind, data in entries if kind == 14]
    assert len(gicd) == len(gicr) == 1
    assert struct.unpack_from("<Q", gicd[0], 8)[0] == (gic_reg[0]<<32 | gic_reg[1])
    assert gicd[0][20] == 3
    assert struct.unpack_from("<QI", gicr[0], 4) == (
        gic_reg[4]<<32 | gic_reg[5], gic_reg[6]<<32 | gic_reg[7])

    gtdt = tables["GTDT"]
    assert struct.unpack_from("<Q", gtdt, 36)[0] == 0xffffffffffffffff
    for i in range(4):
        assert struct.unpack_from("<II", gtdt, 48+i*8) == (irq("/timer", i), 0)
    assert struct.unpack_from("<Q", gtdt, 80)[0] == 0xffffffffffffffff
    assert struct.unpack_from("<II", gtdt, 88) == (0, 0)

    # CSRT: one MTKS/1 group, the always-on timer of the HAL extension
    # (Windows/MtkSystTimer, SYST_CSRT_TIMER) and the deep idle record page.
    repo = Path(__file__).resolve().parents[3]
    csrt = tables["CSRT"]
    assert struct.unpack_from("<I", csrt, 4)[0] == 36 + 24 + 12 + 48 and csrt[8] == 0
    group = struct.unpack_from("<IIIHHHHI", csrt, 36)
    assert group == (24 + 12 + 48, struct.unpack("<I", b"MTKS")[0], 0, 1, 0, 1, 0, 0), group
    assert struct.unpack_from("<IHHI", csrt, 60) == (12 + 48, 2, 0, 0)
    systimer = "/soc/systimer@10017000"
    assert b"mediatek,mt6765-timer\0" in raw_property(systimer, "compatible"), systimer
    syst_reg = cells(systimer, "reg")
    timer_body = struct.unpack_from("<IIQIIIIQII", csrt, 72)
    record = re.search(r'\{"Deep idle record",\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+),\s*AddMem,\s*MEM_RES,'
                       r'\s*UNCACHEABLE,\s*Reserv,\s*UNCACHED_UNBUFFERED_XN\}',
                       (repo/"Platforms/Teclast/t70proPkg/Library/MemoryMapLib/MemoryMapLib.c").read_text())
    record_base, record_size = int(record[1], 16), int(record[2], 16)
    dxe_base = re.search(r"#define IDLE_RECORD_BASE\s+(0x[0-9A-Fa-f]+)",
                         (repo/"Platforms/Teclast/t70proPkg/Drivers/IdleRecordDxe/IdleRecordDxe.c").read_text())
    assert int(dxe_base[1], 16) == record_base and record_size == 0x1000 and record_base % 0x1000 == 0
    # Version 1, MediaTek SYST, DT reg and SPI (level-high; irq() checks the
    # flags), counter clock of the DT /timer, record page of the memory map.
    assert timer_body == (1, 1, syst_reg[0] << 32 | syst_reg[1], syst_reg[2] << 32 | syst_reg[3],
                          irq(systimer), 0, cells("/timer", "clock-frequency")[0], record_base, record_size, 0), timer_body
    csrt_check = {"vendor": "MTKS", "device": 1, "revision": 1, "syst_base": hex(timer_body[2]),
                  "gsiv": timer_body[4], "frequency": timer_body[6], "record_page": hex(record_base)}
    # The extension's driver package binds to a resource-free anchor; the HAL,
    # not a PnP driver, owns the timer block and its interrupt.
    anchor = subprocess.run([acpiexec, "-b", r"evaluate \_SB.SYST._HID;evaluate \_SB.SYST._STA;evaluate \_SB.SYST._CRS",
                             str(paths["DSDT"])], capture_output=True, text=True)
    anchor_out = anchor.stdout + anchor.stderr
    assert '[String] Length 08 = "HANA67D0"' in anchor_out and "[Integer] = 000000000000000F" in anchor_out, anchor_out
    assert "AE_NOT_FOUND" in anchor_out.split("_SB.SYST._CRS", 1)[1], anchor_out

    fadt = tables["FACP"]
    method = (dt_reader["strings"](dt_nodes["/psci"]["properties"]["method"])[0] if dt_reader else
        subprocess.check_output(["fdtget", "-t", "s", str(args.dtb), "/psci", "method"], text=True).strip())
    assert method == "smc"
    # Hardware-reduced, low-power S0 idle (Modern Standby) capable.
    assert struct.unpack_from("<I", fadt, 112)[0] == (1<<20) | (1<<21)
    assert struct.unpack_from("<H", fadt, 129)[0] == 1
    assert struct.unpack_from("<H", fadt, 109)[0] == 1 << 5, "The PMIC RTC does not use PC CMOS"
    assert fadt[45] == 8 and fadt[131] == 6
    assert fadt[116:129] == bytes(13), "No unverified reset register"
    platform_osc = verify_platform_osc(acpiexec, paths["DSDT"])
    rtc_acpi = verify_rtc_aml(acpiexec, iasl, paths["T70RTC"])
    pmic_node = "/soc/pwrap@10026000/mt6366"
    gpio_node = "/soc/pinctrl"
    pmic_eint = "/soc/apirq@1000b000"
    assert b"mediatek,mt6366" in raw_property(pmic_node, "compatible").split(b"\0")
    assert cells(pmic_node, "interrupt-parent") == cells(gpio_node, "phandle")
    assert cells(pmic_node, "interrupts")[:4] == [137, 4, 137, 0]
    assert cells(gpio_node, "mediatek,eint") == cells(pmic_eint, "phandle")
    assert cells(pmic_eint, "reg") == [0, 0x1000B000, 0, 0x1000]
    assert irq(pmic_eint) == 276
    pmic_wake_acpi = verify_pmic_wake_aml(acpiexec, iasl, paths["DSDT"], paths["T70RTC"], paths["T70PWK"])
    pmic_wake_acpi.update({"stock_pmic": pmic_node, "stock_eint": 137, "parent_gsiv": 276})

    # WDAT drives the stock TOPRGU watchdog exactly as stock mtk_wdt does:
    # start = LENGTH(31 s)+key, reload, then MODE with IRQ/dual mode cleared
    # and EN set (no mediatek,disable-extrst / reset-by-toprgu in the DT);
    # stop clears EN only. Run the instructions with the ACPI WDAT semantics
    # on a keyed register model and compare with the stock sequences.
    wdt_node = "/soc/watchdog@10007000"
    assert b"mediatek,mt6589-wdt" in raw_property(wdt_node, "compatible").split(b"\x00")
    wdt_reg = cells(wdt_node, "reg")
    assert wdt_reg == [0, 0x10007000, 0, 0x100], wdt_reg
    for prop in ("mediatek,disable-extrst", "mediatek,reset-by-toprgu", "interrupts"):
        assert not has_property(wdt_node, prop), prop
    wdt_base = wdt_reg[1]
    wdat = tables["WDAT"]
    wdat_header = struct.unpack_from("<IHBBB3xIIIB3xI", wdat, 36)
    assert wdat_header == (32, 0xFFFF, 0xFF, 0xFF, 0xFF, 1000, 31, 31, 1, 10), wdat_header
    assert wdat[45:48] == bytes(3) and wdat[61:64] == bytes(3)
    assert len(wdat) == 68 + 24*wdat_header[-1]
    wdat_entries = []
    for i in range(wdat_header[-1]):
        action, flags, reserved, space, width, offset, access, address, value, mask = \
            struct.unpack_from("<BBHBBBBQII", wdat, 68 + 24*i)
        assert reserved == 0 and (space, width, offset, access) == (0, 32, 0, 3)
        wdat_entries.append((action, flags, address - wdt_base, value, mask))
    assert wdat_entries == [
        (0x01, 0x02, 0x8, 0x1971, 0xFFFF),
        (0x06, 0x02, 0x4, 0xF808, 0xFFFF),
        (0x08, 0x00, 0x0, 0x1, 0x1),
        (0x09, 0x02, 0x4, 0xF808, 0xFFFF),
        (0x09, 0x02, 0x8, 0x1971, 0xFFFF),
        (0x09, 0x82, 0x0, 0x22000001, 0xFF000049),
        (0x0A, 0x00, 0x0, 0x0, 0x1),
        (0x0B, 0x82, 0x0, 0x22000000, 0xFF000001),
        (0x10, 0x00, 0x0, 0x0, 0x8),
        (0x11, 0x82, 0x0, 0x22000000, 0xFF000048),
    ], wdat_entries
    # Only SET_RUNNING_STATE may set MODE.EN.
    assert all(action == 0x09 for action, flags, reg, value, mask in wdat_entries
               if reg == 0 and flags & 2 and value & mask & 1)

    class Toprgu:
        def __init__(self, mode):
            self.mode, self.length, self.reloads, self.writes = mode, 0, 0, []
        def read(self, reg):
            return {0: self.mode, 4: self.length, 8: 0}[reg]
        def write(self, reg, value):
            self.writes.append((reg, value))
            if reg == 0 and value >> 24 == 0x22:
                self.mode = value & 0x00FFFFFF
            elif reg == 4 and value & 0x1F == 0x08:
                self.length = value & 0xFFE0
            elif reg == 8 and value == 0x1971:
                self.reloads += 1

    def wdat_run(hw, action):
        result = None
        for entry_action, flags, reg, value, mask in wdat_entries:
            if entry_action != action:
                continue
            kind = flags & 0x7F
            if kind == 0:
                result = int((hw.read(reg) & mask) == value)
            elif kind == 2:
                x = value & mask
                if flags & 0x80:
                    x |= hw.read(reg) & ~mask & 0xFFFFFFFF
                hw.write(reg, x)
            else:
                raise AssertionError(flags)
        return result

    def stock_start(hw):
        hw.write(4, (31 << 6 << 5) | 0x8)
        hw.write(8, 0x1971)
        hw.write(0, (hw.read(0) & ~(0x8 | 0x40)) | 0x22000000 | 1)

    def stock_stop(hw):
        hw.write(0, (hw.read(0) & ~1) | 0x22000000)

    wdat_cases = []
    for mode in (0x0, 0x4, 0x5, 0x14, 0x4D, 0x48, 0x106, 0xFFFFFE, 0xFFFFFF):
        hw, stock = Toprgu(mode), Toprgu(mode)
        assert wdat_run(hw, 0x08) == (mode & 1) and wdat_run(hw, 0x0A) == int(not mode & 1)
        assert wdat_run(hw, 0x10) == int(not mode & 8)
        wdat_run(hw, 0x09); stock_start(stock)
        assert hw.writes == stock.writes and hw.mode == (mode & ~0x49) | 1, (mode, hw.writes)
        assert (hw.length, hw.reloads) == (0xF800, 1)
        assert (wdat_run(hw, 0x08), wdat_run(hw, 0x0A), wdat_run(hw, 0x10)) == (1, 0, 1)
        wdat_run(hw, 0x01)
        assert hw.reloads == 2 and hw.mode == (mode & ~0x49) | 1
        started = hw.mode
        hw.writes.clear(); stock.writes.clear()
        wdat_run(hw, 0x0B); stock_stop(stock)
        assert hw.writes == stock.writes and hw.mode == started & ~1
        assert (wdat_run(hw, 0x08), wdat_run(hw, 0x0A)) == (0, 1)
        rebooting = Toprgu(mode)
        wdat_run(rebooting, 0x11)
        assert rebooting.mode == mode & ~0x48 and wdat_run(rebooting, 0x10) == 1
        wdat_cases.append({"initial_mode": hex(mode), "started_mode": hex(started),
                           "stopped_mode": hex(hw.mode), "reboot_mode": hex(rebooting.mode)})
    watchdog_wdat = {"node": wdt_node, "base": hex(wdt_base), "period_ms": 1000,
                     "count": 31, "flags": "ENABLED", "entries": len(wdat_entries),
                     "stock_sequence_cases": wdat_cases,
                     "scope": "ACPI WDAT semantics on a keyed register model; no hardware reset test"}

    pptt = tables["PPTT"]
    nodes = {}
    pos = 36
    while pos < len(pptt):
        kind, size = struct.unpack_from("<BB", pptt, pos)
        assert kind == 0 and size == 20 and pos+size <= len(pptt)
        nodes[pos] = struct.unpack_from("<4I", pptt, pos+4)
        pos += size
    assert len(nodes) == 10
    packages = [p for p, v in nodes.items() if v[0] & 1]
    assert len(packages) == 1 and nodes[packages[0]][1] == 0
    clusters = [p for p, v in nodes.items() if v[1] == packages[0]]
    # One DynamIQ cluster: the DSU PMU covers all eight CPUs. The cpu-map's two
    # groups are the A55/A76 performance domains, checked per CPU below.
    assert len(clusters) == 1
    dsu = "/soc/dsu-pmu-0"
    assert b"arm,dsu-pmu" in raw_property(dsu, "compatible").split(b"\x00")
    assert sorted(cpu_uid[p] for p in cells(dsu, "cpus")) == list(range(8))
    performance_controller = "/soc/performance-controller@0011bc00"
    compatible = raw_property(performance_controller, "compatible").split(b"\x00")
    assert b"mediatek,cpufreq-hw" in compatible
    assert cells(performance_controller, "#performance-domain-cells") == [1]
    performance_phandle, = cells(performance_controller, "phandle")
    performance_registers = cells(performance_controller, "reg")
    assert performance_registers == [0, 0x0011bc10, 0, 0x120, 0, 0x0011bd30, 0, 0x120]
    performance_names = raw_property(performance_controller, "reg-names").split(b"\x00")[:-1]
    assert performance_names == [b"performance-domain0", b"performance-domain1"]
    performance_domains = [cells("/cpus/"+n, "performance-domains") for n in cpu_nodes]
    actual = []
    for pos, (flags, owner, uid, resources) in nodes.items():
        assert resources == 0
        if owner == clusters[0]:
            assert flags & 10 == 10
            actual.append(uid)
    topology = []
    for i in range(2):
        expected = [
            cpu_uid[cells("/cpus/cpu-map/cluster%d/%s" % (i, n), "cpu")[0]]
            for n in children("/cpus/cpu-map/cluster%d" % i)]
        assert all(performance_domains[uid] == [performance_phandle, i] for uid in expected)
        topology.append(expected)
    assert actual == topology[0] + topology[1]

    commands = ";".join("evaluate \\_SB.CPU%d._UID" % i for i in range(8))
    result = subprocess.run([acpiexec, "-b", commands, str(paths["DSDT"]), *ssdts.values()],
                            capture_output=True, text=True, check=True)
    output = result.stdout + result.stderr
    integers = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", output)]
    assert integers == list(range(8)), output
    assert "AE_ERROR" not in output and "AE_NOT_FOUND" not in output, output
    idle_root = "/cpus/idle-states"
    assert raw_property(idle_root, "entry-method") == b"arm,psci\0"
    idle_nodes = {
        cells(idle_root + "/" + name, "phandle")[0]: idle_root + "/" + name
        for name in children(idle_root)
    }
    commands = ";".join(r"evaluate \_SB.CPU%d._LPI" % uid for uid in range(len(cpu_nodes)))
    output = subprocess.check_output(
        [acpiexec, "-b", commands, str(paths["DSDT"])], text=True, stderr=subprocess.STDOUT
    )
    assert not re.search(r"\bAE_[A-Z_]+\b", output), output
    packages = re.split(r"^Evaluating \\_SB\.CPU[0-7]\._LPI$", output, flags=re.M)[1:]
    assert len(packages) == len(cpu_nodes), output
    no_counter = bytes.fromhex("82 0C 00") + bytes(12) + b"\x79\0"
    cpu_lpi = []
    for uid, (cpu, package) in enumerate(zip(cpu_nodes, packages)):
        core_idle = idle_nodes[cells("/cpus/" + cpu, "cpu-idle-states")[0]]
        assert raw_property(core_idle, "local-timer-stop") == b""
        psci_state, = cells(core_idle, "arm,psci-suspend-param")
        assert (psci_state & ~0xFFFF) == 0x10000, (cpu, core_idle, psci_state)
        residency, = cells(core_idle, "min-residency-us")
        entry_latency, = cells(core_idle, "entry-latency-us")
        exit_latency, = cells(core_idle, "exit-latency-us")
        wake_latency = entry_latency + exit_latency
        # _LPI keeps WFI only: as _LPI states, core-off with local-timer-stop
        # would be entered without HalpAlwaysOnTimer (Windows 0x5C 0x113 0x21).
        # The CPU PEP offers the stock states (checked below) only in a boot
        # where the CSRT always-on timer is active.
        assert re.findall(r"\[Package\] Contains (\d+) Elements:", package) == ["4", "10"], package
        values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", package)]
        assert values == [0, 0, 1, 1, 1, 1, 0, 0, 0], package
        buffers = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)", package, re.M)
        ffh = b"\x82\x0c\x00\x7f\x20\x00\x03"
        wfi = ffh + struct.pack("<Q", 0xFFFFFFFF) + b"\x79\0"
        assert bytes.fromhex("".join(buffers)) == (wfi + no_counter * 2), package
        cpu_lpi.append({"uid": uid, "wfi_only": True, "stock_dt_core_off_psci": hex(psci_state),
                        "stock_dt_min_residency_us": residency, "stock_dt_wake_latency_us": wake_latency})

    # The CPU PEP's deep states are the stock DT cpuoff, clusteroff and
    # mcusysoff of each CPU: PSCI parameter, entry+exit latency, residency.
    pep_states = re.search(r"States\[2\]\[MTK_IDLE_STATES\] = \{(.*?)\n\};",
                           (repo/"Windows/MtkCpu/DeepIdleCore.c").read_text(), re.S)[1]
    pep_entries = [(int(a, 16), int(b), int(c)) for a, b, c in
                   re.findall(r"\{(0x[0-9A-Fa-f]+)u, (\d+)u, (\d+)u\}", pep_states)]
    pep_table = [pep_entries[:4], pep_entries[4:]]
    assert len(pep_table) == 2 and all(len(c) == 4 and c[0] == (0xFFFFFFFF, 1, 1) for c in pep_table), pep_table
    pep_states_checked = []
    for uid, cpu in enumerate(cpu_nodes):
        dt_states = []
        for phandle in cells("/cpus/" + cpu, "cpu-idle-states")[:3]:
            node = idle_nodes[phandle]
            assert raw_property(node, "local-timer-stop") == b""
            dt_states.append((cells(node, "arm,psci-suspend-param")[0],
                              cells(node, "entry-latency-us")[0] + cells(node, "exit-latency-us")[0],
                              cells(node, "min-residency-us")[0]))
        assert dt_states == pep_table[0 if uid < 6 else 1][1:], (cpu, dt_states)
        pep_states_checked.append({"uid": uid, "states": [[hex(p), l, r] for p, l, r in dt_states]})

    # Exercise the actual guarded AML using simulated SystemMemory only.
    # TSET belongs to a test-only SSDT, never included in the device firmware.
    i2c_cases = []
    fixture = Path(__file__).resolve().parent / "Tests/I2cAcpiTest.asl"
    with tempfile.TemporaryDirectory(prefix="acpi-i2c-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem = str(Path(temp) / "I2cTest")
        subprocess.run([iasl, "-p", stem, str(fixture)], capture_output=True, text=True, check=True)
        cases = [(0,0,0,0,0,[0,0,0]), (1,136000000,136000000,1,136000000,[15,0,0]),
                 (2,136000000,136000000,1,136000000,[0,15,0]), (4,136000000,136000000,1,136000000,[0,0,15]),
                 (7,136000000,136000000,1,136000000,[15,15,15]), (7,136000000,136000000,0,136000000,[0,0,0]),
                 (7,999999,1000000001,1,999999,[0,0,0]), (7,1000000,1000000000,1,1000000001,[15,15,0]),
                 (0,136000000,136000000,1,136000000,[0,0,0])]
        for mask, clock0, clock6, revision, clock1, expected in cases:
            command = ("evaluate \\_SB.TSET %d %d %d %d;evaluate \\_SB.TLIV 19 %d;"
                       "evaluate \\_SB.I2T0._STA;evaluate \\_SB.I2C6._STA;evaluate \\_SB.I2T1._STA") % (
                           mask, clock0, clock6, revision, clock1)
            r = subprocess.run([acpiexec, "-b", command, str(paths["DSDT"]), stem+".aml"], capture_output=True, text=True, check=True)
            out = r.stdout+r.stderr
            values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == expected and "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, (mask,expected,out)
            i2c_cases.append({"ready_mask": mask, "clocks": [clock0,clock6,clock1], "revision": revision, "sta": values})
    # The real runtime AML reads simulated registers; fixture writes are never
    # shipped. Boot handoff remains required but its old frequency is not reused.
    i2c_retained_cases = []
    i2c_restore_cases = []
    fixture = Path(__file__).resolve().parent / "Tests/I2cAcpiTest.asl"
    fields = "IAXI IMUX IFG0 IFG2 IWG0 IWG6 IPM0 IPM6 IPIN IST0 IST6 IDM0 IDM6 MPC0 MPC1 MPWR UPC0 UPC1 UPWR ICL1 IST1 IDM1".split()
    valid = [1,0x200,0,0,0,0,0x111100,0x11000000,0xc03c,0,0,0,0,
             0xff800001,0x150000,1,0xff800001,0x180000,1,136000000,0,0]
    # The I2C parent-clock fixture state, kept for the camera bus cases.
    i2c_fields, i2c_valid = list(fields), list(valid)
    cases = [("UNIVPLL_div20",{},[124800000]*3)]
    cases += [("fixed26",{"IMUX":0},[26000000]*3),
              ("MAINPLL_div32",{"IMUX":0x100},[68250000]*3),
              ("UNIVPLL_postdiv2",{"UPC1":0x1180000},[62400000]*3),
              ("MAINPLL_postdiv2",{"IMUX":0x100,"MPC1":0x1150000},[34125000]*3),
              ("fixed_no_PLL",{"IAXI":0,"IMUX":0,"MPC0":0,"UPC0":0},[26000000]*3),
              ("UNIVPLL_no_MAINPLL",{"IAXI":0,"MPC0":0},[124800000]*3),
              ("MAINPLL_no_UNIVPLL",{"IMUX":0x100,"UPC0":0},[68250000]*3),
              ("unrelated_gate_pin_bits",{"IFG0":1,"IFG2":1,"IWG0":4,"IWG6":1,"IPM0":0xf0111100,"IPM6":0x110000ff},[124800000]*3)]
    cases += [("AXI_parent_%d"%v,{"IAXI":v},[124800000]*3) for v in range(6)]
    denied = [
        ("AXI_unqualified_OSC","IAXI",6),("AXI_invalid","IAXI",7),
        ("I2C_mux_gate","IMUX",0x8200),("I2C_parent_invalid","IMUX",0x300),
        ("I2C_pseudo_gate","IFG0",0x800),("APDMA_pseudo_gate","IFG0",0x1000),
        ("APDMA_gate","IFG2",0x80000000),
        ("MAINPLL_enable","MPC0",0xff800000),("MAINPLL_reset","MPC0",0xff000001),
        ("MAINPLL_divider","MPC0",0xfe800001),("MAINPLL_power","MPWR",0),
        ("MAINPLL_isolation","MPWR",3),("MAINPLL_PCW","MPC1",0),
        ("UNIVPLL_enable","UPC0",0xff800000),("UNIVPLL_reset","UPC0",0xff000001),
        ("UNIVPLL_divider","UPC0",0xfe800001),("UNIVPLL_power","UPWR",0),
        ("UNIVPLL_isolation","UPWR",3),("UNIVPLL_PCW","UPC1",0),
        ("UNIVPLL_VCO_low","UPC1",0x80000),("UNIVPLL_VCO_high","UPC1",0x3fffff),
        ("UNIVPLL_rate_low","UPC1",0x7180000)
    ]
    cases += [(name,{field:value},[0,0,0]) for name,field,value in denied]
    for ix,bus,gate,gate_bit,mode,mode_value,start,dma,pins in [
            (0,0,"IWG0",1,"IPM0",0x110000,"IST0","IDM0",[4,8]),
            (1,6,"IWG6",4,"IPM6",0,"IST6","IDM6",[0x4000,0x8000]),
            (2,1,"IWG0",2,"IPM0",0x1100,"IST1","IDM1",[16,32])]:
        for name,field,value in [
                ("wrapper",gate,gate_bit),("pinmux",mode,mode_value),
                ("controller_active",start,1),("DMA_active",dma,1),
                ("SDA_low","IPIN",0xc03c&~pins[0]),("SCL_low","IPIN",0xc03c&~pins[1])]:
            expected=[124800000]*3;expected[ix]=0
            cases.append(("bus%d_%s"%(bus,name),{field:value},expected))
    with tempfile.TemporaryDirectory(prefix="acpi-i2c-retained-", dir=None if sys.platform=="darwin" else args.build_dir.parent) as temp:
        stem=str(Path(temp)/"I2cLive")
        subprocess.run([iasl,"-p",stem,str(fixture)],capture_output=True,text=True,check=True)
        for name,changes,expected in cases:
            state=valid.copy()
            for field,value in changes.items(): state[fields.index(field)]=value
            command="evaluate \\_SB.TSET 7 136000000 136000000 1;"
            command+=";".join("evaluate \\_SB.TLIV %d 0x%x"%(i,value) for i,value in enumerate(state))
            command+=";evaluate \\_SB.I2T0.IRCK;evaluate \\_SB.I2C6.IRCK;evaluate \\_SB.I2T1.IRCK;evaluate \\_SB.ILCK 3"
            r=subprocess.run([acpiexec,"-b",command,str(paths["DSDT"]),stem+".aml"],capture_output=True,text=True,check=True)
            out=r.stdout+r.stderr
            values=[int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
            assert values==expected+[0] and not re.search(r"\bAE_[A-Z_]+\b",out),(name,expected,out)
            i2c_retained_cases.append({"case":name,"changes":changes,"source_hz":values[:3],"invalid_bus":values[3]})
        # A revoked boot qualification cannot be replaced with runtime clocks.
        for mask,revision,expected in [(0,1,[0,0,0]),(1,1,[124800000,0,0]),(2,1,[0,124800000,0]),
                                       (4,1,[0,0,124800000]),(7,0,[0,0,0]),(7,2,[0,0,0])]:
            command="evaluate \\_SB.TSET %d 136000000 136000000 %d;"%(mask,revision)
            command+=";".join("evaluate \\_SB.TLIV %d 0x%x"%(i,value) for i,value in enumerate(valid))
            command+=";evaluate \\_SB.I2T0.IRCK;evaluate \\_SB.I2C6.IRCK;evaluate \\_SB.I2T1.IRCK"
            r=subprocess.run([acpiexec,"-b",command,str(paths["DSDT"]),stem+".aml"],capture_output=True,text=True,check=True)
            out=r.stdout+r.stderr
            values=[int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
            assert values==expected and not re.search(r"\bAE_[A-Z_]+\b",out),(mask,revision,out)
            i2c_retained_cases.append({"case":"boot_qualification","mask":mask,"revision":revision,"source_hz":values})
        # ACPICA keeps the clear-alias write in its own storage. A gate that
        # does not reflect the write must keep the controller unavailable.
        for index, (bus, gate, bit, dma, pin, start) in enumerate((
                ("I2T0", "IWG0", 1, "IDM0", 4, "IST0"),
                ("I2C6", "IWG6", 4, "IDM6", 0x4000, "IST6"),
                ("I2T1", "IWG0", 2, "IDM1", 16, "IST1"))):
            wrote = [0, bit] if index == 1 else [bit, 0]
            gated = {gate: bit | 8}
            for name, mask, revision, changes, expected in [
                    ("already_live", 7, 1, {}, [124800000, 0, 0]),
                    ("enable_not_reflected", 7, 1, gated, [0] + wrote),
                    ("no_boot_handoff", 7 ^ (1 << index), 1, gated, [0, 0, 0]),
                    ("bad_revision", 7, 2, gated, [0, 0, 0]),
                    ("parent_clock_gated", 7, 1, gated | {"IFG0": 0x800}, [0, 0, 0]),
                    ("apdma_clock_gated", 7, 1, gated | {"IFG2": 0x80000000}, [0, 0, 0]),
                    ("pin_low", 7, 1, gated | {"IPIN": 0xc03c & ~pin}, [0, 0, 0]),
                    ("dma_busy", 7, 1, gated | {dma: 1}, [0, 0, 0]),
                    ("unreadable_wrapper", 7, 1, {gate: 0xffffffff}, [0, 0, 0]),
                    ("controller_busy", 7, 1, {start: 1}, [0, 0, 0])]:
                state = valid.copy()
                for field, value in changes.items():
                    state[fields.index(field)] = value
                command = "evaluate \\_SB.TSET %d 136000000 136000000 %d;" % (mask, revision)
                command += ";".join("evaluate \\_SB.TLIV %d 0x%x" % (i, value) for i, value in enumerate(state + [0, 0]))
                command += ";evaluate \\_SB.%s.IRRS;evaluate \\_SB.TWRP 0;evaluate \\_SB.TWRP 1" % bus
                r = subprocess.run([acpiexec, "-b", command, str(paths["DSDT"]), stem + ".aml"],
                                   capture_output=True, text=True, check=True)
                out = r.stdout + r.stderr
                values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
                assert values == expected and not re.search(r"\bAE_[A-Z_]+\b", out), (bus, name, expected, out)
                i2c_restore_cases.append({"bus": bus, "case": name, "source_hz": values[0],
                                          "wrapper_clear_values": values[1:]})
        # I2C5 and I2C6 share IMP_IIC_WRAP_C, never a DMA channel or gate.
        display_bus_cases = []
        hz = 124800000
        for name, changes, start5, dma5, expected in [
                ("live", {}, 0, 0, [15, hz, hz, hz, 0]),
                ("charger_gated", {"IWG6": 4}, 0, 0, [15, hz, 0, hz, 0]),
                ("charger_dma_busy", {"IDM6": 1}, 0, 0, [15, hz, 0, hz, 0]),
                ("display_gated", {"IWG6": 2}, 0, 0, [15, 0, hz, 0, 2]),
                ("both_gated", {"IWG6": 6}, 0, 0, [15, 0, 0, 0, 2]),
                ("display_dma_busy", {"IWG6": 2}, 0, 1, [15, 0, hz, 0, 0]),
                ("display_active", {}, 1, 0, [15, 0, hz, 0, 0]),
                ("no_wrapper", {"IWG6": 0xffffffff}, 0, 0, [15, 0, 0, 0, 0]),
                ("no_parent", {"IFG0": 0x800}, 0, 0, [0, 0, 0, 0, 0]),
                ("no_apdma", {"IFG2": 0x80000000}, 0, 0, [0, 0, 0, 0, 0])]:
            state = i2c_valid + [0, 0, start5, dma5]
            for field, value in changes.items():
                state[i2c_fields.index(field)] = value
            command = r"evaluate \_SB.TSET 7 136000000 136000000 1;"
            command += ";".join("evaluate \\_SB.TLIV %d 0x%x" % (i, v) for i, v in enumerate(state))
            command += (r";evaluate \_SB.I2C5._STA;evaluate \_SB.I2C5.IRCK;evaluate \_SB.I2C6.IRCK"
                        r";evaluate \_SB.I2C5.IRRS;evaluate \_SB.TWRP 1")
            out = subprocess.check_output([acpiexec, "-b", command, str(paths["DSDT"]), stem + ".aml"],
                                          text=True, stderr=subprocess.STDOUT)
            values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == expected and not re.search(r"\bAE_[A-Z_]+\b", out), (name, expected, out)
            display_bus_cases.append({"case": name, "results": values})
    gpio_cases = []
    fixture = Path(__file__).resolve().parent / "Tests/GpioAcpiTest.asl"
    with tempfile.TemporaryDirectory(prefix="acpi-gpio-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem = str(Path(temp) / "GpioTest")
        subprocess.run([iasl, "-p", stem, str(fixture)], capture_output=True, text=True, check=True)
        for ready, pins, irqs, revision, expected in [
            (0,0,0,0,[0,0]), (1,188,126,1,[1,15]), (0,188,126,1,[0,0]),
            (2,188,126,1,[0,0]), (1,187,126,1,[0,0]), (1,188,125,1,[0,0]),
            (1,188,126,0,[0,0]), (1,188,126,2,[0,0])]:
            command = "evaluate \\_SB.GSET 0x%x 0x%x 0x%x 0x%x;evaluate \\_SB.GPO0.GRDY;evaluate \\_SB.GPO0._STA" % (ready,pins,irqs,revision)
            r = subprocess.run([acpiexec, "-b", command, str(paths["DSDT"]), stem+".aml"], capture_output=True, text=True, check=True)
            out = r.stdout+r.stderr
            values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == expected and "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, (ready,pins,irqs,revision,out)
            gpio_cases.append({"ready":ready,"pins":pins,"interrupt_pins":irqs,"revision":revision,"results":values})
    hall_irq = bytes.fromhex("8c2000010001001500000000e80317000019002300000000005c5f53422e47504f3000")
    # GPIO7 follows the optional cover and charger descriptors in _AEI.
    sd_cd_irq = bytes.fromhex("8c2000010001000500000000000017000019002300000007005c5f53422e47504f3000")
    hall_cases = []
    hall_node = "/soc/odm/hall_para"
    assert raw_property(hall_node, "hall_name") == b"MH248\0"
    assert cells(hall_node, "hall_far_gpvalue") == [0]
    assert cells(hall_node, "hall_int_port") == cells("/soc/pinctrl", "phandle")+[0,1]
    assert raw_property(hall_node, "wakeup-source") == b""
    with tempfile.TemporaryDirectory(prefix="acpi-hall-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        overlays=[]
        for name in ("Gpio", "Hall"):
            stem=str(Path(temp)/name)
            subprocess.run([iasl,"-p",stem,str(Path(__file__).resolve().parent/("Tests/"+name+"AcpiTest.asl"))],capture_output=True,text=True,check=True)
            overlays.append(stem+".aml")
        # Both input levels must work with no GPIO _REG callback. Check the
        # full register to catch accidental use of GPIO7 or another neighbour.
        valid=[1,0,0,1,1,188,126,1]
        wires=[valid]
        for index,value in [(0,0),(0,2),(1,1),(2,1),(3,0),(3,2),
                            (4,0),(4,2),(5,187),(6,125),(7,0),(7,2)]:
            wire=valid.copy();wire[index]=value;wires.append(wire)
        for wire in wires:
            ready=wire==valid
            setup=("evaluate \\_SB.GSET %d %d %d %d;evaluate \\_SB.LSET %d %d %d %d;"
                   % (*wire[4:],*wire[:4]))
            probes=[(0,0,0,0), (1,0,0,1), (0x80,0,0,0)]
            if ready:
                probes += [(0x81,2,0x10,1), (1,1,0,2), (1,0,1,2), (0xffffffff,0,0,2)]
            for raw,direction,mux,level in probes:
                command=setup+("evaluate \\_SB.HRAW 0x%x 0x%x 0x%x;"
                         "evaluate \\_SB.GPO0.HLRD;evaluate \\_SB.GPO0.HLEV;"
                         "evaluate \\_SB.LID0._STA;evaluate \\_SB.LID0._LID;evaluate \\_SB.GPO0._AEI;"
                         "evaluate \\_SB.GPO0._EVT 0;evaluate \\_SB.GPO0._EVT 1") % (raw,direction,mux)
                out=subprocess.check_output([acpiexec,"-b",command,str(paths["DSDT"]),*overlays],
                                            text=True,stderr=subprocess.STDOUT)
                values=[int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
                expected=[int(ready),level if ready else 2,15 if ready else 0,0 if ready and level==1 else 1]
                assert values==expected and not re.search(r"\bAE_[A-Z_]+\b",out),(wire,raw,direction,mux,out)
                notifications=re.findall(r"Received a Device Notify on \[LID0\].*Value 0x80",out)
                assert len(notifications)==int(ready and level!=2),(wire,raw,direction,mux,out)
                rows=re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
                inline=re.findall(r"\[Buffer\] Length [0-9A-F]+ =\s*(?:0000:\s*)?((?:[0-9A-F]{2} ?)+)",out)
                resource=bytes.fromhex("".join(rows or inline))
                expected_resource = (hall_irq if ready else b"")
                expected_resource += (sd_cd_irq if wire[4:] == valid[4:] else b"") + b"\x79\x00"
                assert resource == expected_resource, (wire,raw,direction,mux,resource.hex())
                hall_cases.append({"handoff":wire[:4],"gpio_handoff":wire[4:],
                    "raw_gpio":raw,"direction":direction,"mux":mux,"results":values,
                    "lid_notifications":len(notifications),"aei_bytes":resource.hex()})
        hall_polarity_cases=[]
        for uuid_ok,revision,function in [(1,0,0),(1,0,1),(1,1,0),(1,1,1),(1,0,2),(0,0,0),(0,0,1)]:
            out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.LDSM %d %d %d"%(uuid_ok,revision,function),str(paths["DSDT"]),*overlays],text=True,stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b",out),out
            if uuid_ok and function==1:
                # GPIO0 (hall) and GPIO7 (SD card detect, stock cd-gpios active high).
                assert "[Package] Contains 2 Elements" in out and re.findall(r"\[Integer\] = ([0-9A-F]+)",out)==["0000000000000000","0000000000000007"],out
                returned="high-asserted GPIO0 and GPIO7"
            else:
                expected="03" if uuid_ok and function==0 else "00"
                assert re.findall(r"\[Buffer\] Length 01 =\s*(?:0000:\s*)?([0-9A-F]{2})",out)==[expected],out
                returned=expected
            hall_polarity_cases.append({"uuid_match":uuid_ok,"revision":revision,"function":function,"result":returned})
        # Open -> closed -> open on the same boot, with no handler registration.
        command=(r"evaluate \_SB.GSET 1 188 126 1;evaluate \_SB.LSET 1 0 0 1;"
                 r"evaluate \_SB.HRAW 0 0 0;evaluate \_SB.LID0._LID;"
                 r"evaluate \_SB.HRAW 1 0 0;evaluate \_SB.GPO0._EVT 0;evaluate \_SB.LID0._LID;"
                 r"evaluate \_SB.HRAW 0 0 0;evaluate \_SB.GPO0._EVT 0;evaluate \_SB.LID0._LID;"
                 r"evaluate \_SB.LID0._DEP")
        out=subprocess.check_output([acpiexec,"-b",command,str(paths["DSDT"]),*overlays],text=True,stderr=subprocess.STDOUT)
        assert not re.search(r"\bAE_[A-Z_]+\b",out),out
        assert [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]==[1,0,1],out
        assert re.findall(r"Name (\w+) Device",out)==["GPO0"],out
        assert len(re.findall(r"Received a Device Notify on \[LID0\].*Value 0x80",out))==2,out
    charger = "/soc/i2c@1101a000/sc8989x@6A"
    assert cells(charger, "reg") == [0x6a]
    assert cells(charger, "sc,intr-gpio") == cells("/soc/pinctrl", "phandle") + [12,2]
    power_cases = []
    audio_cases = []
    connectivity_acpi = {}
    with tempfile.TemporaryDirectory(prefix="acpi-power-audio-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        overlays = []
        for name in ("Gpio", "I2c", "Hall", "Power", "Thermal"):
            stem = str(Path(temp)/name)
            subprocess.run([iasl,"-p",stem,str(Path(__file__).resolve().parent/("Tests/"+name+"AcpiTest.asl"))],capture_output=True,text=True,check=True)
            overlays.append(stem+".aml")
        aml = [str(paths["DSDT"]), *overlays]
        aml.extend(ssdts.values())

        def acpi(command):
            out = subprocess.check_output([acpiexec,"-b",command,*aml],text=True,stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b",out),out
            return out

        def integer_results(out):
            return [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]

        def resource_bytes(out):
            rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
            inline = re.findall(r"\[Buffer\] Length [0-9A-F]+ =\s*(?:0000:\s*)?((?:[0-9A-F]{2} ?)+)",out)
            return bytes.fromhex("".join(rows or inline))

        hvfs = "/cpuhvfs@00114400"
        cpu_usram, cpu_csram = (cells(hvfs, "reg")[i:i+4] for i in (0, 4))
        assert raw_property(hvfs, "reg-names").split(b"\x00")[:2] == [b"USRAM", b"CSRAM"]
        assert cpu_usram == [0, 0x00114400, 0, 0xc00]
        assert cpu_csram == [0, 0x0011bc00, 0, 0x1400]
        # The stock driver falls back to the two domain registers without
        # the per-CPU control-group property.
        for name in cpu_nodes:
            cpu_node = "/cpus/" + name
            properties = (dt_nodes[cpu_node]["properties"] if dt_reader else
                          subprocess.check_output(["fdtget", "-p", str(args.dtb), cpu_node],
                                                  text=True).splitlines())
            assert "control-group" not in properties, cpu_node
        cpu_freq_resources = [(1, performance_registers[i+1], performance_registers[i+3]) for i in (0, 4)]
        cpu_freq_resources.extend([(0, cpu_usram[1]+0xbfc, 4), (0, cpu_csram[1]+0x4cc, 4)])
        assert integer_results(acpi(r"evaluate \_SB.CPFM._STA")) == [15]
        assert re.findall(r'\[String\].*"(HANA[0-9A-F]+)"', acpi(r"evaluate \_SB.CPFM._HID")) == ["HANA6799"]
        cpu_freq_crs = resource_bytes(acpi(r"evaluate \_SB.CPFM._CRS"))
        assert cpu_freq_crs == b"".join(struct.pack("<BHBII", 0x86, 9, rw, base, length)
                                       for rw, base, length in cpu_freq_resources)+b"\x79\x00"
        for Uid in range(8):
            CpuPath = "\\_SB.CPU%d" % Uid
            assert integer_results(acpi("evaluate " + CpuPath + "._UID")) == [Uid]
            assert re.findall(r'Name (\w+) Device', acpi("evaluate " + CpuPath + "._DEP")) == ["CPFM"]

        # AttribByte defines a status and a single data byte; the second
        # buffer byte is reserved. _PSR's true result must be integer 1.
        commands = [r"evaluate \_SB.ACAD.SBRD (00 00 24)",r"evaluate \_SB.ACAD.SBRD (01 00 24)",
                    r"evaluate \_SB.ACAD.SBRD (00 00)",r"evaluate \_SB.ACAD.SBRD 1"]
        expected = [0x24,0x100,0x100,0x100]
        assert integer_results(acpi(";".join(commands))) == expected
        for vbus_good in (0, 0x80):
            commands, expected = [], []
            for source in range(8):
                for power_good in (0,4):
                    commands.append(r"evaluate \_SB.ACAD.ISON 0x%x 0x%x" %
                                    (source*32+power_good, vbus_good))
                    expected.append(int(bool(power_good or vbus_good) and source != 7))
            commands.append(r"evaluate \_SB.ACAD.ISON 0x100 0")
            commands.append(r"evaluate \_SB.ACAD.ISON 0 0x100")
            assert integer_results(acpi(";".join(commands))) == expected + [2,2]
        assert re.findall(r'Name (\w+) Device', acpi(r"evaluate \_SB.ACAD._DEP")) == ["I2C6"]
        bat = acpi(r"evaluate \_SB.BAT0._HID;evaluate \_SB.BAT0._STA;evaluate \_SB.BAT0._DEP")
        assert '"HANA67AE"' in bat and integer_results(bat) == [15], bat
        assert re.findall(r'Name (\w+) Device', bat) == ["I2C6", "GPO0"], bat

        adc = "/soc/auxadc@11001000"
        fuse = "/soc/efuse@11c10000"
        clock = "/syscon@10001000"
        adc_reg = cells(adc, "reg")
        gate_address = cells(clock, "reg")[1] + 0x94
        fuse_offset = cells(adc, "mediatek,cali-efuse-reg-offset")[0]
        fuse_address = cells(fuse, "reg")[1] + fuse_offset
        assert cells(adc, "nvmem") == cells(fuse, "phandle")
        assert cells(adc, "clocks") == [cells(clock, "phandle")[0], 23]
        assert [cells(adc, "mediatek,cali-"+field+"-bit")[0] for field in ("en", "ge", "oe")] == [20, 10, 0]
        assert cells("/thermal-ntc1", "io-channels") == [cells(adc, "phandle")[0], 0]
        assert cells("/thermal-ntc2", "io-channels") == [cells(adc, "phandle")[0], 1]
        assert cells("/thermal-ntc1", "temperature-lookup-table") == cells("/thermal-ntc2", "temperature-lookup-table")
        ntc = acpi(r"evaluate \_SB.NTC0._HID;evaluate \_SB.NTC0._PR0")
        assert '"HANA6794"' in ntc and "AXCK" in ntc, ntc
        lvts = "/soc/lvts@1100B000"
        lvts_reg = cells(lvts, "reg")
        lvts_fuses = [fuse + "/data1", fuse + "/data2"]
        assert cells(lvts, "clocks") == [cells(clock, "phandle")[0], 4]
        lvts_reset = clock + "/reset-controller"
        assert cells(lvts, "resets") == [cells(lvts_reset, "phandle")[0], 0]
        assert raw_property(lvts_reset, "compatible") == b"ti,syscon-reset\x00"
        assert cells(lvts_reset, "ti,reset-bits")[:7] == [0x120, 0, 0x124, 0, 0, 0, 0x1c]
        assert cells(lvts, "nvmem-cells") == [cells(node, "phandle")[0] for node in lvts_fuses]
        lvts_calibration = [cells(node, "reg") for node in lvts_fuses]
        assert [length for _, length in lvts_calibration] == [0x2c, 8]
        lvts_sites = ("soc_max", "cpu_little1", "cpu_little2", "cpu_little3",
                      "cpu_little4", "cpu_big1", "cpu_big2", "cpu_big3", "cpu_big4",
                      "gpu2", "gpu1", "soc1", "soc2", "md")
        for index, zone in enumerate(lvts_sites):
            assert cells("/thermal-zones/"+zone, "thermal-sensors") == [cells(lvts, "phandle")[0], index]
        soc_trip = "/thermal-zones/soc_max/trips/soc_max_crit@0"
        assert raw_property(soc_trip, "type") == b"critical\x00"
        trip_millicelsius, = cells(soc_trip, "temperature")
        critical = (trip_millicelsius + 273150 + 50) // 100
        dependency = acpi(r"evaluate \_TZ.SOC0._DEP")
        assert re.findall(r"Name (\w+) Device", dependency) == ["NTC0"], dependency
        assert integer_results(acpi(r"evaluate \_TZ.SOC0._CRT")) == [critical]
        thermal_uuid = "(CD 99 D3 14 27 7A 18 4B 8F B4 7C B7 B9 F4 E5 00)"
        thermal_dsm = r"evaluate \_TZ.SOC0._DSM "
        assert resource_bytes(acpi(thermal_dsm + thermal_uuid + " 0 0 [0]")) == b"\x05"
        sensor = acpi(thermal_dsm + thermal_uuid + " 0 2 [0]")
        assert re.findall(r'\[String\].*("[^"]+")', sensor) == [json.dumps(r"\_SB.NTC0")], sensor
        for query in (thermal_uuid+" 1 2 [0]", thermal_uuid+" 0 1 [0]",
                      thermal_uuid+" 0 3 [0]", "(00) 0 2 [0]", "0 0 2 [0]"):
            assert resource_bytes(acpi(thermal_dsm+query)) == b"\x00", query

        def deci_kelvin(millicelsius):
            return (millicelsius + 273150 + 50) // 100
        # NTC0 completes a high-bound wait on a strictly higher reading.
        # Reserve a two-decikelvin margin to reach the floor at the stock 85 C target.
        gpu_trip = "/thermal-zones/gpu1/trips/trip-point@0"
        assert raw_property(gpu_trip, "type") == b"passive\x00"
        gpu_passive, = cells(gpu_trip, "temperature")
        soc_passive, = integer_results(acpi(r"evaluate \_TZ.SOC0._PSV"))
        assert soc_passive + 2 == deci_kelvin(gpu_passive) < critical, (soc_passive, gpu_passive)

        # The second thermistor shares NTC0 and has a distinct ACPI instance.
        assert cells("/thermal-zones/ltepa_ntc", "thermal-sensors") == cells("/thermal-ntc2", "phandle")
        pa_channel = cells("/thermal-ntc2", "io-channels")[1]
        pa = acpi(r"evaluate \_SB.TPA1._HID;evaluate \_SB.TPA1._UID;evaluate \_SB.TPA1.CHAN;evaluate \_SB.TSKN._UID")
        assert '"HANA679C"' in pa and integer_results(pa) == [1, pa_channel, 0], pa
        assert re.findall(r"Name (\w+) Device", acpi(r"evaluate \_SB.TPA1._DEP")) == ["NTC0"]
        assert re.findall(r"Name (\w+) Device", acpi(r"evaluate \_TZ.LTPA._DEP")) == ["TPA1"]
        pa_dsm = r"evaluate \_TZ.LTPA._DSM " + thermal_uuid
        assert resource_bytes(acpi(pa_dsm + " 0 0 [0]")) == b"\x05"
        assert json.dumps(r"\_SB.TPA1") in acpi(pa_dsm + " 0 2 [0]")
        assert resource_bytes(acpi(pa_dsm + " 1 2 [0]")) == b"\x00"

        # Skin zone: the stock ap_ntc zone reads /thermal-ntc1, the AUXADC
        # channel that TSKN names in CHAN and NTC0 owns. TSKN has no
        # resources of its own and starts after NTC0.
        assert cells("/thermal-zones/ap_ntc", "thermal-sensors") == cells("/thermal-ntc1", "phandle")
        skin_channel = cells("/thermal-ntc1", "io-channels")[1]
        skin_sensor = acpi(r"evaluate \_SB.TSKN._HID;evaluate \_SB.TSKN.CHAN")
        assert '"HANA679C"' in skin_sensor and integer_results(skin_sensor) == [skin_channel], skin_sensor
        assert re.findall(r"Name (\w+) Device", acpi(r"evaluate \_SB.TSKN._DEP")) == ["NTC0"]
        absent = subprocess.run([acpiexec, "-b", r"evaluate \_SB.TSKN._CRS", *aml],
                                capture_output=True, text=True)
        assert "AE_NOT_FOUND" in absent.stdout + absent.stderr, absent.stdout
        # Vendor thermal_policy_{00,02,08}.conf: target_tpcb on ap_ntc.
        # Keep both emergency trips and the independent junction limit.
        skin_trips = [deci_kelvin(value) for value in (61000, 68000, 85000)]
        skin = acpi(r"evaluate \_TZ.SKN0._PSV;evaluate \_TZ.SKN0._HOT;evaluate \_TZ.SKN0._CRT")
        assert integer_results(skin) == skin_trips, skin
        assert skin_trips[0] < skin_trips[1] < skin_trips[2] == soc_passive + 2 < critical
        for zone, control in (("SOC0", [2, 500, 10]), ("SKN0", [10, 0, 10])):
            limits = acpi(";".join(rf"evaluate \_TZ.{zone}.{name}" for name in ("_TC1", "_TC2", "_TSP")))
            assert integer_results(limits) == control, (zone, limits)
        assert re.findall(r"Name (\w+) Device", acpi(r"evaluate \_TZ.SKN0._DEP")) == ["TSKN"]
        skin_dsm = r"evaluate \_TZ.SKN0._DSM "
        assert resource_bytes(acpi(skin_dsm + thermal_uuid + " 0 0 [0]")) == b"\x05"
        sensor = acpi(skin_dsm + thermal_uuid + " 0 2 [0]")
        assert re.findall(r'\[String\].*("[^"]+")', sensor) == [json.dumps(r"\_SB.TSKN")], sensor
        for query in (thermal_uuid+" 1 2 [0]", thermal_uuid+" 0 1 [0]",
                      thermal_uuid+" 0 3 [0]", "(00) 0 2 [0]", "0 0 2 [0]"):
            assert resource_bytes(acpi(skin_dsm+query)) == b"\x00", query
        lvts_bindings = {}
        for index, site in enumerate(lvts_sites[1:], 1):
            name = f"LV{index:02d}"
            path = rf"\_SB.{name}"
            zone_path = rf"\_TZ.TZ{index:02d}"
            site_info = acpi(f"evaluate {path}._HID;evaluate {path}._UID;evaluate {path}.CHAN;"
                             f"evaluate {path}._DEP;evaluate {zone_path}._DEP")
            assert '"HANA679C"' in site_info and integer_results(site_info) == [index + 1, 0x100 + index], site_info
            assert re.findall(r"Name (\w+) Device", site_info) == ["NTC0", name], site_info
            dsm = f"evaluate {zone_path}._DSM {thermal_uuid}"
            assert resource_bytes(acpi(dsm + " 0 0 [0]")) == b"\x05"
            assert json.dumps(path) in acpi(dsm + " 0 2 [0]")
            assert resource_bytes(acpi(dsm + " 1 2 [0]")) == b"\x00"
            curve = acpi(";".join(f"evaluate {zone_path}.{name}" for name in
                                  ("_PSV", "_TC1", "_TC2", "_TSP", "_PSL")))
            assert integer_results(curve) == [deci_kelvin(69000), 4, 0, 10], (zone_path, curve)
            assert re.findall(r"Name (\w+) Device", curve) == [f"CPU{uid}" for uid in range(8)], curve
            lvts_bindings[site] = dict(sensor=path, zone=zone_path, stock_id=index,
                                       passive_deci_kelvin=deci_kelvin(69000))
        pmic_bindings = {}
        pmic_temp = "/mt6366_temp"
        pmic_bus = "/soc/pwrap@10026000/mt6366/"
        pmic_adc = pmic_bus + "mt635x-auxadc"
        pmic_cell = pmic_bus + "mt6358-efuse/mt6366-e-data"
        assert cells(pmic_temp, "nvmem-cells") == cells(pmic_cell, "phandle")
        assert cells(pmic_cell, "reg") == [0x40, 12]
        pmic_channels = cells(pmic_temp, "io-channels")
        assert len(pmic_channels) == 8
        for index, adc_name in enumerate(("chip-temp", "vcore-temp", "vproc-temp", "vgpu-temp")):
            site = "pmic6366_" + ("pmu", "bk1", "bk2", "bk3")[index]
            assert cells("/thermal-zones/"+site, "thermal-sensors") == cells(pmic_temp, "phandle") + [index]
            assert cells(pmic_adc+"/"+adc_name, "channel") == [5 + index]
            assert pmic_channels[2*index:2*index+2] == cells(pmic_adc, "phandle") + [5 + index]
            name = f"PT0{index}"
            path = rf"\_SB.{name}"
            zone_path = rf"\_TZ.TP0{index}"
            site_info = acpi(f"evaluate {path}._HID;evaluate {path}._UID;evaluate {path}.CHAN;"
                             f"evaluate {zone_path}._DEP")
            assert '"HANA679C"' in site_info and integer_results(site_info) == [15 + index, 0x200 + index], site_info
            assert re.findall(r"Name (\w+) Device", site_info) == [name], site_info
            dsm = f"evaluate {zone_path}._DSM {thermal_uuid}"
            assert resource_bytes(acpi(dsm + " 0 0 [0]")) == b"\x05"
            assert json.dumps(path) in acpi(dsm + " 0 2 [0]")
            assert resource_bytes(acpi(dsm + " 1 2 [0]")) == b"\x00"
            pmic_bindings[site] = dict(sensor=path, zone=zone_path, input=adc_name, channel=5 + index)
        # Both zones throttle the same eight cores through the PEP.
        throttled = [re.findall(r"Name (\w+) Device", acpi(r"evaluate \_TZ.%s._PSL" % zone))
                     for zone in ("SOC0", "SKN0")]
        assert throttled[0] == throttled[1] == ["CPU%d" % uid for uid in range(8)], throttled
        # The two INFRACFG_AO gate status words are read through NTC0.CKST,
        # not claimed: SPM0 owns that page and Windows rejects overlaps.
        # The efuse ranges are the device tree's offsets taken as addresses,
        # which older drivers need. The trim itself comes from NTC0.DVIN: LK's
        # word offset / 4, as the stock devinfo provider reads it.
        ntc_resources = [(1, adc_reg[1], adc_reg[3]), (0, fuse_address, 4),
                         (1, lvts_reg[1], lvts_reg[3])]
        efuse_base = cells(fuse, "reg")[1]
        ntc_resources.extend((0, efuse_base + offset, length) for offset, length in lvts_calibration)
        descriptor = b"".join(struct.pack("<BHBII", 0x86, 9, rw, base, length)
                              for rw, base, length in ntc_resources) + b"\x79\x00"
        assert resource_bytes(acpi(r"evaluate \_SB.NTC0._CRS")) == descriptor
        commands = [r"evaluate \_SB.NSET 0x800", r"evaluate \_SB.AXCK._STA",
                    r"evaluate \_SB.NSET 0xc00", r"evaluate \_SB.AXCK._STA",
                    r"evaluate \_SB.AXCK._ON", r"evaluate \_SB.NGET",
                    r"evaluate \_SB.AXCK._OFF", r"evaluate \_SB.NGET"]
        ntc_gate_checks = integer_results(acpi(";".join(commands)))
        assert ntc_gate_checks == [1, 0, 0, 0x400, 0x400, 0x400], ntc_gate_checks
        for status, written in ((0, 0), (0x200, 0), (0x600, 0x400), (0xffffffff, 0)):
            steps = (rf"evaluate \_SB.VTST {status:#x};evaluate \_SB.NTC0.LVON;"
                     r"evaluate \_SB.VTRD")
            # The emulator keeps set/clear aliases and live status independent.
            assert integer_results(acpi(steps)) == [status, written], steps
        assert gate_address == cells(clock, "reg")[1] + 0x94
        for auxadc, lvts_gate in ((0x400, 0), (0, 0x400), (0x12345678, 0x9abcdef0)):
            steps = (rf"evaluate \_SB.NSET {auxadc:#x};evaluate \_SB.VTST {lvts_gate:#x};"
                     r"evaluate \_SB.NTC0.CKST")
            assert resource_bytes(acpi(steps)) == struct.pack("<II", auxadc, lvts_gate), steps

        reset_tail = r"evaluate \_SB.NTC0.LVRS;evaluate \_SB.VRST"
        for gate, expected in ((0, [1, 1, 1]), (0x400, [0, 0, 0]), (0xffffffff, [0, 0, 0])):
            steps = rf"evaluate \_SB.VTST {gate:#x};" + reset_tail
            assert integer_results(acpi(steps)) == expected, steps
        lvts_reset_guard_cases = 0
        for bank in range(4):
            for monitor, irq_mask, trip in ((0x201, 0, 0), (0, 0x80000000, 0), (0, 0, 0x2a32)):
                steps = rf"evaluate \_SB.VRIN {bank} {monitor:#x} {irq_mask:#x} {trip:#x};" + reset_tail
                assert integer_results(acpi(steps)) == [0, 0, 0], steps
                lvts_reset_guard_cases += 1

        # Charger INT (GPIO12): edge, active low, exclusive and wake capable.
        charger_irq = bytes.fromhex("8c200001000100130000000000001700001900230000000c005c5f53422e47504f3000")
        for charger_ready,bus,gpio,hall,handler in [
            (0,1,1,1,1),(1,0,1,1,1),(1,1,0,1,1),
            (1,1,1,0,0),(1,1,1,0,1),(1,1,1,1,1),(2,1,1,0,1)]:
            irq_ready = charger_ready == 1 and bus and gpio
            command = (r"evaluate \_SB.ACAD._REG 9 0;"
                       r"evaluate \_SB.ASET %d;evaluate \_SB.TSET %d 0 136000000 1;"
                       r"evaluate \_SB.GSET %d 188 126 1;evaluate \_SB.LSET %d 0 0 1;"
                       r"evaluate \_SB.ACAD._REG 9 %d;evaluate \_SB.ACAD._STA;"
                       r"evaluate \_SB.GPO0._AEI;evaluate \_SB.GPO0._EVT 12;"
                       r"evaluate \_SB.GPO0._EVT 13;evaluate \_SB.ACAD._REG 9 0;"
                       r"evaluate \_SB.GPO0._EVT 12;evaluate \_SB.ACAD._PSR;"
                       r"evaluate \_SB.BAT0.ACST") % (
                           charger_ready,2*bus,gpio,hall,handler)
            out = acpi(command)
            assert integer_results(out)==[15 if bus else 0,0,2],out
            event_ready = charger_ready == 1 and gpio
            assert out.count("Received a Device Notify on [ACAD]")==int(bus and handler)+int(event_ready and handler),out
            resource = resource_bytes(out)
            expected_resource = (hall_irq if hall and gpio else b"") + (charger_irq if irq_ready else b"")
            expected_resource += (sd_cd_irq if gpio else b"") + b"\x79\x00"
            assert resource == expected_resource, out
            power_cases.append({"handoff_ready":charger_ready,"i2c6":bus,"gpio":gpio,"hall":hall,
                                "handler":handler,"acpi_ready":bool(bus),"irq_ready":bool(irq_ready),
                                "gpio_event_resource":resource.hex()})

        # Compare the installed enumeration resources with the stock DT in
        # order. WLAN/BTIF become present only after the CONN readiness latch.
        for table, name, hid, node, compatible in (
            ("T70BTIF", "BTI0", "HANA6795", "/soc/btif@1100c000", b"mediatek,btif"),
            ("T70WCON", "WCN0", "HANA6796", "/soc/wifi@18000000", b"mediatek,wifi"),
            ("T70CELL", "DPM0", "HANA6797", "/soc/dpmaif@10014000", b"mediatek,dpmaif"),
            ("T70CELL", "CCF0", "HANA6798", "/soc/ccifdriver@10209000", b"mediatek,ccci_ccif"),
        ):
            if table not in ssdts:
                continue
            assert raw_property(node, "compatible") == compatible + b"\x00"
            registers = cells(node, "reg")
            interrupts = cells(node, "interrupts")
            assert registers and len(registers) % 4 == 0 and interrupts and len(interrupts) % 4 == 0
            assert not any(registers[0::4] + registers[2::4])
            windows = list(zip(registers[1::4], registers[3::4]))
            extra_vectors = []
            if name == "WCN0":
                # BTCVSD control/SRAM windows live inside the shared WCN aperture.
                # Enumerate the distinct SCO GSI without claiming overlapping MMIO.
                sco = "/mtk-btcvsd-snd@18050000"
                assert raw_property(sco, "compatible") == b"mediatek,mtk-btcvsd-snd\x00"
                sco_regs = cells(sco, "reg")
                assert sco_regs == [0, 0x18050000, 0, 0x1000,
                                    0, 0x18080000, 0, 0x10000]
                sco_windows = list(zip(sco_regs[1::4], sco_regs[3::4]))
                assert all(any(base <= start and start + size <= base + length
                               for base, length in windows)
                           for start, size in sco_windows)
                assert len(cells(sco, "interrupts")) == 4 and irq(sco) == 439
                extra_vectors.append(irq(sco))
                # Stock consys uses only the keyed CONN reset field at RGU+0x18.
                rgu = cells("/soc/consys@18002000", "reg")[4:8]
                assert rgu == cells("/soc/watchdog@10007000", "reg")
                assert len(rgu) == 4 and rgu[0] == rgu[2] == 0 and rgu[3] >= 0x1c
                windows.append((rgu[1] + 0x18, 4))
            vectors = extra_vectors + [irq(node, i) for i in range(len(interrupts) // 4)]
            if name == "WCN0":
                consys = "/soc/consys@18002000"
                assert irq(consys, 0) == 442
                vectors.append(irq(consys, 0))
            prefix = r"evaluate \_SB." + name
            out = acpi(";".join(prefix + "." + field for field in ("_HID", "_UID", "_STA", "_CRS")))
            assert re.findall(r'\[String\].* = "([^"]+)"', out) == [hid], out
            initial_sta = 0 if name == "BTI0" and "T70WCON" in ssdts else 15
            assert integer_results(out) == [0, initial_sta], out
            memory = b"".join(b"\x86\x09\x00\x01" + struct.pack("<II", *window)
                              for window in windows)
            handoff = b""
            if name == "DPM0":
                # The fixed CCCI handoff follows the DT MMIO windows and IRQ in _CRS.
                handoff = b"\x86\x09\x00\x00" + struct.pack("<II", 0x43F7F180, 0x40)
            elif name == "WCN0":
                # The fixed CONN EMI handoff (LK consys EMI) follows WCN0's IRQs.
                handoff = b"\x86\x09\x00\x00" + struct.pack("<II", 0x43F7F1C0, 0x40)
                # CONN power comes from SPM0, so connectivity starts without the GPU stack.
                dependencies = acpi(prefix + "._DEP")
                assert re.findall(r"Name (\w+) Device", dependencies) == ["SPM0", "GPO0"], dependencies
            irq_descriptors = b"".join(b"\x89\x06\x00\x01\x01" + struct.pack("<I", vector)
                                       for vector in vectors)
            assert resource_bytes(out) == memory + irq_descriptors + handoff + b"\x79\x00", out
            connectivity_acpi[name] = {"hid": hid, "sta": initial_sta, "registers": windows, "gsiv": vectors}

        if "T70MDM" in ssdts:
            assert "T70CELL" not in ssdts
            apm = "/soc/ccifdriver@10209000"
            dma = "/soc/dpmaif@10014000"
            modem = "/soc/mddriver"
            windows = []
            for supplier in (apm, dma, modem):
                registers = cells(supplier, "reg")
                assert len(registers) % 4 == 0 and not any(registers[0::4] + registers[2::4])
                windows += list(zip(registers[1::4], registers[3::4]))
            assert len(windows) == 7
            watchdog_kind, watchdog_spi, watchdog_flags, reserved = cells(modem, "interrupts")[:4]
            assert (watchdog_kind, watchdog_flags, reserved) == (0, 1, 0)
            vectors = [irq(apm, 0), irq(apm, 1), irq(dma), watchdog_spi + 32]
            assert vectors == [258, 259, 273, 142]
            assert cells(apm, "interrupts")[2::4] == [4, 4]
            assert cells(dma, "interrupts")[2::4] == [4]
            assert cells(modem, "interrupts")[2] == 1
            prefix = r"evaluate \_SB.MDM0."
            out = acpi(";".join(prefix + field
                                for field in ("_HID", "_UID", "_STA", "_CCA", "_DEP", "_CRS")))
            assert re.findall(r'\[String\].* = "([^"]+)"', out) == ["HANA67B8"], out
            assert integer_results(out) == [0, 15, 0], out
            assert re.findall(r"Name (\w+) Device", out) == ["SPM0"], out
            handoff = [(0x43F7F180, 0x40), (0x43F7F300, 0x40)]
            memory = b"".join(struct.pack("<BHBII", 0x86, 9, int(i < 6), address, size)
                              for i, (address, size) in enumerate(windows + handoff))
            irq_desc = b"".join(b"\x89\x06\x00\x01\x01" + struct.pack("<I", vector)
                                for vector in vectors[:-1])
            irq_desc += b"\x89\x06\x00\x03\x01" + struct.pack("<I", vectors[-1])
            assert resource_bytes(out) == memory + irq_desc + b"\x79\x00", out
            pa_trip = "/thermal-zones/ltepa_ntc/trips/ltepa-ntc-cri"
            assert raw_property(pa_trip, "type") == b"passive\0"
            assert raw_property("/md-cooler", "compatible") == b"mediatek,mt6295-md-cooler\0"
            assert cells("/md-cooler/pa1/mutt-pa1", "#cooling-cells") == [2]
            assert children("/md-cooler") == ["pa1"]
            limit = deci_kelvin(cells(pa_trip, "temperature")[0])
            pa = acpi(r"evaluate \_TZ.LTPA._PSV;evaluate \_TZ.LTPA._TC1;evaluate \_TZ.LTPA._TC2;"
                      r"evaluate \_TZ.LTPA._TSP;evaluate \_TZ.LTPA._TZD")
            assert integer_results(pa) == [limit, 2, 3, 50], pa
            assert re.findall(r"Name (\w+) Device", pa) == ["MDM0"], pa
            connectivity_acpi["MDM0"] = {"cooling_zone": "LTPA", "passive_dK": limit, "hid": "HANA67B8", "sta": 15, "cca": 0,
                                         "dependencies": ["SPM0"], "registers": windows,
                                         "handoff": handoff, "gsiv": vectors}

        # Radio functions lease the CONN aperture, interrupts and EMI from
        # WCN0: they claim no shared resource and wait for WCN0 to start.
        if "T70BTIF" in ssdts:
            out = acpi(r"evaluate \_SB.BTI0._DEP")
            assert re.findall(r"Name (\w+) Device", out) == ["WCN0"], out
            connectivity_acpi["BTI0"]["dependencies"] = ["WCN0"]
            assert cells("/thermal-zones/consys", "thermal-sensors") == cells("/soc/consys@18002000", "phandle")
            info = acpi(r"evaluate \_SB.CNTS._HID;evaluate \_SB.CNTS._UID;evaluate \_SB.CNTS.CHAN;"
                        r"evaluate \_SB.CNTS._DEP;evaluate \_TZ.TCNS._DEP")
            assert '"HANA679C"' in info and integer_results(info) == [19, 0x300], info
            assert re.findall(r"Name (\w+) Device", info) == ["BTI0", "CNTS"], info
            dsm = r"evaluate \_TZ.TCNS._DSM " + thermal_uuid
            assert resource_bytes(acpi(dsm + " 0 0 [0]")) == b"\x05"
            assert json.dumps(r"\_SB.CNTS") in acpi(dsm + " 0 2 [0]")
            assert resource_bytes(acpi(dsm + " 1 2 [0]")) == b"\x00"
            connectivity_acpi["BTI0"]["thermal"] = dict(sensor="CNTS", zone="TCNS", channel=0x300)
        if "T70WLAN" in ssdts:
            assert "T70WCON" in ssdts
            out = acpi(";".join(r"evaluate \_SB.WLN0." + field
                                for field in ("_HID", "_UID", "_STA", "_CCA", "_DEP")))
            assert re.findall(r'\[String\].* = "([^"]+)"', out) == ["HANA67B0"], out
            assert integer_results(out) == [0, 0, 0], out
            assert re.findall(r"Name (\w+) Device", out) == ["WCN0"], out
            for forbidden in (b"_CRS", b"_PRS", b"_SRS", b"_PS0", b"_PS3"):
                assert forbidden not in tables["T70WLAN"], forbidden
            connectivity_acpi["WLN0"] = {"hid": "HANA67B0", "sta": 0, "ready_sta": 15, "cca": 0,
                                         "dependencies": ["WCN0"], "resources": []}

        if {"T70WCON", "T70WLAN", "T70BTIF"}.issubset(ssdts):
            assert "T70WRDY" in ssdts
            latch = r"evaluate \_SB.WCN0.WLRD "
            sta = r"evaluate \_SB.WLN0._STA;evaluate \_SB.BTI0._STA"
            invalid = (1 << 64) - 1
            for first, second, after_first in ((1, 2, [15, 0]), (2, 1, [0, 15])):
                commands = [sta, latch + "4", sta, latch + str(first), sta,
                            latch + str(first), sta, latch + str(second), sta,
                            latch + "0", sta, latch + "3", sta]
                ready = acpi(";".join(commands))
                assert integer_results(ready) == (
                    [0, 0, invalid, 0, 0, first] + after_first + [first] +
                    after_first + [3, 15, 15, 3, 15, 15, 3, 15, 15]), ready
                for radio in ("WLN0", "BTI0"):
                    assert len(re.findall(rf"Received a (?:System|Device) Notify on \[{radio}\].*Value 0x01", ready)) == 1, ready
            # WLCL withdraws a radio: absent once even if WLRD ran before _STA.
            clear = r"evaluate \_SB.WCN0.WLCL "
            left = acpi(";".join([latch + "3", sta, clear + "4", clear + "1", sta, clear + "1",
                                  latch + "1", sta, clear + "3", latch + "3", sta, sta]))
            assert integer_results(left) == [3, 15, 15, invalid, 2, 0, 15, 2,
                                             3, 15, 15, 0, 3, 0, 0, 15, 15], left
            for radio, checks in (("WLN0", 6), ("BTI0", 4)):
                assert len(re.findall(rf"Received a (?:System|Device) Notify on \[{radio}\].*Value 0x01", left)) == checks, left
            connectivity_acpi["WLRD"] = {"cold": 0, "wlan_mask": 1, "btif_mask": 2,
                                           "withdraw": "WLCL", "ready_sta": 15}

        if "T70AUDIO" in paths:
            assert tables["T70AUDIO"].count(b"HANA67AD\0") == 1
            assert b"HANA6793\0" not in tables["T70AUDIO"]
            afe = "/soc/mt6789-afe-pcm@11210000"
            assert cells(afe,"reg")==[0,0x11210000,0,0x2000] and irq(afe)==266
            i2c1 = "/soc/i2c@11e01000"
            assert cells(i2c1,"clock-frequency")==[400000]
            for channel in range(2):
                amp = i2c1+"/aw882xx@%x"%(0x34+channel)
                assert cells(amp,"reg")==[0x34+channel] and cells(amp,"sound-channel")==[channel]
            afe_desc = bytes.fromhex("86090001000021110020000089060001010a010000")
            amp_prefix = bytes.fromhex("8e1900020001020000010600801a0600")
            amp_desc = b"".join(amp_prefix+struct.pack("<H",address)+b"\\_SB.I2T1\0" for address in (0x34,0x35))
            for mask,rate,revision in [(0,136000000,1),(4,0,1),(4,136000000,0),(4,136000000,1)]:
                ready = mask==4 and rate!=0 and revision==1
                out = acpi((r"evaluate \_SB.TSET %d 0 0 %d;evaluate \_SB.TLIV 19 %d;"
                            r"evaluate \_SB.AFE0._CRS;evaluate \_SB.AFE0._DEP")%(mask,revision,rate))
                assert re.findall(r"Name (\w+) Device",out)==(["I2T1"] if ready else []),out
                assert resource_bytes(out)==afe_desc+(amp_desc if ready else b"")+b"\x79\x00",out
                audio_cases.append({"i2c1_ready_mask":mask,"i2c1_source_hz":rate,
                                    "revision":revision,"amplifier_resources":ready})

    touch_cases = []
    touch_resume_cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-touch-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        overlays = []
        for name in ("I2c", "Gpio", "Himax"):
            stem = str(Path(temp) / name)
            subprocess.run([iasl, "-p", stem, str(Path(__file__).resolve().parent / ("Tests/"+name+"AcpiTest.asl"))], capture_output=True, text=True, check=True)
            overlays.append(stem+".aml")
        for ready, address, pin, revision, bus, gpio, expected in [
            (0,0,0,0,0,0,[0,0]), (1,0x48,9,1,1,1,[1,15]),
            (0,0x48,9,1,1,1,[0,0]), (2,0x48,9,1,1,1,[0,0]),
            (1,0x49,9,1,1,1,[0,0]), (1,0x48,10,1,1,1,[0,0]),
            (1,0x48,9,0,1,1,[0,0]), (1,0x48,9,2,1,1,[0,0]),
            (1,0x48,9,1,0,1,[0,0]), (1,0x48,9,1,2,1,[0,0]),
            (1,0x48,9,1,1,0,[0,0])]:
            command = ("evaluate \\_SB.TSET %d 136000000 136000000 1;"
                       "evaluate \\_SB.GSET %d 188 126 1;"
                       "evaluate \\_SB.HSET %d %d %d %d;"
                       "evaluate \\_SB.HXT0.HMXR;evaluate \\_SB.HXT0._STA") % (bus,gpio,ready,address,pin,revision)
            r = subprocess.run([acpiexec, "-b", command, str(paths["DSDT"]), *overlays], capture_output=True, text=True, check=True)
            out = r.stdout+r.stderr
            values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == expected and "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, (command,expected,out)
            touch_cases.append({"handoff":[ready,address,pin,revision],"parents":[bus,gpio],"results":values})
        for fault, token, ready in [(n, 1, 1) for n in range(9)] + [
                (0,0,1), (0,0xFFFFFF,1), (0,0x1000000,1), (0,1,0)]:
            expected = (token << 8) | 1 if not fault and 0 < token <= 0xFFFFFF and ready else 0
            command = (r"evaluate \_SB.TSET 1 136000000 136000000 1;"
                       r"evaluate \_SB.GSET 1 188 126 1;"
                       r"evaluate \_SB.HSET %d 0x48 9 1;"
                       r"evaluate \_SB.HRTS %d;"
                       r"evaluate \_SB.HXT0.HMRD 0x%x") % (ready, fault, token)
            r = subprocess.run([acpiexec, "-b", command, str(paths["DSDT"]), *overlays],
                               capture_output=True, text=True, check=True)
            out = r.stdout+r.stderr
            values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == [expected] and "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, (command,expected,out)
            touch_resume_cases.append({"pad_fault":fault,"token":token,"handoff_ready":ready,"result":values[0]})
        # Decode the actual AML resource buffer, not just the ASL source text.
        r = subprocess.run([acpiexec, "-b", "evaluate \\_SB.HXT0._CRS;evaluate \\_SB.HXT0._DEP", str(paths["DSDT"])], capture_output=True, text=True, check=True)
        out = r.stdout+r.stderr
        assert "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, out
        rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
        resource = bytes.fromhex("".join(rows))
        touch_node = "/soc/i2c@11e00000/himax_ts@48"
        assert cells(touch_node,"reg") == [0x48]
        assert cells(touch_node,"interrupts") == [9,2,9,0]
        assert cells(touch_node,"himax,irq-gpio")[1:] == [9,0]
        assert cells(touch_node,"himax,rst-gpio")[1:] == [152,0]
        serial_length = struct.unpack_from("<H",resource,1)[0]+3
        serial = resource[:serial_length]
        assert serial[0] == 0x8e and serial[3:12] == bytes([2,0,1,2,0,0,1,6,0]), serial.hex()
        assert struct.unpack_from("<IH",serial,12) == (400000,0x48)
        assert serial[18:] == b"\\_SB.I2T0\0"
        gpio_desc = resource[serial_length:]
        assert gpio_desc[0] == 0x8c and gpio_desc[3:9] == bytes([1,0,1,0,3,0]), gpio_desc.hex()
        pin_offset = struct.unpack_from("<H",gpio_desc,14)[0]
        source_offset = struct.unpack_from("<H",gpio_desc,17)[0]
        assert struct.unpack_from("<H",gpio_desc,pin_offset)[0] == 9
        assert gpio_desc[source_offset:source_offset+10] == b"\\_SB.GPO0\0"
        assert "[Package] Contains 2 Elements" in out, out
        assert re.findall(r"Name (\w+) Device",out) == ["I2T0","GPO0"], out
        assert b"HANA8313\0" in tables["DSDT"]
        inf = Path(__file__).resolve().parents[3] / "Windows/HimaxTouch/HimaxTouch.inf"
        assert r"ACPI\HANA8313" in inf.read_text()
    # MSDC1 is not SDHCI. Enumerate the actual board resources for the future
    # custom host driver; no PNP0D40/inbox-driver or OS data-path qualification.
    sd_node = "/soc/mmc@11240000"
    sd_regs = cells(sd_node, "reg")
    sd_cd = cells(sd_node, "cd-gpios")
    assert sd_regs == [0,0x11240000,0,0x1000,0,0x11ef0000,0,0x1000]
    assert sd_cd == cells("/soc/pinctrl", "phandle")+[7,0]
    assert cells(sd_node, "cd-debounce-delay-ms") == [0]
    assert cells(sd_node, "host-index") == [1]
    sd_cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-sd-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem = str(Path(temp)/"GpioTest")
        subprocess.run([iasl,"-p",stem,str(Path(__file__).resolve().parent/"Tests/GpioAcpiTest.asl")],capture_output=True,text=True,check=True)
        for ready,pins,irqs,revision,expected in [
                (1,188,126,1,15),(0,188,126,1,0),(2,188,126,1,0),
                (1,187,126,1,0),(1,188,125,1,0),(1,188,126,0,0),(1,188,126,2,0)]:
            command = "evaluate \\_SB.GSET %d %d %d %d;evaluate \\_SB.SDC1._STA" % (ready,pins,irqs,revision)
            out = subprocess.check_output([acpiexec,"-b",command,str(paths["DSDT"]),stem+".aml"],text=True,stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b",out),out
            values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
            assert values == [expected],out
            sd_cases.append({"gpio_handoff":[ready,pins,irqs,revision],"sta":values[0]})
    out = subprocess.check_output([acpiexec,"-b","evaluate \\_SB.SDC1._CRS",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out),out
    rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
    sd_resource = bytes.fromhex("".join(rows))
    sd_prefix = b"\x86\x09\x00\x01" + struct.pack("<II", sd_regs[1], sd_regs[3])
    sd_prefix += b"\x89\x06\x00\x01\x01" + struct.pack("<I", irq(sd_node))
    sd_top = b"\x86\x09\x00\x01" + struct.pack("<II", sd_regs[5], sd_regs[7])
    # Omit GpioInt and _DEP on GPO0 so SD boot does not pull MtkGpio / inbox
    # GPIOClx0101 before \SystemRoot is mounted; SDCD samples GPIO7 via MMIO.
    assert sd_resource == sd_prefix + sd_top + b"\x79\x00", sd_resource.hex()
    dep_out = subprocess.check_output([acpiexec,"-b","evaluate \\_SB.SDC1._DEP",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert "AE_NOT_FOUND" in dep_out, dep_out
    out = subprocess.check_output([acpiexec,"-b","evaluate \\_SB.SDC1._DSD;evaluate \\_SB.SDC1._HID;evaluate \\_SB.SDC1._UID;evaluate \\_SB.SDC1._CCA",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out),out
    assert all('"'+name+'"' in out for name in ("bus-width","max-frequency","HANA6792")),out
    assert '"cd-gpios"' not in out, out
    sd_values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
    assert sd_values == [*cells(sd_node,"bus-width"),*cells(sd_node,"max-frequency"),1,0],out
    removal = subprocess.check_output([acpiexec,"-b","evaluate \\_SB.SDC1._RMV",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert "AE_NOT_FOUND" in removal, removal
    sd_acpi = {"node":sd_node,"device":"\\_SB.SDC1","hid":"HANA6792",
        "registers":sd_regs,"gsiv":irq(sd_node),"card_detect_gpio":sd_cd[1:],
        "card_detect_gpio_interrupt":None,"gpio_dep_omitted_for_sd_boot":True,
        "resource_bytes":sd_resource.hex(),"gpio_dependency_cases":sd_cases,
        "properties_evaluated":True,"sta_scope":"fixed controller presence with valid GPIO provider, not media readiness",
        "SDHCI_compatibility_claimed":False,"Windows_host_driver_implemented":False,
        "power_clock_resume_implemented":False,"physical_execution":False}

    ufs_cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-ufs-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem = str(Path(temp) / "UfsTest")
        subprocess.run([iasl, "-p", stem, str(Path(__file__).resolve().parent / "Tests/UfsAcpiTest.asl")], capture_output=True, text=True, check=True)
        for ready, address, lun, revision, expected in [
            (0,0,0,0,[0,0]), (1,0x11270000,2,1,[1,15]),
            (0,0x11270000,2,1,[0,0]), (2,0x11270000,2,1,[0,0]),
            (1,0x11271000,2,1,[0,0]), (1,0x11270000,0,1,[0,0]),
            (1,0x11270000,2,0,[0,0]), (1,0x11270000,2,2,[0,0])]:
            command = "evaluate \\_SB.USET %d %d %d %d;evaluate \\_SB.UFS0.URDY;evaluate \\_SB.UFS0._STA" % (ready,address,lun,revision)
            r = subprocess.run([acpiexec, "-b", command, str(paths["DSDT"]), stem+".aml"], capture_output=True, text=True, check=True)
            out = r.stdout+r.stderr
            values = [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == expected and "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, (command,out)
            ufs_cases.append({"handoff":[ready,address,lun,revision],"results":values})
        r = subprocess.run([acpiexec, "-b", "evaluate \\_SB.UFS0._CRS;evaluate \\_SB.UFS0._CCA", str(paths["DSDT"])], capture_output=True, text=True, check=True)
        out = r.stdout+r.stderr
        assert "AE_ERROR" not in out and "AE_NOT_FOUND" not in out, out
        rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
        ufs_resource = bytes.fromhex("".join(rows))
        ufs_regs = cells("/soc/ufshci@11270000","reg")
        assert ufs_regs == [0,0x11270000,0,0x2300]
        assert ufs_resource[:12] == b"\x86\x09\x00\x01"+struct.pack("<II",ufs_regs[1],ufs_regs[3])
        assert ufs_resource[12:24] == b"\x86\x09\x00\x00"+struct.pack("<II",0x43f7f0b0,16)
        assert ufs_resource[24:33] == b"\x89\x06\x00\x01\x01"+struct.pack("<I",irq("/soc/ufshci@11270000"))
        assert re.findall(r"\[Integer\] = ([0-9A-F]+)",out) == ["0000000000000000"]
        assert b"HANA678B\0" in tables["DSDT"]
        inf = Path(__file__).resolve().parents[3] / "Windows/MtkUfs/MtkUfs.inf"
        assert r"ACPI\HANA678B" in inf.read_text()
    # SCP sensor hub: SNS0 resources come from the stock /soc/scp node, the
    # payload windows from the ScpBootDxe record (MtkScpHandoff.h, 0x43F7F6C0).
    scp_node = "/soc/scp@10500000"
    assert raw_property(scp_node, "compatible") == b"mediatek,scp\x00"
    scp_regs = cells(scp_node, "reg")
    scp_reg_names = raw_property(scp_node, "reg-names").rstrip(b"\0").decode().split("\0")
    assert len(scp_regs) == 4 * len(scp_reg_names)
    scp_reg = {name: scp_regs[i*4:i*4+4] for i, name in enumerate(scp_reg_names)}
    assert all(r[0] == r[2] == 0 for r in scp_reg.values())
    scp_cfg, scp_mbox = scp_reg["scp_cfgreg"], scp_reg["mbox2_base"]
    assert scp_cfg == [0, 0x10724000, 0, 0x1000] and scp_mbox[3] == 0x100
    # The hub sets and clears mailbox 2 bits at +0x100/+0x10C; one window.
    assert scp_reg["mbox2_set"] == [0, scp_mbox[1] + 0x100, 0, 4]
    assert scp_reg["mbox2_clr"] == [0, scp_mbox[1] + 0x10C, 0, 4]
    scp_windows = [(scp_cfg[1], scp_cfg[3]), (scp_mbox[1], 0x110)]
    scp_irq_names = raw_property(scp_node, "interrupt-names").rstrip(b"\0").decode().split("\0")
    assert len(cells(scp_node, "interrupts")) == 4 * len(scp_irq_names)
    scp_gsiv = irq(scp_node, scp_irq_names.index("mbox2"))  # SPI, flags 4: level/high
    assert scp_gsiv == 502
    # The stock SCP driver enables IRQ wake for each successfully probed mailbox.
    assert cells(scp_node, "mbox-count") == [4]
    # Payload sizes and offsets in scp_share from the stock memory table.
    assert raw_property(scp_node, "scp-mem-key") == b"mediatek,reserve-memory-scp_share\x00"
    assert raw_property(scp_node, "secure-dump") == b"enable\x00"
    table = cells(scp_node, "scp-mem-tbl")
    assert len(table) % 3 == 0 and table[0::3] == list(range(len(table) // 3)) and not any(table[2::3])
    sizes = table[1::3]
    offset = cells(scp_node, "secure-dump-size")[0]
    offsets = [offset + sum(sizes[:i]) for i in range(len(sizes))]
    scp_data = (offsets[2], sizes[2])
    scp_aux = (offsets[8], sum(sizes[8:13]))
    assert scp_data == (0x2CA700, 0x100000) and scp_aux == (0x76D800, 0x13200)
    sensor_cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-sensors-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem = str(Path(temp) / "SensorsTest")
        subprocess.run([iasl, "-p", stem, str(Path(__file__).resolve().parent / "Tests/SensorsAcpiTest.asl")], capture_output=True, text=True, check=True)
        sensor_aml = [str(paths["DSDT"]), paths["T70SENS"], stem + ".aml"]
        def sensors(command):
            out = subprocess.check_output([acpiexec, "-b", command, *map(str, sensor_aml)], text=True, stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b", out), out
            return out
        out = sensors(r"evaluate \_SB.SNS0._HID;evaluate \_SB.SNS0._UID;evaluate \_SB.SNS0._CCA;"
                      r"evaluate \_SB.SNS0._STA;evaluate \_SB.SNS0._S0W")
        assert re.findall(r'\[String\].* = "([^"]+)"', out) == ["HANA67A0"], out
        # No record in acpiexec memory: the hub was not started, SNS0 is absent.
        assert integer_results(out) == [0, 0, 0, 3], out
        # Readiness comes from the handoff, and the wake resource covers S0 idle.
        for absent in ("_DEP", "_PRW"):
            result = subprocess.run([acpiexec, "-b", rf"evaluate \_SB.SNS0.{absent}", *map(str, sensor_aml)],
                                    capture_output=True, text=True, check=True)
            assert set(re.findall(r"\bAE_[A-Z_]+\b", result.stdout + result.stderr)) == {"AE_NOT_FOUND"}, result.stdout + result.stderr
        share = 0x7E000000
        record = [0x48504353, 1, 0x40, 0xFF, share, 0x800000,
                  share + scp_data[0], scp_data[1], share + scp_aux[0], scp_aux[1]]
        top = 0x100000000 - 0x800000
        def moved(base):
            return [(4, base), (6, base + scp_data[0]), (8, base + scp_aux[0])]
        # The boot handoff page holds the record: scp_share (which the SCP
        # writes) over any of it is refused, e.g. a share at 0x43C70000 whose
        # data window covers the record slot; just below or above is fine.
        handoff_page = (0x43F7F000, 0x1000)
        assert handoff_page[0] <= 0x43F7F6C0 and 0x43F7F6C0 + 0x40 <= sum(handoff_page)
        assert 0x43C70000 + scp_data[0] <= 0x43F7F6C0 < 0x43C70000 + scp_data[0] + scp_data[1]
        cases = [([], 15), ([(3, 0x1FF)], 15),
                 (moved(top), 15), (moved(top + 0x10000), 0),
                 (moved(0x43C70000), 0), (moved(0x43780000), 0), (moved(0x43F70000), 0),
                 (moved(0x43770000), 15), (moved(0x43F80000), 15),
                 ([(0, 0x48504354)], 0), ([(1, 0)], 0), ([(1, 2)], 0), ([(2, 0x3C)], 0)]
        cases += [([(3, 0xFF & ~(1 << bit))], 0) for bit in range(8)]
        cases += [([change], 0) for change in (
            (4, 0), (4, share + 0x1000), (5, 0), (5, 0x7FF000), (5, 0x700000),
            (6, 0), (6, share + scp_data[0] + 2), (6, share - 0x1000), (6, share + 0x7FF000),
            (7, scp_data[1] // 2), (8, 0), (8, share + scp_aux[0] + 1), (8, share + 0x7F0000),
            (9, scp_aux[1] - 0x200))]
        for changes, expected in cases:
            wire = record.copy()
            command = r"evaluate \_SB.SINI;"
            for index, value in changes:
                wire[index] = value
                command += r"evaluate \_SB.SSET %d 0x%x;" % (index, value)
            out = sensors(command + r"evaluate \_SB.SNS0._STA;evaluate \_SB.SNS0._CRS")
            assert integer_results(out) == [expected], (changes, out)
            # _CRS always carries the record's bases; _STA decides presence.
            sensor_resource = resource_bytes(out)
            assert sensor_resource == b"".join(b"\x86\x09\x00\x01" + struct.pack("<II", *window) for window in
                                               scp_windows + [(wire[6], 0x100000), (wire[8], 0x13200)]) + \
                b"\x89\x06\x00\x11\x01" + struct.pack("<I", scp_gsiv) + b"\x79\x00", (changes, out)
            if not changes:
                sensor_full_resource = sensor_resource
            sensor_cases.append({"changes": [[index, hex(value)] for index, value in changes], "sta": expected})
    # No other table claims the SCP windows or the record slot. The data and
    # aux windows come from the LK share at boot; the _STA cases above refuse
    # a share over the handoff page, and here no static resource may lie in
    # the reference record's windows either.
    scp_record = (0x43F7F6C0, 0x40)
    scp_claimed = scp_windows + [(record[6], scp_data[1]), (record[8], scp_aux[1]), scp_record]
    for table_id, data in tables.items():
        if table_id == "T70SENS":
            continue
        for match in re.finditer(re.escape(b"\x86\x09\x00"), data):
            if match.start() + 12 > len(data):
                continue
            base, length = struct.unpack_from("<II", data, match.start() + 4)
            for start, size in scp_claimed:
                assert base + length <= start or start + size <= base, (table_id, hex(base), hex(length))
        assert b"\x0c" + struct.pack("<I", scp_record[0]) not in data, table_id
    assert r"ACPI\HANA67A0" in (Path(__file__).resolve().parents[3] / "Windows/MtkSensors/MtkSensors.inf").read_text()
    pwm_node = "/soc/disp_pwm0@1100e000"
    pwm_regs = cells(pwm_node, "reg")
    assert pwm_regs == [0, 0x1100e000, 0, 0x1000]
    pwm_range = (pwm_regs[1], pwm_regs[3])
    # Stock CLK_IFRAO_DISP_PWM, CLK_TOP_DISP_PWM_SEL and CLK_TOP_OSC_D4.
    infra = cells("/syscon@10001000", "phandle")[0]
    top = cells("/syscon@10000000", "phandle")[0]
    assert cells(pwm_node, "clocks") == [infra, 35, top, 28, top, 133]
    assert raw_property(pwm_node, "clock-names") == b"main\0mm\0pwm_src\0"

    display_cases = []
    backlight_cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-display-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem = str(Path(temp)/"DisplayTest")
        subprocess.run([iasl,"-p",stem,str(Path(__file__).resolve().parent/"Tests/DisplayAcpiTest.asl")],capture_output=True,text=True,check=True)

        def display(command):
            out = subprocess.check_output([acpiexec, "-b", command, str(paths["DSDT"]), stem+".aml"],
                                          text=True, stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b", out), out
            return out

        # One panel is one display adapter: only GPU0 has a display class.
        assert sum(len(re.findall(rb"_CLS\x12.\x03\x0a\x03", data, re.S)) for data in tables.values()) == 1
        assert all(b"HANA678C\0" not in data for data in tables.values())

        baseline=[1,1,0x80000000,0,0xc00000,0,1400,2240,5600,1,0,0]
        for changes in [[],[(0,0)],[(0,2)],[(1,0)],[(2,0x80000001)],[(2,0)],[(3,16)],
                        [(4,0xbf67ff)],[(4,0x4000001)],[(5,1)],[(6,0)],[(6,4097)],[(7,0)],
                        [(7,4097)],[(8,5599)],[(8,65540)],[(9,2)],[(10,1)],[(11,1)],
                        [(2,0xfffff000),(3,15)]]:
            wire=baseline.copy()
            command=r"evaluate \_SB.DINI;evaluate \_SB.DBLK 0 0 0;"
            for index,value in changes:
                wire[index]=value
                command+=r"evaluate \_SB.DSET %d 0x%x;" % (index,value)
            # Even with open gates, BLRD refuses every invalid record.
            out = display(command + r"evaluate \_SB.GPU0.DRDY;evaluate \_SB.GPU0.DFBI;evaluate \_SB.GPU0.BLRD")
            expected=int(not changes)
            assert integer_results(out) == [expected]*2, (changes,out)
            returned=resource_bytes(out)
            wire[0]=expected;wire[10]=wire[11]=0
            assert returned==struct.pack("<12I",*wire),(changes,returned.hex(),wire,out)
            display_cases.append({"changes":changes,"ready":expected,"dfbi":returned.hex(),"BLRD":expected})

        # Verify the complete predicate with a valid record and independent
        # changes to each clock word, including unrelated bits.
        live_pll = (0xff800001, 0x180000, 1)
        clock_cases = [
            ("26MHz", 0, 0, 0, live_pll, 1),
            ("unrelated bits", 0x81080020, 0x80000002, 0, live_pll, 1),
            ("infra gate closed", 0, 4, 0, live_pll, 0),
            ("top gate closed", 0x800000, 0, 0, live_pll, 0),
            ("infra unreadable", 0, 0xffffffff, 0, live_pll, 0),
            ("top unreadable", 0xffffffff, 0, 0, live_pll, 0),
            ("UNIVPLL", 0x10000, 0, 0, live_pll, 1),
            ("UNIVPLL disabled", 0x10000, 0, 0, (0xff800000, live_pll[1], 1), 0),
            ("UNIVPLL isolated", 0x10000, 0, 0, (live_pll[0], live_pll[1], 3), 0),
            ("UNIVPLL invalid PCW", 0x10000, 0, 0, (live_pll[0], 0, 1), 0),
            ("UNIVPLL CON0 unreadable", 0x10000, 0, 0, (0xffffffff, live_pll[1], 1), 0),
            ("OSC_D2", 0x20000, 0, 5, (0, 0, 0), 1),
            ("OSC_D4", 0x30000, 0, 5, (0, 0, 0), 1),
            ("OSC_D16 with unrelated oscillator bits", 0x40000, 0, 0xfffffffd, (0, 0, 0), 1),
            ("ULPOSC disabled", 0x20000, 0, 4, live_pll, 0),
            ("ULPOSC in reset", 0x30000, 0, 7, live_pll, 0),
            ("ULPOSC gate closed", 0x40000, 0, 1, live_pll, 0),
            ("ULPOSC unreadable", 0x20000, 0, 0xffffffff, live_pll, 0),
            ("OSC infra gate closed", 0x30000, 4, 5, live_pll, 0),
            ("OSC top gate closed", 0x840000, 0, 5, live_pll, 0),
        ]
        clock_cases.extend(("reserved selector %d" % selector, selector << 16, 0, 5, live_pll, 0)
                           for selector in range(5, 8))
        for name, mux, gate, osc, pll, expected in clock_cases:
            command = (r"evaluate \_SB.DINI;evaluate \_SB.DBLK 0x%x 0x%x 0x%x;"
                       r"evaluate \_SB.DBLP 0x%x 0x%x 0x%x;evaluate \_SB.GPU0.BLRD")
            out = display(command % (mux, gate, osc, *pll))
            assert integer_results(out) == [expected], (name,out)
            backlight_cases.append({"case":name,"BLRD":expected})

        # The display-only fallback binds the same node, ranked below maliwddm.
        inf=(Path(__file__).resolve().parents[3]/"Windows/MtkDisplay/MtkDisplay.inf").read_text()
        assert r"ACPI\HANA678E" in inf and re.search(r"^FeatureScore=FA$", inf, re.M)
    usb_role_ids = [tables["DSDT"].count(hid) for hid in (b"HANA67B2\0", b"HANA67B3\0")]
    assert usb_role_ids in ([0, 0], [1, 1]), usb_role_ids
    usb_profiles_present = usb_role_ids == [1, 1]
    usb_auto = b"\x5b\x80UBHO\x00\x0c\xf0\xf8\xf7\x43\x0a\x04" in tables["DSDT"]
    assert not usb_auto or usb_profiles_present
    usb_role_profile = usb_profiles_present and not usb_auto
    if usb_profiles_present:
        verify_urs = Path(__file__).resolve().parents[3]/"Windows/MtkUsbRole/verify-acpi.py"
        musb_verifier = runpy.run_path(str(verify_urs))
        if usb_auto:
            musb_verifier["verify_auto_profile"](paths["DSDT"], acpiexec, iasl)
        else:
            musb_verifier["verify_active_profile"](paths["DSDT"], acpiexec)
    musb_cases = []
    musb_gate_cases = []
    with tempfile.TemporaryDirectory(prefix="acpi-musb-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem=str(Path(temp)/"MusbTest")
        subprocess.run([iasl,"-p",stem,str(Path(__file__).resolve().parent/"Tests/MusbAcpiTest.asl")],capture_output=True,text=True,check=True)
        valid_changes=[[],[(12,0x101)],[(12,0x103)],[(12,0x303)],[(12,0x503)],[(13,31)],
                       [(1,2),(15,1)],[(1,2),(2,0xef),(15,2)],[(1,2),(2,0x7f),(15,3)]]
        mutations=valid_changes+[[(i,0)] for i in range(12)]+[[(12,0)],[(12,0x102)],[(12,0x703)],[(12,0x110)],[(13,32)],[(14,0)],[(15,1)]]
        mutations += [[(0,2)],[(1,2)],[(2,0xff)]]
        mutations += [[(2,0x7f ^ (1<<i))] for i in range(7)]
        mutations += [[(1,2),(2,0x7f ^ (1<<i)),(15,1)] for i in range(7)]
        mutations += [[(1,2),(2,0xef ^ (1<<i)),(15,2)] for i in (0,1,2,3,5,6,7)]
        mutations += [[(1,2),(15,2)],[(1,2),(2,0xef),(15,1)],
                      [(1,2),(2,0x6f),(15,2)],[(1,2),(2,0xff),(15,2)],
                      [(1,2),(2,0x1ef),(15,1)],[(1,2),(2,0xef),(15,3)],
                      [(1,2),(2,0x6f),(15,3)],
                      [(1,3),(2,0x7f),(15,1)],
                      [(1,1),(2,0xef),(15,2)],[(1,1),(15,1)],[(1,1),(2,0x6f)]]
        for changes in mutations:
            command="evaluate \\_SB.MINI;"
            for index,value in changes: command+="evaluate \\_SB.MSET %d 0x%x;"%(index,value)
            command+="evaluate \\_SB.USB0.MHRD;evaluate \\_SB.USB0._STA"
            result=subprocess.run([acpiexec,"-b",command,str(paths["DSDT"]),stem+".aml"],capture_output=True,text=True,check=True)
            out=result.stdout+result.stderr
            values=[int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
            # MHRD validates the record in both profiles. USB0 enumeration
            # depends on the selected profile, independently of the record.
            expected=[1 if changes in valid_changes else 0, 0 if usb_role_profile else 15]
            assert values==expected and "AE_ERROR" not in out and "AE_NOT_FOUND" not in out,(changes,out)
            musb_cases.append({"changes":changes,"ready_and_sta":values})
        # MCLK returns an opaque identity of the exact retained rate settings.
        clock = 0x1000007e
        live = [0x01000000, 0, 0x980000, 5, 0xff800001, 0x180000, 1]
        for changes, expected in [
            ({}, clock), ({0: 0}, 0x7d), ({0: 0x02000000}, clock + 1), ({0: 0x03000000}, clock + 2),
            ({2: 0x97ffe1}, 0x10000002), ({2: 0x98001f}, 0x100000fa),
            ({5: 0x180001}, clock + 0x100), ({5: 0x1180000}, clock + 0x20000000),
            ({0: 0x81000000}, 0), ({1: 2}, 0), ({2: 0x970000}, 0), ({2: 0x1980000}, 0),
            ({2: 0x180000}, 0),
            ({3: 1}, 0), ({3: 4}, 0), ({3: 7}, 0), ({4: 0xff800000}, 0), ({5: 0}, 0), ({6: 3}, 0),
        ]:
            regs = [changes.get(i, value) for i, value in enumerate(live)]
            command = "evaluate \\_SB.MLIV " + " ".join(hex(value) for value in regs)
            command += ";evaluate \\_SB.USB0.MCLK"
            out = subprocess.check_output([acpiexec, "-b", command, str(paths["DSDT"]), stem+".aml"],
                                          text=True, stderr=subprocess.STDOUT)
            values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
            assert values == [expected] and not re.search(r"\bAE_[A-Z_]+\b", out), (changes, expected, out)
            musb_cases.append({"live_clock_registers": regs, "clock_identity": values[0]})
        # Register writes in the production AML, including the complete PLL
        # sequence. AcpiExec does not latch W1C alias writes into status.
        top_clear = [(0x100000a8, 0x80000000)]
        bus_clear = [(0x100010a8, 2)]
        pll_on = [(0x1000c3cc, 3), (0x1000c3cc, 1), (0x1000c3cc, 5), (0x1000c3c4, 0x980000)]
        program = [(0x1000c3c4, 0x10180000), (0x1000c3c8, 0x80340012)]
        pll_off = {2: 0x180000, 3: 2}
        blank = {0: 0x81000000, 1: 2, 2: 0x10000000, 3: 0x102}
        blank_on = [(0x1000c3cc, 0x103), (0x1000c3cc, 0x101), (0x1000c3cc, 0x105),
                    (0x1000c3c4, 0x10980000)]
        for name, changes, identity, expected, writes in [
            ("blank_isolated_pll", blank, clock, 0, program + blank_on + top_clear),
            ("blank_at_lowest_pcw", blank, 0x10000002, 0,
             [(0x1000c3c4, 0x1017ffe1), program[1], *blank_on[:3],
              (0x1000c3c4, 0x1097ffe1), *top_clear]),
            ("blank_at_highest_pcw", blank, 0x100000fa, 0,
             [(0x1000c3c4, 0x1018001f), program[1], *blank_on[:3],
              (0x1000c3c4, 0x1098001f), *top_clear]),
            ("blank_with_fixed_parent", blank | {0: 0x80000000}, 0x7d, 0, program + blank_on + top_clear),
            ("blank_with_top_open", blank | {0: 0x01000000}, clock, 0, []),
            ("blank_with_bus_open", blank | {1: 0}, clock, 0, []),
            ("blank_with_output_on", blank | {3: 5}, clock, 0, []),
            ("blank_without_isolation", blank | {3: 0}, clock, 0, []),
            ("blank_with_reset_released", blank | {2: 0x10800000}, clock, 0, []),
            ("blank_with_pdiv", blank | {2: 0x11000000}, clock, 0, []),
            ("blank_with_selector_drift", blank | {0: 0x82000000}, clock, 0, []),
            ("blank_with_parent_pcw_drift", blank | {5: 0x180001}, clock, 0, []),
            ("blank_with_parent_divider_drift", blank | {5: 0x1180000}, clock, 0, []),
            ("blank_with_parent_off", blank | {4: 0}, clock, 0, []),
            ("blank_with_unencodable_pcw", blank, 0x100000fe, 0, []),
            ("blank_with_identity_overflow", blank, 0x11000007e, 0, []),
            ("retained", {}, clock, clock, []),
            ("powered_pll_in_reset", {2: 0x180000}, clock, 0, []),
            ("powered_pll_in_reset_with_gates_off", {0: 0x81000000, 1: 2, 2: 0x180000}, clock, 0, []),
            ("bus_gate", {1: 2}, clock, 0, bus_clear),
            ("bus_gate_unrelated_bits", {1: 0xffffffff}, clock, 0, bus_clear),
            ("fixed_parent", {0: 0, 1: 2}, 0x7d, 0, bus_clear),
            ("alternate_parent_2", {0: 0x02000000, 1: 2}, clock + 1, 0, bus_clear),
            ("alternate_parent_3", {0: 0x03000000, 1: 2}, clock + 2, 0, bus_clear),
            ("zero_identity", {1: 2}, 0, 0, []),
            ("different_identity", {1: 2}, clock + 1, 0, []),
            ("top_gate", {0: 0x81000000, 1: 2}, clock, 0, top_clear),
            ("usb_pll_off", pll_off, clock, clock, pll_on),
            ("usb_pll_and_bus_off", pll_off | {1: 2}, clock, 0, pll_on + bus_clear),
            ("all_usb_clocks_off", pll_off | {0: 0x81000000, 1: 2}, clock, 0, pll_on + top_clear),
            ("pll_unrelated_bits", {2: 0x10180000, 3: 0x102}, clock, clock,
             [(0x1000c3cc, 0x103), (0x1000c3cc, 0x101), (0x1000c3cc, 0x105), (0x1000c3c4, 0x10980000)]),
            ("pll_state_incomplete", {1: 2, 3: 1}, clock, 0, []),
            ("pll_state_isolated_with_output", {1: 2, 3: 7}, clock, 0, []),
            ("pll_reset_state_unexpected", {1: 2, 2: 0x980000, 3: 2}, clock, 0, []),
            ("usb_pll_unprogrammed", {1: 2, 2: 0, 3: 2}, clock, 0, []),
            ("usb_pll_pcw_low", {1: 2, 2: 0x17ffe0}, clock, 0, []),
            ("usb_pll_pcw_high", {1: 2, 2: 0x180020}, clock, 0, []),
            ("usb_pll_pcw_drift_same_rounded_rate", {1: 2, 2: 0x180001, 3: 2}, clock, 0, []),
            ("shared_parent_pcw_drift_same_rounded_rate", pll_off | {1: 2, 5: 0x180001}, clock, 0, []),
            ("shared_parent_divider_changed", pll_off | {1: 2, 5: 0x1180000}, clock, 0, []),
            ("shared_parent_off", pll_off | {1: 2, 4: 0}, clock, 0, []),
            ("shared_parent_isolated", pll_off | {1: 2, 6: 3}, clock, 0, []),
        ]:
            regs = [changes.get(i, value) for i, value in enumerate(live)]
            command = "evaluate \\_SB.MLIV " + " ".join(hex(value) for value in regs)
            command += f";evaluate \\_SB.MSTC 0x340012;evaluate \\_SB.USB0.MGON {identity:#x}"
            result = subprocess.run([acpiexec, "-vr", "-b", command, str(paths["DSDT"]), stem+".aml"],
                                    capture_output=True, text=True, check=True)
            trace = (result.stdout + result.stderr).split(r"Evaluating \_SB.USB0.MGON", 1)[1]
            values = [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", trace)]
            observed = [(int(address, 16), int(value, 16)) for value, address in
                        re.findall(r"SystemMemory Write:\s+Val ([0-9A-F]+) Addr ([0-9A-F]+) BitWidth 20", trace)]
            assert values == [expected] and observed == writes and not re.search(r"\bAE_[A-Z_]+\b", trace), (
                name, identity, expected, writes, trace)
            musb_gate_cases.append({"case": name, "clock_registers": regs, "expected_identity": identity,
                                    "result": values[0], "writes": observed})
        out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.USB0._CRS;evaluate \\_SB.USB0._CCA",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
        assert "AE_ERROR" not in out and "AE_NOT_FOUND" not in out,out
        if usb_role_profile:
            musb_resource = musb_verifier["resource_bytes"](out)
        else:
            rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)", out, re.M)
            musb_resource = bytes.fromhex("".join(rows))
        musb_regs=cells("/soc/usb0@11200000","reg")
        assert musb_regs==[0,0x11200000,0,0x10000,0,0x11f40000,0,0x10000]
        phy_child = "/soc/usb-phy@11f40000/usb-phy@11f40000"
        phy_regs = cells(phy_child, "reg")
        assert phy_regs == [0, musb_regs[5], 0, 0x700] and phy_regs[3] < musb_regs[7]
        if usb_role_profile:
            assert musb_resource == b"\x79\x00"
        else:
            assert musb_resource[:12]==b"\x86\x09\x00\x01"+struct.pack("<II",musb_regs[1],musb_regs[3])
            assert musb_resource[12:24]==b"\x86\x09\x00\x00"+struct.pack("<II",0x43f7f100,64)
            assert musb_resource[24:36]==b"\x86\x09\x00\x01"+struct.pack("<II",phy_regs[1],phy_regs[3])
            assert musb_resource[36:45]==b"\x89\x06\x00\x01\x01"+struct.pack("<I",irq("/soc/usb0@11200000"))
        # BAT0 owns the shared charger and exclusive GPIO48/GPIO86 outputs.
        i2c_node="/soc/i2c@1101a000"
        charger_node=i2c_node+"/sc8989x@6A"
        assert cells(i2c_node+"/husb311@4e","reg")==[0x4e] and cells(charger_node,"reg")==[0x6a]
        gpio_handle = cells("/soc/pinctrl", "phandle")
        assert cells(i2c_node+"/husb311@4e", "husb311pd,intr_gpio") == gpio_handle + [13, 0]
        assert cells(i2c_node+"/husb311@4e", "tcpc,role_def") == [5]
        assert raw_property(charger_node, "compatible") == b"southchip,sc89890h\0"
        boost_pins = [(48, 0), (86, 0)]
        for name, pin in zip(("en-gpio", "otg-gpio"), boost_pins):
            assert cells(charger_node, "sc,sc8989x," + name) == gpio_handle + list(pin), name
        def i2c(address,speed):
            return (b"\x8e\x19\x00\x02\x00\x01\x06\x00\x00\x01\x06\x00"+
                    struct.pack("<IH",speed,address)+b"\\_SB.I2C6\0")
        if not usb_role_profile:
            assert musb_resource[45:]==i2c(0x4e,400000)+b"\x79\x00",musb_resource[45:].hex()
        out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.BAT0._CRS",str(paths["DSDT"])],
                                    text=True,stderr=subprocess.STDOUT)
        assert not re.search(r"\bAE_[A-Z_]+\b",out),out
        rows=re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
        tail=bytes.fromhex("".join(rows))
        charger_bus_hz, = cells(i2c_node, "clock-frequency")
        assert tail.startswith(i2c(0x6a,charger_bus_hz)),tail.hex()
        tail=tail[28:]
        for pin,_ in boost_pins:
            # Consumer GpioIo, exclusive, IoRestrictionNoneAndPreserve so that a
            # closed connection keeps the pin level; default pull, no debounce.
            assert tail[0]==0x8c,tail.hex()
            size=3+struct.unpack_from("<H",tail,1)[0]
            (revision,kind,general,io,pull,drive,debounce,pins_at,source_index,
             name_at,vendor_at,vendor_bytes)=struct.unpack_from("<BBHHBHHHBHHH",tail,3)
            assert (revision,kind,general,io,pull,drive,debounce,source_index,vendor_bytes)==(1,1,1,3,0,0,0,0,0),tail.hex()
            assert name_at-pins_at==2 and struct.unpack_from("<H",tail,pins_at)[0]==pin,tail.hex()
            assert tail[name_at:vendor_at]==b"\\_SB.GPO0\0" and vendor_at==size,tail.hex()
            tail=tail[size:]
        assert tail==b"\x79\x00",tail.hex()
        # USB0.MOTP: the boost pins as two equal samples of mode, output latch,
        # direction and level, with GPIO48 in byte 0 and GPIO86 in byte 1.
        def pin_byte(direction,output,level,mode):
            return (mode<<4)|(output<<2)|(direction<<1)|level
        for words48,words86 in [((0,0,0,0),(0,0,0,0)),
                ((0x10000,0x10000,0x10000,0),(0x400000,0x400000,0x400000,0)),
                ((0x10000,0,0,0),(0x400000,0,0,0)),((0,0,0x10000,0),(0,0,0x400000,0)),
                ((0x10000,0x10000,0,1),(0x400000,0,0,0x1000000)),
                ((0,0,0,0xf),(0,0,0,0xf000000)),
                ((0xfffeffff,0xfffeffff,0xfffeffff,0xfffffff0),(0xffbfffff,0xffbfffff,0xffbfffff,0xf0ffffff))]:
            command="evaluate \\_SB.MPN1 "+" ".join(hex(x) for x in words48)
            command+=";evaluate \\_SB.MPN2 "+" ".join(hex(x) for x in words86)
            command+=";evaluate \\_SB.USB0.MOTP;evaluate \\_SB.BAT0.CPIN"
            result=subprocess.run([acpiexec,"-b",command,str(paths["DSDT"]),stem+".aml"],capture_output=True,text=True,check=True)
            out=result.stdout+result.stderr
            values=[int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]
            byte48=pin_byte(words48[0]>>16&1,words48[1]>>16&1,words48[2]>>16&1,words48[3]&0xf)
            byte86=pin_byte(words86[0]>>22&1,words86[1]>>22&1,words86[2]>>22&1,words86[3]>>24&0xf)
            assert values==[0x01000000|byte86<<8|byte48]*2 and not re.search(r"\bAE_[A-Z_]+\b",out),(words48,words86,out)
            musb_cases.append({"boost_pin_words":[words48,words86],"motp":values[0],"bat0_cpin":values[1]})
        assert tables["DSDT"].count(b"HANA67AC\0") == 1
        assert b"HANA678D\0" not in tables["DSDT"]
        assert tables["DSDT"].count(b"HANA67AE\0") == 1
        assert b"HANA679B\0" not in tables["DSDT"]
        assert r"ACPI\HANA67AE" in (Path(__file__).resolve().parents[3]/"Windows/MtkBattery/MtkBattery.inf").read_text()
        assert r"ACPI\HANA67AC" in (Path(__file__).resolve().parents[3]/"Windows/MtkUsb/MtkUsb.inf").read_text()
    # Stock matrix controller rising-edge IRQ is a single ordinary extended
    # interrupt resource. Its flags must not claim system wake. PMIC TOPSTATUS
    # remains a separate shared-broker path, with no per-key GPIO fabrication.
    keypad_node="/soc/kp@10010000"
    keypad_regs=cells(keypad_node,"reg")
    keypad_irq=cells(keypad_node,"interrupts")
    keypad_map=cells(keypad_node,"mediatek,hw-init-map")
    assert keypad_regs==[0,0x10010000,0,0x1000]
    assert keypad_irq==[0,106,1,0]  # stock GIC SPI106, rising edge
    assert len(keypad_map)==72 and keypad_map[:2]==[115,114] and not any(keypad_map[2:])
    assert cells(keypad_node,"mediatek,key-debounce-ms")==[1024]
    assert cells(keypad_node,"mediatek,use-extend-type")==[0]
    power_node="/soc/pwrap@10026000/mt6366/mt6366keys/power"
    assert cells(power_node,"linux,keycodes")==[116]
    assert raw_property(power_node,"wakeup-source")==b""
    out=subprocess.check_output([acpiexec,"-b",
        "evaluate \\_SB.KPD0._CRS;evaluate \\_SB.KPD0._STA;evaluate \\_SB.KPD0._HID",
        str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out),out
    rows=re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
    inline=re.findall(r"\[Buffer\] Length [0-9A-F]+ =\s*(?:0000:\s*)?((?:[0-9A-F]{2} ?)+)",out)
    keypad_resource=bytes.fromhex("".join(rows or inline))
    keypad_gsiv=keypad_irq[1]+32
    assert keypad_gsiv==138
    # Extended interrupt flags: consumer + edge, active-high, exclusive,
    # no wake capability. Compare the complete AML resource bytes.
    expected_keypad=(b"\x86\x09\x00\x01"+struct.pack("<II",keypad_regs[1],keypad_regs[3])+
        b"\x89\x06\x00\x03\x01"+struct.pack("<I",keypad_gsiv)+b"\x79\x00")
    assert keypad_resource==expected_keypad,(keypad_resource.hex(),expected_keypad.hex())
    assert [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]==[15],out
    assert '"HANA6790"' in out,out
    out=subprocess.check_output([acpiexec,"-b",
        "evaluate \\_SB.BTN0._HID;evaluate \\_SB.BTN0._CID;evaluate \\_SB.BTN0._STA",
        str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out),out
    assert '"HANA6791"' in out and '"PNP0C40"' in out,out
    assert [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]==[15],out
    # Cover wake is described by the wake-capable GPIO resource in GPO0._AEI.
    absent=("BTN0._CRS","BTN0._PRW","KPD0._PRW","LID0._PRW")
    for name in absent:
        out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB."+name,
            str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
        assert "AE_NOT_FOUND" in out and "[Buffer]" not in out and "[Package]" not in out,(name,out)
        assert not set(re.findall(r"\bAE_[A-Z_]+\b",out))-{"AE_NOT_FOUND"},out
    physical_buttons={
        "provider":"\\_SB.KPD0","provider_HID":"HANA6790",
        "inbox":"\\_SB.BTN0","inbox_HID":"HANA6791","inbox_CID":"PNP0C40",
        "stock_keypad_node":keypad_node,"registers":keypad_regs,"stock_gsiv":keypad_gsiv,
        "IRQ_resource_assigned":True,"IRQ_wake_capability_flag":False,
        "debounce_register_offset":24,"debounce_low14_value":1024,"map_entries_not_register_value":72,
        "interrupt":"stock GIC SPI106, rising edge, GSIV138, exclusive ordinary interrupt; no wake flag",
        "volume_map":{"status_word0_bit0":115,"status_word0_bit1":114,"active_low":True},
        "power":{"node":power_node,"linux_keycode":116,"TOPSTATUS":0x28,
            "active_low_bit":1,"read_path":"existing shared PMIC PRM broker; no second PWRAP mapping"},
        "resource_bytes":keypad_resource.hex(),
        "inbox_GPIO_resources_created":False,"PMIC_wake_route_claimed":False,
        "absent_resources_evaluated":list(absent),"STA_is_presence_only":True,
        "Windows_or_physical_execution":False}
    # Evaluate the compiled GPU AML, and compare the complete returned resource
    # template to stock DTB and the binder's raw GSIV contract. _STA denotes
    # device presence; it never qualifies power, cache, DMA or installed drivers.
    mali_node="/soc/mali@13000000"
    mali_names=raw_property(mali_node,"interrupt-names").rstrip(b"\0").decode().split("\0")
    assert mali_names==["GPU","MMU","JOB","EVENT","PWR"]
    mali_regs=cells(mali_node,"reg");mali_gsiv=[irq(mali_node,i) for i in range(3)]
    assert mali_regs==[0,0x13000000,0,0x4000] and mali_gsiv==[428,429,430]
    # Compare every broker resource to the stock tree, not the new ASL text.
    owner_nodes=[("/soc/gpufreq",1),("/soc/gpufreq",5),("/soc/gpufreq",0),
                 ("/soc/gpufreq",8),("/soc/mcusys_pll1u_top@1000c000",0)]
    owner_regs=[cells(n,"reg")[i*4:i*4+4] for n,i in owner_nodes]
    assert owner_regs==[[0,b,0,4096] for b in (0x10006000,0x10001000,0x13fbf000,0x10000000,0x1000c000)]
    assert cells("/syscon@13fbf000","reg")==owner_regs[2]
    pwrap_regs=cells("/soc/pwrap@10026000","reg")
    assert pwrap_regs==[0,0x10026000,0,4096]
    # GPU0 describes the Mali, MFG_TOP, panel pipeline and power pins.
    # After Mali and MFG_TOP come MMSYS config, OVL0 and OVL0_2L (one range),
    # RDMA0, COLOR0 to DITHER0 (one range including reserved 0x1400A000),
    # DSI0 and the backlight PWM.
    mmsys_regs=cells("/soc/dispsys_config@14000000","reg")
    assert mmsys_regs==[0,0x14000000,0,0x1000]
    ovl_regs=[cells(n,"reg") for n in ("/soc/disp_ovl0@14005000","/soc/disp_ovl0_2l@14006000")]
    assert ovl_regs==[[0,0x14005000,0,0x1000],[0,0x14006000,0,0x1000]]
    rdma_regs=cells("/soc/disp_rdma0@14007000","reg")
    assert rdma_regs==[0,0x14007000,0,0x1000]
    pq_nodes=["/soc/disp_color0@14009000","/soc/reserved@1400a000","/soc/disp_ccorr0@1400b000",
              "/soc/disp_aal0@1400c000","/soc/disp_gamma0@1400d000","/soc/disp_postmask0@1400e000",
              "/soc/disp_dither0@1400f000"]
    pq_regs=[cells(n,"reg") for n in pq_nodes]
    assert pq_regs==[[0,0x14009000+0x1000*i,0,0x1000] for i in range(len(pq_nodes))],pq_regs
    assert raw_property(pq_nodes[1],"compatible")==b"mediatek,reserved\0"
    dsi_node="/soc/dsi@14013000"
    dsi_regs=cells(dsi_node,"reg")
    assert dsi_regs==[0,0x14013000,0,0x1000]
    gpu_ranges=[(mali_regs[1],mali_regs[3]),(owner_regs[2][1],owner_regs[2][3]),
                (mmsys_regs[1],mmsys_regs[3]),(ovl_regs[0][1],ovl_regs[0][3]+ovl_regs[1][3]),
                (rdma_regs[1],rdma_regs[3]),(pq_regs[0][1],sum(r[3] for r in pq_regs)),
                (dsi_regs[1],dsi_regs[3]),pwm_range]
    # The panel's eight pins in the stock panel1@0 node, active high on the
    # SoC pin controller, in GPU0's order. reset-gpios (85) belongs only to
    # the stock driver's debug command and is not listed.
    pinctrl=cells("/soc/pinctrl","phandle")[0]
    panel_node=dsi_node+"/panel1@0"
    panel_roles=("edp_en","edp_rst","bl_power","avdd","vdd18","vdd33","avee","vdd12")
    panel_gpios=[cells(panel_node,role+"-gpios") for role in panel_roles]
    assert all(len(g)==3 and g[0]==pinctrl and g[2]==0 for g in panel_gpios),panel_gpios
    panel_pins=[g[1] for g in panel_gpios]
    assert panel_pins==[37,43,15,3,155,49,153,36],panel_pins
    gpio_source=b"\\_SB.GPO0\0"
    def gpio_io(pin):
        # Consumer GpioIo (revision 1), exclusive, IoRestrictionNoneAndPreserve
        # so that a closed connection keeps the pin level; default pull, no
        # drive strength, debounce or vendor data; one pin on GPO0.
        body=struct.pack("<BBHHBHHHBHHHH",1,1,1,3,0,0,0,23,0,25,25+len(gpio_source),0,pin)
        return struct.pack("<BH",0x8c,len(body)+len(gpio_source))+body+gpio_source
    out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.GPU0._CRS;evaluate \\_SB.GPU0._CCA;evaluate \\_SB.GPU0._STA",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert "AE_ERROR" not in out and "AE_NOT_FOUND" not in out,out
    rows=re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
    mali_resource=bytes.fromhex("".join(rows))
    expected_mali=b"".join(b"\x86\x09\x00\x01"+struct.pack("<II",*r) for r in gpu_ranges)
    expected_mali+=b"".join(b"\x89\x06\x00\x01\x01"+struct.pack("<I",n) for n in mali_gsiv)
    expected_mali+=b"".join(gpio_io(pin) for pin in panel_pins)+b"\x79\x00"
    assert mali_resource==expected_mali,(mali_resource.hex(),expected_mali.hex())
    # _CCA 0; _STA 0 here: acpiexec memory holds no GpuPowerDxe record (magic
    # at 0x43F7F500), and GPU0 is present only when the firmware published one.
    assert [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]==[0,0],out
    assert b"HANA678E\0" in tables["DSDT"]
    # Every range GPU0 declares has one owner.
    fixed=[(m.start(),)+struct.unpack_from("<II",data,m.end())
           for data in tables.values() for m in re.finditer(rb"\x86\x09\x00[\x00\x01]",data)]
    for base,length in gpu_ranges:
        assert len([f for f in fixed if f[1]<base+length and base<f[1]+f[2]])==1,(hex(base),fixed)
    # The DSI0 interrupt is level triggered. It is assigned only with a driver
    # that clears DSI INTSTA in its ISR, so no table lists it yet.
    dsi_gsiv=irq(dsi_node)
    assert dsi_gsiv==333
    for table_id,data in tables.items():
        assert not re.search(rb"\x89\x06\x00[\x00-\x1f]\x01"+re.escape(struct.pack("<I",dsi_gsiv)),data),table_id
    # PNLG is the pin of each GpioIo resource in _CRS order: the driver tells
    # the connections apart by it.
    descriptors,at=[],0
    while at<len(mali_resource):
        size=3+struct.unpack_from("<H",mali_resource,at+1)[0] if mali_resource[at]&0x80 else 1+(mali_resource[at]&7)
        descriptors.append(mali_resource[at:at+size]);at+=size
    crs_pins=[struct.unpack_from("<H",d,struct.unpack_from("<H",d,14)[0])[0] for d in descriptors if d[0]==0x8c]
    out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.GPU0.PNLG",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out) and "[Buffer] Length %02X ="%len(crs_pins) in out,out
    pnlg=bytes.fromhex("".join(re.findall(r"\[Buffer\] Length [0-9A-F]+ =\s*(?:0000:\s*)?((?:[0-9A-F]{2} ?)+)",out)))
    assert list(pnlg)==crs_pins==panel_pins,(pnlg.hex(),crs_pins)
    # Each GPO0 link must refer to exactly one descriptor. The camera's
    # MsftFunctionConfig embeds a PinFunction descriptor (0x8d) with a
    # different header from GpioIo/GpioInt. Check all pins in either list.
    acpi_gpio_users = {}
    for table_id, data in tables.items():
        links = {m.start(): [] for m in re.finditer(re.escape(gpio_source), data)}
        for match in re.finditer(rb"[\x8c\x8d]", data):
            start = match.start()
            pin_field = 14 if data[start] == 0x8c else 9
            if start + pin_field + 9 > len(data):
                continue
            pin_at, index, source_at, vendor_at, vendor_size = struct.unpack_from("<HBHHH", data, start + pin_field)
            source_start = start + source_at
            if source_start not in links:
                continue
            length = 3 + struct.unpack_from("<H", data, start + 1)[0]
            if length < source_at + len(gpio_source):
                continue
            assert start + length <= len(data) and data[start + 3] == 1 and index == 0
            assert pin_field + 9 <= pin_at < source_at and (source_at - pin_at) % 2 == 0
            assert vendor_at == source_at + len(gpio_source) and vendor_at + vendor_size == length
            links[source_start].append(start)
            for at in range(start + pin_at, source_start, 2):
                acpi_gpio_users.setdefault(struct.unpack_from("<H", data, at)[0], []).append((table_id, start))
        assert all(len(starts) == 1 for starts in links.values()), (table_id, links)
    assert all(len(acpi_gpio_users[pin]) == 1 for pin in panel_pins), acpi_gpio_users
    # In the stock tree the panel pins have no enabled user but panel1@0: no
    # GPIO or interrupt specifier on the pin controller, and no pin state,
    # names them anywhere else. The rt5133 on I2C5 shares GPIO15 and is
    # disabled.
    def dt_properties(node):
        return (list(dt_nodes[node]["properties"]) if dt_reader else
                subprocess.check_output(["fdtget","-p",str(args.dtb),node],text=True).splitlines())
    def dt_walk(node):
        yield node
        for child in children(node):
            yield from dt_walk(node.rstrip("/")+"/"+child)
    def dt_cells(node,prop):
        value=raw_property(node,prop)
        return list(struct.unpack(">%dI"%(len(value)//4),value)) if len(value)%4==0 else None
    def dt_enabled(node):
        parts=node.rstrip("/").split("/")
        for path in ["/".join(parts[:i]) for i in range(2,len(parts)+1)]:
            if "status" in dt_properties(path) and raw_property(path,"status") not in (b"okay\0",b"ok\0"):
                return False
        return True
    dt_all=list(dt_nodes) if dt_reader else list(dt_walk("/"))
    dt_phandles={dt_cells(n,"phandle")[0]:n for n in dt_all if "phandle" in dt_properties(n)}
    dt_pin_users=[]
    for node in dt_all:
        props=dt_properties(node)
        for prop in props:
            if not (prop.endswith(("-gpio","-gpios")) or prop in ("gpio","gpios","interrupts-extended")):
                continue
            values,i=dt_cells(node,prop) or [],0
            size="#interrupt-cells" if prop=="interrupts-extended" else "#gpio-cells"
            while i<len(values):
                if values[i]==0:
                    i+=1;continue
                provider=dt_phandles.get(values[i])
                if provider is None or size not in dt_properties(provider):
                    break  # not a phandle list
                if values[i]==pinctrl and values[i+1] in panel_pins:
                    dt_pin_users.append((node,prop,values[i+1]))
                i+=1+dt_cells(provider,size)[0]
        if "interrupts" in props and "interrupt-parent" in props and dt_cells(node,"interrupt-parent")==[pinctrl]:
            values=dt_cells(node,"interrupts")
            step=cells("/soc/pinctrl","#interrupt-cells")[0]
            dt_pin_users+=[(node,"interrupts",p) for p in values[::step] if p in panel_pins]
        if "pinmux" in props:
            dt_pin_users+=[(node,"pinmux",v>>8) for v in dt_cells(node,"pinmux") if v>>8 in panel_pins]
    assert sorted(p for n,_,p in dt_pin_users if n==panel_node)==sorted(panel_pins),dt_pin_users
    dt_other_pin_users=[u for u in dt_pin_users if u[0]!=panel_node]
    assert dt_enabled(panel_node) and not any(dt_enabled(n) for n,_,_ in dt_other_pin_users),dt_pin_users
    # SKN0 controls the backlight. The stock tree has a /charger-cooler
    # device but maps no thermal zone to it, so no ACPI zone lists BAT0.
    assert dt_enabled("/charger-cooler")
    assert raw_property("/charger-cooler", "compatible") == b"mediatek,mt6375-charger-cooler\0"
    assert cells("/charger-cooler", "#cooling-cells") == [2]
    charger_cooler = dt_cells("/charger-cooler", "phandle")[0]
    cooling_maps = [dt_cells(n, "cooling-device")[0] for n in dt_all if "cooling-device" in dt_properties(n)]
    assert cooling_maps and charger_cooler not in cooling_maps, cooling_maps
    zone_aml=[str(paths["DSDT"]),*ssdts.values()]
    out=subprocess.check_output([acpiexec,"-b","objects ThermalZone",*zone_aml],text=True,stderr=subprocess.STDOUT)
    zones=re.findall(r"^\s*(\\[\w.]+) Thermal\s",out,re.M)
    assert "\\_TZ.SKN0" in zones and len(set(zones))==len(zones),out
    zone_devices={}
    for zone in zones:
        for name in ("_TZD","_PSL"):
            out=subprocess.check_output([acpiexec,"-b","evaluate %s.%s"%(zone,name),*zone_aml],text=True,stderr=subprocess.STDOUT)
            assert not set(re.findall(r"\bAE_[A-Z_]+\b",out))-{"AE_NOT_FOUND"},out
            zone_devices[zone+"."+name]=re.findall(r"Name (\w+) Device",out)
    assert zone_devices.pop("\\_TZ.SKN0._TZD")==["GPU0"],zone_devices
    assert zone_devices.pop("\\_TZ.LTPA._TZD")==["MDM0"],zone_devices
    assert not any({"GPU0","BAT0","MDM0"}.intersection(devices) for devices in zone_devices.values()),zone_devices
    # DFBI and BLRD are checked with the display cases above. EDID is the
    # internal panel's base block, byte for byte the one Tools/panel-edid.py
    # builds from the stock timing.
    edid_tool=runpy.run_path(str(Path(__file__).resolve().parent/"Tools/panel-edid.py"))
    expected_edid=edid_tool["build_edid"]()
    _,edid_refresh=edid_tool["check"](expected_edid)
    edid_tool["check_dsi_core"](Path(__file__).resolve().parents[3])
    out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.GPU0.EDID",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out) and "[Buffer] Length 80 =" in out,out
    edid=bytes.fromhex("".join(re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)))
    assert len(edid)==128 and sum(edid)%256==0 and edid==expected_edid,(edid.hex(),expected_edid.hex())
    # SPM0 owns the shared SPM, INFRACFG_AO, TOPCKGEN and APMIXED pages and
    # GPU0 depends on it alone. MFG0, the old separate MFG_TOP owner, is gone.
    spm_regs=[owner_regs[i] for i in (0,1,3,4)]
    def owner_resource_of(device,regs,prefix="",fixtures=()):
        commands=prefix+"evaluate \\_SB.%s._CRS;evaluate \\_SB.%s._STA"%(device,device)
        out=subprocess.check_output([acpiexec,"-b",commands,str(paths["DSDT"]),*map(str,fixtures)],
                                    text=True,stderr=subprocess.STDOUT)
        assert "AE_ERROR" not in out and "AE_NOT_FOUND" not in out,out
        # acpiexec prints short buffers inline after the length.
        rows=re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)
        inline=re.findall(r"\[Buffer\] Length [0-9A-F]+ =\s*(?:0000:\s*)?((?:[0-9A-F]{2} ?)+)",out)
        resource=bytes.fromhex("".join(rows or inline))
        assert resource==b"".join(b"\x86\x09\x00\x01"+struct.pack("<II",r[1],r[3]) for r in regs)+b"\x79\x00",(device,resource.hex())
        assert re.findall(r"\[Integer\] = ([0-9A-F]+)",out)==["000000000000000F"],out
        return resource
    spm_resource=owner_resource_of("SPM0",spm_regs)
    dvfs_node="/soc/dvfsrc@10012000"
    dvfs_regs=cells(dvfs_node,"reg")
    assert dvfs_regs==[0,0x10012000,0,0x1000,0,0x10006000,0,0x1000],dvfs_regs
    assert raw_property(dvfs_node,"compatible")==b"mediatek,mt6789-dvfsrc\0"
    vcore=cells(dvfs_node+"/dvfsrc-vcore","phandle")
    for node in ("/soc/vdec@16000000","/soc/venc@17000000"):
        assert cells(node,"mmdvfs-dvfsrc-vcore-supply")==vcore
    assert len([f for f in fixed if f[1]<dvfs_regs[1]+dvfs_regs[3] and dvfs_regs[1]<f[1]+f[2]])==1
    with tempfile.TemporaryDirectory(prefix="acpi-dvfsrc-") as temp:
        fixture=Path(temp)/"DvfsrcProbe.asl"
        fixture.write_text(r'''DefinitionBlock ("", "SSDT", 2, "T70", "DVFSTEST", 1)
{
    External (\_SB.SPM0.DVOK, FieldUnitObj)
    Method (\_SB.DVTS, 1, Serialized)
    {
        Store (Arg0, \_SB.SPM0.DVOK)
    }
}
''')
        subprocess.run([iasl,str(fixture)],check=True,capture_output=True,text=True)
        ready_regs=spm_regs+[dvfs_regs[:4]]
        spm_dvfsrc_resource=owner_resource_of("SPM0",ready_regs,r"evaluate \_SB.DVTS 0x31534644;",
                                            (fixture.with_suffix(".aml"),))
        owner_resource_of("SPM0",spm_regs,r"evaluate \_SB.DVTS 0x31534645;",
                          (fixture.with_suffix(".aml"),))
    for device,expected in (("SPM0",None),("GPU0",["SPM0"]),("VCU0",["SPM0"])):
        out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.%s._DEP"%device,str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
        if expected is None:
            # The power owner itself waits for nothing.
            assert "AE_NOT_FOUND" in out,out
            continue
        assert "AE_ERROR" not in out and "AE_NOT_FOUND" not in out,out
        assert "[Package] Contains %d Elements"%len(expected) in out and re.findall(r"Name (\w+) Device",out)==expected,out
    out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.MFG0._HID",str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert "AE_NOT_FOUND" in out and "[String]" not in out,out
    assert all(b"HANA678F\0" not in data for data in tables.values())
    assert b"HANA679A\0" in tables["DSDT"]
    spm_inf=(Path(__file__).resolve().parents[3]/"Windows/MtkSpm/MtkSpm.inf").read_text()
    assert r"ACPI\HANA679A" in spm_inf
    # VCU0 is the video codec (mtkvcu): VDEC, VDEC_FMT, larb7, VENC_SYS, the
    # VENC core, SMI common, the multimedia IOMMU with its banks, GCE, larb0
    # and larb1, in the driver's order, then the VDEC, VENC, GCE and IOMMU
    # interrupts. Ranges and interrupts are the stock tree's.
    vcu_regs=cells("/soc/vcu@16000000","reg")
    assert vcu_regs==[0,0x16000000,0,0x40000,0,0x17020000,0,0x10000,0,0x17820000,0,0x10000],vcu_regs
    # The daemon's VDEC window holds every VDEC block, larb4, VDEC_SYS and
    # VDEC_FMT's view of it; VDEC_FMT's own RDMA and WDMA pages are adjacent.
    vdec_window=(vcu_regs[1],vcu_regs[3])
    fmt_regs=cells("/soc/vdec-fmt@16080000","reg")
    assert fmt_regs[:8]==[0,0x16080000,0,0x1000,0,0x16081000,0,0x1000],fmt_regs
    inner=[cells(n,"reg") for n in ("/soc/vdec@16000000","/soc/smi-larb4@1602e000","/syscon@1602f000")]+[fmt_regs[8:]]
    for reg in inner:
        for i in range(0,len(reg),4):
            assert reg[i]==reg[i+2]==0 and vdec_window[0]<=reg[i+1] and reg[i+1]+reg[i+3]<=sum(vdec_window),reg
    # VENC_SYS is the daemon's window; the core is the encoder's own, the
    # larger of the two views of it.
    venc_regs=cells("/soc/venc@17000000","reg")
    assert venc_regs==[0,0x17020000,0,0x2000,0,0x17820000,0,0x20000],venc_regs
    venc_clock_node="/syscon@17000000"
    venc_clock=cells(venc_clock_node,"reg")
    assert venc_clock==[0,0x17000000,0,0x1000],venc_clock
    assert raw_property(venc_clock_node,"compatible").split(b"\0")[0]==b"mediatek,mt6789-vencsys"
    assert cells("/soc/venc@17000000","clocks")==cells(venc_clock_node,"phandle")+[1]
    larb_regs={n:cells("/soc/smi-larb%d@%x"%(n,b),"reg") for n,b in ((7,0x17010000),(0,0x14003000),(1,0x14004000))}
    assert all(r==[0,b,0,0x1000] for r,b in zip(larb_regs.values(),(0x17010000,0x14003000,0x14004000))),larb_regs
    smi_regs=cells("/soc/smi-disp-comm@14002000","reg")
    assert smi_regs==[0,0x14002000,0,0x1000]
    iommu_nodes=["/soc/iommu@%x"%(0x14016000+0x1000*i) for i in range(5)]
    assert [cells(n,"reg") for n in iommu_nodes]==[[0,0x14016000+0x1000*i,0,0x1000] for i in range(5)]
    assert [raw_property(n,"compatible") for n in iommu_nodes]==[b"mediatek,mt6789-disp-iommu\0"]+[
        b"mediatek,common-disp-iommu-bank%d\0"%i for i in range(1,5)]
    gce_node="/soc/gce@10228000"
    gce_regs=cells(gce_node,"reg")
    assert gce_regs==[0,0x10228000,0,0x4000]
    vcu_ranges=[vdec_window,(fmt_regs[1],fmt_regs[3]+fmt_regs[7]),(0x17010000,0x1000),
                (vcu_regs[5],vcu_regs[7]),(venc_regs[5],venc_regs[7]),(smi_regs[1],smi_regs[3]),
                (0x14016000,0x1000*len(iommu_nodes)),(gce_regs[1],gce_regs[3]),
                (0x14003000,0x1000),(0x14004000,0x1000),(venc_clock[1],venc_clock[3])]
    # Level, active high (irq checks the flags); the bank interrupts are not
    # assigned until a driver handles bank faults.
    vcu_gsiv=[irq(n) for n in ("/soc/vdec@16000000","/soc/venc@17000000",gce_node,iommu_nodes[0])]
    assert vcu_gsiv==[490,374,267,335],vcu_gsiv
    bank_gsiv=[irq(n) for n in iommu_nodes[1:]]
    assert bank_gsiv==[336,337,338,339],bank_gsiv
    out=subprocess.check_output([acpiexec,"-b",";".join("evaluate \\_SB.VCU0."+m for m in ("_CRS","_CCA","_STA","_UID","_HID")),
                                 str(paths["DSDT"])],text=True,stderr=subprocess.STDOUT)
    assert not re.search(r"\bAE_[A-Z_]+\b",out),out
    vcu_resource=bytes.fromhex("".join(re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)))
    expected_vcu=b"".join(b"\x86\x09\x00\x01"+struct.pack("<II",*r) for r in vcu_ranges)
    expected_vcu+=b"".join(b"\x89\x06\x00\x01\x01"+struct.pack("<I",n) for n in vcu_gsiv)+b"\x79\x00"
    assert vcu_resource==expected_vcu,(vcu_resource.hex(),expected_vcu.hex())
    assert [int(x,16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)",out)]==[0,0xF,0],out
    assert re.findall(r'\[String\].*"(HANA[0-9A-F]+)"',out)==["HANA67C8"],out
    assert all(b"HANA67C8\0" not in data for table_id,data in tables.items() if table_id!="DSDT")
    assert tables["DSDT"].count(b"HANA67C8\0")==1
    # The IOMMU, SMI common, larb0 and larb1 serve the display too, and GCE is
    # shared on Android: no other device in any table lists any VCU0 range or
    # interrupt, GPU0 included, and the ranges do not overlap one another.
    for base,length in vcu_ranges:
        assert len([f for f in fixed if f[1]<base+length and base<f[1]+f[2]])==1,(hex(base),fixed)
    assert all(not (a[0]<b[0]+b[1] and b[0]<a[0]+a[1]) for i,a in enumerate(vcu_ranges) for b in vcu_ranges[i+1:])
    assert not any(b<g+n and g<b+l for b,l in vcu_ranges for g,n in gpu_ranges) and vcu_gsiv[3] not in mali_gsiv
    def gsiv_users(gsiv):
        return sum(len(re.findall(rb"\x89\x06\x00[\x00-\x1f]\x01"+re.escape(struct.pack("<I",gsiv)),data))
                   for data in tables.values())
    assert [gsiv_users(n) for n in vcu_gsiv]==[1]*4 and [gsiv_users(n) for n in bank_gsiv]==[0]*4
    fixed_gsiv={irq("/timer",i) for i in range(4)}|{irq("/soc/pmu"),irq("/interrupt-controller")}
    assert not fixed_gsiv&set(vcu_gsiv+bank_gsiv)
    # In the stock tree these SPIs belong to these nodes alone.
    gic=cells("/interrupt-controller","phandle")[0]
    def interrupt_parent(node):
        parts=node.rstrip("/").split("/")
        for path in ["/".join(parts[:i]) or "/" for i in range(len(parts),0,-1)]:
            if "interrupt-parent" in dt_properties(path):
                return dt_cells(path,"interrupt-parent")[0]
        return None
    spi_users={}
    for node in dt_all:
        props=dt_properties(node)
        if "interrupts" in props and interrupt_parent(node)==gic:
            values=dt_cells(node,"interrupts") or []
            for i in range(0,len(values)-3,4):
                if values[i]==0: spi_users.setdefault(values[i+1]+32,[]).append(node)
        if "interrupts-extended" in props:
            values,i=dt_cells(node,"interrupts-extended") or [],0
            while i<len(values):
                provider=dt_phandles.get(values[i])
                if provider is None or "#interrupt-cells" not in dt_properties(provider):
                    break
                if values[i]==gic and values[i+1]==0:
                    spi_users.setdefault(values[i+2]+32,[]).append(node)
                i+=1+dt_cells(provider,"#interrupt-cells")[0]
    vcu_irq_nodes=["/soc/vdec@16000000","/soc/venc@17000000",gce_node,*iommu_nodes]
    assert [spi_users.get(n) for n in vcu_gsiv+bank_gsiv]==[[n] for n in vcu_irq_nodes],{n:spi_users.get(n) for n in vcu_gsiv+bank_gsiv}
    # DVIN in VCU0, GPU0 and NTC0 returns \_SB.DVIF, which only the SSDT that
    # DevinfoAcpiDxe installs at boot defines; without it, an empty buffer.
    # The SSDT is built here from the driver's template the way the driver
    # builds it, with LK's layout: the count (220), then the words.
    assert tables["DSDT"].count(b"\x15\\\x2e_SB_DVIF\x03\x00")==1  # External (\_SB.DVIF, BuffObj)
    template_asl=Path(__file__).resolve().parent/"Drivers/DevinfoAcpiDxe/DevinfoSsdt.asl"
    devinfo=struct.pack("<I",220)+b"".join(struct.pack("<I",(0x11C10000^(i*0x9E3779B9))&0xFFFFFFFF) for i in range(220))
    static_aml=[str(paths["DSDT"]),*ssdts.values()]
    with tempfile.TemporaryDirectory(prefix="acpi-devinfo-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
        stem=str(Path(temp)/"DevinfoSsdt")
        subprocess.run([iasl,"-p",stem,str(template_asl)],capture_output=True,text=True,check=True)
        template=Path(stem+".aml").read_bytes()
        assert template[:4]==b"SSDT" and template[10:24]==b"T70PROT70DVINF" and sum(template)%256==0
        assert template[16:24].decode() not in tables
        fills=[m.start()+3 for m in re.finditer(re.escape(b"\x0b"+struct.pack("<H",len(devinfo))+b"\xa5"*len(devinfo)),template)]
        assert len(fills)==1 and fills[0]+len(devinfo)==len(template),fills
        assert template[fills[0]-11:fills[0]-5]==b"\x08DVIF\x11"
        dvif=bytearray(template)
        dvif[fills[0]:fills[0]+len(devinfo)]=devinfo
        dvif[9]=0
        dvif[9]=-sum(dvif)&0xFF
        Path(stem+"-filled.aml").write_bytes(dvif)
        dvin={}
        for device in ("VCU0","GPU0","NTC0"):
            for loaded,expected in ((static_aml,b""),(static_aml+[stem+"-filled.aml"],devinfo)):
                out=subprocess.check_output([acpiexec,"-b","evaluate \\_SB.%s.DVIN;evaluate \\_SB.DVIF"%device,*loaded],
                                            text=True,stderr=subprocess.STDOUT)
                # \_SB.DVIF itself is unresolved exactly when no SSDT defines it.
                assert set(re.findall(r"\bAE_[A-Z_]+\b",out))==(set() if expected else {"AE_NOT_FOUND"}),out
                buffers=re.findall(r"\[Buffer\] Length ([0-9A-F]+) =",out)
                assert buffers==(["%02X"%len(devinfo)]*2 if expected else ["00"]),out
                returned=bytes.fromhex("".join(re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)",out,re.M)))
                assert returned==expected*(2 if expected else 1),(device,returned[:16].hex())
                dvin.setdefault(device,[]).append(len(returned)//(2 if expected else 1))

        camera_trim_lengths = {}
        if "T70CAM" in ssdts:
            invalid = bytearray(dvif)
            invalid[fills[0]:fills[0]+4] = struct.pack("<I", 219)
            invalid[9] = 0
            invalid[9] = -sum(invalid) & 0xFF
            Path(stem+"-invalid.aml").write_bytes(invalid)
            for label, extra, expected in (("absent", [], b""),
                    ("invalid_count", [stem+"-invalid.aml"], b""),
                    ("valid", [stem+"-filled.aml"], devinfo[0x1a8:0x1a8+12])):
                out = subprocess.check_output(
                    [acpiexec, "-b", r"evaluate \_SB.CAMS.CTRM", *static_aml, *extra],
                    text=True, stderr=subprocess.STDOUT)
                assert not re.search(r"\bAE_[A-Z_]+\b", out), out
                assert re.findall(r"\[Buffer\] Length ([0-9A-F]+) =", out) == [f"{len(expected):02X}"], out
                returned = bytes.fromhex("".join(re.findall(r"\b[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)", out)))
                assert returned == expected, (label, returned.hex())
                camera_trim_lengths[label] = len(returned)
    gpio_regs = cells("/soc/pinctrl","reg")
    eint_regs = cells("/soc/apirq@1000b000","reg")
    for reg in [gpio_regs[i:i+4] for i in range(0,len(gpio_regs),4)]+[eint_regs]:
        assert reg[0] == reg[2] == 0
        assert b"\x86\x09\x00\x01"+struct.pack("<II",reg[1],reg[3]) in tables["DSDT"]
    gpio_gsiv = irq("/soc/apirq@1000b000")
    assert cells("/soc/pinctrl","gpio-ranges")[1:] == [0,0,188]
    assert tables["DSDT"].count(b"\x89\x06\x00\x09\x01"+struct.pack("<I",gpio_gsiv)) == 6
    resources = []
    for node in ("/soc/i2c@11e00000", "/soc/i2c@1101a000", "/soc/i2c@11e01000"):
        reg = cells(node,"reg")
        assert reg[0] == reg[2] == reg[4] == reg[6] == 0
        for address, length in ((reg[1],reg[3]),(reg[5],reg[7])):
            # Memory32Fixed, read/write, exactly the DTB controller/APDMA tuple.
            assert b"\x86\x09\x00\x01"+struct.pack("<II",address,length) in tables["DSDT"]
        gsiv = irq(node)
        assert b"\x89\x06\x00\x01\x01"+struct.pack("<I",gsiv) in tables["DSDT"]
        resources.append({"node":node,"registers":reg,"gsiv":gsiv})
    # Camera: the three sensor buses the boot firmware does not hand off, the
    # hub resource contract (consumed by position), and capture endpoints.
    # Derive the board resource checks from the stock tree.
    camera_acpi = None
    # Camera.asl is in AcpiTables.inf: its table must be the one checked here.
    assert ("Camera" in asl_stems) == ("T70CAM" in ssdts), ("Camera.asl table", sorted(ssdts))
    if "T70CAM" in ssdts:
        gpio_source = b"\\_SB.GPO0\0"
        def camera_memory(base, length):
            return b"\x86\x09\x00\x01" + struct.pack("<II", base, length)
        def camera_irq(gsiv):
            # Consumer, level, active high, exclusive.
            return b"\x89\x06\x00\x01\x01" + struct.pack("<I", gsiv)
        def camera_i2c(address, bus, speed=400000):
            source = ("\\_SB.%s\0" % bus).encode()
            return (b"\x8e" + struct.pack("<H", 15 + len(source)) + bytes([2, 0, 1, 2, 0, 0, 1, 6, 0]) +
                    struct.pack("<IH", speed, address) + source)
        def camera_gpio_output(pin):
            # GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly): consumer,
            # output only, exclusive, pull none, default drive, no debounce.
            name_offset = 25
            return (struct.pack("<BHBBHHBHHHBHHH", 0x8c, name_offset + len(gpio_source) - 3, 1, 1, 1, 2, 3,
                                0, 0, 23, 0, name_offset, name_offset + len(gpio_source), 0) +
                    struct.pack("<H", pin) + gpio_source)
        def function_config(pull, function, pins, vendor=b"", source=gpio_source):
            # MsftFunctionConfig as the Microsoft compiler emits it: a vendor
            # long descriptor (UUID F3D54460-111F-4A60-B8B0-9C2D2330DD2F)
            # carrying a pin function body whose flags 0x10 mean exclusive
            # consumer. Pull: 0 default, 1 up, 2 down, 3 none.
            pin_offset = 18
            name_offset = pin_offset + 2 * len(pins)
            vendor_offset = name_offset + len(source)
            body = struct.pack("<BHBHBHHBHHH", 0x8d, vendor_offset + len(vendor) - 3, 1, 0x10, pull, function,
                               pin_offset, 0, name_offset, vendor_offset, len(vendor))
            body += b"".join(struct.pack("<H", pin) for pin in pins) + source + vendor
            data = b"\x00" + bytes.fromhex("6044D5F31F11604AB8B09C2D2330DD2F") + body
            return struct.pack("<BH", 0x84, len(data)) + data
        # Known answer: a published Microsoft-compiled descriptor,
        # MsftFunctionConfig (Exclusive, PullUp, 4, "\\_SB.GPI0", 0, ResourceConsumer) { 2, 3 }.
        assert function_config(1, 4, [2, 3], source=b"\\_SB.GPI0\0") == bytes.fromhex(
            "843100006044d5f31f11604ab8b09c2d2330dd2f8d1d00011000010400120000160020"
            "000000020003005c5f53422e4750493000")

        def camera_run(command, extra=()):
            out = subprocess.check_output([acpiexec, "-b", command, str(paths["DSDT"]), *ssdts.values(), *extra],
                                          text=True, stderr=subprocess.STDOUT)
            assert not re.search(r"\bAE_[A-Z_]+\b", out), (command, out)
            return out
        def camera_bytes(out):
            rows = re.findall(r"^\s*[0-9A-F]{4}: ((?:[0-9A-F]{2} )+)", out, re.M)
            inline = re.findall(r"\[Buffer\] Length [0-9A-F]+ =\s*(?:0000:\s*)?((?:[0-9A-F]{2} ?)+)", out)
            return bytes.fromhex("".join(rows or inline))
        def camera_integers(out):
            return [int(x, 16) for x in re.findall(r"\[Integer\] = ([0-9A-F]+)", out)]
        def camera_dep(name):
            out = camera_run(r"evaluate \_SB.%s._DEP" % name)
            return re.findall(r"Name (\w+) Device", out)
        def camera_dep_optional(name):
            result = subprocess.run(
                [acpiexec, "-b", r"evaluate \_SB.%s._DEP" % name,
                 str(paths["DSDT"]), *ssdts.values()],
                capture_output=True, text=True)
            out = result.stdout + result.stderr
            missing = r"Evaluation of \_SB." + name + "._DEP failed with status AE_NOT_FOUND"
            if missing in out:
                return []
            assert not re.search(r"\bAE_[A-Z_]+\b", out), out
            return re.findall(r"Name (\w+) Device", out)
        def dt_string(node, prop):
            return raw_property(node, prop).rstrip(b"\0").decode()
        def dt_strings(node, prop):
            return [s.decode() for s in raw_property(node, prop).rstrip(b"\0").split(b"\0")]
        def pin_state(consumer, state, symbol):
            # The stock consumer's named pinctrl state and the stock symbol
            # must be the same node; returns (pin, function, node).
            index = dt_strings(consumer, "pinctrl-names").index(state)
            node = dt_string("/__symbols__", symbol)
            assert cells(consumer, "pinctrl-%d" % index) == cells(node, "phandle"), (consumer, state, node)
            pinmux, = cells(node + "/pins_cmd_dat", "pinmux")
            return pinmux >> 8, pinmux & 0xff, node + "/pins_cmd_dat"

        # Display I2C5 uses the same Windows FunctionConfig format as the camera buses.
        display_bus = dt_string("/aliases", "i2c5")
        display_wrap = "/syscon@1101B000"
        assert dt_strings(display_wrap, "compatible") == ["mediatek,mt6789-imp_iic_wrap_c", "syscon"]
        assert dt_string(display_bus, "compatible") == "mediatek,mt6983-i2c"
        assert dt_string(display_bus + "/it6151_edp@58", "compatible") == "mediatek,it6151_edp"
        assert cells(display_bus + "/it6151_edp@58", "reg") == [0x58]
        clocks5 = cells(display_bus, "clocks")
        clocks6 = cells(dt_string("/aliases", "i2c6"), "clocks")
        assert clocks5 == [cells(display_wrap, "phandle")[0], 1, *clocks6[2:]]
        assert clocks6[:2] == [clocks5[0], 2]
        assert dt_strings(display_bus, "clock-names") == ["main", "dma"]
        reg5 = cells(display_bus, "reg")
        assert reg5 == [0, 0x11017000, 0, 0x1000, 0, 0x10217400, 0, 0x80]
        assert irq(display_bus) == 181
        out = camera_run(r"evaluate \_SB.I2C5._HID;evaluate \_SB.I2C5._UID;evaluate \_SB.I2C5._CCA;evaluate \_SB.I2C5._CRS")
        assert re.findall(r'\[String\].* = "([^"]+)"', out) == ["HANA6789"]
        assert camera_integers(out) == [5, 0] and camera_dep("I2C5") == ["GPO0"]
        assert camera_bytes(out) == (camera_memory(reg5[1], reg5[3]) + camera_memory(reg5[5], reg5[7]) +
                                     camera_irq(irq(display_bus)) + function_config(0, 1, [140, 141]) + b"\x79\x00")
        # Sensor buses: alias, stock controller/APDMA tuple, GSIV and the
        # IMP_IIC_WRAP_EN gate (clk-mt6789-impen: gate shift equals clock id).
        wrap = "/syscon@11EB4000"
        assert raw_property(wrap, "compatible") == b"mediatek,mt6789-imp_iic_wrap_en\0syscon\0"
        wrap_reg = cells(wrap, "reg")
        assert wrap_reg[0] == wrap_reg[2] == 0 and wrap_reg[3] >= 0xe08
        wrap_phandle, = cells(wrap, "phandle")
        # SCL/SDA mux function 1 per the stock MT6789 pinctrl table; the stock
        # tree carries no pin state for these buses.
        bus_pins = {"I2C2": [134, 135], "I2C4": [138, 139], "I2C8": [146, 147]}
        camera_buses = {}
        for name, alias, slot in (("I2C2", "i2c2", "camera_main_two_mtk"), ("I2C4", "i2c4", "camera_sub_mtk"), ("I2C8", "i2c8", "camera_main_mtk")):
            node = dt_string("/aliases", alias)
            reg = cells(node, "reg")
            assert len(reg) == 8 and reg[0] == reg[2] == reg[4] == reg[6] == 0 and reg[3] == 0x1000 and reg[7] == 0x80
            assert raw_property(node, "compatible") == b"mediatek,mt6983-i2c\0"
            clocks = cells(node, "clocks")
            assert clocks[0] == wrap_phandle and dt_strings(node, "clock-names") == ["main", "dma"]
            gate = 1 << clocks[1]
            gsiv = irq(node)
            assert dt_string("/__symbols__", slot).rsplit("/", 1)[0] == node
            camera_buses[name] = {"node": node, "base": reg[1], "dma": reg[5], "gsiv": gsiv, "gate": gate,
                                  "pins": bus_pins[name]}
        assert [camera_buses[n]["gate"] for n in ("I2C2", "I2C4", "I2C8")] == [1, 2, 4]
        # The AML reads exactly these registers: wrapper STA/CLR, controller
        # START and APDMA EN.
        ssdt = tables["T70CAM"]
        def region(name, address, length):
            return b"\x5b\x80" + name + b"\x00\x0c" + struct.pack("<I", address) + b"\x0a" + bytes([length])
        for field, address, length in [(b"ICST", cells(display_wrap, "reg")[1] + 0xe00, 8),
                                       (b"ICS5", reg5[1] + 0x24, 2), (b"IDS5", reg5[5] + 8, 4)]:
            assert tables["DSDT"].count(region(field, address, length)) == 1
        assert ssdt.count(region(b"CWEN", wrap_reg[1] + 0xe00, 8)) == 1
        for suffix, name in ((b"2", "I2C2"), (b"4", "I2C4"), (b"8", "I2C8")):
            bus = camera_buses[name]
            assert ssdt.count(region(b"CST" + suffix, bus["base"] + 0x24, 2)) == 1
            assert ssdt.count(region(b"CDM" + suffix, bus["dma"] + 8, 4)) == 1

        # Runtime methods over simulated memory: IRDY/IRCK/IRRS with the shared
        # I2C parent-clock fixture and the camera register fixture.
        camera_cases = []
        with tempfile.TemporaryDirectory(prefix="acpi-camera-", dir=None if sys.platform == "darwin" else args.build_dir.parent) as temp:
            overlays = []
            for fixture_name in ("I2c", "Camera"):
                stem = str(Path(temp) / fixture_name)
                subprocess.run([iasl, "-p", stem, str(Path(__file__).resolve().parent / ("Tests/%sAcpiTest.asl" % fixture_name))],
                               capture_output=True, text=True, check=True)
                overlays.append(stem + ".aml")
            rate = 124800000
            for index, name in enumerate(("I2C4", "I2C8", "I2C2")):
                gate = camera_buses[name]["gate"]
                other = camera_buses["I2C8" if index == 0 else "I2C4"]["gate"]
                # (case, i2c fixture changes, wrapper and bus register changes,
                #  expected [IRDY, IRCK own, IRCK other, IRRS own, clear written, _STA own])
                busy_start = {"CIS" + name[-1]: 1}
                busy_dma = {"CID" + name[-1]: 1}
                for case, changes, camera, expected in [
                        ("live", {}, {}, [1, rate, rate, rate, 0, 15]),
                        ("other_gate_closed", {}, {"CWGT": other}, [1, rate, 0, rate, 0, 15]),
                        ("gate_closed_clear_not_reflected", {}, {"CWGT": gate | 8}, [1, 0, rate, 0, gate, 15]),
                        ("gate_closed_dma_busy", {}, {"CWGT": gate, **busy_dma}, [1, 0, rate, 0, 0, 15]),
                        ("i2c_parent_gated", {"IFG0": 0x800}, {"CWGT": gate}, [0, 0, 0, 0, 0, 0]),
                        ("apdma_clock_gated", {"IFG2": 0x80000000}, {"CWGT": gate}, [0, 0, 0, 0, 0, 0]),
                        ("unreadable_wrapper", {}, {"CWGT": 0xffffffff}, [1, 0, 0, 0, 0, 15]),
                        ("controller_busy", {}, busy_start, [1, 0, rate, 0, 0, 15]),
                        ("dma_busy", {}, busy_dma, [1, 0, rate, 0, 0, 15])]:
                    state = list(i2c_valid)
                    for field, value in changes.items():
                        state[i2c_fields.index(field)] = value
                    registers = {"CWGT": 0, "CIS2": 0, "CID2": 0, "CIS4": 0, "CIS8": 0, "CID4": 0, "CID8": 0}
                    registers.update(camera)
                    other_name = "I2C8" if index == 0 else "I2C4"
                    command = ";".join("evaluate \\_SB.TLIV %d 0x%x" % (i, value) for i, value in enumerate(state))
                    command += ";evaluate \\_SB.CSET 0x%x 0 0x%x 0x%x 0x%x 0x%x" % tuple(
                        registers[k] for k in ("CWGT", "CIS4", "CIS8", "CID4", "CID8"))
                    command += ";evaluate \\_SB.CS2T %d %d" % (registers["CIS2"], registers["CID2"])
                    command += (";evaluate \\_SB.%s.IRDY;evaluate \\_SB.%s.IRCK;evaluate \\_SB.%s.IRCK;"
                                "evaluate \\_SB.%s.IRRS;evaluate \\_SB.CWRT;evaluate \\_SB.%s._STA") % (
                                    name, name, other_name, name, name)
                    values = camera_integers(camera_run(command, overlays))
                    assert values == expected, (name, case, expected, values)
                    camera_cases.append({"bus": name, "case": case, "results": values})

        # Bus devices: identity, dependency and the complete resource template.
        bus_acpi = {}
        for uid, name in ((2, "I2C2"), (4, "I2C4"), (8, "I2C8")):
            bus = camera_buses[name]
            out = camera_run(r"evaluate \_SB.%s._HID;evaluate \_SB.%s._UID;evaluate \_SB.%s._CCA;evaluate \_SB.%s._CRS"
                             % (name, name, name, name))
            assert re.findall(r'\[String\].* = "([^"]+)"', out) == ["HANA6789"], out
            assert camera_integers(out) == [uid, 0], out
            expected = (camera_memory(bus["base"], 0x1000) + camera_memory(bus["dma"], 0x80) +
                        camera_irq(bus["gsiv"]) + function_config(0, 1, bus["pins"]) + b"\x79\x00")
            assert camera_bytes(out) == expected, (name, camera_bytes(out).hex(), expected.hex())
            assert camera_dep(name) == ["GPO0"]
            bus_acpi[name] = {"uid": uid, "node": bus["node"], "base": hex(bus["base"]), "dma": hex(bus["dma"]),
                              "gsiv": bus["gsiv"], "wrapper_gate_bit": bus["gate"].bit_length() - 1,
                              "scl_sda_function1": bus["pins"], "resource_bytes": expected.hex()}

        # Hub contract. Every pin comes from the stock consumer's own state.
        hw = "/kd-camera-hw1"
        assert raw_property(hw, "compatible") == b"mediatek,imgsensor\0"
        outputs = []
        for slot in ("cam0", "cam1"):
            for rail, symbol in (("vcama", "vcama"), ("vcamd", "vcamd"), ("vcamio", "vcamio"), ("vcamafvdd", "vcamaf")):
                pin, function, node = pin_state(hw, "%s_ldo_%s_1" % (slot, rail), "camera_pins_%s_ldo_%s_1" % (slot, symbol))
                assert function == 0 and raw_property(node, "output-high") == b""
                outputs.append((slot, rail, pin))
        # The rails are one set shared by both slots.
        rails = [pin for slot, _, pin in outputs if slot == "cam0"]
        assert rails == [pin for slot, _, pin in outputs if slot == "cam1"] == [157, 158, 159, 156]
        slot_pins = []
        for slot in ("cam0", "cam1"):
            for kind in ("pnd", "rst"):
                pin, function, node = pin_state(hw, "%s_%s1" % (slot, kind), "camera_pins_%s_%s_1" % (slot, kind))
                assert function == 0 and raw_property(node, "output-high") == b""
                slot_pins.append(pin)
        assert slot_pins == [19, 20, 17, 16]
        flash = "/flashlights_cp2155"
        assert raw_property(flash, "compatible") == b"mediatek,flashlights_cp2155\0"
        hwen, function, node = pin_state(flash, "hwen_high", "flashlights_cp2155_pins_hwen_high")
        assert function == 0 and raw_property(node, "output-high") == b"" and hwen == 154
        clocks = []
        for slot in ("cam0", "cam1"):
            pin, function, node = pin_state(hw, "%s_mclk_4mA" % slot, "camera_pins_%s_mclk_4ma" % slot)
            drive, = cells(node, "drive-strength")
            assert function == 1 and drive == 1
            clocks.append((pin, function, 0x80 | drive))
        assert [pin for pin, _, _ in clocks] == [128, 126]

        aux_node = dt_string("/__symbols__", "camera_main_two_mtk")
        assert aux_node.rsplit("/", 1)[0] == camera_buses["I2C2"]["node"]
        # The stock dispatcher node uses a placeholder address. The sensor
        # drivers probe GC6153 and GC030A at their individual addresses.
        assert cells(aux_node, "reg") == [0x10]
        aux_targets = [(0x40, "I2C2", 100000), (0x21, "I2C2", 400000)]
        aux_outputs = []
        for state, symbol, expected_pin in (
                ("cam2_pnd", "camera_pins_cam2_pnd_", 21),
                ("cam2_rst", "camera_pins_cam2_rst_", 22),
                ("cam2_ldo_vcama_", "camera_pins_cam2_ldo_vcama_", 150),
                ("cam2_ldo_vcamd_", "camera_pins_cam2_ldo_vcamd_", 151),
                ("cam2_ldo_vcamio_", "camera_pins_cam2_ldo_vcamio_", rails[2])):
            for suffix, level in (("0", "output-low"), ("1", "output-high")):
                pin, function, node = pin_state(hw, state + suffix, symbol + suffix)
                assert (pin, function) == (expected_pin, 0), (state, suffix, pin, function)
                assert raw_property(node, level) == b"", (node, level)
            aux_outputs.append(expected_pin)
        aux_gpio = aux_outputs[:-1]
        shared_dovdd = aux_outputs[-1]
        assert shared_dovdd == 159
        aux_mclk, aux_function, node = pin_state(hw, "cam2_mclk_4mA", "camera_pins_cam2_mclk_4ma")
        drive, = cells(node, "drive-strength")
        assert (aux_mclk, aux_function, drive) == (129, 1, 1)
        aux_clock = (aux_mclk, aux_function, 0x80 | drive)

        def reg_of(node):
            reg = cells(node, "reg")
            assert len(reg) == 4 and reg[0] == reg[2] == 0, (node, reg)
            return reg[1], reg[3]
        camsys = reg_of("/syscon@1a000000")
        assert raw_property("/syscon@1a000000", "compatible") == b"mediatek,mt6789-camsys_main\0syscon\0"
        larb = reg_of("/soc/smi-larb13@1a001000")
        assert cells("/soc/smi-larb13@1a001000", "mediatek,larb-id") == [13]
        seninf = [reg_of("/soc/seninf%d@%x" % (n, 0x1a004000 + (n - 1) * 0x1000)) for n in range(1, 7)]
        assert all(base == seninf[0][0] + i * 0x1000 and length == 0x1000 for i, (base, length) in enumerate(seninf))
        sub_common = reg_of("/soc/cam-smi-4x1-sub-comm0@1a00d000")
        camsv_node = "/soc/camsv4_legacy@1a094000"
        camsv = reg_of(camsv_node)
        assert camsv == (0x1a094000, 0x1000)
        assert cells(camsv_node, "iommus")[1] & 0x1ff == (13 << 5) | 8
        camsv_gsiv = irq(camsv_node)
        # The CSI receiver analog PHYs have no stock tree node; the stock
        # seninf driver maps them from SENINF_MAP_BASE_ANA.
        csi_phy = (0x11c80000, 0xc000)
        windows = [camsys, larb, (seninf[0][0], 0x6000), sub_common, csi_phy, camsv]
        assert sub_common == (0x1a00d000, 0x1000)
        sensors = [(0x36, "I2C8"), (0x10, "I2C8"), (0x21, "I2C4"), (0x36, "I2C4"), (0x10, "I2C4")]
        hub_primary = b"".join(camera_memory(*window) for window in windows) + camera_irq(camsv_gsiv)
        hub_suffix = b"".join(camera_i2c(address, bus) for address, bus in sensors)
        hub_suffix += b"".join(camera_gpio_output(pin) for pin in rails + slot_pins + [hwen])
        hub_suffix += b"".join(function_config(3, function, [pin], bytes([vendor])) for pin, function, vendor in clocks)
        # The DT node is the lens dispatcher. The OEM mainaf driver selects
        # the 7-bit actuator address at runtime after identifying the imager.
        lens_node = dt_string("/__symbols__", "camera_main_af_mtk")
        assert lens_node.rsplit("/", 1)[0] == dt_string("/aliases", "i2c8")
        assert cells(lens_node, "reg") == [0x72]
        lens_targets = [(0x0C, "I2C8"), (0x0E, "I2C8")]
        hub_suffix += b"".join(camera_i2c(address, bus) for address, bus in lens_targets)
        hub_suffix += b"".join(camera_i2c(address, bus, speed) for address, bus, speed in aux_targets)
        hub_suffix += b"".join(camera_gpio_output(pin) for pin in aux_gpio)
        hub_suffix += function_config(3, aux_function, [aux_mclk], bytes([aux_clock[2]]))
        hub = hub_primary + hub_suffix + b"\x79\x00"
        out = camera_run(r"evaluate \_SB.CAMS._HID;evaluate \_SB.CAMS._UID;evaluate \_SB.CAMS._STA;"
                         r"evaluate \_SB.CAMS._CCA;evaluate \_SB.CAMS._CRS")
        hub_hid = re.findall(r'\[String\].* = "([^"]+)"', out)
        assert hub_hid in (["HANA67AF"], ["HANA67D1"]), out
        main_isp_profile = hub_hid == ["HANA67D1"]
        assert camera_integers(out) == [0, 15, 0], out
        assert all(hid not in ssdt for hid in (b"HANA67A8\0", b"HANA67AB\0"))
        hub_dep = ["GPO0", "I2C4", "I2C8", "SPM0", "I2C2"]
        if main_isp_profile:
            hub_dep.append("VCU0")
        assert camera_dep("CAMS") == hub_dep
        dependency_graph = None
        if main_isp_profile:
            dependency_graph = {"CAMS": hub_dep}
            pending = list(hub_dep)
            while pending:
                name = pending.pop()
                if name in dependency_graph:
                    continue
                dependencies = camera_dep_optional(name)
                dependency_graph[name] = dependencies
                pending.extend(dependencies)
            assert dependency_graph["VCU0"] == ["SPM0"], dependency_graph
            assert dependency_graph["SPM0"] == [], dependency_graph
            visiting, visited = set(), set()
            def visit_dependency(name):
                assert name not in visiting, ("ACPI _DEP cycle", name, dependency_graph)
                if name in visited:
                    return
                visiting.add(name)
                for dependency in dependency_graph[name]:
                    visit_dependency(dependency)
                visiting.remove(name)
                visited.add(name)
            visit_dependency("CAMS")

        # The primary ISP template uses the stock CAM A/B windows and IRQs.
        # In native mode it moves under CAMS after its original primary list.
        native_windows = []
        native_irqs = []
        for index, raw, base, larb_base, larb_id in (
                (1, "a", 0x1a030000, 0x1a00f000, 16),
                (2, "b", 0x1a050000, 0x1a010000, 17)):
            core = f"/soc/cam{index}_legacy@{base:x}"
            inner = f"/soc/cam{index}_inner_legacy@{base + 0x8000:x}"
            clock = f"/soc/camsys_raw{raw}_legacy@{base + 0x1f000:x}"
            larb_node = f"/soc/smi-larb{larb_id}@{larb_base:x}"
            assert raw_property(core, "compatible") == f"mediatek,cam{index}_legacy\0".encode()
            assert cells(core, "mediatek,larb") == cells(larb_node, "phandle")
            assert cells(larb_node, "mediatek,larb-id") == [larb_id]
            assert cells(core, "power-domains") == cells(larb_node, "power-domains")
            native_windows.extend(reg_of(node) for node in (core, inner, clock, larb_node))
            native_irqs.append(irq(core))
        assert native_irqs == [384, 385]
        native_isp = (b"".join(camera_memory(*window) for window in native_windows) +
                      b"".join(camera_irq(vector) for vector in native_irqs) + b"\x79\x00")

        common1_node = "/soc/cam-smi-3x1-sub-comm1@1a00c000"
        common1 = reg_of(common1_node)
        assert common1 == (0x1a00c000, 0x1000), (common1_node, common1)
        cam_a = "/soc/cam1_legacy@1a030000"
        larb_a = "/soc/smi-larb16@1a00f000"
        common1_phandle, = cells(common1_node, "phandle")
        assert cells(cam_a, "mediatek,larb") == cells(larb_a, "phandle")
        assert cells(larb_a, "mediatek,smi-supply")[0] == common1_phandle
        assert common1 != sub_common and sub_common not in native_windows

        if main_isp_profile:
            owned_hub = (hub_primary + native_isp[:-2] + camera_memory(*common1) +
                         hub_suffix + b"\x79\x00")
            assert camera_bytes(out) == owned_hub, (camera_bytes(out).hex(), owned_hub.hex())
            absent = subprocess.run([acpiexec, "-b", r"evaluate \_SB.CISP._HID",
                                     str(paths["DSDT"]), *ssdts.values()],
                                    capture_output=True, text=True)
            assert "AE_NOT_FOUND" in absent.stdout + absent.stderr, absent.stdout
        else:
            owned_hub = hub
            assert camera_bytes(out) == hub, (camera_bytes(out).hex(), hub.hex())
            cisp = camera_run(r"evaluate \_SB.CISP._HID;evaluate \_SB.CISP._UID")
            assert camera_integers(cisp) == [0x020cd041], cisp  # EisaId("PNP0C02")
            assert re.findall(r'\[String\].* = "([^"]+)"', cisp) == ["T70CameraIsp"], cisp
            assert camera_bytes(camera_run(r"evaluate \_SB.CISP._CRS")) == native_isp
        assert camera_bytes(camera_run(r"evaluate \_SB.CAMS.CIRS")) == native_isp

        # No other descriptor anywhere in the namespace names a camera pin.
        def pin_census():
            uses = {}
            for table_id, data in tables.items():
                for at in range(len(data) - 25):
                    if data[at] == 0x8c and data[at + 3] == 1 and data[at + 4] in (0, 1):
                        pin_offset, = struct.unpack_from("<H", data, at + 14)
                        name_offset, = struct.unpack_from("<H", data, at + 17)
                        if data[at + name_offset:at + name_offset + len(gpio_source)] == gpio_source:
                            for p in range(pin_offset, name_offset, 2):
                                uses.setdefault(struct.unpack_from("<H", data, at + p)[0], []).append((table_id, "gpio"))
                    if data[at:at + 1] == b"\x84" and data[at + 3:at + 20] == b"\x00" + bytes.fromhex("6044D5F31F11604AB8B09C2D2330DD2F"):
                        body = at + 20
                        pin_offset, = struct.unpack_from("<H", data, body + 9)
                        name_offset, = struct.unpack_from("<H", data, body + 12)
                        for p in range(pin_offset, name_offset, 2):
                            uses.setdefault(struct.unpack_from("<H", data, body + p)[0], []).append((table_id, "function"))
            return uses
        census = pin_census()
        for pin in (140, 141):
            assert census.get(pin) == [("DSDT", "function")], (pin, census.get(pin))
        camera_outputs = rails + slot_pins + [hwen] + aux_gpio
        all_clocks = clocks + [aux_clock]
        camera_functions = [pin for pin, _, _ in all_clocks] + sum(bus_pins.values(), [])
        camera_pins = camera_outputs + camera_functions
        assert len(set(camera_pins)) == len(camera_pins)
        for pin in camera_pins:
            kind = "function" if pin in camera_functions else "gpio"
            assert census.get(pin) == [("T70CAM", kind)], (pin, census.get(pin))

        # Windows Frame Server rotates CAM0 and CAM1 using camera interface
        # properties. All three endpoints advertise zero _PLD rotation.
        endpoints = {}
        for name, hid, slot, panel, sta, rotation in (
                ("CAM0", "HANA67A9", "camera_main_mtk", 5, 15, 0),
                ("CAM1", "HANA67AA", "camera_sub_mtk", 4, 15, 0),
                ("CAM2", "HANA67B1", "camera_main_two_mtk", 5, 0, 0)):
            out = camera_run(r"evaluate \_SB.%s._HID;evaluate \_SB.%s._UID;evaluate \_SB.%s._STA;evaluate \_SB.%s._PLD"
                             % (name, name, name, name))
            assert re.findall(r'\[String\].* = "([^"]+)"', out) == [hid], out
            assert camera_integers(out) == [0, sta], out
            assert "[Package] Contains 1 Elements" in out, out
            pld = camera_bytes(out)
            assert len(pld) == 20, pld.hex()
            bits = int.from_bytes(pld, "little")
            def field(low, width):
                return (bits >> low) & ((1 << width) - 1)
            decoded = {"revision": field(0, 7), "ignore_color": field(7, 1), "user_visible": field(64, 1),
                       "dock": field(65, 1), "lid": field(66, 1), "panel": field(67, 3),
                       "rotation": field(115, 4), "vertical_offset": field(128, 16), "horizontal_offset": field(144, 16)}
            assert decoded == {"revision": 2, "ignore_color": 1, "user_visible": 1, "dock": 0, "lid": 0,
                               "panel": panel, "rotation": rotation,
                               "vertical_offset": 0xffff, "horizontal_offset": 0xffff}, (name, decoded)
            assert camera_dep(name) == ["CAMS"]
            endpoints[name] = {"hid": hid, "slot": dt_string("/__symbols__", slot), "pld": pld.hex(), **decoded}

        aux_lifecycle = [
            ("CAM2._STA", 0),
            ("CAMS.C2PR 0", 0),
            ("CAMS.C2PR 2", 0xff),
            ('CAMS.C2PR "1"', 0xff),
            ("CAM2._STA", 0),
            ("CAMS.C2PR 1", 1),
            ("CAM2._STA", 15),
            ("CAMS.C2PR 1", 1),
            ("CAMS.C2PR 0xffffffffffffffff", 0xff),
            ('CAMS.C2PR "0"', 0xff),
            ("CAM2._STA", 15),
            ("CAMS.C2PR 0", 0),
            ("CAM2._STA", 0),
            ("CAMS.C2PR 0", 0),
        ]
        out = camera_run(";".join(rf"evaluate \_SB.{method}" for method, _ in aux_lifecycle))
        assert camera_integers(out) == [result for _, result in aux_lifecycle], out
        events = re.findall(r"Received a System Notify on \[(\w+)\].*Value (0x[0-9A-Fa-f]+)", out)
        assert events == [("CAM2", "0x01"), ("CAM2", "0x01")], out

        camera_acpi = {"buses": bus_acpi, "bus_runtime_cases": camera_cases,
                       "hub": {"hid": hub_hid[0], "main_isp_profile": main_isp_profile,
                               "resource_bytes": owned_hub.hex(),
                               "memory": [[hex(base), hex(length)] for base, length in windows],
                               "gsiv": camsv_gsiv,
                               "i2c": [[hex(a), bus] for a, bus in sensors + lens_targets] +
                                      [[hex(a), bus] for a, bus, _ in aux_targets],
                               "gpio_outputs": camera_outputs,
                               "mclk_function_config": [[pin, function, hex(vendor)] for pin, function, vendor in all_clocks],
                               "DEP": hub_dep},
                       "main_isp": {"owner": "CAMS" if main_isp_profile else "CISP",
                                    "memory": [[hex(base), hex(length)] for base, length in native_windows],
                                    "gsiv": native_irqs, "resource_bytes": native_isp.hex(),
                                    "provisioning_dependency_chain":
                                        ["CAMS -> VCU0 -> SPM0"] if main_isp_profile else None,
                                    "provisioning_dependency_graph": dependency_graph,
                                    "common1_extension": [hex(common1[0]), hex(common1[1])]
                                        if main_isp_profile else None},
                       "endpoints": endpoints, "camera_pins_unique": sorted(camera_pins),
                       "rear_aux": {"stock_node": aux_node, "shared_dovdd": shared_dovdd,
                                    "probe_targets": [[hex(address), bus, speed] for address, bus, speed in aux_targets],
                                    "lifecycle": aux_lifecycle, "notifications": events},
                       "scope": "Actual AML with simulated memory and stock tree values; no device or Windows execution."}
    print(json.dumps({
        "status": "pass", "cpus": len(affinities), "platform_osc": platform_osc,
        "mpidr": [hex(x) for x in affinities], "cluster_uids": topology,
        "cpu_efficiency_classes": [data[76] for data in gicc],
        "stock_cpu_performance_domains": {
            "controller": performance_controller,
            "by_uid": [spec[1] for spec in performance_domains],
            "registers": [
                {"name": name.decode(), "base": hex(performance_registers[i*4+1]),
                 "size": performance_registers[i*4+3]} for i, name in enumerate(performance_names)
            ]},
        "cpu_frequency_acpi": {"hid": "HANA6799", "resources": [
            {"writable": bool(rw), "base": hex(base), "size": size}
            for rw, base, size in cpu_freq_resources]},
        "connectivity_acpi": connectivity_acpi,
        "table_load_order": table_order,
        "timer_gsiv": [irq("/timer", i) for i in range(4)],
        "psci": method, "dsdt_uids_evaluated": integers,
        "cpu_lpi": cpu_lpi,
        "cpu_pep_deep_states": pep_states_checked,
        "csrt_always_on_timer": csrt_check,
        "watchdog_wdat": watchdog_wdat,
        "display_readiness_cases":display_cases,
        "display_backlight_acpi":{"device":"\\_SB.GPU0","node":pwm_node,"clock_cases":backlight_cases,
                                 "physical_execution":False},
        "usb_role_profile":"auto" if usb_auto else "urs" if usb_role_profile else "legacy",
        "musb_readiness_cases":musb_cases,"musb_gate_resume_cases":musb_gate_cases,
        "musb_resource_bytes":musb_resource.hex(),
        "physical_buttons":physical_buttons,
        "mali_resources_match_dtb":{"node":mali_node,"registers":mali_regs,"irq_names":mali_names[:3],"gsiv":mali_gsiv,"unbound_irq_names":mali_names[3:],"sta_is_presence_only":True,"physical_execution":False},
        "mali_resource_bytes":mali_resource.hex(),
        "gpu_display_acpi":{"device":"\\_SB.GPU0","hid":"HANA678E","DEP":"\\_SB.SPM0",
            "memory_ranges":[[hex(b),hex(n)] for b,n in gpu_ranges],"gsiv":mali_gsiv,
            "stock_nodes":[mali_node,"/syscon@13fbf000","/soc/dispsys_config@14000000",
                           "/soc/disp_ovl0@14005000","/soc/disp_ovl0_2l@14006000","/soc/disp_rdma0@14007000",
                           *pq_nodes,dsi_node,panel_node,pwm_node],
            "ranges_overlap_other_devices":False,"dsi_gsiv_unassigned":dsi_gsiv,"MFG0_present":False,
            "panel_gpio":{"controller":"\\_SB.GPO0","roles":list(panel_roles),"pins":panel_pins,
                          "PNLG":list(pnlg),"other_acpi_users":False,
                          "other_stock_dt_users_disabled":["%s %s %d"%u for u in dt_other_pin_users]},
            "skin_zone_TZD":["\\_SB.GPU0"],"thermal_zones":zones,
            "edid_bytes":edid.hex(),"edid_refresh_hz":round(edid_refresh,4),
            "PWRAP_in_OS_resources":False,"PWRAP_runtime_broker_registers":pwrap_regs,"physical_execution":False},
        "soc_power_owner":{"device":"\\_SB.SPM0","hid":"HANA679A","registers":spm_regs,"resource_bytes":spm_resource.hex(),
                           "dvfsrc_ready_resource_bytes":spm_dvfsrc_resource.hex(),"dvfsrc_stock_registers":dvfs_regs,
                           "dependents":["\\_SB.GPU0","\\_SB.VCU0","\\_SB.WCN0"]},
        "video_codec_acpi":{"device":"\\_SB.VCU0","hid":"HANA67C8","DEP":"\\_SB.SPM0","CCA":0,
            "memory_ranges":[[hex(b),hex(n)] for b,n in vcu_ranges],"gsiv":vcu_gsiv,"bank_gsiv_unassigned":bank_gsiv,
            "stock_nodes":["/soc/vcu@16000000","/soc/vdec@16000000","/soc/vdec-fmt@16080000","/soc/venc@17000000",venc_clock_node,
                           *["/soc/smi-larb%d@%x"%(n,r[1]) for n,r in larb_regs.items()],"/soc/smi-disp-comm@14002000",
                           *iommu_nodes,gce_node],
            "ranges_overlap_other_devices":False,"gsiv_other_users":False,"resource_bytes":vcu_resource.hex(),
            "DVIN":{"devices":["\\_SB.VCU0","\\_SB.GPU0","\\_SB.NTC0"],"external":"\\_SB.DVIF BuffObj",
                    "ssdt_template":str(template_asl.relative_to(Path(__file__).resolve().parent)),
                    "ssdt_oem_table_id":"T70DVINF","ssdt_bytes":len(template),"words_offset":fills[0],
                    "returned_bytes_without_and_with_ssdt":dvin,
                    "camera_trim_returned_bytes":camera_trim_lengths}},
        "sd_acpi":sd_acpi,
        "ntc_acpi": {"hid": "HANA6794", "resources": ntc_resources, "gate_script": ntc_gate_checks,
                     "soc_critical_deci_kelvin": critical, "soc_passive_deci_kelvin": soc_passive,
                     "soc_zone_sensor": "NTC0", "lvts_reset_guard_cases": lvts_reset_guard_cases},
        "pmic_sites_acpi": pmic_bindings,
        "lvts_sites_acpi": lvts_bindings,
        "ltepa_acpi": {"hid": "HANA679C", "uid": 1, "sensor": "\\_SB.TPA1", "auxadc_channel": pa_channel},
        "skin_acpi": {"hid": "HANA679C", "sensor": "\\_SB.TSKN", "auxadc_channel": skin_channel,
                      "passive_hot_critical_deci_kelvin": skin_trips},
        "ufs_readiness_cases":ufs_cases,"ufs_resource_bytes":ufs_resource.hex(),
        "sensor_hub_acpi":{"node":scp_node,"device":"\\_SB.SNS0","hid":"HANA67A0",
                           "registers":[[hex(b),hex(n)] for b,n in scp_windows],"gsiv":scp_gsiv,"trigger":"level/high",
                           "wake_capable":True,"sharing":"ExclusiveAndWake","s0_wake_state":3,"s0_wake_device_state":"D3hot",
                           "scp_share_offsets":{"data":[hex(x) for x in scp_data],"aux":[hex(x) for x in scp_aux]},
                           "record":[hex(x) for x in scp_record],"resource_bytes":sensor_full_resource.hex(),
                           "readiness_cases":sensor_cases},
        "rtc_acpi": rtc_acpi, "pmic_wake_acpi": pmic_wake_acpi,
        "touch_readiness_cases": touch_cases, "touch_resume_cases": touch_resume_cases,
        "touch_resource_bytes":resource.hex(),
        "charger_acpi_cases": power_cases, "speaker_i2c_resource_cases": audio_cases,
        "dtb_reader": "bounded Python stock-module parser" if dt_reader else "fdtget",
        "magnetic_cover_cases":hall_cases,"magnetic_cover_polarity_cases":hall_polarity_cases,"magnetic_cover_scope":"MH248 GPIO0; virtual MMIO and AML without a GPIO OpRegion handler, no physical wake test",
        "gpio_readiness_cases": gpio_cases, "gpio_resources_match_dtb": {"gpio":gpio_regs,"eint":eint_regs,"shared_gsiv":gpio_gsiv,"logical_banks":6},
        "i2c_readiness_cases": i2c_cases, "i2c_resources_match_dtb": resources,
        "i2c_retained_readiness_cases": i2c_retained_cases,
        "display_i2c5_cases": display_bus_cases,
        "i2c_wrapper_restore_cases": i2c_restore_cases,
        "camera_acpi": camera_acpi,
        "i2c_retained_scope": "Actual AML with simulated memory. IRCK reads live state; IRRS restores only a dedicated wrapper gate under retained parents. No physical resume proof.",
        "tables": {s: {"path": str(paths[s]), "bytes": len(b),
                       "sha256": hashlib.sha256(b).hexdigest()}
                   for s,b in tables.items()}
    }, indent=2))

if __name__ == "__main__":
    main()
