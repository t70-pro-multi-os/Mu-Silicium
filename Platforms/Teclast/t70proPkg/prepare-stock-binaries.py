#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build analysis/stock-binaries from the official firmware RAR.

The RAR is the official Teclast full-image package; the original device backup
folder is not opened. Sparse super/vendor_boot/boot images are unpacked into a
temporary work directory that is deleted when the run ends, so no logical
partition copy is kept in the output. The verified stock kernel Image is placed
at analysis/stock-kernel-image for the offline kernel readers. No device access.
"""
import argparse, hashlib, importlib.util, json, struct, subprocess, sys, tempfile
from pathlib import Path

PKG = Path(__file__).resolve().parent
REPO = PKG.parents[2]
PROJECT = REPO.parent

def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

def digest(data):
    return hashlib.sha256(data).hexdigest()

def is_sparse(path):
    with path.open("rb") as head:
        magic = head.read(4)
    return len(magic) == 4 and struct.unpack("<I", magic)[0] == 0xED26FF3A

def ensure_raw(path, work):
    if not is_sparse(path):
        return path
    raw = path.with_suffix(".raw.img")
    subprocess.run(["simg2img", str(path), str(raw)], check=True)
    if not raw.is_file() or raw.stat().st_size == 0:
        raise ValueError("Sparse image conversion produced nothing: " + str(path))
    return raw

def assemble_partition(stream, super_part, partition, out_path):
    chunk = 4 * 1024 * 1024
    written = 0
    with out_path.open("wb") as target:
        for extent in partition["extents"]:
            for offset in range(0, extent["bytes"], chunk):
                length = min(chunk, extent["bytes"] - offset)
                if extent["type"] == 0:
                    data = stock.read_at(stream, super_part["offset_bytes"] + extent["super_offset"] + offset, length)
                else:
                    data = b"\0" * length
                target.write(data)
                written += length
    if written != partition["bytes"]:
        raise ValueError("Short partition assembly: " + out_path.name)

def verify_boot_kernel(boot_image, kernel_copy):
    with boot_image.open("rb") as source:
        header = source.read(4096)
        if header[:8] != b"ANDROID!" or struct.unpack_from("<I", header, 40)[0] != 4:
            raise ValueError("Not the expected Android boot v4 header")
        size = struct.unpack_from("<I", header, 8)[0]
        if not 0 < size <= 32 * 1024 * 1024 or size + 4096 > boot_image.stat().st_size:
            raise ValueError("Unexpected bounded stock kernel size")
        compressed = source.read(size)
        if len(compressed) != size or compressed[:4] != bytes.fromhex("02214c18"):
            raise ValueError("Truncated or unexpected compressed kernel")
    raw = subprocess.run(["lz4", "-dc"], input=compressed, capture_output=True, check=True).stdout
    if digest(raw) != stock_kernel.EXPECTED or raw[56:60] != b"ARM\x64":
        raise ValueError("Stock ARM64 Image identity mismatch")
    if kernel_copy.exists() and kernel_copy.read_bytes() != raw:
        raise ValueError("Existing verified stock Image copy differs")
    kernel_copy.write_bytes(raw)
    return {"bytes": len(raw), "sha256": digest(raw)}

GNSS_FILES = ("/bin/mnld", "/lib64/mt6789/libmnl.so", "/lib64/android.hardware.gnss-V5-ndk.so",
              "/lib64/vendor.mediatek.hardware.gnss-V3-ndk.so",
              "/lib64/hw/android.hardware.gnss-impl-mediatek.so",
              "/lib64/hw/vendor.mediatek.hardware.gnss-impl.so",
              "/lib64/hw/vendor.mediatek.hardware.gnss.batching-impl.so")

def vendor_a_gnss(erofs, out):
    target = out / "vendor_a_gnss"
    target.mkdir(exist_ok=True)
    files = []
    for source_path in GNSS_FILES:
        name = source_path.rsplit("/", 1)[1]
        listing = erofs(["--ls", "--path=" + source_path.rsplit("/", 1)[0]]).decode("utf-8")
        rows = [line.split() for line in listing.splitlines()]
        match = [row for row in rows if len(row) == 3 and row[2] == name]
        if len(match) != 1 or match[0][1] != "1":
            raise ValueError("Expected exactly one regular stock GNSS file at " + source_path)
        data = erofs(["--cat", "--path=" + source_path])
        out_path = target / name
        if out_path.is_symlink():
            raise ValueError("Refusing GNSS symlink output")
        if out_path.exists():
            if out_path.read_bytes() != data:
                raise ValueError("Existing original GNSS file differs: " + name)
        else:
            out_path.write_bytes(data)
        files.append({"name": name, "path": "vendor_a_gnss/" + name,
                      "source_path": source_path, "bytes": len(data), "sha256": digest(data)})
    manifest = {"schema": 1, "scope": "Static shipped GNSS userspace files; never executed or installed",
                "device_access": False, "partition": "vendor_a", "original_access": "rb",
                "file_count": len(files), "files": files,
                "source_sha256": digest((PKG / "Linux/prepare-stock-firmware.py").read_bytes())}
    (out / "gnss-userspace.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest

def erofs_reader(image):
    def run(option):
        result = subprocess.run(["dump.erofs", *option, str(image)], capture_output=True, check=True)
        if result.stderr:
            raise ValueError("EROFS read reported an error")
        return result.stdout
    return run

def module_selections(hardware, stream, super_part, vendor_boot_image, out):
    """Catalog every shipped module, then select all of them for extraction."""
    catalogs = {}
    boot_result = stock.inspect_vendor_boot(vendor_boot_image.open("rb"),
        {"offset_bytes": 0, "size_bytes": vendor_boot_image.stat().st_size}, hardware, None)
    for index, fragment in enumerate(boot_result["fragments"]):
        catalogs.update({f"vendor_boot_a:{index}:{name}": info for name, info in fragment.get("modules", {}).items()})
    for source in ("vendor_dlkm_a", "system_dlkm_a", "odm_dlkm_a"):
        if source not in partitions_info or partitions_info[source]["bytes"] == 0:
            continue
        result = stock.inspect_dlkm(stream, super_part, partitions_info[source], source, hardware, None)
        catalogs.update({f"{source}:{name}": info for name, info in result.get("modules", {}).items()})
    if not catalogs:
        raise ValueError("No stock modules found in the official firmware")
    extraction = stock.ModuleExtraction(out, sorted(catalogs))
    boot_result = stock.inspect_vendor_boot(vendor_boot_image.open("rb"),
        {"offset_bytes": 0, "size_bytes": vendor_boot_image.stat().st_size}, hardware, extraction)
    for source in ("vendor_dlkm_a", "system_dlkm_a", "odm_dlkm_a"):
        if source not in partitions_info or partitions_info[source]["bytes"] == 0:
            continue
        stock.inspect_dlkm(stream, super_part, partitions_info[source], source, hardware, extraction)
    return extraction.finish(), catalogs

def vendor_a_firmware(firmware, erofs, out, rar, geometry):
    names, excluded = firmware.firmware_names(erofs(["--ls", "--path=/firmware"]).decode("utf-8"))
    target = out / "vendor_a_firmware"
    target.mkdir(exist_ok=True)
    files = []
    total = 0
    for name in names:
        data = erofs(["--cat", "--path=/firmware/" + name])
        total += len(data)
        if (not data and not name.endswith(".cfg")) or total > firmware.MAX_PAYLOAD:
            raise ValueError("Invalid firmware payload size: " + name)
        out_path = target / name
        if out_path.is_symlink():
            raise ValueError("Refusing firmware symlink output")
        if out_path.exists():
            if out_path.read_bytes() != data:
                raise ValueError("Existing original firmware differs: " + name)
        else:
            out_path.write_bytes(data)
        files.append({"name": name, "path": "vendor_a_firmware/" + name, "source_path": "/firmware/" + name,
                      "bytes": len(data), "sha256": digest(data)})
    manifest = {"schema": 1,
                "scope": "Static shipped vendor firmware only; no calibration, modem partitions, userdata or firmware update",
                "device_access": False, "partition": "vendor_a", "original_access": "rb",
                "source_rar": str(rar), "logical_partition_copies_saved": False,
                "lp_checks": geometry, "excluded_nonregular_or_nonfirmware": excluded,
                "file_count": len(files), "total_bytes": sum(item["bytes"] for item in files),
                "files": files, "source_sha256": digest((PKG / "Linux/prepare-stock-firmware.py").read_bytes())}
    checked = firmware.entries(manifest, out)
    manifest["verified_archive_file_count"] = len(checked)
    (out / "firmware-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest

def verify_module_manifest(out):
    manifest = json.loads((out / "manifest.json").read_text())
    if manifest.get("schema") != 1 or manifest.get("device_access") is not False:
        raise ValueError("Extraction manifest was not written as expected")
    for entry in manifest["modules"]:
        target = Path(entry["path"])
        if out.resolve() not in target.resolve().parents or target.is_symlink():
            raise ValueError("Extracted module escaped its directory: " + entry["selection"])
        raw = target.read_bytes()
        if len(raw) != entry["bytes"] or digest(raw) != entry["sha256"]:
            raise ValueError("Extracted module integrity mismatch: " + entry["selection"])
    return manifest

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rar", type=Path, required=True, help="official Teclast full-image RAR")
    parser.add_argument("--hardware", type=Path, default=PROJECT / "analysis/runtime-hardware.json")
    parser.add_argument("--output", type=Path, default=PROJECT / "analysis/stock-binaries")
    parser.add_argument("--work", type=Path, help="empty scratch directory; default under REPO/Build, removed afterwards")
    parser.add_argument("--keep-work", action="store_true")
    args = parser.parse_args()
    global stock, stock_kernel, firmware, partitions_info
    stock = load("stock_inspect", PKG / "inspect-stock-modules.py")
    stock_kernel = load("stock_kernel_inspect", PKG / "inspect-stock-kernel.py")
    firmware = load("stock_firmware", PKG / "Linux/prepare-stock-firmware.py")
    hardware = json.loads(args.hardware.read_text())
    rar = args.rar
    if not rar.is_file():
        raise ValueError("Official firmware RAR is missing: " + str(rar))
    out = args.output
    if (out / "manifest.json").exists() or (out / "firmware-manifest.json").exists():
        raise ValueError("Refusing to overwrite an existing stock-binaries build: " + str(out))
    out.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="stock-binaries-", dir=args.work if args.work else REPO / "Build"))
    try:
        for member in ("Firmware/super.img", "Firmware/vendor_boot.img", "Firmware/boot.img"):
            subprocess.run(["bsdtar", "-x", "-f", str(rar), "-C", str(work), member], check=True)
        super_image = ensure_raw(work / "Firmware/super.img", work)
        vendor_boot_image = ensure_raw(work / "Firmware/vendor_boot.img", work)
        boot_image = ensure_raw(work / "Firmware/boot.img", work)
        kernel_copy = PROJECT / "analysis/stock-kernel-image"
        kernel_copy.parent.mkdir(parents=True, exist_ok=True)
        kernel = verify_boot_kernel(boot_image, kernel_copy)
        super_part = {"offset_bytes": 0, "size_bytes": super_image.stat().st_size}
        with super_image.open("rb") as stream:
            partitions, geometry = stock.logical_partitions(stream, super_part)
            global partitions_info
            partitions_info = partitions
            required = ("vendor_a", "vendor_dlkm_a")
            missing = [name for name in required if name not in partitions]
            if missing:
                raise ValueError("Official super is missing logical partitions: " + ", ".join(missing))
            if not 0 < partitions["vendor_a"]["bytes"] <= 2 * 1024 * 1024 * 1024:
                raise ValueError("vendor_a partition size is out of bounds")
            vendor_a_image = work / "vendor_a.raw"
            assemble_partition(stream, super_part, partitions["vendor_a"], vendor_a_image)
            read_erofs = erofs_reader(vendor_a_image)
            firmware_manifest = vendor_a_firmware(firmware, read_erofs, out, rar, geometry)
            gnss_manifest = vendor_a_gnss(read_erofs, out)
            selection_manifest, catalog = module_selections(hardware, stream, super_part, vendor_boot_image, out)
        module_manifest = verify_module_manifest(out)
        summary = {"kernel_image": kernel, "firmware_files": firmware_manifest["file_count"],
                   "firmware_bytes": firmware_manifest["total_bytes"], "gnss_files": gnss_manifest["file_count"],
                   "modules": len(module_manifest["modules"]), "catalog_modules": len(catalog),
                   "output": str(out)}
        print(json.dumps(summary))
    finally:
        if not args.keep_work:
            import shutil
            shutil.rmtree(work, ignore_errors=True)

if __name__ == "__main__":
    main()
