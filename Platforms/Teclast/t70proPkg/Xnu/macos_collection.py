# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link the T70 arm64e kernel with signed macOS 14.6.1 KDK extensions."""
import argparse
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
from macos_volume import BUILD, MANIFEST
from xnu_paths import MAC, OUT, RELEASE

HERE = Path(__file__).resolve().parent
MU = HERE.parents[3]
KIT = MU.parent / "xnu-sources/XnuPrelink"
KIT_REVISION = "c645d76bb0ab8c506a76840ddf93a2276d419a0e"
COLLECTION = OUT / "tools/xnu-prelink-macos" / BUILD / "kernel.macho"
RECORD = OUT / "analysis/xnu-macos-qemu-arm64e-prelink-build.json"
NATIVE = RELEASE / "XnuStage-macos-qemu-arm64e/xnu/kernel.macho"
NATIVE_RECORD = OUT / "analysis/xnu-kernel-macos-qemu-arm64e-build.json"
KERNEL_MEMBER = "kernelcache.release.vma2"
KERNEL_IM4P_SHA256 = "66ef41611bd978d8b9e28cce35f83e2e638e06a6c24055cb1042e724faf2e3ba"
KERNEL_SHA256 = "80894ff3eeda33b9be2b6a275098a013cbca7e3ca61c4f2ea4038eeb80809783"
# On 23G93, Sandbox starts AMFI's MAC policy registration.
ROOTS = ("com.apple.security.AppleImage4", "com.apple.driver.AppleMobileFileIntegrity",
         "com.apple.security.sandbox", "com.apple.filesystems.apfs",
         "com.apple.AppleFSCompression.AppleFSCompressionTypeZlib")
ARM64E = (0xfeedfacf, 0x0100000c, 2)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def collection_reader():
    git = ["git", "-C", KIT]
    head = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip()
    changed = subprocess.check_output([*git, "status", "--porcelain", "--untracked-files=all"])
    if head != KIT_REVISION or changed:
        raise ValueError("The pinned XnuPrelink Mach-O reader is required")
    sys.path.insert(0, str(KIT))
    from kc_image import Image
    from fileset_emit import prelink_info
    return Image, prelink_info


def macho_kind(raw):
    magic, cpu, subtype, kind = struct.unpack_from("<4I", raw)
    if (magic, cpu, subtype & 0xffffff) != ARM64E:
        raise ValueError("Expected an arm64e Mach-O")
    return kind


def bind(lib, name, result, *params):
    function = getattr(lib, name)
    function.restype = result
    function.argtypes = params
    return function


def restore_collection(ipsw):
    from restore_inputs import im4p_payload

    with zipfile.ZipFile(ipsw) as archive:
        for member, limit in (("BuildManifest.plist", 32 << 20), (KERNEL_MEMBER, 32 << 20)):
            if archive.namelist().count(member) != 1 or archive.getinfo(member).file_size > limit:
                raise ValueError("Missing or unexpected 23G93 restore member " + member)
        manifest = archive.read("BuildManifest.plist")
        if sha(manifest) != MANIFEST:
            raise ValueError("Expected the original 23G93 BuildManifest")
        info = plistlib.loads(manifest)
        identities = [entry for entry in info["BuildIdentities"]
                      if entry["Info"]["DeviceClass"] == "vma2macosap"]
        raw = archive.read(KERNEL_MEMBER)
    digest = hashlib.sha384(raw).digest()
    if (info["ProductBuildVersion"] != BUILD or sha(raw) != KERNEL_IM4P_SHA256 or
            {entry["Info"]["RestoreBehavior"] for entry in identities} != {"Erase", "Update"} or
            not all(entry["Manifest"]["KernelCache"]["Digest"] == digest and
                    entry["Manifest"]["KernelCache"]["Info"]["Path"] == KERNEL_MEMBER
                    for entry in identities)):
        raise ValueError("The kernel collection differs from the original 23G93 restore input")
    payload = im4p_payload(raw)
    lib = C.CDLL("/usr/lib/libcompression.dylib")
    decode = bind(lib, "compression_decode_buffer", C.c_size_t, C.c_void_p, C.c_size_t,
                  C.c_char_p, C.c_size_t, C.c_void_p, C.c_int)
    buffer = C.create_string_buffer(67977217)
    size = decode(buffer, len(buffer), payload, len(payload), None, 0x801)  # COMPRESSION_LZFSE
    result = buffer.raw[:size]
    if size != 67977216 or sha(result) != KERNEL_SHA256 or macho_kind(result) != 12:
        raise ValueError("Unexpected decoded 23G93 kernel collection")
    return result


def kdk_inputs(kit, original, prelink_info):
    base = kit / "System/Library"
    version = plistlib.loads((base / "CoreServices/SystemVersion.plist").read_bytes())
    if version["ProductBuildVersion"] != BUILD:
        raise ValueError("Use the matching Apple Kernel Debug Kit for " + BUILD)
    records = {item["CFBundleIdentifier"]: item
               for item in prelink_info(original)[1]["_PrelinkInfoDictionary"]}
    pending = list(ROOTS)
    entries = {}
    while pending:
        name = pending.pop()
        if name in entries:
            continue
        record = records[name]
        bundle_path = record["_PrelinkBundlePath"]
        executable = None
        if name.startswith("com.apple.kpi.") and record.get("OSKernelResource") is True:
            if name in original.entries:
                raise ValueError("Unexpected executable for kernel resource " + name)
            info = {key: value for key, value in record.items() if not key.startswith("_")}
        else:
            bundle = (kit / bundle_path.lstrip("/")).resolve()
            if bundle.suffix != ".kext" or not bundle.is_relative_to(base / "Extensions"):
                raise ValueError("Unexpected restore bundle path for " + name)
            subprocess.run(["/usr/bin/codesign", "--verify", "--strict", "-R=anchor apple", bundle], check=True)
            info = plistlib.loads((bundle / "Contents/Info.plist").read_bytes())
            relative = record["_PrelinkExecutableRelativePath"]
            if relative != "Contents/MacOS/" + info["CFBundleExecutable"]:
                raise ValueError("Mismatched executable path for " + name)
            executable = (bundle / relative).read_bytes()
        dependencies = (info.get("OSBundleLibraries_arm64e") or info.get("OSBundleLibraries_arm64")
                        or info.get("OSBundleLibraries") or {})
        if (info["CFBundleIdentifier"] != name or info["CFBundleVersion"] != record["CFBundleVersion"] or
                dependencies != (record.get("OSBundleLibraries") or {})):
            raise ValueError("The KDK and restore bundle metadata differ for " + name)
        entries[name] = (bundle_path, info, executable, dependencies)
        pending.extend(dependencies)
    return entries


P, U32, U64 = C.c_void_p, C.c_uint32, C.c_uint64


# Structures from Apple's dyld kernel-collection-builder/kernel_collection_builder.h.
class BuildOptions(C.Structure):
    _fields_ = [("version", U64), ("kind", U32), ("strip", U32), ("arch", P), ("verbose", C.c_bool)]


class KextFile(C.Structure):
    _fields_ = [("version", U64), ("path", P), ("data", P), ("dependencies", P),
                ("identifier", P), ("bundle_path", P), ("plist", P), ("strip", U32)]


class CollectionFile(C.Structure):
    _fields_ = [("version", U64), ("kind", U32), ("data", P), ("warnings", P)]


def link_collection(native, entries):
    cf = C.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    string = bind(cf, "CFStringCreateWithCString", P, P, C.c_char_p, U32)
    data = bind(cf, "CFDataCreate", P, P, C.c_char_p, C.c_long)
    plist = bind(cf, "CFPropertyListCreateWithData", P, P, P, C.c_ulong, P, P)
    show = bind(cf, "CFShow", None, P)
    release = bind(cf, "CFRelease", None, P)
    bytes_at = bind(cf, "CFDataGetBytePtr", P, P)
    length = bind(cf, "CFDataGetLength", C.c_long, P)
    array_count = bind(cf, "CFArrayGetCount", C.c_long, P)

    linker = C.CDLL("/usr/lib/libKernelCollectionBuilder.dylib")
    version = bind(linker, "getVersion", None, C.POINTER(U32), C.POINTER(U32))
    create = bind(linker, "createKernelCollectionBuilder", P, C.POINTER(BuildOptions))
    destroy = bind(linker, "destroyKernelCollectionBuilder", None, P)
    add_kernel = bind(linker, "addKernelFile", C.c_bool, P, P, P)
    add_kext = bind(linker, "addKextDataFile", C.c_bool, P, C.POINTER(KextFile))
    run = bind(linker, "runKernelCollectionBuilder", C.c_bool, P)
    errors = bind(linker, "getErrors", C.POINTER(C.c_char_p), P, C.POINTER(U64))
    kext_errors = bind(linker, "getKextErrors", P, P)
    results = bind(linker, "getCollectionFileResults", C.POINTER(C.POINTER(CollectionFile)), P, C.POINTER(U64))
    major, minor = U32(), U32()
    version(C.byref(major), C.byref(minor))
    if major.value != 1:
        raise ValueError("Unsupported Apple KernelCollectionBuilder API")

    owned = []

    def retain(value):
        if not value:
            raise ValueError("Could not create a Core Foundation object")
        owned.append(value)
        return value

    def cf_string(value):
        return retain(string(None, value.encode(), 0x08000100))  # kCFStringEncodingUTF8

    def cf_data(value):
        return retain(data(None, value, len(value)))

    def cf_plist(value):
        return retain(plist(None, cf_data(plistlib.dumps(value)), 0, None, None))

    def failure(message):
        count = U64()
        diagnostics = errors(builder, C.byref(count))
        for index in range(count.value):
            print(diagnostics[index].decode(), file=sys.stderr)
        detail = kext_errors(builder)
        if detail:
            show(detail)
        raise ValueError(message)

    builder = None
    try:
        # v1 baseKC, stripNone and binaryStripNone keep the test symbols.
        options = BuildOptions(1, 1, 1, cf_string("arm64e"), False)
        builder = create(C.byref(options))
        if not builder:
            raise ValueError("Cannot create an Apple kernel collection builder")
        if not add_kernel(builder, cf_string("/System/Library/Kernels/kernel"), cf_data(native)):
            failure("Apple collection builder rejected T70 XNU")
        for name, (bundle, info, executable, dependencies) in sorted(entries.items()):
            path = cf_string(bundle + "/Contents/MacOS/" + info["CFBundleExecutable"]) if executable else None
            item = KextFile(1, path, cf_data(executable) if executable else None, cf_plist(sorted(dependencies)),
                            cf_string(name), cf_string(bundle), cf_plist(info), 1)
            if not add_kext(builder, C.byref(item)):
                failure("Apple collection builder rejected " + name)
        if not run(builder):
            failure("Apple kernel collection link failed")
        count = U64()
        files = results(builder, C.byref(count))
        if count.value != 1:
            raise ValueError("Expected one linked Apple kernel collection")
        file = files[0].contents
        if (file.version, file.kind) != (1, 1):
            raise ValueError("Unexpected kernel collection result")
        if file.warnings and array_count(file.warnings):
            show(file.warnings)
        return C.string_at(bytes_at(file.data), length(file.data)), [major.value, minor.value]
    finally:
        if builder:
            destroy(builder)
        for value in reversed(owned):
            release(value)


def verified_collection(native_sha256):
    record = json.loads(RECORD.read_text())
    raw = COLLECTION.read_bytes()
    if (record["status"] != "linked" or record["build"] != BUILD or
            record["native_sha256"] != native_sha256 or record["sha256"] != sha(raw) or macho_kind(raw) != 12):
        raise ValueError("The 23G93 collection must match the current arm64e XNU")
    image, _ = collection_reader()
    collection = image(raw)
    expected = {"com.apple.kernel", *record["modules"]}
    if set(collection.entries) != expected or not expected.issuperset(ROOTS):
        raise ValueError("Unexpected members in the macOS collection")
    return COLLECTION, collection


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kdk", type=Path, required=True, help="Extracted or installed Apple 23G93 KDK")
    parser.add_argument("--ipsw", type=Path, required=True, help="Original local 23G93 UniversalMac restore IPSW")
    parser.add_argument("--t70-external", action="store_true",
                        help="Include the local T70 USB and SD driver for the Cocoa boot")
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not MAC:
        parser.error("Use the Apple kernel collection builder on macOS")
    if not args.locked:
        os.execv(sys.executable, [sys.executable, str(MU / "Resources/Scripts/with-build-lock"),
                 "T70Pro", "Link signed macOS arm64e extensions", "--", sys.executable, "-B", str(Path(__file__)),
                 *sys.argv[1:], "--locked"])
    build = json.loads(NATIVE_RECORD.read_text())
    native = NATIVE.read_bytes()
    if (build["status"] != "passed" or not build["qemu_arm64e"] or build["target_os_build"] != BUILD or
            build["image"]["sha256"] != sha(native) or macho_kind(native) != 2):
        raise ValueError("Build the 23G93 arm64e kernel first")
    image, prelink_info = collection_reader()
    entries = kdk_inputs(args.kdk.resolve(), image(restore_collection(args.ipsw)), prelink_info)
    COLLECTION.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="link-", dir=COLLECTION.parent) as folder:
        work = Path(folder)
        local_storage = None
        if args.t70_external:
            sys.path.insert(0, str(HERE / "Drivers"))
            from build_t70_external_arm64e import BUNDLE, build_module

            entry, sources = build_module(work, entries)
            if macho_kind(entry[2]) != 11:
                raise ValueError("Expected a locally built arm64e storage kext")
            entries[BUNDLE] = entry
            local_storage = dict(bundle_id=BUNDLE, source_sha256=sources, signing="local ad hoc")
        raw, api = link_collection(native, entries)
        modules = {name: dict(version=info["CFBundleVersion"], sha256=sha(executable))
                   for name, (_, info, executable, _) in entries.items() if executable}
        if macho_kind(raw) != 12 or set(image(raw).entries) != {"com.apple.kernel", *modules}:
            raise ValueError("The linked arm64e collection did not contain the expected extensions")
        record = dict(status="linked", build=BUILD, architecture="arm64e", api=api, modules=modules,
                      native_sha256=sha(native), sha256=sha(raw), bytes=len(raw),
                      restore_collection_sha256=KERNEL_SHA256, kdk_signature_requirement="anchor apple")
        if local_storage:
            record["t70_external_storage"] = local_storage
        staged = work / COLLECTION.name
        staged.write_bytes(raw)
        staged.replace(COLLECTION)
    RECORD.write_text(json.dumps(record, indent=2) + "\n")
    print(RECORD, flush=True)


if __name__ == "__main__":
    main()
