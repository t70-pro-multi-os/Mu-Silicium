#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
r"""Collect and decode one round of Windows records into a single report.

The input is a Windows partition root: the partition as mounted, or a folder
holding the same files. It is only read:
    Windows/System32/config/SYSTEM[.LOG1|.LOG2]
    Windows/System32/winevt/Logs/System.evtx and Application.evtx
    WoaUpdate/Logs/*.log
Everything is written to the folder given with --out.

    woa-records.py WINDOWS_ROOT --out OUTPUT_DIR [--since YYYY-MM-DDTHH:MM]

    woa-records.py /mnt/win --out ~/scratch/woa-records-out
    woa-records.py copy-of-partition --out out --since 2026-12-12T08:00

Steps, each leaving its raw output in the output folder:
1. apply the SYSTEM transaction logs with regipy, so the hive holds what the
   last boot flushed but Windows had not yet written back -> SYSTEM-recovered
2. read the display start and power records and decode battery, idle and device records
   (decode-sensors-diag.py only reads text, so its MtkSensorsDiag value is
   written to sensors-diag-input.txt first)
3. list the Enum\ACPI\HANA* devices: driver (Service), ConfigFlags and every
   Mtk*/Hm* value under Device Parameters, binary values as the first 64
   bytes in hex -> hana-devices.txt
4. list the Enum\USB devices: parent (Properties .../000A) and the last
   arrival/removal times (Properties .../0065/0066/0067) -> usb-devices.txt
5. decode the event logs one event per line with python-evtx ->
   system-evtx.txt, application-evtx.txt, the last boot section (from
   Kernel-General 12) -> last-boot.txt, and a shutdown/sleep/crash summary
   -> events-summary.txt
6. the pnputil records in WoaUpdate/Logs/*.log as UTF-8 (they come back in
   CP949) -> pnputil-<name>.txt, their "devices with problems" parts ->
   pnputil-problems.txt

All of it is gathered into report.txt.

Needs regipy and python-evtx in the python that runs this script. To make a
venv (the same on the Mac and in the builder):
    python3 -m venv ~/teclast-t70pro/.venv
    ~/teclast-t70pro/.venv/bin/pip install regipy python-evtx
    ~/teclast-t70pro/.venv/bin/python Platforms/Teclast/t70proPkg/Tools/woa-records.py ...
See Platforms/Teclast/t70proPkg/RECOVERY-WOA.md, section 7. When the records
came from someone else, run this with python -I.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from datetime import datetime, timedelta
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
SYSTEM_HIVE = Path("Windows/System32/config/SYSTEM")
EVTX_LOGS = {
    "system": Path("Windows/System32/winevt/Logs/System.evtx"),
    "application": Path("Windows/System32/winevt/Logs/Application.evtx"),
}
PROPERTIES_GUID = "{83da6326-97a6-4088-9453-a1923f573b29}"
HEX_PREVIEW = 64
FILETIME_ZERO = datetime(1601, 1, 1)
USB_TIME_LABELS = {"0065": "last arrival (0065)", "0066": "last removal (0066)", "0067": "0067"}
# provider name suffix -> event ids for the shutdown/sleep/crash summary
SUMMARY_EVENTS = [
    ("User32", {1074}),
    ("Kernel-Power", {40, 41, 42, 107, 109, 187, 566}),
    ("Kernel-General", {12, 13}),
    ("volmgr", {45, 46}),
    ("BugCheck", {1001}),
    ("EventLog", {6008}),
]
EVENT_LINE = re.compile(r"^(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}) (\S+) (\d+)(?: |$)")
SECTION_MARK = re.compile(r"^(={2,}.*)$|^(exit code .*)$", re.MULTILINE)


def say(lines, text):
    lines.append(text)
    print(text)


def sibling(hive, suffix):
    """The hive path + suffix, matched case-insensitively among its folder."""
    wanted = (hive.name + suffix).lower()
    for name in os.listdir(hive.parent):
        if name.lower() == wanted:
            return hive.parent / name
    return None


def recover_hive(root, out, lines):
    """Apply SYSTEM.LOG1/LOG2; the recovered hive lands in the output folder."""
    hive = root / SYSTEM_HIVE
    if not hive.is_file():
        raise SystemExit(f"no {SYSTEM_HIVE} under {root}")
    recovered = out / "SYSTEM-recovered"
    logs = [p for p in (sibling(hive, ".LOG1"), sibling(hive, ".LOG2")) if p]
    if not logs:
        shutil.copyfile(hive, recovered)
        say(lines, "no SYSTEM.LOG1/LOG2 next to the hive; the hive alone is the recovered copy")
        return recovered
    try:
        from regipy.recovery import apply_transaction_logs
    except ImportError:
        raise SystemExit("applying the transaction logs needs regipy (pip install regipy)")
    try:
        apply_transaction_logs(str(hive), str(logs[0]),
                               str(logs[1]) if len(logs) > 1 else None, str(recovered))
        say(lines, f"applied {len(logs)} transaction log(s) -> SYSTEM-recovered")
    except Exception as error:
        shutil.copyfile(hive, recovered)
        say(lines, f"the transaction logs could not be applied "
                   f"({type(error).__name__}: {error}); the hive alone is the recovered copy")
    return recovered


def open_hive(path):
    try:
        from regipy.registry import RegistryHive
    except ImportError:
        raise SystemExit("reading the hive needs regipy (pip install regipy)")
    return RegistryHive(str(path))


def current_set(hive):
    current = 1
    try:
        for v in hive.get_key("\\Select").iter_values(trim_values=False):
            if v.name == "Current" and isinstance(v.value, int):
                current = v.value
    except Exception:
        pass
    return f"ControlSet{current:03d}"


def render_value(value):
    if isinstance(value, (bytes, bytearray)):
        shown = bytes(value[:HEX_PREVIEW]).hex()
        return f"REG_BINARY {len(value)} bytes, first {min(len(value), HEX_PREVIEW)}: {shown}"
    if isinstance(value, int):
        return f"{value:#x} ({value})"
    if isinstance(value, datetime):
        return value.strftime("%Y-%m-%d %H:%M:%S") + " UTC"
    if isinstance(value, list):
        return ", ".join(render_value(item) for item in value)
    return str(value)


def filetime_text(value):
    if isinstance(value, (bytes, bytearray)) and len(value) == 8:
        ticks = struct.unpack_from("<Q", value)[0]
        value = FILETIME_ZERO + timedelta(microseconds=ticks / 10)
    return render_value(value)


def device_parameters(hive, base, lines, sensors):
    """Lines for Device Parameters (and its subkeys); returns MtkSensorsDiag bytes."""
    try:
        dp = hive.get_key(base + "\\Device Parameters")
    except Exception:
        lines.append("  Device Parameters: none")
        return sensors
    lines.append("  Device Parameters:")
    for v in sorted(dp.iter_values(trim_values=False), key=lambda v: v.name):
        lines.append(f"    {v.name}: {render_value(v.value)}")
        if v.name == "MtkSensorsDiag" and isinstance(v.value, (bytes, bytearray)):
            sensors = bytes(v.value)
    for sub in dp.iter_subkeys():
        values = sorted(sub.iter_values(trim_values=False), key=lambda v: v.name)
        if not values:
            continue
        lines.append(f"  Device Parameters\\{sub.name}:")
        for v in values:
            lines.append(f"    {v.name}: {render_value(v.value)}")
            if v.name == "MtkSensorsDiag" and isinstance(v.value, (bytes, bytearray)):
                sensors = bytes(v.value)
    return sensors


# Windows/MtkDisplay/bdd.hxx. A successful StartDevice return and the
# subsequent device-manager status describe different points in time.
DISPLAY_START = struct.Struct("<10IQ4I2Q4IQI")
DISPLAY_POWER = struct.Struct("<16IQ4IQ4I")
START_STEPS = ("none", "busy", "parameters", "device-info", "check-first",
               "acquire-post", "check-second", "handoff-changed",
               "post-mismatch", "map", "clear")
POWER_EVENTS = {1: "adapter", 2: "monitor", 3: "visibility"}


def display_step(step):
    if step == 0xff:
        return "done"
    return START_STEPS[step] if step < len(START_STEPS) else f"unknown-{step}"


def display_start(blob):
    if not isinstance(blob, (bytes, bytearray)) or len(blob) != DISPLAY_START.size:
        return "MtkDisplayStart invalid size"
    (version, size, step, status, check, check_status, width, height, pitch, fmt,
     base, target, acpi, ready, revision, dfbi_base, region, dw, dh, dp,
     dfbi_fmt, _, starts) = DISPLAY_START.unpack(blob)
    if version != 1 or size != DISPLAY_START.size:
        return f"MtkDisplayStart unsupported header version={version} size={size}"
    return (f"MtkDisplayStart starts={starts} step={display_step(step)} status={status:#010x} "
            f"check={check:#x}/{check_status:#010x}\n"
            f"  POST {width}x{height} pitch={pitch} base={base:#x} format={fmt:#x} "
            f"target={target:#x} acpi={acpi:#x}\n"
            f"  DFBI {dw}x{dh} pitch={dp} base={dfbi_base:#x} size={region} "
            f"format={dfbi_fmt:#x} ready={ready} revision={revision}")


def display_power(blob):
    if not isinstance(blob, (bytes, bytearray)) or len(blob) != 8 * DISPLAY_POWER.size:
        return ["MtkDisplayPower invalid size"]
    entries = []
    for slot, row in enumerate(DISPLAY_POWER.iter_unpack(blob)):
        version, seq = row[:2]
        if seq == 0:
            continue
        if version != 1 or (seq - 1) % 8 != slot:
            return [f"MtkDisplayPower invalid slot={slot} version={version} sequence={seq}"]
        entries.append(row)
    if not entries:
        return ["MtkDisplayPower no events"]
    # The sequence is an unsigned 32-bit counter. A wrapped log retains
    # adjacent sequence numbers apart from the unused zero entry.
    newest = entries[0][1]
    for row in entries:
        if 0 < ((row[1] - newest) & 0xffffffff) < 0x80000000:
            newest = row[1]
    lines = ["MtkDisplayPower (oldest first, may predate the latest start)"]
    for row in sorted(entries, key=lambda r: (newest - r[1]) & 0xffffffff, reverse=True):
        (_, seq, event, requested, action, adapter, monitor, flags, status,
         step, check, check_status, post_status, width, height, pitch, base,
         dw, dh, dp, fmt, dfbi_base, presents, deferred, dropped, restored) = row
        kind = POWER_EVENTS.get(event, f"unknown-{event}")
        lines.append(f"  #{seq} {kind} requested={requested} action={action} "
                     f"adapter={adapter} monitor={monitor} flags={flags:#x} ready={flags & 1} "
                     f"resume={status:#010x} step={display_step(step)} presents={presents} "
                     f"deferred={deferred} dropped={dropped} restored={restored}")
        if step:
            lines.append(f"    check={check:#x}/{check_status:#010x} "
                         f"DFBI {dw}x{dh} pitch={dp} base={dfbi_base:#x}")
        if step >= 6:
            lines.append(f"    POST {post_status:#010x} {width}x{height} pitch={pitch} "
                         f"base={base:#x} format={fmt:#x}")
    return lines


def service_values(hive, name):
    try:
        key = hive.get_key(f"\\{current_set(hive)}\\Services\\{name}")
        return {v.name: v.value for v in key.iter_values(trim_values=False)}
    except Exception as error:
        return {"error": type(error).__name__}


def survey_display(hive):
    values = {k.casefold(): v for k, v in service_values(hive, "MtkDisplay").items()}
    if "error" in values:
        return [f"MtkDisplay service unavailable ({values['error']})"]
    lines = [display_start(values["mtkdisplaystart"]) if "mtkdisplaystart" in values
             else "MtkDisplayStart absent"]
    lines.extend(display_power(values["mtkdisplaypower"]) if "mtkdisplaypower" in values
                 else ["MtkDisplayPower absent"])
    return lines


def idle_input(hive):
    """Build the existing decoder's text input from just the idle values."""
    values = service_values(hive, r"MtkCpu\Parameters")
    lines = []
    for name, value in sorted(values.items()):
        if not re.fullmatch("DeepIdle[A-Za-z]+", name):
            continue
        if isinstance(value, int) and 0 <= value <= 0xffffffff:
            lines.append(f'"{name}"=dword:{value:08x}')
        elif isinstance(value, (bytes, bytearray)) and name in ("DeepIdleSession", "DeepIdlePrevious"):
            lines.append(f'"{name}"=hex:{value.hex(",")}')
    return lines


def survey_hana(hive):
    """(lines, sensor bytes, device count) for every Enum ACPI HANA* instance."""
    cs = current_set(hive)
    lines, sensors, count = [], None, 0
    try:
        acpi = hive.get_key(f"\\{cs}\\Enum\\ACPI")
    except Exception:
        return [f"{cs}\\Enum\\ACPI not found"], None, 0
    for family in acpi.iter_subkeys():
        if not family.name.upper().startswith("HANA"):
            continue
        for inst in family.iter_subkeys():
            count += 1
            values = {v.name: v for v in inst.iter_values(trim_values=False)}
            lines.append(f"{cs}\\Enum\\ACPI\\{family.name}\\{inst.name}")
            lines.append(f"  Service: {values['Service'].value if 'Service' in values else '-'}")
            flags = values.get("ConfigFlags")
            if flags is not None and isinstance(flags.value, int):
                lines.append(f"  ConfigFlags: {flags.value:#x}")
            else:
                lines.append("  ConfigFlags: -")
            sensors = device_parameters(hive, f"\\{cs}\\Enum\\ACPI\\{family.name}\\{inst.name}",
                                        lines, sensors)
            lines.append("")
    return lines, sensors, count


def survey_usb(hive):
    """(lines, device count) for every Enum USB instance."""
    cs = current_set(hive)
    lines, count = [], 0
    try:
        usb = hive.get_key(f"\\{cs}\\Enum\\USB")
    except Exception:
        return [f"{cs}\\Enum\\USB not found"], 0
    for dev in usb.iter_subkeys():
        for inst in dev.iter_subkeys():
            count += 1
            base = f"\\{cs}\\Enum\\USB\\{dev.name}\\{inst.name}"
            lines.append(base.lstrip("\\"))
            parent, times = None, {}
            try:
                props = hive.get_key(base + "\\Properties\\" + PROPERTIES_GUID)
            except Exception:
                props = None
            if props is not None:
                for sub in props.iter_subkeys():
                    vals = list(sub.iter_values(trim_values=False))
                    if not vals:
                        continue
                    if sub.name == "000A":
                        parent = render_value(vals[0].value)
                    elif sub.name in USB_TIME_LABELS:
                        times[sub.name] = filetime_text(vals[0].value)
            lines.append(f"  parent: {parent or '-'}")
            for key, label in USB_TIME_LABELS.items():
                if key in times:
                    lines.append(f"  {label}: {times[key]}")
            lines.append("")
    return lines, count


def run_diag_tools(hive_path, out, sensors, lines, idle):
    plans = [
        ("decode-usb-diag.py", ["--hive", str(hive_path)]),
        ("decode-input-diag.py", ["--hive", str(hive_path)]),
        ("decode-audio-diag.py", ["--hive", str(hive_path)]),
        ("decode-buttons-diag.py", ["--hive", str(hive_path)]),
        ("decode-camera-diag.py", ["--hive", str(hive_path)]),
        ("decode-battery-diag.py", ["--hive", str(hive_path)]),
    ]
    if idle:
        export = out / "idle-input.reg.txt"
        export.write_text("Windows Registry Editor Version 5.00\n\n" + "\n".join(idle) + "\n", encoding="utf-8")
        decoder = TOOLS.parents[3] / "Windows/MtkCpu/decode-idle-record.py"
        plans.append((decoder, [str(export)]))
    else:
        say(lines, "no deep idle record under MtkCpu parameters")
    if sensors is not None:
        sample = out / "sensors-diag-input.txt"
        sample.write_text(sensors.hex() + "\n", encoding="ascii")
        plans.append(("decode-sensors-diag.py", [str(sample)]))
    else:
        say(lines, "no MtkSensorsDiag value under the HANA devices; decode-sensors-diag.py skipped")
    results = []
    for tool, args in plans:
        name = Path(tool).with_suffix(".txt").name
        with open(out / name, "wb") as fh:
            done = subprocess.run([sys.executable, "-I", str(TOOLS / tool), *args],
                                  stdout=fh, stderr=subprocess.PIPE)
        error = done.stderr.decode("utf-8", "replace").strip()
        if error:
            with open(out / name, "a", encoding="utf-8") as fh:
                fh.write(f"\n[stderr]\n{error}\n")
        results.append((name, done.returncode))
        say(lines, f"{tool}: exit {done.returncode} -> {name}")
    return results


def decode_evtx(root, out, since, lines):
    texts = {}
    for name, rel in EVTX_LOGS.items():
        src = root / rel
        if not src.is_file():
            say(lines, f"{rel}: not present")
            continue
        dst = out / f"{name}-evtx.txt"
        argv = [sys.executable, str(TOOLS / "evtx2txt.py"), str(src)]
        if since:
            argv += ["--since", since]
        with open(dst, "wb") as fh:
            done = subprocess.run(argv, stdout=fh, stderr=subprocess.PIPE)
        error = done.stderr.decode("utf-8", "replace").strip()
        events = sum(1 for _ in open(dst, encoding="utf-8", errors="replace"))
        detail = f"exit {done.returncode}, {events} events"
        say(lines, f"{rel}: {detail} -> {dst.name}" + (f"; stderr: {error[:200]}" if error else ""))
        if done.returncode == 0:
            texts[name] = dst
    return texts


def event_summary(texts, out):
    buckets = {name: [] for name, _ in SUMMARY_EVENTS}
    for log, path in sorted(texts.items()):
        for line in open(path, encoding="utf-8", errors="replace"):
            m = EVENT_LINE.match(line)
            if not m:
                continue
            provider, event_id = m.group(2), int(m.group(3))
            for name, ids in SUMMARY_EVENTS:
                if provider.lower().endswith(name.lower()) and event_id in ids:
                    buckets[name].append(f"[{log}] {line.rstrip()}")
                    break
    parts = []
    for name, _ in SUMMARY_EVENTS:
        if buckets[name]:
            parts.append(name)
            parts.extend("  " + row for row in buckets[name])
    text = "\n".join(parts) if parts else "(no shutdown/sleep/crash events)"
    (out / "events-summary.txt").write_text(text + "\n", encoding="utf-8")
    return text


def last_boot(texts, out):
    path = texts.get("system")
    if not path:
        return "system.evtx was not decoded"
    rows = open(path, encoding="utf-8", errors="replace").read().splitlines()
    start = 0
    for i, row in enumerate(rows):
        m = EVENT_LINE.match(row)
        if m and m.group(2).lower().endswith("kernel-general") and m.group(3) == "12":
            start = i
    head = f"from {rows[start]}" if start else "no Kernel-General 12 event; the whole log"
    body = "\n".join(rows[start:]) + "\n"
    (out / "last-boot.txt").write_text(head + "\n" + body, encoding="utf-8")
    return f"{head} ({len(rows) - start} events)"


def decode_record(data):
    """The WoaUpdate logs come back in mixed encodings; UTF-8 when valid, else CP949."""
    for encoding in ("utf-8-sig", "cp949"):
        try:
            return data.decode(encoding)
        except UnicodeDecodeError:
            continue
    return data.decode("cp949", "replace")


def pnputil_problems(root, out, lines):
    folder = root / "WoaUpdate" / "Logs"
    if not folder.is_dir():
        say(lines, "WoaUpdate/Logs: not present")
        return ""
    parts, converted = [], 0
    for src in sorted(folder.glob("*.log")):
        text = decode_record(src.read_bytes())
        (out / f"pnputil-{src.name}.txt").write_text(text, encoding="utf-8")
        converted += 1
        for m in re.finditer(r"^.*devices with problems.*$", text, re.IGNORECASE | re.MULTILINE):
            rest = text[m.start():]
            stop = SECTION_MARK.search(rest, len(m.group(0)))
            part = rest[:stop.start()] if stop else rest
            parts.append(f"--- {src.name} ---\n" + part.rstrip() + "\n")
    text = "\n".join(parts) if parts else "(no devices-with-problems section in the WoaUpdate logs)"
    (out / "pnputil-problems.txt").write_text(text + "\n", encoding="utf-8")
    say(lines, f"{converted} WoaUpdate log(s) converted to UTF-8 -> pnputil-<name>.txt; "
               "problem devices -> pnputil-problems.txt")
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("root", help="Windows partition root (mounted, or a folder with the same files)")
    parser.add_argument("--out", required=True, help="output folder; the input is never written to")
    parser.add_argument("--since", help="decode only events at or after YYYY-MM-DDTHH:MM")
    args = parser.parse_args()
    root = Path(args.root).expanduser()
    out = Path(args.out).expanduser()
    os.makedirs(out, exist_ok=True)

    notes = [f"input: {root}", f"output: {out}"]
    hive = recover_hive(root, out, notes)
    reader = open_hive(hive)
    hana_lines, sensors, hana_count = survey_hana(reader)
    (out / "hana-devices.txt").write_text("\n".join(hana_lines) + "\n", encoding="utf-8")
    usb_lines, usb_count = survey_usb(reader)
    (out / "usb-devices.txt").write_text("\n".join(usb_lines) + "\n", encoding="utf-8")
    say(notes, f"{hana_count} HANA device(s) -> hana-devices.txt, "
               f"{usb_count} USB device(s) -> usb-devices.txt")
    display = survey_display(reader)
    (out / "display.txt").write_text("\n".join(display) + "\n", encoding="utf-8")
    results = run_diag_tools(hive, out, sensors, notes, idle_input(reader))
    texts = decode_evtx(root, out, args.since, notes)
    summary_text = event_summary(texts, out)
    boot_text = last_boot(texts, out)
    pnputil_text = pnputil_problems(root, out, notes)

    report = [f"# Windows records: {root}", "", "## notes"]
    report.extend("- " + n for n in notes)
    report.append("")
    report.append("## MtkDisplay startup and power events")
    report.extend(display)
    report.append("## Device diagnostics")
    for name, rc in results:
        report.append(f"### {name} (exit {rc})")
        report.append((out / name).read_text(encoding="utf-8", errors="replace"))
    report.append("## Enum\\ACPI\\HANA* devices")
    report.extend(hana_lines)
    report.append("## Enum\\USB devices")
    report.extend(usb_lines)
    report.append("## event logs")
    report.append("shutdown/sleep/crash summary (events-summary.txt):")
    report.append(summary_text)
    report.append("last boot (last-boot.txt):")
    report.append(boot_text)
    report.append("## pnputil problem devices (pnputil-problems.txt)")
    report.append(pnputil_text)
    (out / "report.txt").write_text("\n".join(report) + "\n", encoding="utf-8")
    print(f"report: {out / 'report.txt'}")


if __name__ == "__main__":
    main()

