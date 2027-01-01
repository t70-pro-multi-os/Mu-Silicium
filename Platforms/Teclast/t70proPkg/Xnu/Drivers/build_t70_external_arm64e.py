# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the local T70 block transport against the recorded arm64e kernel ABI."""
import hashlib
from pathlib import Path
import subprocess
import sys

from build_t70_external import DRIVER, MEDIA, MU, OUT, compile_kernel_source
from build_virtio_mmio import IOSTORAGE_REV

BUNDLE = "org.t70pro.driver.ExternalStorage"
EXECUTABLE = "T70ExternalStorage"
NATIVE_BUILD = OUT / "tools/xnu-build-macos-qemu-arm64e"
KPI = ("com.apple.iokit.IOStorageFamily", "com.apple.kpi.bsd", "com.apple.kpi.iokit",
       "com.apple.kpi.libkern", "com.apple.kpi.mach")


def build_module(work, kdk_entries):
    project = MU.parent
    common = project / "xnu-sources/UniXNU"
    headers = work / "storage-headers"
    subprocess.run([sys.executable, "-B", common / "scripts/prepare-storage-headers.py",
                    "--source", project / "xnu-sources/IOStorageFamily", "--revision", IOSTORAGE_REV,
                    "--output", headers], check=True)
    objects = NATIVE_BUILD / "build/xnu/ios-obj/DEVELOPMENT_ARM64_T70PRO"
    c = objects / "bsd/DEVELOPMENT/vfs_init.o.json"
    cpp = objects / "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    sources = ((cpp, DRIVER / "NativeT70ExternalBlock.cpp"),
               (c, DRIVER / "T70UsbDisk.c"),
               (c, DRIVER / "T70SdPio.c"),
               (c, MEDIA / "Library/MusbHostCoreLib/MusbHostCore.c"),
               (c, DRIVER / "T70ExternalStorageKmod.c"))
    includes = (headers / "include", NATIVE_BUILD / ".cache/xnu-work/osfmk", MEDIA / "Include")
    compiled = []
    for recipe, source in sources:
        object_path = work / (source.stem + ".o")
        compile_kernel_source(recipe, source, object_path, includes,
                              ("-UXNU_KERNEL_PRIVATE", "-DT70_QEMU_USB_WRITES=1"))
        compiled.append(object_path)

    executable = work / EXECUTABLE
    subprocess.run(["xcrun", "clang++", "-target", "arm64e-apple-macos14.0", "-nostdlib",
                    "-Wl,-kext,-add_split_seg_info,-fixup_chains,-undefined,dynamic_lookup",
                    "-o", executable, *compiled], check=True)
    subprocess.run(["/usr/bin/codesign", "--sign", "-", "--timestamp=none", executable], check=True)
    subprocess.run(["/usr/bin/codesign", "--verify", "--strict", executable], check=True)

    dependencies = {name: kdk_entries[name][1]["CFBundleVersion"] for name in KPI}
    personality = dict(CFBundleIdentifier=BUNDLE, IOClass="NativeT70ExternalBlock",
                       IOMatchCategory="NativeT70ExternalBlock", IOProviderClass="IOPlatformDevice",
                       IONameMatch=["mediatek,mt6789-usb20", "mediatek,mt6789-mmc"], IOProbeScore=1000)
    info = dict(CFBundleIdentifier=BUNDLE, CFBundleName="T70 External Storage", CFBundleVersion="1.0",
                CFBundleInfoDictionaryVersion="6.0", CFBundlePackageType="KEXT", CFBundleExecutable=EXECUTABLE,
                OSBundleRequired="Root", OSBundleLibraries=dependencies,
                IOKitPersonalities={"T70 USB and SD": personality})
    entry = ("/Library/Extensions/T70ExternalStorage.kext", info, executable.read_bytes(), dependencies)
    provenance = {str(path.relative_to(MU)): hashlib.sha256(path.read_bytes()).hexdigest()
                  for _, path in sources}
    return entry, provenance
