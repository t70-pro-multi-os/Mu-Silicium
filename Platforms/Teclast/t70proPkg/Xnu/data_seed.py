# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate volatile APFS Data inputs before creating an ADT."""
import json
from pathlib import Path
import struct
import sys
import uuid

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4] / "xnu-sources/DarwinBoot/Test"))
import packed_ramdisk


def verified_seed(folder, os_uuid, build="21H461"):
    path = folder / "data.dbr"
    report = json.loads((folder / "seed.json").read_text())
    import macos_volume
    sources = {"21H461": "3f99b859c9728379110b66657c7b15285bcb1925ad8b5726542e2cdcf8b1028d",
               macos_volume.BUILD: macos_volume.MEMBER_SHA256}
    if (build not in sources or report["build"] != build or report["os_uuid"] != str(os_uuid).upper()
            or report["persistent"] is not False or report["user_setup_modified"] is not False
            or report["source_sha256"] != sources[build]
            or folder.is_symlink() or (folder / "seed.json").is_symlink()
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


def macos_seed(out, system_uuid):
    """Create a fresh volatile APFS mount fixture, never a copy of a VM Data volume."""
    import runpy
    import subprocess
    import tempfile
    import macos_volume

    folder = out / "data" / macos_volume.BUILD
    if folder.exists():
        return verified_seed(folder, system_uuid, macos_volume.BUILD)
    if sys.platform != "darwin" or folder.is_symlink() or folder.parent.is_symlink():
        raise ValueError("Create the initial 23G93 Data volume on the Mac")
    folder.parent.mkdir(exist_ok=True)
    mount = runpy.run_path(str(HERE / "prepare-data-seed.py"))["mount"]
    with tempfile.TemporaryDirectory(prefix="t70-data-") as work, \
            tempfile.TemporaryDirectory(prefix="data-", dir=folder.parent) as stage:
        tmp = Path(work)
        raw = tmp / "Data.cdr"
        subprocess.run(["hdiutil", "create", "-size", "1g", "-layout", "NONE", "-fs", "APFS",
                        "-volname", "Data", "-type", "UDTO", raw], check=True)
        if raw.stat().st_size != 1 << 30:
            raise ValueError("Unexpected APFS Data geometry")
        # These are mount points only. No user records, passwords or setup markers.
        dirs = ("Applications", "Library/Preferences", "System/Library", "Users", "Volumes",
                "private/etc", "private/tmp", "private/var/db", "private/var/log",
                "private/var/run", "private/var/tmp", "usr/local", "mnt", "opt")
        with mount(raw, tmp / "data", False) as volume_uuid:
            for name in dirs:
                (tmp / "data" / name).mkdir(parents=True, exist_ok=True)
            for name in ("private/var/tmp", "private/tmp"):
                (tmp / "data" / name).chmod(0o1777)
        with mount(raw, tmp / "readback", True) as observed:
            if observed != volume_uuid or not all((tmp / "readback" / name).is_dir() for name in dirs):
                raise ValueError("macOS Data readback mismatch")
        ready = Path(stage) / "ready"
        ready.mkdir()
        record = dict(build=macos_volume.BUILD, os_uuid=str(system_uuid).upper(),
                      source_sha256=macos_volume.MEMBER_SHA256, volume_uuid=volume_uuid,
                      persistent=False, user_setup_modified=False, template_populated=False,
                      mount_fixture_only=True)
        record.update(packed_ramdisk.pack(raw, ready / "data.dbr"))
        (ready / "seed.json").write_text(json.dumps(record, indent=2) + "\n")
        verified_seed(ready, system_uuid, macos_volume.BUILD)
        ready.rename(folder)
    return verified_seed(folder, system_uuid, macos_volume.BUILD)
