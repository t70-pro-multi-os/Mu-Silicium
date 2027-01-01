#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the pinned DarwinBoot with the T70 exception-level handoff."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from xnu_paths import OUT

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
DRIVER = REPO.parent / "xnu-sources/DarwinBoot/DarwinBootPkg/Driver"
BRIDGE = HERE / "T70DarwinEntry.S"


def replace_one(text, old, new):
    if text.count(old) != 1:
        raise ValueError("The pinned DarwinBoot integration point changed: " + old)
    return text.replace(old, new, 1)


def build(command):
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="darwinboot-", dir=OUT) as build_input:
        overlay = Path(build_input) / "DarwinBootPkg/Driver"
        overlay.mkdir(parents=True)
        for header in DRIVER.glob("*.h"):
            (overlay / header.name).symlink_to(header)
        (overlay / BRIDGE.name).symlink_to(BRIDGE)

        inf = (DRIVER / "DarwinBoot.inf").read_text()
        inf = replace_one(inf, "  Entry.S\n", "  Entry.S\n  T70DarwinEntry.S\n")
        (overlay / "DarwinBoot.inf").write_text(inf)

        loader = (DRIVER / "DarwinBoot.c").read_text()
        loader = replace_one(loader, "UINT64 EFIAPI DarwinCurrentEl (VOID);",
                             "UINT64 EFIAPI DarwinCurrentEl (VOID);\n"
                             "BOOLEAN EFIAPI T70DarwinHandoffAllowed (VOID);\n"
                             "BOOLEAN EFIAPI T70DarwinPauthAvailable (VOID);")
        loader = replace_one(loader, "(DarwinCurrentEl () != 4)",
                             "(!T70DarwinHandoffAllowed ())")
        parse_anchor = "Status = ParseKernel (Image, ImageSize, &Kernel);\n  if (EFI_ERROR (Status)) { goto Fail; }"
        loader = replace_one(loader, parse_anchor,
                             parse_anchor + "\n  if (((U32 ((CONST UINT8 *)Image + 8) & 0xffffff) == 2) &&"
                             " !T70DarwinPauthAvailable ()) {\n"
                             "    Status = EFI_UNSUPPORTED;\n    goto Fail;\n  }")
        # VMA2 filesets have separate collection and com.apple.kernel entry PCs.
        # ParseKernelHeader validates each PC against executable mapped segments.
        loader = replace_one(loader, "if (EFI_ERROR (Status) || (Member.Entry != Kernel->Entry)) { return EFI_LOAD_ERROR; }",
                             "if (EFI_ERROR (Status)) { return EFI_LOAD_ERROR; }")
        # Fileset root/member subtype capability bits may differ on arm64e.
        loader = replace_one(loader, "(U32 (Data + Header + 8) != U32 (Data + 8))",
                             "((U32 (Data + Header + 8) & 0x00ffffff) != (U32 (Data + 8) & 0x00ffffff))")
        # The outer fileset entry is the handoff PC. A member PC may carry auth bits.
        loader = replace_one(loader, "if (!Executable || (Kernel->Entry & 3) ||",
                             "if (((Header == 0) && !Executable) || (Kernel->Entry & 3) ||")
        loader = replace_one(loader, "Status = ParseKernel (Image, ImageSize, &Kernel);\n  if (EFI_ERROR (Status)) { goto Fail; }",
                             "Status = ParseKernel (Image, ImageSize, &Kernel);\n  Print (L\"DARWINBOOT: ParseKernel returned %r\\n\", Status);\n  if (EFI_ERROR (Status)) { goto Fail; }")
        loader = replace_one(loader, "Status = ParseKernelHeader (Data, Size, 0, Kernel);\n  if (EFI_ERROR (Status) || (U32 (Data + 12) != 12)) { return Status; }",
                             "Status = ParseKernelHeader (Data, Size, 0, Kernel);\n  if (EFI_ERROR (Status)) { Print (L\"DARWINBOOT: fileset root parse failed %r\\n\", Status); return Status; }\n  if (U32 (Data + 12) != 12) { return Status; }")
        loader = loader.replace("if (!Covered) { return EFI_LOAD_ERROR; }",
                                "if (!Covered) { Print (L\"DARWINBOOT: fileset coverage failed\\n\"); return EFI_LOAD_ERROR; }")
        loader = replace_one(loader, "Status = ParseKernelHeader (Data, Size, Header, &Member);\n        if (EFI_ERROR (Status)) { return EFI_LOAD_ERROR; }",
                             "Status = ParseKernelHeader (Data, Size, Header, &Member);\n        if (EFI_ERROR (Status)) { Print (L\"DARWINBOOT: com.apple.kernel parse failed %r\\n\", Status); return EFI_LOAD_ERROR; }")
        loader = replace_one(loader, '    Print (L"DARWINBOOT: unsupported inputs or exception level; firmware retained\\n");',
                             '    Print (L"DARWINBOOT: unsupported inputs or EL%u boot state; firmware retained\\n",\n'
                             '           (UINT32)(DarwinCurrentEl () >> 2));\n'
                             '    if (DarwinCurrentEl () == 8) {\n'
                             '      Print (L"DARWINBOOT: HCR_EL2=0x%lx\\n", READ_SYSREG (hcr_el2));\n'
                             '    }')
        loader = replace_one(loader, '  Print (L"DARWINBOOT: inputs validated; exiting boot services\\n");',
                             '  if (DarwinCurrentEl () == 8) {\n'
                             '    Print (L"DARWINBOOT: EL2 to EL1 at kernel entry\\n");\n'
                             '  }\n'
                             '  Print (L"DARWINBOOT: inputs validated; exiting boot services\\n");')
        (overlay / "DarwinBoot.c").write_text(loader)

        entry = (DRIVER / "Entry.S").read_text()
        entry = replace_one(entry, "PA (0 for none), x5=its size in bytes. EL1 only.",
                            "PA (0 for none), x5=its size in bytes.")
        entry = replace_one(entry, "  mrs x4, sctlr_el1\n",
                            "  mrs x4, CurrentEL\n"
                            "  cmp x4, #8\n"
                            "  b.ne 4f\n"
                            "  b ASM_PFX(T70DarwinEnterEl1)\n"
                            "4:\n"
                            "  mrs x4, sctlr_el1\n")
        (overlay / "Entry.S").write_text(entry)
        env = os.environ.copy()
        env["PACKAGES_PATH"] = build_input + os.pathsep + env["PACKAGES_PATH"]
        subprocess.run(command, env=env, check=True)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("Usage: build-darwinboot.py BUILD_COMMAND [ARG ...]")
    build(sys.argv[1:])
