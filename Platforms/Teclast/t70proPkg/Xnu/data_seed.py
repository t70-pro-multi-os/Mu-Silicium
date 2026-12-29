# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate the exact 21H461 volatile Data inputs before creating an ADT."""
import json
from pathlib import Path
import struct
import sys
import uuid

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4] / "xnu-sources/DarwinBoot/Test"))
import packed_ramdisk


def verified_seed(folder, os_uuid):
    path = folder / "data.dbr"
    report = json.loads((folder / "seed.json").read_text())
    if (report["build"] != "21H461" or report["os_uuid"] != str(os_uuid).upper()
            or report["persistent"] is not False or report["user_setup_modified"] is not False
            or report["source_sha256"] != "3f99b859c9728379110b66657c7b15285bcb1925ad8b5726542e2cdcf8b1028d"
            or path.is_symlink() or not 32 <= path.stat().st_size <= 32 << 20):
        raise ValueError("Incompatible APFS Data source or installation mode")
    metadata, page = packed_ramdisk.inspect(path)
    if (not metadata["packed"] or metadata["bytes"] != 1 << 30 or
            any(report.get(key) != value for key, value in metadata.items()) or
            struct.unpack_from("<4sIQ", page, 32) != (b"NXSB", 4096, 1 << 18)):
        raise ValueError("Data packing, APFS size or digest mismatch")
    # Cross-check the volume identity inside the new single-volume seed.
    # In 21H461 APSB the volume UUID is at 0xf0. This is not the NXSB UUID.
    _, regions = packed_ramdisk.regions(path.read_bytes())
    ids = {str(uuid.UUID(bytes=bytes(chunk[i+240:i+256]))).upper()
           for _, chunk in regions for i in range(0, len(chunk), 4096)
           if chunk[i+32:i+36] == b"APSB" and chunk[i+704:i+709] == b"Data\0"}
    if ids != {report["volume_uuid"]} or report["os_uuid"] in ids:
        raise ValueError("Data volume UUID mismatch")
    return report
