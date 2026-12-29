# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the T70 digitizer against UniXNU's pinned 21H461 HID class audit."""
import hashlib
import json
from pathlib import Path
import sys
import tomllib

from xnu_paths import KERNEL, OUT

TOUCH = KERNEL.parent / "t70pro-himax-touch"
HID = "com.apple.iokit.IOHIDFamily"
HID_ROOTS = [HID, "com.apple.iokit.IOHIDEventDriver"]


def reference_image(tree, project):
    sys.path.insert(0, str(tree / "kits/XnuPrelink"))
    from emit_prelink import emit
    base = json.loads((OUT / "analysis/xnu-kernel-build.json").read_text())["image"]
    profile = project / "xnu-sources/UniXNU/profiles/os/ipados-17.7.11-21H461/profile.toml"
    config = tomllib.loads(profile.read_text())["kernel"]["prelink"]
    native = Path(base["stage"]).read_bytes()
    original = (OUT / "tools/xnu-os-ios/ipsw/21H461/kernelcache.decompressed").read_bytes()
    if (hashlib.sha256(native).hexdigest() != base["sha256"] or
            hashlib.sha256(original).hexdigest() != config["kernelcache_sha256"]):
        raise ValueError("HID qualification requires the pinned arm64 iOS 17 inputs")
    driver, entry = config["early_security_init"].split("=")
    roots = ["com.apple.security.AppleImage4", driver, "com.apple.filesystems.apfs", *HID_ROOTS]
    return emit(native, original, roots, int(config["slide"], 0), {driver: int(entry, 0)})


def build_digitizer(tree, project, recipe, includes, compile_source):
    # Use the upstream class layout and all of its checks. Only substitute
    # the board source, compiler invocation and Linux tool locations.
    directory = tree / "build/t70-hid"
    directory.mkdir(exist_ok=True)
    source = TOUCH / "xnu/T70HimaxDevice.cpp"
    audit = tree / "scripts/build-sheng-hid-input.py"
    code = audit.read_text()
    start = code.index("p=ROOT/'build/xnu-prelink/")
    end = code.index("require(hashlib.sha256(b).hexdigest()==plan['candidate_sha256']", start)
    code = code[:start] + "b,plan=reference_image(ROOT,project)\nm=macho(b)\n" + code[end:]
    replacements = {
        "OUT=ROOT/'build/sheng-hid-input'": "OUT=directory",
        "print(run(['python3',ROOT/'scripts/build-arm-driver.py','NativeHidInput'],text=True),end='')":
            "compile_source(recipe, source, OUT/'T70HimaxDevice.o', (*includes, OUT))",
        "llvm=Path(run(['brew','--prefix','llvm'],text=True).strip())/'bin'": "llvm=Path('/usr/bin')",
        "(ROOT/'drivers/ShengHidInput/NativeHidInput.cpp').read_bytes()": "source.read_bytes()",
    }
    for old, new in replacements.items():
        if code.count(old) != 1:
            raise ValueError("Unexpected upstream HID driver recipe: " + old)
        code = code.replace(old, new)
    # Both board classes have a 14-character C++ name and implement the
    # same ten virtual slots. The audit checks the compiled relocations.
    code = code.replace("NativeHidInput", "T70HimaxDevice")
    sys.path.insert(0, str(audit.parent))
    environment = dict(__file__=str(audit), reference_image=reference_image, project=project,
                       source=source, compile_source=compile_source, recipe=recipe,
                       includes=includes, directory=directory)
    exec(compile(code, str(audit), "exec"), environment)
    report = json.loads((directory / "abi-audit.json").read_text())
    if report["original_slots"] != 207 or report["original_instance_size"] != 208:
        raise ValueError("Unexpected 21H461 IOHIDDevice ABI")
    return [directory / "T70HimaxDevice.late.o", directory / "hid-original-bindings.o"], report
