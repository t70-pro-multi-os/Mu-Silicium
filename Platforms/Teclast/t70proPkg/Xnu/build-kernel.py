#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the T70PRO fork with pinned UniXNU Linux recipes in one builder workspace."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
sys.dont_write_bytecode = True
from xnu_paths import KERNEL, LOGS, MAC, OUT, RELEASE
import tomllib

here = Path(__file__).resolve().parent
mu = here.parents[3]
project = mu.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--os", choices=("ios", "macos"), default="ios")
parser.add_argument("--qemu-arm64e", action="store_true",
                    help="Build the macOS arm64e kernel for the PAuth-enabled T70 QEMU model")
parser.add_argument("--virtio", action="store_true", help="Build isolated iOS QEMU VirtIO storage")
parser.add_argument("--t70-ufs", action="store_true", help="Build isolated T70 UFS provider with VirtIO for VM checks")
parser.add_argument("--t70-external", action="store_true", help="Build T70 USB and SD storage for real hardware")
parser.add_argument("--driver-only", action="store_true", help="Build only the isolated VirtIO driver archive")
parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
args = parser.parse_args()
if args.t70_ufs and args.t70_external:
    parser.error("Choose either T70 UFS or external storage")
if args.t70_ufs or args.t70_external:
    args.virtio = True
    if args.driver_only:
        parser.error("A physical storage driver requires the complete kernel build")
if args.virtio and args.os != "ios":
    parser.error("--virtio is an iOS-only QEMU candidate")
if args.driver_only and not args.virtio:
    parser.error("--driver-only requires --virtio")
if args.qemu_arm64e and not (MAC and args.os == "macos"):
    parser.error("Use --os macos --qemu-arm64e on the Mac with Apple Clang")
if MAC and not args.qemu_arm64e:
    parser.error("The standard T70 build uses the builder Linux toolchain")
architecture = "arm64e" if args.qemu_arm64e else "arm64"
isa = "-march=armv8.5-a" if args.qemu_arm64e else "-march=armv8.2-a -mcpu=cortex-a55"
os_suffix = "-macos" if args.os == "macos" else ""
if args.qemu_arm64e:
    os_suffix += "-qemu-arm64e"
variant_suffix = ("-t70-external" if args.t70_external else "-t70-ufs" if args.t70_ufs
                  else "-virtio" if args.virtio else os_suffix)
if not args.locked:
    os.execv(sys.executable,
             [sys.executable, str(mu / "Resources/Scripts/with-build-lock"), "T70Pro", "Build T70PRO XNU kernel", "--",
              sys.executable, str(Path(__file__).resolve()), *sys.argv[1:], "--locked"])
sys.dont_write_bytecode = True
common = project / "xnu-sources/UniXNU"
kernel = KERNEL
prefix = project / "tools/unixnu-linux"
tree = OUT / ("tools/xnu-build" + variant_suffix)
analysis = OUT / "analysis"
report_path = analysis / ("xnu-kernel" + variant_suffix + "-build.json")
report = {"started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
          "target": "T70PRO", "architecture": architecture, "stages": [], "os_abi": args.os,
          "compiler_platform": "macOS 14.0" if args.os == "macos" else "iOS 17.0",
          "native_user_va_limit_bytes": 0xfc0000000, "hardware_page_bytes": 4096,
          "device_boot": "not_run", "status": "running"}
if args.virtio:
    report["candidate_kind"] = "ios-security-" + variant_suffix[1:] + "-native-build"
    report["runtime_qualified"] = False

if args.qemu_arm64e:
    from macos_volume import BUILD, VERSION
    report.update(qemu_arm64e=True, target_os_version=VERSION, target_os_build=BUILD,
                  target_os_runtime_qualified=False)
elif args.os == "macos":
    target_profile = here / "targets/macbook-neo.toml"
    selected_target = tomllib.loads(target_profile.read_text())
    report["product_target"] = selected_target["product"]
    report["target_os_version"] = selected_target["ipsw"]["version"]
    report["target_os_build"] = selected_target["ipsw"]["build"]
    report["target_profile_sha256"] = hashlib.sha256(target_profile.read_bytes()).hexdigest()
    report["target_os_runtime_qualified"] = False


def run(label, command, *, cwd=None, env=None, tolerate=False):
    log = LOGS / ("xnu" + variant_suffix + "-" + label + ".log")
    print(label + ": " + str(log), flush=True)
    with log.open("w") as output:
        result = subprocess.run([str(p) for p in command], cwd=cwd, env=env,
                                stdout=output, stderr=subprocess.STDOUT)
    report["stages"].append({"name": label, "exit_code": result.returncode, "log": str(log)})
    report_path.write_text(json.dumps(report, indent=2) + "\n")
    if result.returncode and not tolerate:
        print("\n".join(log.read_text(errors="replace").splitlines()[-45:]), flush=True)
        raise RuntimeError(label + " failed (" + str(result.returncode) + ")")
    return result.returncode

def git(directory, *args):
    return subprocess.check_output(["git", "-C", str(directory), *args], text=True).strip()

def fetch(name, url, revision):
    destination = project / "xnu-sources" / name
    if not destination.exists():
        destination.mkdir()
        subprocess.run(["git", "init", "-q", str(destination)], check=True)
        subprocess.run(["git", "-C", str(destination), "remote", "add", "origin", url], check=True)
        subprocess.run(["git", "-C", str(destination), "fetch", "--depth=1", "origin", revision], check=True)
        subprocess.run(["git", "-C", str(destination), "checkout", "--detach", "FETCH_HEAD"], check=True)
    if git(destination, "rev-parse", "HEAD") != revision or git(destination, "status", "--porcelain"):
        raise RuntimeError(name + ": pin mismatch/modified source; preserved without reset")
    return destination

def link(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.is_symlink():
        if destination.resolve() == source.resolve():
            return
        raise RuntimeError("Existing link points elsewhere: " + str(destination))
    if destination.exists():
        raise RuntimeError("Existing non-link preserved: " + str(destination))
    destination.symlink_to(source.resolve())

try:
    run("loader-source-pins", [sys.executable, here / "prepare-sources.py", "--check"])
    baseline = git(kernel, "rev-parse", "HEAD")
    donor = "53bc420e5acda41c1689f6690a85841393a347cf"
    if git(kernel, "merge-base", donor, baseline) != donor or git(kernel, "branch", "--show-current") != "t70pro":
        raise RuntimeError("Review the new kernel base before changing the build pin")
    report["kernel_base_commit"] = donor
    report["kernel_commit"] = baseline
    report["kernel_dirty"] = bool(git(kernel, "status", "--porcelain"))
    report["common_commit"] = git(common, "rev-parse", "HEAD")
    tree.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(common / "scripts"))
    from unixnu.tree import _copy_scripts
    _copy_scripts(common / "scripts", tree / "scripts")
    # Like UniXNU tree.assemble: scripts are generated copies, modules are links.
    # Adapt the device/OS/CPU selection; do not reapply Apple patches to this existing fork.
    adaptations = {}
    for script in (tree / "scripts").rglob("*"):
        if not script.is_file() or script.suffix not in (".py", ".sh"):
            continue
        original = script.read_text()
        updated = original.replace("DEVELOPMENT_ARM64_BCM2837", "DEVELOPMENT_ARM64_T70PRO")
        updated = updated.replace("mach.development.bcm2837", "mach.development.t70pro")
        updated = updated.replace("MACHINE_CONFIGS=BCM2837", "MACHINE_CONFIGS=T70PRO")
        if args.virtio and script.name == "build-xnu-4k-baseline.sh":
            dollar = "$"
            old_guard = "\n".join([
                "if [ \"" + dollar + "{XNU_NATIVE_VIRTIO_BLOCK:-0}\" = 1 ]; then",
                "  if [ \"" + dollar + "{XNU_NATIVE_AES:-0}\" != 1 ]; then",
                "    echo 'NativeVirtioBlock currently requires the qualified NativeAES/original-storage prelink baseline' >&2",
                "    exit 1",
                "  fi",
                "  PERSONALITY_CFLAGS=\"$PERSONALITY_CFLAGS -DXNU_NATIVE_VIRTIO_BLOCK=1\"",
                "fi",
            ])
            new_guard = "\n".join([
                "if [ \"" + dollar + "{XNU_NATIVE_VIRTIO_BLOCK:-0}\" = 1 ]; then",
                "  if [ \"" + dollar + "{XNU_T70_VIRTIO_IOSTORAGE_AUDIT:-0}\" != 1 ]; then",
                "    echo 'NativeVirtioBlock requires the measured Darwin23 original IOStorageFamily ABI audit' >&2",
                "    exit 1",
                "  fi",
                "  PERSONALITY_CFLAGS=\"$PERSONALITY_CFLAGS -DXNU_NATIVE_VIRTIO_BLOCK=1\"",
                "fi",
            ])
            if updated.count(old_guard) != 1:
                raise RuntimeError("Generated VirtIO guard anchor changed")
            if args.t70_ufs:
                # Make owns KernelConfigTables.cpo. Its final link pass can
                # invalidate objects after the storage archive is generated.
                new_guard = new_guard.replace("-DXNU_NATIVE_VIRTIO_BLOCK=1",
                                              "-DXNU_NATIVE_VIRTIO_BLOCK=1 -DXNU_T70_UFS=1")
            if args.t70_external:
                new_guard = new_guard.replace("-DXNU_NATIVE_VIRTIO_BLOCK=1",
                    "-DXNU_NATIVE_VIRTIO_BLOCK=1 -DXNU_T70_EXTERNAL_STORAGE=1 -DXNU_NATIVE_RAM_BLOCK=1")
                for target in ("bsd_init", "kern_exec"):
                    flags = target + ".o_CFLAGS_ADD="
                    if updated.count(flags) != 1:
                        raise RuntimeError("Missing external build flags for " + target)
                    updated = updated.replace(flags, flags + "-DXNU_MT6789_DATA=1 ", 1)
                archive_line = '  KERNEL_EXTRA_ARCHIVES="$KERNEL_EXTRA_ARCHIVES ${XNU_EXTRA_LD_ARCHIVES:-}"'
                if updated.count(archive_line) != 1:
                    raise RuntimeError("Generated storage archive anchor changed")
                updated = updated.replace(archive_line, archive_line +
                    '\n  KERNEL_ARCHIVE_DEPENDENCIES="$KERNEL_ARCHIVE_DEPENDENCIES $XNU_T70_EXTERNAL_ARCHIVE"', 1)
            updated = updated.replace(old_guard, new_guard, 1)
        if args.os == "macos":
            updated = updated.replace("mach.development.t70pro", "kernel.development.t70pro")
            if script.name == "build-xnu-4k-baseline.sh":
                updated = updated.replace("export PLATFORM=iPhoneOS HOST_CC=", "export PLATFORM=MacOSX HOST_CC=")
                updated = updated.replace('-miphoneos-version-min=$IOS_VERSION $XNU_TARGET_DEFINE',
                                          '-mmacosx-version-min=14.0 $XNU_TARGET_DEFINE')
                updated = updated.replace('-Wl,-ios_version_min,$IOS_VERSION', '-Wl,-platform_version,macos,14.0,14.0')
            elif script.name == "build-firehose.sh":
                updated = updated.replace('"$ARCH-apple-ios$IOS_VERSION"', '"$ARCH-apple-macos14.0"')
                updated = updated.replace('xcrun --sdk iphoneos', 'xcrun --sdk macosx')
                if args.qemu_arm64e:
                    start = updated.index("if [ ! -d .cache/libdispatch-work/.git ]; then")
                    end = updated.index("  # No Xcode:", start)
                    updated = updated[:start] + "if true; then\n" + updated[end:]
                    updated = updated.replace("WORK=.cache/libdispatch-work", "WORK=refer/libdispatch")
                    updated = updated.replace("$WORK/../xnu-work/EXTERNAL_HEADERS", "$ROOT/.cache/xnu-work/EXTERNAL_HEADERS")
                    updated = updated.replace('-mkernel -nostdinc', '-mkernel')
                    # Redirect unifdef into a sibling file. Its -o option
                    # can attempt a cross-filesystem rename on macOS.
                    header = '"$FAKEROOT/usr/local/include/kernel/os/firehose_buffer_private.h"'
                    source = '"$WORK/os/firehose_buffer_private.h"'
                    status = " || [ $? -eq 1 ]"
                    original_output = "    -o " + header + " " + chr(92) + chr(10) + "    " + source + status
                    new_output = "    " + source + " > " + header + ".new" + status
                    new_output += chr(10) + "  mv " + header + ".new " + header
                    if updated.count(original_output) != 1:
                        raise RuntimeError("Unexpected firehose private-header recipe")
                    updated = updated.replace(original_output, new_output)
            elif script.name == "prepare-xnu.py":
                updated = updated.replace("'arm64-apple-ios17.0'", "'arm64-apple-macos14.0'")
            elif script.name in ("build-corecrypto-14.py", "build-libpthread-kernel.py"):
                updated = updated.replace("'--sdk', 'iphoneos'", "'--sdk', 'macosx'")
            elif script.name == "kernel_target.py":
                updated = updated.replace("TRIPLE = f'{ARCH}-apple-ios{IOS_VERSION}'", "TRIPLE = f'{ARCH}-apple-macos14.0'")
                updated = updated.replace("DEPLOYMENT = (2, int(_major) << 16 | int(_minor) << 8)",
                                          "DEPLOYMENT = (1, 14 << 16)")
        if args.qemu_arm64e:
            updated = updated.replace("arm64-apple-macos14.0", "arm64e-apple-macos14.0")
        if script.suffix == ".py":
            compile_flags = "".join(repr(flag) + ", " for flag in isa.split())
            updated = updated.replace("'-target', TRIPLE,", "'-target', TRIPLE, " + compile_flags.rstrip())
            for triple in ("arm64-apple-ios17.0", architecture + "-apple-macos14.0"):
                target = "'-target', " + repr(triple) + ","
                updated = updated.replace(target, target + " " + compile_flags.rstrip())
        elif script.name == "build-firehose.sh":
            for triple in ('"$ARCH-apple-ios$IOS_VERSION"', '"$ARCH-apple-macos14.0"'):
                updated = updated.replace(triple + ' -std=', triple + ' ' + isa + ' -std=')
        if updated != original:
            script.write_text(updated)
            adaptations[str(script.relative_to(tree))] = {
                "original_sha256": hashlib.sha256(original.encode()).hexdigest(),
                "generated_sha256": hashlib.sha256(updated.encode()).hexdigest()}
    report["generated_recipe_adaptations"] = adaptations
    link(common / "components.toml", tree / "components.toml")
    link(common / "patches/libpthread", tree / "patches/libpthread")
    link(kernel, tree / "refer/xnu")
    link(kernel, tree / ".cache/xnu-work")
    # Share the pinned dependency inputs across all ABI and storage variants.
    for entry in ("linux/llvm-project", "linux/Libc", "libdispatch-work", "libpthread-work", "sources"):
        shared = OUT / "inputs" / entry
        if shared.is_dir():
            link(shared, tree / ".cache" / entry)
    modules = {}
    catalog = tomllib.loads((common / "components.toml").read_text())["component"]
    for spec in catalog:
        if spec["id"] in ("ArmCpu", "ArmDTPlatform") or (args.t70_external and spec["id"] == "RamBlock"):
            source = fetch(spec["id"], spec["repository"], spec["revision"])
            link(source, tree / spec["path"])
            modules[spec["id"]] = spec["revision"]
    references = tomllib.loads((common / "feeds.toml").read_text())["source"]
    for spec in references:
        if spec["name"] in ("libplatform", "libdispatch", "AvailabilityVersions", "corecrypto-2023", "libpthread"):
            source = fetch(spec["name"], spec["git"], spec["commit"])
            link(source, tree / "refer" / spec["name"])
            modules[spec["name"]] = spec["commit"]
    virtio_source = None
    storage_revision = "e45fbe30a7879e0b16e26dddb78538f1b00e0bff"
    if args.virtio:
        base_conditionals = OUT / "tools/xnu-build/.cache/fakeroot/usr/include/TargetConditionals.h"
        base_fakeroot = OUT / "tools/xnu-build/.cache/fakeroot"
        variant_fakeroot = tree / ".cache/fakeroot"
        if variant_fakeroot.is_symlink():
            if variant_fakeroot.resolve() != base_fakeroot.resolve():
                raise RuntimeError("Refusing an unexpected variant fakeroot link")
            variant_fakeroot.unlink()
        variant_conditionals = variant_fakeroot / "usr/include/TargetConditionals.h"
        variant_conditionals.parent.mkdir(parents=True, exist_ok=True)
        if variant_conditionals.exists():
            if variant_conditionals.read_bytes() != base_conditionals.read_bytes():
                raise RuntimeError("Existing variant TargetConditionals.h differs; preserving it")
        else:
            shutil.copyfile(base_conditionals, variant_conditionals)
        spec = next(item for item in catalog if item["id"] == "VirtioMmioBlock")
        virtio_source = fetch(spec["id"], spec["repository"], spec["revision"])
        storage_source = project / "xnu-sources/IOStorageFamily"
        if git(storage_source, "rev-parse", "HEAD") != storage_revision or git(storage_source, "status", "--porcelain", "--untracked-files=all"):
            raise RuntimeError("IOStorageFamily source pin mismatch/modified source; preserving it")
        link(storage_source, tree / "refer/IOStorageFamily")
        prelink_tools = project / "xnu-sources/XnuPrelink"
        if git(prelink_tools, "status", "--porcelain", "--untracked-files=all"):
            raise RuntimeError("XnuPrelink source is modified; preserving it")
        link(prelink_tools, tree / "kits/XnuPrelink")
        modules["XnuPrelink"] = git(prelink_tools, "rev-parse", "HEAD")
        modules["VirtioMmioBlock"] = spec["revision"]
        modules["IOStorageFamily"] = storage_revision
    report["module_revisions"] = modules
    if args.virtio:
        report["virtio_mmio_block_sources"] = {
            "repository": str(virtio_source),
            "revision": git(virtio_source, "rev-parse", "HEAD"),
            "source_sha256": hashlib.sha256((virtio_source / "NativeVirtioBlock.cpp").read_bytes()).hexdigest(),
            "storage_family_revision": storage_revision,
            "storage_family_path": str(storage_source),
        }
    os.environ["UNIXNU_TOOLCHAIN"] = str(prefix)
    from types import SimpleNamespace
    from unixnu.kernel import linux_env, toolchain_path
    env = {key: value for key, value in os.environ.items() if not key.startswith(("XNU_", "UNIXNU_"))}
    if MAC:
        clang = subprocess.check_output(["xcrun", "--sdk", "macosx", "--find", "clang"], text=True).strip()
        check = ('#include <ptrauth.h>\nstruct guarded { void *'
                 ' __ptrauth(2,1,17,"authenticates-null-values") pointer; };\n')
        subprocess.run([clang, "-target", "arm64e-apple-macos14.0", "-x", "c", "-fsyntax-only", "-"],
                       input=check, text=True, check=True)
        env.update(PLATFORM="MacOSX", PATH=toolchain_path(env.get("PATH")),
                   CROSS_CLANG=clang, UNIXNU_SDKROOT=str(tree / ".cache/fakeroot"))
    else:
        env.update(linux_env(SimpleNamespace(tree=tree)))
    env.update({
        "UNIXNU_TOOLCHAIN": str(prefix), "PYTHONDONTWRITEBYTECODE": "1",
        "ZERO_AR_DATE": "1", "MAKEFLAGS": "--output-sync=target", "JOBS": "12", "UNIXNU_XNU_ARCH": architecture,
        "UNIXNU_IOS_VERSION": "17.0", "UNIXNU_XNU_TARGET": "macosx" if args.os == "macos" else "ios",
        "UNIXNU_XNU_COMMIT": baseline,
        "UNIXNU_PATCH_LIST": "device-managed-t70pro-fork",
        "XNU_SOURCE_CORECRYPTO14": "1", "XNU_SOURCE_PTHREAD": "1",
        "XNU_ARM_DT_PLATFORM": "1", "XNU_ARMCPU": "1",
        "XNU_NATIVE_ARCH_TIMER": "1", "XNU_NATIVE_PAN": "1",
        "XNU_DT_PANIC_REGION": "1", "XNU_NATIVE_AES": "0",
        "XNU_SOURCE_MOCKFS": "0", "XNU_CRYPTO_BOOTSTRAP": "source"})
    if args.virtio:
        env.update({
            "XNU_NATIVE_VIRTIO_BLOCK": "1",
            "XNU_NATIVE_VIRTIO_BLOCK_ARCHIVE": str(tree / "build/virtio-mmio-block/libVirtioMmioBlock.a"),
            "XNU_T70_VIRTIO_IOSTORAGE_AUDIT": "1",
        })
    if args.t70_ufs:
        env["XNU_EXTRA_LD_ARCHIVES"] = "-Wl,-force_load," + str(tree / "build/t70-ufs/libNativeT70UfsBlock.a")
    if args.t70_external:
        env["XNU_T70_EXTERNAL_ARCHIVE"] = str(tree / "build/t70-external/libT70External.a")
        env["XNU_EXTRA_LD_ARCHIVES"] = "-Wl,-force_load," + env["XNU_T70_EXTERNAL_ARCHIVE"]
    if args.os == "macos":
        env["DARWIN_TRIPLE"] = architecture + "-apple-macos14.0"
        env["XNU_SDKROOT"] = "macosx"
    if args.qemu_arm64e:
        env["XNU_T70_QEMU_PAUTH"] = "1"
        env["MAKEFLAGS"] = ""
        env["JOBS"] = "6"
    report["selection"] = {key: value for key, value in env.items() if key.startswith(("XNU_", "UNIXNU_"))}
    # XNU does not track the machine-and-OS MASTER file as a make prerequisite.
    config_files = ("config/MASTER", "config/MASTER.arm64", "config/MASTER.arm64.t70pro",
                    "config/MASTER.arm64.t70pro.MacOSX", "makedefs/MakeInc.def")
    if args.virtio:
        config_files += ("iokit/KernelConfigTables.cpp",)
    configuration = {"os_abi": args.os, "generated_recipes": adaptations, "selection": report["selection"],
                     "kernel_configuration_sha256": {name: hashlib.sha256((kernel/name).read_bytes()).hexdigest()
                                                        for name in config_files}}
    if args.virtio:
        audit_path = OUT / "tools/xnu-build/build/storage-abi/interface-audit.json"
        qualification_path = analysis / "xnu-storage-abi-qualification.json"
        configuration["virtio_mmio_block"] = {
            "source_revision": git(virtio_source, "rev-parse", "HEAD"),
            "source_sha256": hashlib.sha256((virtio_source / "NativeVirtioBlock.cpp").read_bytes()).hexdigest(),
            "generator_sha256": hashlib.sha256((here / "Drivers/build_virtio_mmio.py").read_bytes()).hexdigest(),
            "storage_audit_sha256": hashlib.sha256(audit_path.read_bytes()).hexdigest(),
            "storage_qualification_sha256": hashlib.sha256(qualification_path.read_bytes()).hexdigest(),
            "target_conditionals_sha256": hashlib.sha256((OUT / "tools/xnu-build/.cache/fakeroot/usr/include/TargetConditionals.h").read_bytes()).hexdigest(),
            "xnu_prelink_revision": modules["XnuPrelink"],
            "xnu_prelink_source_sha256": hashlib.sha256((prelink_tools / "native_prelink.py").read_bytes()).hexdigest(),
        }
    if args.t70_ufs:
        driver_sources = sorted((here / "Drivers/T70Ufs").glob("*"))
        shared_root = mu / "Silicon/MediaTek/MediaTekPkg"
        driver_sources += [shared_root / "Library/UfsCoreLib" / name for name in ("MtkUfsTransport.c", "MtkUfsCore.c")]
        driver_sources += [shared_root / "Include/Library" / name for name in ("MtkUfsTransport.h", "MtkUfsCore.h")]
        driver_sources += [here / "Drivers/build_t70_ufs.py"]
        configuration["t70_ufs"] = {str(path): hashlib.sha256(path.read_bytes()).hexdigest()
                                    for path in driver_sources if path.is_file()}
    stamp = tree / "build/t70pro-configuration.json"
    objects = tree / "build/xnu"
    previous = json.loads(stamp.read_text()) if stamp.is_file() else None
    # UFS objects and its catalogue are rebuilt on every run; they only require relinking.
    changed = previous is None or (
        {key:value for key,value in previous.items() if key != "t70_ufs"} !=
        {key:value for key,value in configuration.items() if key != "t70_ufs"})
    if changed and objects.exists():
        if objects.is_symlink() or objects.resolve() != tree.resolve() / "build/xnu":
            raise RuntimeError("Refusing to clean an unexpected generated object directory")
        shutil.rmtree(objects)
    # These two archives are otherwise reused solely on file existence.
    # Invalidate only generated dependencies when the target configuration changes.
    invalidated = []
    if changed:
        library_dir = tree / ".cache/fakeroot/usr/local/lib/kernel"
        if library_dir.exists() and library_dir.resolve() != tree.resolve() / ".cache/fakeroot/usr/local/lib/kernel":
            raise RuntimeError("Refusing to clean an unexpected generated library directory")
        for name in ("libfirehose_kernel.a", "libcc_kext.a"):
            archive = library_dir / name
            if archive.is_symlink():
                raise RuntimeError("Unexpected generated library symlink preserved: " + str(archive))
            if archive.is_file():
                archive.unlink()
                invalidated.append(str(archive))
    report["invalidated_generated_libraries"] = invalidated
    stamp.parent.mkdir(parents=True, exist_ok=True)
    stamp.write_text(json.dumps(configuration, indent=2) + "\n")
    report["configuration"] = configuration
    report["configuration_rebuilt"] = changed
    if args.virtio and args.driver_only:
        base_record = OUT / "tools/xnu-build/build/xnu/ios-obj/DEVELOPMENT_ARM64_T70PRO/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
        helper = here / "Drivers/build_virtio_mmio.py"
        run("virtio-driver-only", [sys.executable, helper, "--project", project, "--tree", tree,
            "--source-repository", virtio_source,
            "--storage-audit", OUT / "tools/xnu-build/build/storage-abi/interface-audit.json",
            "--qualification", analysis / "xnu-storage-abi-qualification.json",
            "--compile-record", base_record, "--locked"], cwd=tree, env=env)
        driver_report = tree / "build/virtio-mmio-block/t70pro-build-report.json"
        report["virtio_mmio_block"] = json.loads(driver_report.read_text())
        report["status"] = "driver_archive_built_runtime_unqualified"
        print("PASS: isolated iOS VirtIO archive built; link/runtime pending", flush=True)
        raise SystemExit(0)
    record = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_T70PRO/osfmk/DEVELOPMENT/startup.o.json"
    if not record.exists() or not (record.parents[2] / "link.filelist").is_file():
        run("kernel-bootstrap", ["bash", tree / "scripts/build-xnu-4k-baseline.sh"],
            cwd=tree, env={**env, "XNU_BOOTSTRAP": "1"}, tolerate=True)
        if not record.is_file() or not (record.parents[2] / "link.filelist").is_file():
            raise RuntimeError("Bootstrap failed before compile records and link.filelist were ready; inspect its log")
    for label, command in [
        ("corecrypto-plain", ["build-corecrypto-14.py"]),
        ("corecrypto-namespaced", ["build-corecrypto-14.py", "--namespace"]),
        ("armdt-platform", ["build-arm-driver.py", "ArmDTPlatform"]),
        ("armcpu", ["build-arm-driver.py", "ArmCpu"]),
        ("pthread", ["build-libpthread-kernel.py"]),
    ]:
        run(label, [sys.executable, tree / "scripts" / command[0], *command[1:]], cwd=tree, env=env)
    if args.virtio:
        helper = here / "Drivers/build_virtio_mmio.py"
        run("virtio-driver", [sys.executable, helper, "--project", project, "--tree", tree,
            "--source-repository", virtio_source,
            "--storage-audit", OUT / "tools/xnu-build/build/storage-abi/interface-audit.json",
            "--qualification", analysis / "xnu-storage-abi-qualification.json", "--locked"], cwd=tree, env=env)
        report["virtio_mmio_block"] = json.loads((tree / "build/virtio-mmio-block/t70pro-build-report.json").read_text())
    if args.t70_ufs:
        run("t70-ufs-driver", [sys.executable, here / "Drivers/build_t70_ufs.py",
            "--project", project, "--tree", tree, "--locked"], cwd=tree, env=env)
        report["t70_ufs"] = json.loads((tree / "build/t70-ufs/build-report.json").read_text())
    if args.t70_external:
        run("t70-external-driver", [sys.executable, here / "Drivers/build_t70_external.py",
            "--tree", tree], cwd=tree, env=env)
        report["t70_external"] = json.loads((tree / "build/t70-external/build-report.json").read_text())
    run("kernel-final", ["bash", tree / "scripts/build-xnu-4k-baseline.sh"], cwd=tree, env=env)
    image_name = "kernel" if args.os == "macos" else "mach"
    image = tree / f"build/xnu/ios-obj/DEVELOPMENT_ARM64_T70PRO/{image_name}.development.t70pro.unstripped"
    data = image.read_bytes()
    if args.t70_external and (b"MT6789 APFS: AppleFSCompression start" not in data or
                              b"/System/Volumes/Preboot/Cryptexes/OS" not in data):
        raise RuntimeError("Missing external filesystem initialization in bsd_init or kern_exec")
    magic, cpu, subtype, kind = struct.unpack_from("<4I", data)
    expected_subtype = 2 if args.qemu_arm64e else 0
    if (magic, cpu, subtype & 0xffffff, kind) != (0xfeedfacf, 0x100000c, expected_subtype, 2):
        raise RuntimeError(f"Expected an {architecture} MH_EXECUTE kernel")
    stage = (OUT / ("tools/xnu-prelink-ios/" + variant_suffix[1:] + "-native/kernel.macho") if args.virtio else
             RELEASE / f"XnuStage{os_suffix}/xnu/kernel.macho")
    stage.parent.mkdir(parents=True, exist_ok=True)
    stage.write_bytes(data)
    if stage.read_bytes() != data:
        raise RuntimeError("Staged kernel differs from the build output")
    if args.os == "macos" and not args.qemu_arm64e:
        staged_profile = stage.parent.parent / "os-target.toml"
        shutil.copyfile(target_profile, staged_profile)
        report["target_profile_stage"] = str(staged_profile)
    report["image"] = {"path": str(image), "stage": str(stage), "bytes": len(data),
                       "sha256": hashlib.sha256(data).hexdigest(), "format": architecture + " MH_EXECUTE"}
    names = subprocess.check_output(["xcrun", "nm", "-u", "-j", str(image)], env=env, text=True)
    report["undefined_symbols"] = sorted(set(names.splitlines()))
    if report["undefined_symbols"]:
        raise RuntimeError("Final kernel has unresolved symbols")
    if args.virtio:
        defined = subprocess.check_output(["xcrun", "nm", "-g", str(image)], env=env, text=True)
        symbols = {fields[-1] for line in defined.splitlines()
                   if len(fields := line.split()) >= 3 and fields[-2] not in ("U", "u")}
        required = set(report["virtio_mmio_block"]["required_symbols"])
        if not required or required - symbols:
            raise RuntimeError("Full kernel lacks required VirtIO driver symbols")
        report["virtio_mmio_block"].update(linked_into_kernel=True,
            linked_kernel_sha256=report["image"]["sha256"], linked_symbols_checked=sorted(required))
    if args.t70_ufs:
        required = set(report["t70_ufs"]["required_symbols"])
        if not required or required - symbols:
            raise RuntimeError("Full kernel lacks required T70 UFS provider/block symbols")
        catalogue = image.parent / "iokit/DEVELOPMENT/KernelConfigTables.cpo"
        compiled = catalogue.read_bytes()
        for driver_name in (b"T70UfsControllerProvider", b"NativeT70UfsBlock"):
            entry = b"'IOClass'         = " + driver_name + b";"
            if entry not in compiled or entry not in data:
                raise RuntimeError("Missing IOKit registration after final link: " + driver_name.decode())
        report["t70_ufs"].update(catalogue_object=str(catalogue),
            catalogue_object_sha256=hashlib.sha256(compiled).hexdigest(),
            status="archive_and_iokit_registration_built_runtime_unqualified",
            linked_into_kernel=True,
            linked_kernel_sha256=report["image"]["sha256"], linked_symbols_checked=sorted(required))
    if args.t70_external:
        required = set(report["t70_external"]["required_symbols"])
        catalogue = image.parent / "iokit/DEVELOPMENT/KernelConfigTables.cpo"
        if not required or required - symbols:
            raise RuntimeError("Missing T70 driver symbols after link: " + str(sorted(required - symbols)))
        compiled = catalogue.read_bytes()
        for name in ("NativeT70ExternalBlock", "NativeRamBlock", "T70ScpSys", "T70Gpio", "T70BootDisplay", "T70Keypad",
                     "T70I2c", "T70Rtc", "MH248", "MT6789AuxADC", "MT6789SensorHub"):
            registration = f"'IOClass'         = {name};".encode()
            if registration not in compiled or registration not in data:
                raise RuntimeError("Missing IOKit registration after final link: " + name)
        report["t70_external"].update(catalogue_object=str(catalogue),
            catalogue_object_sha256=hashlib.sha256(catalogue.read_bytes()).hexdigest(),
            status="archive_and_iokit_registration_built_runtime_unqualified",
            linked_into_kernel=True, linked_kernel_sha256=report["image"]["sha256"],
            linked_symbols_checked=sorted(required))
    source_files = ("makedefs/MakeInc.def", "config/MASTER.arm64.t70pro",
                    "config/MASTER.arm64.t70pro.MacOSX",
                    "pexpert/arm/pe_identify_machine.c", "pexpert/pexpert/arm64/T70PRO.h", "pexpert/pexpert/arm64/board_config.h",
                    "pexpert/pexpert/arm64/Makefile", "osfmk/arm64/start.s", "osfmk/arm64/proc_reg.h",
                    "osfmk/kern/debug.c", "osfmk/kern/kalloc.c", "osfmk/kern/zalloc.c", "osfmk/arm/arm_init.c",
                    "osfmk/mach/arm/vm_param.h", "bsd/kern/bsd_init.c", "bsd/kern/kern_exec.c",
                    "iokit/Kernel/IOCPU.cpp", "osfmk/kern/printf.c",
                    "iokit/Kernel/IODeviceTreeSupport.cpp",
                    "osfmk/prng/prng_random.c", "bsd/kern/hvg_sysctl.c", "iokit/KernelConfigTables.cpp", "libkern/c++/OSValueObject.cpp",
                    "iokit/Kernel/IOPlatformExpert.cpp", "iokit/bsddev/IOKitBSDInit.cpp",
                    "SETUP/kextsymboltool/kextsymboltool.c")
    if args.qemu_arm64e:
        source_files += ("osfmk/arm64/t70_qemu_pauth.h", "osfmk/arm64/pac_asm.h",
                         "osfmk/arm64/machine_routines_asm.s", "osfmk/arm/machine_routines_apple.c",
                         "osfmk/mach/dyld_kernel_fixups.h", "SETUP/kextsymboltool/Makefile")
    report["kernel_source_sha256"] = {name: hashlib.sha256((kernel / name).read_bytes()).hexdigest()
                                       for name in source_files}
    report["builder_script_sha256"] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    report["toolchain_prefix"] = str(prefix)
    report["crypto_integrity_record"] = str(image.with_suffix(image.suffix + ".crypto-hmac.json"))
    if args.virtio:
        report["adt"] = json.loads((analysis / "xnu-adt-build.json").read_text())
        report["adt_reused_from_base_ios_build"] = True
    else:
        run("platform-adt", [sys.executable, here / "prepare-adt.py", "--os", args.os, "--locked",
                             *(("--qemu-arm64e",) if args.qemu_arm64e else ())])
        report["adt"] = json.loads((analysis / f"xnu-adt{os_suffix}-build.json").read_text())
    report["bootable_adt"] = "staged_requires_successful_live_UEFI_window_allocation_and_platform_checks"
    report["compile_os_flags"] = {}
    expected = "-DXNU_TARGET_OS_OSX" if args.os == "macos" else "-DXNU_TARGET_OS_IOS"
    other = "-DXNU_TARGET_OS_IOS" if args.os == "macos" else "-DXNU_TARGET_OS_OSX"
    recipes = [tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_T70PRO" / name for name in
               ("osfmk/DEVELOPMENT/startup.o.json", "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")]
    recipes += [tree / "build" / name / "compile-command.json" for name in ("armcpu", "armdt-platform")]
    for recipe in recipes:
        record = json.loads(recipe.read_text().strip().rstrip(","))
        arguments = record["arguments"] if isinstance(record, dict) else record
        if not all(flag in arguments for flag in isa.split()):
            raise RuntimeError("CPU architecture flags differ from the chosen profile: " + str(recipe))
        if args.qemu_arm64e and not ("arm64e" in arguments or any(
                arg.startswith("arm64e-apple-macos") for arg in arguments)):
            raise RuntimeError("Missing arm64e ABI in compile recipe: " + str(recipe))
        defines = {arg[2:] for arg in arguments if arg.startswith("-D") and len(arg) > 2}
        defines.update(arguments[i+1] for i,arg in enumerate(arguments[:-1]) if arg == "-D")
        if expected[2:] not in defines or other[2:] in defines:
            raise RuntimeError("Mixed/wrong kernel OS flags: " + str(recipe))
        if args.os == "macos" and {"CONFIG_JETSAM", "CONFIG_FREEZE", "XNU_PLATFORM_iPhoneOS", "SCHED_HYGIENE_DEBUG"} & defines:
            raise RuntimeError("Unsupported phone/private-debug configuration in macOS kernel: " + str(recipe))
        report["compile_os_flags"][str(recipe)] = expected
    report["status"] = "driver_linked_kernel_built_runtime_unqualified" if args.virtio else "passed"
    if args.virtio:
        report["device_boot"] = "not_run"
        report["runtime_qualified"] = False
        print("PASS: isolated T70PRO " + variant_suffix[1:] + " iOS kernel built; runtime verification pending", flush=True)
    else:
        print("PASS: T70PRO full kernel and runtime allocation ADT staged", flush=True)
except Exception as error:
    report["status"] = "failed"
    report["error"] = str(error)
    raise
finally:
    report["finished_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    report_path.write_text(json.dumps(report, indent=2) + "\n")
    print("Report:", report_path, flush=True)
