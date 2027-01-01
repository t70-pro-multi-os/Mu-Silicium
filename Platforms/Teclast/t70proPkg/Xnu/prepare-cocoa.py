#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build or validate the native T70 Cocoa frontend in the shared XNU output."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from xnu_paths import MAC, OUT

MU = Path(__file__).resolve().parents[4]
TESTS = Path(__file__).resolve().parent.parent / "Tests/Qemu"
DEST = OUT / "tools/t70-board"
BINARY = DEST / "build/qemu-system-aarch64-cocoa"
PROVENANCE = DEST / "build-provenance-cocoa.json"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(binary, metadata):
    if not binary.is_file() or binary.is_symlink() or sha(binary) != metadata["sha256"]:
        raise ValueError("Missing or changed Cocoa binary")
    pinned = json.loads((TESTS / "sources.json").read_text())
    sources = [TESTS / f for f in ("t70-test.c", "t70-musb.c", "t70-msdc.c")] + list(TESTS.glob("t70-*.inc"))
    patches = {f["path"]: sha(TESTS / f["path"]) for f in pinned["qemu_patches"]}
    if (metadata["sources_sha256"] != sha(TESTS / "sources.json") or
            metadata["patch_sha256"] != sha(TESTS / "musb-v8.2.0.patch") or
            metadata["qemu_patches"] != patches or "--enable-cocoa" not in metadata["configure"] or
            metadata["board_source_sha256"] != {f.name: sha(f) for f in sources}):
        raise ValueError("T70 board source or build settings changed")
    displays = subprocess.check_output([binary, "-display", "help"], text=True).splitlines()
    machines = subprocess.check_output([binary, "-machine", "help"], text=True).splitlines()
    if "cocoa" not in displays or not any(line.startswith("t70-test ") for line in machines):
        raise ValueError("The T70 board and Cocoa display must both be available")
    subprocess.run(["/usr/bin/codesign", "--verify", binary], check=True)


def main():
    if not MAC:
        sys.exit("Run this command on the Mac through the OrbStack builder share")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--refresh", action="store_true",
                        help="Rebuild a previously managed Cocoa binary with the current board sources")
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if BINARY.exists() and PROVENANCE.is_file() and not args.refresh:
        verify(BINARY, json.loads(PROVENANCE.read_text()))
        print("Verified T70 Cocoa frontend", BINARY)
        return
    if not args.locked:
        os.execv(sys.executable, [sys.executable, str(MU / "Resources/Scripts/with-build-lock"),
                 "T70Pro", "Build T70 Cocoa frontend", "--", sys.executable, "-B", str(Path(__file__)),
                 *sys.argv[1:], "--locked"])
    if BINARY.is_symlink() or PROVENANCE.is_symlink():
        raise RuntimeError("Cocoa output paths must be regular files")
    if BINARY.exists() or PROVENANCE.exists():
        if (not args.refresh or not BINARY.is_file() or not PROVENANCE.is_file() or
                sha(BINARY) != json.loads(PROVENANCE.read_text())["sha256"]):
            raise RuntimeError("Preserved an incomplete or unmanaged Cocoa build")
    BINARY.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir="/private/tmp", prefix="t70-cocoa-") as work:
        build = Path(work)
        env = dict(os.environ, PYTHON=sys.executable, HOMEBREW_NO_AUTO_UPDATE="1")
        subprocess.run([sys.executable, "-B", TESTS / "prepare-qemu.py", "--work-dir", build,
                        "--downloads", MU.parent / "tools/t70-qemu"], check=True, env=env)
        meta = json.loads((build / "build-provenance.json").read_text())
        meta["binary"] = str(BINARY)
        meta["configure"][0] = "qemu-10.2.0/configure"
        with tempfile.TemporaryDirectory(dir=DEST, prefix="frontend-") as staged:
            candidate = Path(staged) / BINARY.name
            shutil.copyfile(build / "build/qemu-system-aarch64", candidate)
            candidate.chmod(0o755)
            verify(candidate, meta)
            record = Path(staged) / PROVENANCE.name
            record.write_text(json.dumps(meta, indent=2) + "\n")
            candidate.replace(BINARY)
            record.replace(PROVENANCE)
    print("Built native T70 Cocoa frontend", BINARY)


if __name__ == "__main__":
    main()
