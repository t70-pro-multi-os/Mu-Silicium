#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that firmware-owned memory is the same at every boot.

Windows resumes from S4 only if the firmware's ranges match the boot that
hibernated (oem-uefi, "Hibernation State (S4) transition requirements"); else
winresume.efi stops with 0xC0000411. The unchanged trial firmware boots on the
QEMU test board with different disks, keyboards and LK inputs. Each boot takes
the real GetMemoryMap after ReadyToBoot, then leaves boot services.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import json
import runpy
import struct
import subprocess
import sys

PACKAGE = Path(__file__).resolve().parents[1]
REPO = PACKAGE.parents[2]
HARNESS = PACKAGE / "Tests/Qemu"
STOCK_DTB = REPO.parent / "analysis/stock-fdt/effective.dtb"
SOURCE = ["--usb-power-path", "typec-source"]
BOOTS = {
    "no-disk": [],
    "recovery": ["--lk-boot-mode", "2"],
    "devinfo": ["--devinfo-fixture", "valid"],
    "sd": ["--sd"],
    "sd-keyboard": ["--sd", "--usb", "keyboard", *SOURCE],
    "ufs": ["--ufs"],
    "keyboard": ["--usb", "keyboard", *SOURCE],
    "usb-disk": ["--usb", "hub", *SOURCE],
}
# Microsoft UEFI firmware requirements define OS physical memory through the
# system address map, excluding only Reserved, Unusable and undefined ranges.
# For EFI_MEMORY_TYPE, these are the RAM-backed types used by the OS: loader,
# boot services, runtime, conventional, ACPI reclaim/NVS, persistent and
# unaccepted memory. MMIO, MMIO port space, PAL code and Reserved are excluded.
OS_PHYSICAL_TYPES = frozenset((1, 2, 3, 4, 5, 6, 7, 9, 10, 14, 15))
# Preserve the previous exact firmware-owned comparison unchanged.
OWNED_OS_TYPES = frozenset((1, 2, 3, 4, 7))
EFI_MEMORY_RUNTIME = 0x8000000000000000
BINS = {0: "Reserved", 5: "RuntimeServicesCode", 6: "RuntimeServicesData",
        9: "ACPIReclaim", 10: "ACPIMemoryNVS"}
DXE_HEAP = range(0x44400000, 0x47C80000)  # MemoryMapLib.c "DXE Heap"


def normalize_ranges(ranges):
    # Merge adjacent ranges across EFI type boundaries. Reject overlaps.
    merged = []
    for start, end in sorted(ranges):
        if end <= start:
            raise AssertionError(f"invalid physical range {start:#x}..{end:#x}")
        if merged and start < merged[-1][1]:
            raise AssertionError(f"overlapping physical ranges at {start:#x}")
        if merged and start == merged[-1][1]:
            merged[-1][1] = end
        else:
            merged.append([start, end])
    return merged


def memory_map_signature(entries):
    os_ranges = []
    runtime_ranges = []
    for kind, start, _virtual, pages, attributes in entries:
        if pages == 0:
            continue
        end = start + (pages << 12)
        if kind in OS_PHYSICAL_TYPES:
            os_ranges.append((start, end))
        if attributes & EFI_MEMORY_RUNTIME:
            runtime_ranges.append((start, end))
    return {
        "os_physical": normalize_ranges(os_ranges),
        "runtime": normalize_ranges(runtime_ranges),
    }


def check_memory_map_signature(reference, candidate, name):
    if reference["os_physical"] != candidate["os_physical"]:
        raise AssertionError(
            f"{name}: OS physical memory differs: "
            f"{reference['os_physical']} != {candidate['os_physical']}")
    if reference["runtime"] != candidate["runtime"]:
        raise AssertionError(
            f"{name}: EFI_MEMORY_RUNTIME ranges differ: "
            f"{reference['runtime']} != {candidate['runtime']}")


def verify_camera_dma(pool, entries):
    """The CAMS descriptor must describe pages that remain reserved at EBS."""
    start, size = pool["base"], pool["bytes"]
    end = start + size
    assert 0x40000000 <= start and end <= 0x100000000 and size == 0x01000000
    reserved = []
    for kind, base, _virtual, pages, attributes in entries:
        stop = base + (pages << 12)
        if pages and base < end and start < stop:
            assert kind == 0 and not attributes & EFI_MEMORY_RUNTIME, (
                "camera DMA intersects OS or runtime memory", kind, hex(base), pages)
            reserved.append((max(base, start), min(stop, end)))
    assert normalize_ranges(reserved) == [[start, end]], ("camera DMA reservation has a hole", pool)


def memory_map_comparison_smoke():
    runtime = EFI_MEMORY_RUNTIME
    baseline = [
        (1, 0x1000, 0, 3, 0),       # LoaderCode
        (4, 0x4000, 0, 4, 0),       # BootServicesData
        (7, 0x9000, 0, 3, 0),       # ConventionalMemory
    ]
    repartitioned = [
        (1, 0x1000, 0, 1, 0),       # changed LoaderCode boundary
        (2, 0x2000, 0, 2, 0),       # LoaderData
        (3, 0x4000, 0, 1, 0),       # changed BootServices boundary
        (4, 0x5000, 0, 3, 0),       # BootServicesData
        (7, 0x9000, 0, 3, 0),
    ]
    reference = memory_map_signature(baseline)
    assert memory_map_signature(repartitioned) == reference, "equivalent loader/boot-services partition changed the normalized map"

    one_page_hole = [
        (1, 0x1000, 0, 3, 0),
        (4, 0x5000, 0, 3, 0),       # 0x4000..0x5000 is missing
        (7, 0x9000, 0, 3, 0),
    ]
    hole = memory_map_signature(one_page_hole)
    assert hole["os_physical"] != reference["os_physical"], "one-page OS memory hole was accepted"
    assert hole["runtime"] == reference["runtime"], "the OS-hole fixture unexpectedly changed runtime memory"

    runtime_marked_os_memory = [
        *baseline[:-1],
        (7, 0x9000, 0, 3, runtime),  # same OS pages with EFI_MEMORY_RUNTIME set
    ]
    marked = memory_map_signature(runtime_marked_os_memory)
    assert marked["os_physical"] == reference["os_physical"], "runtime attribute changed OS physical pages"
    assert marked["runtime"] != reference["runtime"], "runtime-marked OS memory was not captured"

    pool = {"base": 0xA0000000, "bytes": 0x01000000}
    verify_camera_dma(pool, [(0, 0x9FFF0000, 0, 2064, 0), (0, 0xA0800000, 0, 2048, 0)])
    for bad in (((7, 0xA0000000, 0, 4096, 0),),
                ((0, 0xA0000000, 0, 4095, 0),),
                ((0, 0xA0000000, 0, 4096, runtime),)):
        try:
            verify_camera_dma(pool, bad)
        except AssertionError:
            continue
        raise AssertionError("invalid camera DMA reservation accepted")


def boot(arguments):
    """Run verify-qemu.py and take the map at the end of its own probe."""
    sys.path.insert(0, str(HARNESS))
    import firmware_probe
    checks = firmware_probe.exercise

    def exercise(remote, monitor, build, out, mode, report):
        checks(remote, monitor, build, out, mode, report)
        probe = firmware_probe.Probe(remote, monitor, build, out)
        probe.refresh()
        probe.call("BdsDxe", "EfiSignalEventReadyToBoot")
        at, statistics = probe.scratch, probe.address("DxeCore", "mMemoryTypeStatistics")
        # EFI_MEMORY_TYPE_STATISTICS: base, last byte, pages in use, pages of the bin.
        bins = lambda: {kind: struct.unpack("<4Q", remote.memory(statistics + 48 * kind, 32)) for kind in BINS}
        probe.write(at, struct.pack("<Q", 0x20000))
        status = probe.call("DxeCore", "CoreGetMemoryMap", at, at + 0x10000, at + 8, at + 16, at + 24)
        assert status == 0, hex(status)
        size, key, stride = struct.unpack("<3Q", remote.memory(at, 24))
        data = remote.memory(at + 0x10000, size)
        entries = [struct.unpack_from("<I4xQQQQ", data, place) for place in range(0, size, stride)]
        result = {"bins": bins(), "owned": sorted((start, pages, kind, attributes)
                  for kind, start, _, pages, attributes in entries if kind not in OWNED_OS_TYPES),
                  "memory": memory_map_signature(entries)}
        camera_dma = report["installed_acpi"].get("camera_dma")
        if camera_dma:
            verify_camera_dma(camera_dma, entries)
            result["camera_dma"] = camera_dma
        image = probe.read64(probe.address("DxeCore", "gDxeCoreImageHandle"))
        result["exit"] = probe.call("DxeCore", "CoreExitBootServices", image, key)
        result["bins_after_exit"] = bins()
        (out / "s4-map.json").write_text(json.dumps(result))

    firmware_probe.exercise = exercise
    sys.argv = [str(HARNESS / "verify-qemu.py"), *arguments]
    runpy.run_path(sys.argv[0], run_name="__main__")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="new directory for the runs")
    parser.add_argument("--build-dir", type=Path, default=REPO / "Build/t70proPkg/RELEASE_CLANGPDB",
                        help="output of build.sh firmware-trial")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--qemu", type=Path, help="T70 board binary built by Tests/Qemu/prepare-qemu.py")
    parser.add_argument("--sd-write-test", action="store_true",
                        help="expect the Windows SD profile on the two virtual SD boots")
    parser.add_argument("--camera-dma", action="store_true",
                        help="require the same camera DMA reservation in all virtual boots")
    options = parser.parse_args()
    options.output.mkdir(parents=True)

    def run(name):
        out = options.output / name
        flags = ["--sd-write-test"] if options.sd_write_test and "--sd" in BOOTS[name] else []
        if options.qemu:
            flags.extend(["--qemu", options.qemu])
        with (options.output / (name + ".log")).open("w") as log:
            done = subprocess.run([sys.executable, "-B", __file__, "--boot", "--output", out, "--build-dir",
                                   options.build_dir, "--seconds", "6", *BOOTS[name], *flags], stdout=log,
                                  stderr=subprocess.STDOUT, timeout=600)
        assert done.returncode == 0, f"{name}: boot failed, see {log.name}"
        return json.loads((out / "s4-map.json").read_text())

    with ThreadPoolExecutor(options.jobs) as pool:
        results = dict(zip(BOOTS, pool.map(run, BOOTS)))
    first, reference = next(iter(results.items()))
    for name, result in results.items():
        check_memory_map_signature(reference["memory"], result["memory"], name)
        moved = [entry for entry in result["owned"] + reference["owned"]
                 if (entry in result["owned"]) != (entry in reference["owned"])]
        assert not moved, f"{name} and {first} differ: " + ", ".join(
            f"{start:#x}+{pages:#x} type {kind} {attributes:#x}" for start, pages, kind, attributes in moved)
        assert result["exit"] == 0, (name, "ExitBootServices", hex(result["exit"]))
        assert result["bins_after_exit"] == result["bins"], (name, "firmware memory changed after the map was taken")

    # Only a bin keeps its place, so nothing firmware-owned may lie beside them
    # in the heap, and each needs room: the tablet adds LK's DTB, which
    # BootStatusDxe copies to ACPI reclaim memory, and the buffers of its three
    # I2C buses, which these boots do not start; one eighth stays free.
    if options.camera_dma:
        camera_dma = reference.get("camera_dma")
        assert camera_dma, f"{first}: missing camera DMA reservation"
        for name, result in results.items():
            assert result.get("camera_dma") == camera_dma, f"{name}: camera DMA reservation differs"
        print(f"Camera DMA at {camera_dma['base']:#x}, {camera_dma['bytes'] >> 20} MiB, "
              f"reserved in {len(results)} boots")
    table = {int(kind): values for kind, values in reference["bins"].items()}
    heap = [entry[:3] for entry in reference["owned"] if entry[0] in DXE_HEAP]
    assert heap == sorted([base, pages, kind] for kind, (base, _, _, pages) in table.items()), heap
    for kind, (base, _, _, pages) in table.items():
        used = max(result["bins"][str(kind)][2] for result in results.values())
        if kind == 9:
            used += (STOCK_DTB.stat().st_size + 0xFFF) >> 12
        if kind == 6:
            used += 3 * 32  # I2cDxe.c:370, one buffer for each of the three buses in I2cPlatformDxe
        assert used * 8 <= pages * 7, f"raise PcdMemoryTypeEfi{BINS[kind]}: {used} of {pages} pages used"
        print(f"{BINS[kind]:20} {base:#x} {pages:5} pages, {used:4} used")
    print(f"S4 memory map: {len(reference['owned'])} firmware-owned ranges identical in {len(results)} boots; QEMU, no device")


if __name__ == "__main__":
    if sys.argv[1:2] == ["--boot"]:
        boot(sys.argv[2:])
    elif sys.argv[1:2] == ["--self-test"]:
        memory_map_comparison_smoke()
        print("S4 map comparison smoke: partition boundaries, one-page hole and EFI_MEMORY_RUNTIME passed")
    else:
        memory_map_comparison_smoke()
        main()
