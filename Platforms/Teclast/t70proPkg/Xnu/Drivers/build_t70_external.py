#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link the T70 external disk transport against the recorded Darwin storage ABI."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from xnu_paths import KERNEL, OUT
from build_t70_hid import TOUCH, build_digitizer

HERE = Path(__file__).resolve().parent
MU = HERE.parents[4]
MEDIA = MU / "Silicon/MediaTek/MediaTekPkg"
DRIVER = HERE / "T70ExternalStorage"
PLATFORM = HERE / "T70Platform"
SENSORS = MU / "Windows/MtkSensors"
CLASS = "NativeT70ExternalBlock"
SYMBOLS = ["_mt6789_macos_profile", "_mt6789_macos_volume", "_mt6789_systemos_volume", "_mt6789_data_volume", "_native_ram_block_ready", "_native_ram_block_volume_seed", "_native_ram_block_bytes",
           "_native_ram_block_seed_sha256", "_native_ram_block_sparse", "_T70SdPioRead", "_T70UsbDiskAttach", "_T70UsbDiskRead",
           "_MusbHostDataTransferRouted", "__ZTV22NativeT70ExternalBlock",
           "__ZTV9T70ScpSys", "__ZTV7T70Gpio", "__ZTV14T70BootDisplay", "__ZTV9T70Keypad",
           "__ZTV6T70I2c", "__ZTV6T70Rtc", "_MiTransferTimed", "_SpReadSc8989xIdentity", "_SpReadHusb311Identity",
           "__ZTV14T70HimaxDevice", "_T70Read", "_T70Encode", "_T70Decode", "_HmDecodeEvent",
           "__ZTV5MH248", "__ZTV12MT6789AuxADC", "__ZTV15MT6789SensorHub",
           "_MtkThermalApNtcConvert", "_MtkHubListParse", "_MtkHubDecodeItem",
           "_t70_ufs_mount_vtable_offset", "_t70_ufs_vfs_name_offset",
           "_t70_ufs_mount_flags_offset", "_t70_ufs_mnt_rdonly_flag", "_t70_ufs_fs_name_bytes"]

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def compile_kernel_source(recipe, source, destination, includes, extra=()):
    record = json.loads(recipe.read_text().strip().rstrip(","))
    command = []
    arguments = iter(record["arguments"])
    for arg in arguments:
        if arg == record["file"]:
            command.append(str(source))
        elif arg == "-o":
            next(arguments)
            command.extend(["-o", str(destination)])
        elif arg == "-Xclang":
            flag = next(arguments)
            if not flag.startswith("-W"):
                command.extend([arg, flag])
        elif not arg.startswith("-W"):
            command.append(arg)
    command.extend(["-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                    "-Wno-c99-designator", "-Wno-reorder-init-list",
                    "-Wno-deprecated-enum-enum-conversion",
                    "-Wno-unnecessary-virtual-specifier", "-Wno-sign-compare",
                    "-Wno-missing-designated-field-initializers", "-mgeneral-regs-only"])
    for inc in includes:
        command.extend(["-I", str(inc)])
    subprocess.run([*command, *extra], cwd=record["directory"], check=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tree", type=Path, required=True)
    args = parser.parse_args()
    tree = args.tree.resolve()
    if tree != OUT / "tools/xnu-build-t70-external":
        raise SystemExit("Use the dedicated T70 external-storage build")
    out = tree / "build/t70-external"
    out.mkdir(parents=True, exist_ok=True)

    virtio = json.loads((tree / "build/virtio-mmio-block/t70pro-build-report.json").read_text())
    audit_path = tree / "build/storage-abi/interface-audit.json"
    if digest(audit_path) != virtio["storage_abi_audit_sha256"] or virtio["storage_abi_method_slots"] != 190:
        raise SystemExit("The original IOStorageFamily class ABI and source must match")

    objects = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_T70PRO"
    cpp_recipe = objects / "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    c_recipe = objects / "bsd/DEVELOPMENT/vfs_init.o.json"
    includes = (tree / "build/storage-abi/include", tree / ".cache/xnu-work/osfmk", MEDIA / "Include",
                TOUCH / "include", TOUCH / "xnu", SENSORS)
    sources = [(cpp_recipe, DRIVER / f"{CLASS}.cpp"),
               (cpp_recipe, DRIVER / "MT6789Data.cpp"),
               (cpp_recipe, PLATFORM / "T70Platform.cpp"),
               (cpp_recipe, PLATFORM / "T70I2c.cpp"),
               (cpp_recipe, PLATFORM / "T70Rtc.cpp"),
               (cpp_recipe, PLATFORM / "MH248.cpp"),
               (cpp_recipe, PLATFORM / "MT6789AuxADC.cpp"),
               (cpp_recipe, PLATFORM / "MT6789SensorHub.cpp"),
               (c_recipe, MEDIA / "Library/StockPowerCoreLib/MtkThermalCore.c"),
               (c_recipe, TOUCH / "src/T70Panel.c"),
               (c_recipe, TOUCH / "src/T70Himax.c"),
               (c_recipe, TOUCH / "src/T70Report.c"),
               (c_recipe, MEDIA / "Library/HimaxCoreLib/HimaxCore.c"),
               (c_recipe, MEDIA / "Library/MtkI2cCoreLib/MtkI2cCore.c"),
               (c_recipe, MEDIA / "Library/StockPowerCoreLib/StockPowerCore.c"),
               (c_recipe, DRIVER / "T70SdPio.c"),
               (c_recipe, DRIVER / "T70UsbDisk.c"),
               (c_recipe, MEDIA / "Library/MusbHostCoreLib/MusbHostCore.c")]
    # Shared VFS layout constants for the read-only VM observer. No UFS driver is linked here.
    mount_layout = HERE / "T70Ufs/T70UfsMountLayout.c"
    sources.append((c_recipe, mount_layout))
    outputs = []
    for recipe, source in sources:
        path = out / (source.stem + ".o")
        extra = ("-DBSD_KERNEL_PRIVATE=1",) if source == mount_layout else ()
        compile_kernel_source(recipe, source, path, includes, extra)
        outputs.append(path)

    # The shared mailbox protocol is portable C. Its final float scaling
    # helper is user-mode only. XNU consumes the integer samples and gain.
    wire = SENSORS / "ScpHub.c"
    integer_code, marker, tail = wire.read_text().partition("\nint MtkHubScale(")
    if not marker or tail.count("\n}") != 1:
        raise SystemExit("Review changed sensor hub scaling boundary")
    with tempfile.TemporaryDirectory(dir=out, prefix="scp-") as temp:
        integer_source = Path(temp) / "ScpHub.c"
        integer_source.write_text(integer_code)
        compile_kernel_source(c_recipe, integer_source, out / "ScpHub.o", includes)
    outputs.append(out / "ScpHub.o")

    upstream = (tree / "scripts/build-virtio-mmio-bindings.py").read_text()
    replacements = [
        ("choices=['VirtioMmioBlock', 'RamBlock', 'NativeVirtioBlock', 'NativeRamBlock']",
         "choices=['VirtioMmioBlock', 'RamBlock', 'NativeVirtioBlock', 'NativeRamBlock', 'T70External']"),
        ("{'VirtioMmioBlock': 'NativeVirtioBlock', 'RamBlock': 'NativeRamBlock'}[canonical]",
         "{'VirtioMmioBlock': 'NativeVirtioBlock', 'RamBlock': 'NativeRamBlock', "
         "'T70External': 'NativeT70ExternalBlock'}[canonical]"),
    ]
    for old, new in replacements:
        if upstream.count(old) != 1:
            raise SystemExit("Pinned storage binding helper changed")
        upstream = upstream.replace(old, new, 1)
    helper = tree / "scripts/build-t70-external-bindings.py"
    helper.write_text(upstream)
    subprocess.run([sys.executable, helper, "--component", "T70External", "--directory", out],
                   cwd=tree, check=True)
    bindings_path = out / "bindings.json"
    bindings = json.loads(bindings_path.read_text())
    shared_bindings = json.loads(Path(virtio["bindings"]).read_text())
    if (bindings["compiled_object_sha256"] != digest(outputs[0]) or
            bindings["virtual_methods_checked"] != 190 or bindings["unresolved_original_imports"] or
            any(shared_bindings["bindings"].get(name) != addr for name, addr in bindings["bindings"].items())):
        raise SystemExit("T70 storage class imports do not match the IOStorageFamily ABI")

    # Keep the sparse disk private to this boot. No persistent UFS backend is linked.
    ram_source = tree / "drivers/RamBlock/NativeRamBlock.cpp"
    ram_dir = tree / "build/ram-block"
    ram_dir.mkdir(exist_ok=True)
    ram_object = ram_dir / "NativeRamBlock.o"
    compile_kernel_source(cpp_recipe, ram_source, ram_object, includes)
    subprocess.run([sys.executable, tree / "scripts/build-virtio-mmio-bindings.py",
                    "--component", "RamBlock", "--directory", ram_dir], cwd=tree, check=True)
    ram_abi = json.loads((ram_dir / "bindings.json").read_text())
    if (ram_abi["compiled_object_sha256"] != digest(ram_object) or ram_abi["virtual_methods_checked"] != 190
            or ram_abi["unresolved_original_imports"] or not ram_abi["bindings"]
            or any(shared_bindings["bindings"].get(key) != value for key, value in ram_abi["bindings"].items())):
        raise SystemExit("RamBlock IOStorageFamily bindings do not match the storage archive")
    outputs.append(ram_object)
    hid_objects, hid_abi = build_digitizer(tree, MU.parent, cpp_recipe, includes, compile_kernel_source)
    outputs.extend(hid_objects)
    # The linked VirtIO archive already provides the identical storage bindings.
    archive = out / "libT70External.a"
    if archive.is_symlink():
        raise SystemExit("Unexpected archive symlink")
    archive.unlink(missing_ok=True)
    subprocess.run(["xcrun", "ar", "rcs", archive, *outputs], check=True)
    symbols = subprocess.check_output(["xcrun", "nm", "-g", archive], text=True)
    defined = {fields[-1] for line in symbols.splitlines()
               if len(fields := line.split()) >= 3 and fields[-2] not in ("U", "u")}
    if set(SYMBOLS) - defined:
        raise SystemExit("Missing external disk driver symbols: " + str(set(SYMBOLS) - defined))

    files = [source for _, source in sources] + sorted(DRIVER.glob("*.h")) + sorted(PLATFORM.glob("*.h")) + [
        MEDIA / "Include/Library/MusbHostCore.h", MEDIA / "Include/Library/MtkMusbPlatformCore.h",
        MEDIA / "Include/Library/MtkI2cCore.h", MEDIA / "Include/Library/StockPowerCore.h",
        MEDIA / "Include/Library/HimaxCore.h", HERE / "build_t70_hid.py",
        MEDIA / "Include/Library/MtkScpHandoff.h", MEDIA / "Include/Library/MtkThermalCore.h",
        wire, SENSORS / "ScpHub.h",
        TOUCH / "include/T70Touch.h", TOUCH / "include/T70Panel.h",
        TOUCH / "xnu/T70HimaxDevice.cpp", TOUCH / "xnu/T70HimaxDevice.hpp",
        MU.parent / "xnu-sources/UniXNU/scripts/build-sheng-hid-input.py",
        DRIVER.parent / "T70Ufs/T70UfsMemory.h", HERE.parents[1] / "Library/T70ExternalBootMedia.h",
        Path(__file__).resolve()]
    files += [ram_source.resolve(), *sorted(ram_source.resolve().parent.glob("*.h"))]
    files += [KERNEL / "bsd/sys" / name for name in
              ("mount_internal.h", "proc_internal.h", "filedesc.h", "vnode_internal.h", "vnode.h")]
    catalogue = KERNEL / "iokit/KernelConfigTables.cpp"
    report = dict(status="archive_built_runtime_unqualified", linked_into_kernel=False,
                  hid_abi=hid_abi, ram_abi=ram_abi,
                  touch_commit=subprocess.check_output(["git", "-C", TOUCH, "rev-parse", "HEAD"], text=True).strip(),
                  physical_io_verified=False, archive=str(archive), archive_sha256=digest(archive),
                  bindings=str(bindings_path), bindings_sha256=digest(bindings_path),
                  storage_abi_audit_sha256=digest(audit_path),
                  virtual_methods_checked=bindings["virtual_methods_checked"], required_symbols=SYMBOLS,
                  catalogue_source=str(catalogue), catalogue_source_sha256=digest(catalogue),
                  files=[{"path": str(path), "sha256": digest(path)} for path in files])
    (out / "build-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print("PASS: external SD and USB storage objects and measured IOKit class ABI", flush=True)

if __name__ == "__main__":
    main()
