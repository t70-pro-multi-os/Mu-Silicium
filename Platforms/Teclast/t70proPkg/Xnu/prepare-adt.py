#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage hardware ADT using a completely UEFI-allocated initial RAM window."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import uuid
sys.dont_write_bytecode = True
from xnu_paths import OUT, RELEASE
from xnu_adt import interrupt_routes, read_nodes, with_iokit_phandle
here = Path(__file__).resolve().parent
mu = here.parents[3]
project = mu.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--os", choices=("ios", "macos"), default="ios")
parser.add_argument("--root-volume-uuid", type=uuid.UUID,
                    help="Select an existing root volume by the UUID that IOKit publishes")
parser.add_argument("--external-stage", action="store_true",
                    help="Keep removable-root ADT output separate from diagnostic EFI output")
parser.add_argument("--qemu-arm64e", action="store_true",
                    help="Keep the arm64e QEMU allocation ADT separate from the native T70 ADT")
parser.add_argument("--whole-disks", action="store_true")
parser.add_argument("--macos-volume", action="store_true",
                    help="Use a separate ADT for the 23G93 filesystem test with the iOS ABI kernel")
parser.add_argument("--with-data", action="store_true", help="Supply the verified 21H461 RAM Data disk")
parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
args = parser.parse_args()
if args.qemu_arm64e and (args.os != "macos" or args.external_stage or args.macos_volume):
    parser.error("The arm64e QEMU ADT requires the macOS diagnostic target")
os_suffix = "-macos" if args.os == "macos" else ""
if args.qemu_arm64e:
    os_suffix += "-qemu-arm64e"
if args.macos_volume:
    from macos_volume import BUILD, OS_UUID
    if (args.os != "ios" or not args.external_stage or args.root_volume_uuid != OS_UUID or
            args.with_data or args.whole_disks):
        parser.error("The 23G93 mount test needs the external 23G93 root and no 21H461 sidecars")
    os_suffix = "-" + BUILD
if not args.locked:
    os.execv(str(mu / "Resources/Scripts/with-build-lock"),
             ["with-build-lock", "T70Pro", "Prepare XNU runtime allocation ADT", "--",
              sys.executable, str(Path(__file__).resolve()), *sys.argv[1:], "--locked"])
sys.dont_write_bytecode = True
subprocess.run([sys.executable, str(here / "analyze-stock.py"), "--locked"], check=True)
sys.path.insert(0, str(project / "xnu-sources/UniXNU/scripts"))
from unixnu.devicetree import read_fdt, node, hardware_properties, arm_io_window, empty_nvram_proxy
from t70_devices import controllers, export_devices, verify_resources
facts = json.loads((OUT / "analysis/xnu-stock-platform.json").read_text())
raw = Path(facts["dtb"]).read_bytes()
assert hashlib.sha256(raw).hexdigest() == facts["dtb_sha256"]
root = read_fdt(raw)
cpus = next(entry for entry in root.children if entry.name == "cpus")
handles = {entry.scalar("phandle"): entry for entry in root.walk() if "phandle" in entry.properties}
hardware = [entry for entry in root.walk() if "unixnu,adt-name" in entry.properties and entry.enabled()]
stock_blob = (OUT / "stock-fdt/effective.dtb").read_bytes()
if hashlib.sha256(stock_blob).hexdigest() != facts["input_sha256"]["effective.dtb"]:
    raise ValueError("Stock FDT changed after the board check")
stock = read_fdt(stock_blob)
devices = controllers(stock)
base, size = arm_io_window([*hardware, *devices.values()])
intc = next(entry for entry in hardware if entry.strings("unixnu,adt-name") == ["intc"])
io_children = [node(entry.strings("unixnu,adt-name")[0],
                    with_iokit_phandle(hardware_properties(entry, handles, base))) for entry in hardware]
io_children.extend(export_devices(stock, devices, intc, base))
cpu_nodes = []
for index, entry in enumerate(cpus.children):
    cpu_nodes.append(node("cpu" + str(index), [
        ("reg", struct.pack("<I", entry.scalar("reg"))), ("device_type", b"cpu\0"),
        ("compatible", entry.properties["compatible"]),
        ("state", b"running\0" if index == 0 else b"waiting\0"),
        ("timebase-frequency", struct.pack("<I", cpus.scalar("timebase-frequency"))),
        ("cluster-type", struct.pack("<I", ord(entry.strings("unixnu,cluster-type")[0])))]))
# This is an allocation request, not a declaration of physical DRAM. DarwinBoot
# must allocate every page as loader memory before XNU is allowed to use it.
window = 0x10000000
chosen = [("random-seed", os.urandom(256)), *empty_nvram_proxy(),
          ("darwinboot-memory-size", struct.pack("<Q", window))]
if args.whole_disks:
    if not args.with_data:
        parser.error("SHNGROOT requires the matching Data seed")
    chosen.append(("unixnu-userdata", struct.pack("<I", 1)))
memory_map = []
if args.qemu_arm64e:
    memory_map.append(("TrustCache", bytes(16)))
data_seed = None
if args.with_data:
    if not args.external_stage or args.os != "ios" or not args.root_volume_uuid:
        parser.error("--with-data requires the 21H461 external root")
    from data_seed import verified_seed
    data_seed = verified_seed(OUT / "data/21H461", args.root_volume_uuid)
    memory_map.extend([("PackedRAMDisk", bytes(16)), ("TrustCache", bytes(16))])
    chosen.extend([("data-volume-uuid", data_seed["volume_uuid"].encode("ascii") + b"\0"),
                   ("data-seed-sha256", bytes.fromhex(data_seed["sha256"]))])
system_volume_auth = None
chosen_children = [node("memory-map", memory_map)]
if args.os == "ios" or args.qemu_arm64e:
    # Supply the schema expected by Image4 and restrict execution to platform code.
    # The container has no manifest claims.
    chosen_children.append(node("manifest-properties"))
    chosen.extend([("crypto-hash-method", b"sha2-384\0"),
                   ("amfi-only-platform-code", struct.pack("<I", 1))])
if args.root_volume_uuid:
    root_uuid = str(args.root_volume_uuid).upper()
    xml = ('<dict><key>IOProviderClass</key><string>IOMedia</string>'
           '<key>IOPropertyMatch</key><dict><key>UUID</key><string>' + root_uuid +
           '</string></dict></dict>\0')
    chosen.append(("root-matching", xml.encode("ascii")))
    if args.external_stage and args.os == "ios" and not args.macos_volume:
        from restore_inputs import IOS_ROOT, system_volume_auth_blob
        if root_uuid == IOS_ROOT:
            system_volume_auth = system_volume_auth_blob(OUT)
            chosen.append(("system-volume-auth-blob", system_volume_auth))
            chosen_children.append(node("secure-boot-hashes", [
                ("system-volume-auth-blob", system_volume_auth)]))
psci = next(entry for entry in root.children if entry.name == "psci")
children = [node("chosen", chosen, chosen_children), node("cpus", children=cpu_nodes),
            node("psci", hardware_properties(psci, handles)),
            node("arm-io", [("device_type", b"arm-io\0"), ("#address-cells", struct.pack("<I", 2)),
                            ("#size-cells", struct.pack("<I", 2)), ("ranges", struct.pack("<QQQ", 0, base, size)),
                            ("t70-external-controllers", struct.pack("<I", 1))],
                 io_children),
            node("defaults"), node("options"), node("product")]
adt = node("device-tree", [("compatible", root.properties["compatible"]),
                          ("model", root.properties["model"]), ("#address-cells", struct.pack("<I", 2)),
                          ("#size-cells", struct.pack("<I", 2))], children)
routes = interrupt_routes(adt)
resources = verify_resources(read_nodes(adt), devices)
stage_name = f"XnuExternalStage{os_suffix}" if args.external_stage else f"XnuStage{os_suffix}"
stage = RELEASE / stage_name / "xnu/kernel.macho.adt"
stage.parent.mkdir(parents=True, exist_ok=True)
stage.write_bytes(adt)
assert stage.read_bytes() == adt
report = {"status": "staged", "os_abi": args.os, "path": str(stage), "bytes": len(adt), "sha256": hashlib.sha256(adt).hexdigest(),
          "memory_policy": "entire_contiguous_window_allocated_by_DarwinBoot_from_live_UEFI_free_memory",
          "requested_window_bytes": window, "physical_dram_declared": False, "fixed_ram_or_reservations": False,
          "excluded_ranges_enabled": False, "framebuffer_policy": "live_GOP_validated_against_runtime_SEC_display_reservation",
          "iokit_interrupt_routes": routes, "stock_devices": resources,
          "stock_dtb_sha256": facts["input_sha256"]["effective.dtb"],
          "device_exporter_sha256": hashlib.sha256((here / "t70_devices.py").read_bytes()).hexdigest(),
          "root_volume_uuid": str(args.root_volume_uuid) if args.root_volume_uuid else None,
          "system_volume_auth_blob_bytes": len(system_volume_auth) if system_volume_auth else 0,
          "system_volume_auth_blob_sha256": (hashlib.sha256(system_volume_auth).hexdigest()
                                             if system_volume_auth else None),
          "hardware_dtb_sha256": facts["dtb_sha256"], "generator_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
          "device_boot": "not_run", "userspace_supplied": False, "whole_disks": args.whole_disks, "data_seed": data_seed}
scope = "-external" if args.external_stage else ""
(OUT / f"analysis/xnu-adt{scope}{os_suffix}-build.json").write_text(json.dumps(report, indent=2) + "\n")
print(f"PASS: staged 256 MiB allocation ADT with {len(resources)} stock controllers and {len(routes)} resolved IOKit interrupt routes")
