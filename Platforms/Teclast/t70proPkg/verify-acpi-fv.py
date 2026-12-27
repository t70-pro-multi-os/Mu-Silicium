#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare packaged ACPI and installer DEPEX with independently built tables.

This inspects existing FD bytes; it does not execute DXE or prove a fresh full
firmware build. Pass fresh source-built tables to --tables-dir for provenance.
"""
import argparse
import hashlib
import json
import lzma
from pathlib import Path
import struct
import uuid


def sections(data):
    offset = 0
    while offset < len(data):
        assert offset + 4 <= len(data)
        size = int.from_bytes(data[offset:offset+3], 'little')
        header = 4
        if size == 0xffffff:
            assert offset + 8 <= len(data)
            size = struct.unpack_from('<I', data, offset+4)[0]
            header = 8
        assert header <= size <= len(data)-offset
        yield data[offset+3], data[offset+header:offset+size]
        offset = (offset+size+3) & ~3


def files(volume):
    assert volume[40:44] == b'_FVH'
    assert struct.unpack_from('<Q', volume, 32)[0] <= len(volume)
    offset = (struct.unpack_from('<H', volume, 48)[0]+7) & ~7
    result = {}
    while offset+24 <= len(volume) and volume[offset:offset+24] != b'\xff'*24:
        size = int.from_bytes(volume[offset+20:offset+23], 'little')
        assert 24 <= size <= len(volume)-offset
        if volume[offset+18] != 0xf0:
            guid = str(uuid.UUID(bytes_le=volume[offset:offset+16]))
            assert guid not in result
            result[guid] = volume[offset+24:offset+size]
        offset = (offset+size+7) & ~7
    return result


GPU_POWER_DXE = 'f98d2f01-9acc-418d-a230-53ac3ff7288c'


def verify_gpu_power_driver(packaged, build=None):
    """The DXE whose boot record makes GPU0 visible must be in this FV."""
    records = list(sections(packaged[GPU_POWER_DXE]))
    images = [d for k, d in records if k == 0x10]
    dependencies = [d for k, d in records if k == 0x13]
    assert len(images) == len(dependencies) == 1
    if build is not None:
        assert images[0] == (build/'AARCH64/GpuPowerDxe.efi').read_bytes()
    else:
        image = images[0]
        assert len(image) >= 64 and image[:2] == b'MZ'
        pe_offset = struct.unpack_from('<I', image, 0x3c)[0]
        assert pe_offset + 6 <= len(image) and image[pe_offset:pe_offset+6] == b'PE\0\0\x64\xaa'
    assert dependencies[0] == (b'\x02' + uuid.UUID('13a3f0f6-264a-3ef0-f2e0-dec512342f34').bytes_le + b'\x08')
    return dict(module='GpuPowerDxe', embedded_pe_matches_build=build is not None, depex=dependencies[0].hex(),
                gpu_sta_record='0x43F7F500')


def verify_scp_boot_driver(packaged, build):
    """SNS0 needs the sensor-hub handoff created by this exact DXE image."""
    records = list(sections(packaged['6f3b0e52-8d1c-4a57-9e2b-31c7a4d05b86']))
    images = [data for kind, data in records if kind == 0x10]
    dependencies = [data for kind, data in records if kind == 0x13]
    assert images == [(build / 'AARCH64/ScpBootDxe.efi').read_bytes()]
    # PMIC AND (ACPI table AND PCD). EDK2 adds the PCD dependency.
    protocols = ('b6028a3a-8a09-428a-9533-09ab688f4004',
                 'ffe06bdd-6107-46a6-7bb2-5a9c7ec5275c',
                 '13a3f0f6-264a-3ef0-f2e0-dec512342f34')
    assert dependencies == [b''.join(b'\x02' + uuid.UUID(p).bytes_le for p in protocols) + b'\x03\x03\x08']
    return dict(module='ScpBootDxe', embedded_pe_matches_build=True, depex=dependencies[0].hex(),
                sns_sta_record='0x43F7F6C0')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--tables-dir', type=Path, required=True)
    parser.add_argument('--gpu-accelerated', action='store_true')
    parser.add_argument('--windows-sd', action='store_true',
                        help='also require GPU memory in the Device Manager form')
    args = parser.parse_args()
    build, tables = args.build_dir, args.tables_dir
    fd = (build/'FV/SILICIUM_UEFI.fd').read_bytes()
    outer = files(fd)
    guided = list(sections(outer['8642f9e8-2005-4199-89f2-0552c6810876']))
    assert len(guided) == 1 and guided[0][0] == 2
    payload = guided[0][1]
    assert payload[:16] == uuid.UUID('ee4e5898-3914-4259-9d6e-dc7bd79403cf').bytes_le
    offset = struct.unpack_from('<H', payload, 16)[0]-4
    assert 20 <= offset < len(payload)
    volumes = [d for k, d in sections(lzma.decompress(payload[offset:])) if k == 0x17]
    assert len(volumes) == 1
    assert volumes[0] == (build/'FV/FVMAIN.Fv').read_bytes()
    packaged = files(volumes[0])
    raws = [d for k, d in sections(packaged['dc48e1ab-ed92-4cb3-a12f-8149619187ef']) if k == 0x19]
    # C tables are named by file; every one the host build produced (TPM2
    # included) is packaged.
    # EDK2 keeps SoC tables in MT6789/, while build-acpi-host.py writes a flat directory.
    fixed = sorted(tables.rglob("*.acpi"))
    names = {path.read_bytes()[:4]: str(path.relative_to(tables)) for path in fixed}
    assert {b'FACP', b'APIC', b'GTDT', b'PPTT', b'WDAT'} <= names.keys(), names
    assert len(names) == len(fixed), names
    for path in sorted(tables.glob("*.aml")):
        table = path.read_bytes()
        signature = table[:4]
        assert len(table) >= 36 and signature in {b'DSDT', b'SSDT'}, path
        table_id = signature if signature == b'DSDT' else table[16:24].rstrip(b"\x00 ")
        assert table_id and table_id not in names, (table_id, path)
        names[table_id] = path.name
    assert b'DSDT' in names
    assert len(raws) == len(names), (len(raws), names)
    # AcpiPlatformDxe installs the RAW sections in FV order; verify-acpi.py
    # checks cross-table references against DSDT-then-file-name order, so the
    # SSDT sections must appear sorted by their source file name.
    ssdt_files = [names[data[16:24].rstrip(b"\x00 ")] for data in raws if data[:4] == b'SSDT']
    assert ssdt_files == sorted(ssdt_files), ssdt_files
    seen, result = set(), []
    for data in raws:
        signature = data[:4]
        table_id = data[16:24].rstrip(b"\x00 ") if signature == b'SSDT' else signature
        assert table_id in names and table_id not in seen, table_id
        seen.add(table_id)
        size = struct.unpack_from('<I', data, 4)[0]
        assert 36 <= size <= len(data)
        actual = bytearray(data[:size])
        expected = bytearray((tables/names[table_id]).read_bytes())
        assert size == len(expected)
        ignored = [9] + (list(range(32,36)) if signature in (b'DSDT', b'SSDT') else [])
        # Installer recomputes checksums; IASL version is not AML semantics.
        for index in ignored:
            actual[index] = expected[index] = 0
        assert actual == expected, signature
        result.append(dict(signature=signature.decode(), oem_table_id=data[16:24].decode().rstrip("\x00 "),
                           bytes=size, raw_bytes=len(data), ignored_header_offsets=ignored))
    drivers = []
    # A stale standalone GPU app or a detached UiApp build must not pass.
    assert '4f12c592-e4d8-4aa3-88de-a9c297f04056' not in packaged
    ui = (build / 'AARCH64/UiApp.efi').read_bytes()
    assert [d for k, d in sections(packaged['462caa21-7614-4503-836e-8ab6f4662331']) if k == 0x10] == [ui]
    assert all(s.encode('utf-16le') not in ui for s in ('T70 D1', 'I=0000', 'press Enter to toggle'))
    if args.windows_sd:
        for text in ('LTE Radio', 'GPU Memory', 'Driver Default', '2048 MiB', r'\EFI\T70GPU.CFG'):
            assert text.encode('utf-16le') in ui, text
    drivers.append(dict(module='UiApp', embedded_pe_matches_build=True))
    for guid, name in [('cb933912-df8f-4305-b1f9-7b44fa11395c','AcpiPlatform'), ('9622e42c-8e38-4a08-9e8f-54f784652f6b','AcpiTableDxe')]:
        records = list(sections(packaged[guid]))
        images = [d for k,d in records if k == 0x10]
        dependencies = [d for k,d in records if k == 0x13]
        assert len(images) == len(dependencies) == 1
        assert images[0] == (build/'AARCH64'/f'{name}.efi').read_bytes()
        if name == 'AcpiPlatform':
            assert dependencies[0] == (b'\x02'+uuid.UUID('ffe06bdd-6107-46a6-7bb2-5a9c7ec5275c').bytes_le
                + b'\x02'+uuid.UUID('13a3f0f6-264a-3ef0-f2e0-dec512342f34').bytes_le+b'\x03\x08')
            assert uuid.UUID('dc48e1ab-ed92-4cb3-a12f-8149619187ef').bytes_le in images[0]
        else:
            assert dependencies[0] == b'\x02'+uuid.UUID('13a3f0f6-264a-3ef0-f2e0-dec512342f34').bytes_le+b'\x08'
        drivers.append(dict(module=name, embedded_pe_matches_build=True, depex=dependencies[0].hex()))
    # DevinfoAcpiDxe installs, at EndOfDxe, the SSDT that defines \_SB.DVIF
    # from LK's /chosen atag,devinfo. Its template is the module's own AML,
    # built into the image by AmlToC; no static table has its table ID. Its
    # DEPEX is TRUE and PcdLib's, so the PCD protocol alone.
    records = list(sections(packaged['9337ab0f-ddc3-4f2e-95e1-686a7cbf8989']))
    images = [d for k,d in records if k == 0x10]
    dependencies = [d for k,d in records if k == 0x13]
    assert len(images) == len(dependencies) == 1
    assert images[0] == (build/'AARCH64/DevinfoAcpiDxe.efi').read_bytes()
    assert dependencies[0] == b'\x02'+uuid.UUID('13a3f0f6-264a-3ef0-f2e0-dec512342f34').bytes_le+b'\x08'
    templates = list(build.glob('AARCH64/**/DevinfoAcpiDxe/OUTPUT/DevinfoSsdt.aml'))
    assert len(templates) == 1, templates
    template = templates[0].read_bytes()
    assert template[:4] == b'SSDT' and template[16:24] == b'T70DVINF' and template[16:24] not in names
    assert images[0].count(template) == 1
    assert all(d == template for k,d in records if k == 0x19)
    drivers.append(dict(module='DevinfoAcpiDxe', embedded_pe_matches_build=True, depex=dependencies[0].hex(),
                        ssdt_template_bytes=len(template), ssdt_template_in_image=True))
    if b'T70SENS' in names:
        drivers.append(verify_scp_boot_driver(packaged, build))
    # GPU0._STA is gated by the record GpuPowerDxe publishes at ReadyToBoot.
    # Checking only the DSDT would let a perfectly matched GPU INF disappear
    # from PnP when that DXE is absent from the shipped firmware volume.
    if args.gpu_accelerated or GPU_POWER_DXE in packaged:
        drivers.append(verify_gpu_power_driver(packaged, build))
    print(json.dumps(dict(status='pass', scope='existing FD/FV packaging; no DXE execution or device boot', fd_sha256=hashlib.sha256(fd).hexdigest(), tables=result, ssdt_install_order=ssdt_files, drivers=drivers), indent=2))


if __name__ == '__main__':
    main()
