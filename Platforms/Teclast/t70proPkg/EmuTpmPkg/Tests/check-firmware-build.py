#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check a firmware build output for the emulated TPM's link invariants.

  * The runtime engine links only stateless OpenSSL objects: big numbers,
    AES, SHA and the allocator glue. Error queues, RAND, providers, library
    contexts and threads keep global pointers that would go stale when the
    OS remaps runtime memory.
  * The runtime driver exports the PRM module descriptor and both handlers.

Usage: check-firmware-build.py <Build/.../RELEASE_CLANGPDB>
"""
import re
import struct
import sys
from pathlib import Path

ALLOWED_OPENSSL = re.compile(
    r"^(bn_[a-z0-9_]+|aes_core|sha1dgst|sha256|sha512|mem|mem_clr|mem_sec|cpuid|OpensslLibConstructor)\.obj$")
EXPORTS = {"PrmModuleExportDescriptor", "EmuTpmStartHandler", "EmuTpmSyncHandler"}
MODULE = "t70proPkg/EmuTpmPkg/Drivers/EmuTpmRuntimeDxe/EmuTpmRuntimeDxe/OUTPUT"


def openssl_objects(map_path):
    objects = set()
    for line in map_path.read_text().splitlines():
        match = re.search(r"OpensslLibCrypto[^ ]*/([^/ ]+\.obj):\(", line)
        if match:
            objects.add(match.group(1))
    return objects


def pe_exports(path):
    data = path.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError(f"{path}: not a PE image")
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    directory = optional + (112 if magic == 0x20B else 96)
    export_rva = struct.unpack_from("<I", data, directory)[0]
    table = []
    for index in range(sections):
        header = optional + optional_size + 40 * index
        virtual_size, rva, raw_size, raw = struct.unpack_from("<IIII", data, header + 8)
        table.append((rva, max(virtual_size, raw_size), raw))

    def offset(rva):
        for start, size, raw in table:
            if start <= rva < start + size:
                return raw + rva - start
        raise ValueError(f"{path}: RVA {rva:#x} outside the image")

    if export_rva == 0:
        return set()
    export = offset(export_rva)
    count = struct.unpack_from("<I", data, export + 24)[0]
    names_rva = struct.unpack_from("<I", data, export + 32)[0]
    names = set()
    for index in range(count):
        start = offset(struct.unpack_from("<I", data, offset(names_rva) + 4 * index)[0])
        names.add(data[start:data.index(b"\0", start)].decode("ascii"))
    return names


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    output = Path(sys.argv[1]) / "AARCH64" / MODULE
    map_path = output / "EmuTpmRuntimeDxe.map"
    image = output / "EmuTpmRuntimeDxe.efi"
    objects = openssl_objects(map_path)
    stateful = sorted(o for o in objects if not ALLOWED_OPENSSL.match(o))
    if not objects or stateful:
        sys.exit(f"EmuTpmRuntimeDxe links stateful OpenSSL objects: {stateful or 'none found'}")
    missing = sorted(EXPORTS - pe_exports(image))
    if missing:
        sys.exit(f"EmuTpmRuntimeDxe lacks PRM exports: {missing}")
    print(f"EmuTpmRuntimeDxe: {len(objects)} OpenSSL objects, all stateless; PRM exports present")


if __name__ == "__main__":
    main()
