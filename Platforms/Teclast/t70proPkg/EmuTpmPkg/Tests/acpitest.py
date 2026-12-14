# SPDX-License-Identifier: BSD-2-Clause-Patent
"""acpiexec test of the emulated TPM's SSDT (Silicium-ACPI .../t70pro/Tpm.asl).

acpiexec cannot run the PlatformRtMechanism region (its PRM debug print
overflows a stack buffer), so the one store to that region is replaced by
a call to the test double TPRM in Acpi/TpmAcpiTest.asl. Everything else in
the table runs as written.
"""
from pathlib import Path
import re
import subprocess

HERE = Path(__file__).resolve().parent
REPO = next(p for p in HERE.parents if (p / "Mu_Basecore").exists() and (p / "Platforms").is_dir())
TPM_ASL = REPO / "Silicium-ACPI/Platforms/Teclast/t70pro/Tpm.asl"
TRANSPORT = "Local1 = (PRMF = Local0)"


def compile_asl(source, out):
    result = subprocess.run(["iasl", "-p", str(out.with_suffix("")), str(source)],
                            capture_output=True, text=True)
    errors = re.search(r"Compilation successful\. 0 Errors, 0 Warnings", result.stdout)
    if result.returncode != 0 or not errors:
        raise RuntimeError(result.stdout + result.stderr)
    return out


def run(work):
    """Return (failed checks, store notifications, acpiexec output)."""
    work.mkdir(parents=True, exist_ok=True)
    text = TPM_ASL.read_text()
    if text.count(TRANSPORT) != 1:
        raise RuntimeError(f"{TPM_ASL}: expected one '{TRANSPORT}'")
    text = text.replace(TRANSPORT, "Local1 = \\TPRM (Local0)")
    text = text.replace("{\n", "{\n    External (\\TPRM, MethodObj)\n", 1)
    (work / "tpm.asl").write_text(text)
    tpm = compile_asl(work / "tpm.asl", work / "tpm.aml")
    test = compile_asl(HERE / "Acpi/TpmAcpiTest.asl", work / "test.aml")
    result = subprocess.run(["acpiexec", "-b", "execute \\MAIN", str(tpm), str(test)],
                            capture_output=True, text=True, timeout=120)
    output = result.stdout + result.stderr
    match = re.search(r"Evaluation of \\MAIN returned object .*?\n\s+\[Integer\] = ([0-9A-Fa-f]+)", output)
    failed = int(match.group(1), 16) if match else None
    notifies = len(re.findall(r"Notify.*\[TPMS\].*0x80", output))
    return failed, notifies, output
