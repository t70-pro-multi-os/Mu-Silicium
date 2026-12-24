#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Execute the production wireless SSDTs in ACPICA (no hardware/Windows claim)."""

import argparse
from collections import Counter, deque
import hashlib
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[5]
SOURCES = ROOT / "Silicium-ACPI/Platforms/Teclast/t70pro"
TABLES = ("Connectivity", "RadioWlan", "RadioBtif", "WirelessReady")
RADIOS = ("WLN0", "BTI0")  # bits 0 and 1 of the WLRD and WLCL masks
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


def contract(state, method, arg):
    """What WCN0 promises: the next state, the result, the radios sent a Device Check.

    WLRD publishes and WLCL withdraws the radios in a mask. _STA of a radio is 0x0F
    while it is published, but reports each withdrawal once whatever followed it.
    """
    ready, leaving = state
    if method == "_STA":
        if leaving & arg:
            return (ready, leaving ^ arg), 0, ready & arg
        return state, 15 if ready & arg else 0, 0
    if arg > 3:
        return state, (1 << 64) - 1, 0
    changed = arg & (~ready if method == "WLRD" else ready)
    ready ^= changed
    return (ready, leaving | (changed if method == "WLCL" else 0)), ready, changed


def check_enumeration():
    """With no Device Check pending, Windows shows exactly the published radios.

    It takes any number of pending checks as one, decides by the first _STA read of
    an enumeration and finishes a removal before the next one. It also reads _STA a
    second time and for power, capability and state requests: only if such a read
    and WLRD both precede the enumeration does a withdrawn device stay.
    """
    # Gate, published, check pending, PDO, another _STA read since the last WLCL.
    states = [((0, 0), False, False, None, False)]
    for state, published, pending, pdo, read in states:
        assert pending or pdo == ("live" if published else None), (state, published, pdo)
        for call in ("WLRD", "WLCL", "read") + ("enumerate",) * pending:
            after, result, check = contract(state, call if call[0] == "W" else "_STA", 1)
            if call == "enumerate":
                assert read or not (result and pdo == "withdrawn"), "the withdrawn device never left"
                step = after, published, bool(check), "live" if result else None, False
            else:
                gone = call == "WLCL" and published
                step = (after, call == "WLRD" or published and not gone, pending or bool(check),
                        "withdrawn" if pdo and gone else pdo, not gone and (read or call == "read"))
            if step not in states:
                states.append(step)
    print("PASS enumeration model:", len(states), "states")


def every_transition():
    """Calls that take each transition of the gate at least once from a cold boot."""
    calls = [(m, a) for m in ("WLRD", "WLCL") for a in range(5)] + [("_STA", 1), ("_STA", 2)]
    state, done, path = (0, 0), set(), []
    while True:
        reach, queue = {state: []}, deque([state])
        while queue:
            at = queue.popleft()
            fresh = next((c for c in calls if (at, c) not in done), None)
            if fresh:
                break
            for call in calls:
                to = contract(at, *call)[0]
                if to not in reach:
                    reach[to] = reach[at] + [call]
                    queue.append(to)
        else:
            return path
        done.add((at, fresh))
        path += reach[at] + [fresh]
        state = contract(at, *fresh)[0]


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

    def execute(name, ops):
        # Commands go through stdin: acpiexec -b takes at most 1023 characters.
        result = subprocess.run([a.acpiexec, *files], input="\n".join([*ops, "quit", ""]),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (out / (name + ".txt")).write_text(result.stdout)
        result.check_returncode()
        return ([int(v, 16) for v in re.findall(r"\[Integer\]\s*=\s*([0-9a-fA-F]+)", result.stdout)],
                re.findall(r"Received a System Notify on \[(WLN0|BTI0)\].*?Value 0x01", result.stdout))

    # A driver set that knows only WLRD.
    sta = [r"execute \_SB.WLN0._STA", r"execute \_SB.BTI0._STA"]
    gate = r"execute \_SB.WCN0.WLRD "
    for first, second, ready, notify in (
        (1, 2, [15, 0], ["WLN0", "BTI0"]),
        (2, 1, [0, 15], ["BTI0", "WLN0"]),
    ):
        ops = [r"execute \_SB.WCN0._STA", *sta, gate + "4", *sta,
               gate + str(first), *sta, gate + str(first),
               gate + str(second), *sta, gate + "0", *sta]
        seen, notices = execute(f"aml-order-{first}", ops)
        want = [15, 0, 0, (1 << 64) - 1, 0, 0, first, *ready, first, 3, 15, 15, 3, 15, 15]
        assert seen == want, (first, seen, want)
        assert notices == notify, (first, notices, notify)
        print(f"PASS order {first},{second}: one Device Check for each newly ready device")

    check_enumeration()
    state, ops, want, checks = (0, 0), [], [], Counter()
    path = every_transition()
    for method, arg in path:
        state, result, check = contract(state, method, arg)
        ops.append(rf"execute \_SB.{RADIOS[arg - 1]}._STA" if method == "_STA"
                   else rf"execute \_SB.WCN0.{method} {arg}")
        want.append(result)
        checks.update(r for i, r in enumerate(RADIOS) if check >> i & 1)
    # acpiexec delivers a Notify in its own thread: end with calls that send none.
    seen, notices = execute("aml-gate", ops + [r"execute \_SB.WCN0._STA"] * 10)
    assert seen == want + [15] * 10, [x for x in zip(path, seen, want) if x[1] != x[2]][:3]
    assert Counter(notices) == checks, (Counter(notices), checks)
    print("PASS gate:", len(path), "calls,", dict(checks), "Device Checks")


if __name__ == "__main__":
    run()

