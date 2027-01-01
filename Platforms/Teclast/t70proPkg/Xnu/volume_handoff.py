# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Supply the original SystemVolume input to APFS without changing its verifier."""
import ctypes
import ctypes.util
from collections import defaultdict
import hashlib
import plistlib
import struct
import sys
import uuid
import zipfile

import macos_volume
from restore_inputs import MANIFEST, im4p_payload, check
from unixnu.devicetree import node
from xnu_adt import read_nodes

CHOSEN = "/device-tree/chosen"
IOS_ROOT = "04769D26-2CA0-4825-B443-E2E5F88300F2"
VMA2_DEVICE_TREE = "Firmware/all_flash/DeviceTree.vma2macosap.im4p"
VMA2_IDENTITY_SHA256 = "84fa618ee228a82edff0d1fd744190e0192ef2faf366c87813249bd2db9ddd38"
INPUTS = {
    "21H461": ("j120ap", "044-76040-038.dmg", MANIFEST,
               "559decd34e5c73119b55706ee546016a06ee8faad3c2364a796c728efe7c6192"),
    "23G93": ("vma2macosap", macos_volume.MEMBER, macos_volume.MANIFEST,
              "fc6eaa356ceb6ba72c055e9913b244039ecaf36c805ab92fc975ff76db00dc71"),
}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def verified_payload(build, manifest, raw):
    board, dmg, pinned_manifest, pinned_member = INPUTS[build]
    check(sha(manifest) == pinned_manifest and sha(raw) == pinned_member,
          "The SystemVolume input or BuildManifest differs from the pinned build")
    info = plistlib.loads(manifest)
    matches = [i for i in info["BuildIdentities"] if i["Info"]["DeviceClass"] == board]
    check(info["ProductBuildVersion"] == build and
          {i["Info"]["RestoreBehavior"] for i in matches} == {"Erase", "Update"},
          "Missing matching SystemVolume restore identities")
    path = "Firmware/" + dmg + ".root_hash"
    digest = hashlib.sha384(raw).digest()
    for identity in matches:
        os_image = identity["Manifest"]["OS"]
        record = identity["Manifest"]["SystemVolume"]
        check(os_image["Info"]["Path"] == dmg and record["Info"]["Path"] == path and
              record["Digest"] == digest and record["Info"].get("Personalize") is True,
              "SystemVolume does not describe the selected OS member")
    payload = im4p_payload(raw)
    check(len(payload) == 208 and struct.unpack_from("<4I", payload) == (2, 0, 1, 32),
          "Unexpected SystemVolume payload")
    # The full IM4P is a restore container. Pass only its original octets, and
    # do not equate a digest match with a signed or personalized boot manifest.
    return payload, dict(build=build, member=path, manifest_sha256=pinned_manifest,
                         member_sha384=digest.hex(), payload_sha256=sha(payload),
                         payload_bytes=len(payload), personalized_manifest_supplied=False)


def load_payload(out, build, ipsw=None):
    if build == "21H461":
        check(ipsw is None, "Use the staged 21H461 inputs")
        folder = out / "tools/xnu-os-ios/ipsw" / build
        manifest = (folder / "BuildManifest.plist").read_bytes()
        raw = (folder / (INPUTS[build][1] + ".root_hash")).read_bytes()
    else:
        check(build == macos_volume.BUILD and ipsw is not None and ipsw.is_file(),
              "Use the local 23G93 IPSW for this macOS volume")
        path = "Firmware/" + macos_volume.MEMBER + ".root_hash"
        with zipfile.ZipFile(ipsw) as archive:
            names = archive.namelist()
            check(names.count(path) == names.count("BuildManifest.plist") == 1 and
                  archive.getinfo(path).file_size == 229 and
                  archive.getinfo("BuildManifest.plist").file_size <= 32 << 20,
                  "Missing or ambiguous 23G93 SystemVolume inputs")
            manifest = archive.read("BuildManifest.plist")
            raw = archive.read(path)
    return verified_payload(build, manifest, raw)


def lzfse_decode(payload):
    """Decode the LZFSE stream Apple ships inside DeviceTree IM4P members."""
    if sys.platform != "darwin":
        raise ValueError("The vma2 DeviceTree needs the macOS libcompression")
    lib = ctypes.CDLL(ctypes.util.find_library("compression") or "/usr/lib/libcompression.dylib")
    lib.compression_decode_buffer.restype = ctypes.c_size_t
    lib.compression_decode_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t,
                                              ctypes.c_void_p, ctypes.c_size_t,
                                              ctypes.c_void_p, ctypes.c_int]
    out = ctypes.create_string_buffer(1 << 22)
    decoded = lib.compression_decode_buffer(out, ctypes.sizeof(out), payload, len(payload),
                                            None, 0x801)
    if not decoded:
        raise ValueError("LZFSE decode failed for the vma2 DeviceTree")
    return out.raw[:decoded]


def read_adt_nodes(data):
    """Read an Apple DeviceTree whose property sizes may carry the syscfg flag bit."""
    nodes = {}

    def read_node(offset, parent):
        properties, children = struct.unpack_from("<II", data, offset)
        offset += 8
        attrs = {}
        for _ in range(properties):
            key = data[offset:offset + 32].split(b"\0", 1)[0].decode("ascii")
            size = struct.unpack_from("<I", data, offset + 32)[0] & 0x7fffffff
            offset += 36
            value = data[offset:offset + size]
            offset += (size + 3) & ~3
            if not key or key in attrs:
                raise ValueError("Invalid DeviceTree property name")
            attrs[key] = value
        name = attrs.get("name", b"").rstrip(b"\0").decode("ascii")
        path = parent + "/" + name
        nodes[path] = attrs
        for _ in range(children):
            offset = read_node(offset, path)
        return offset

    if read_node(0, "") != len(data):
        raise ValueError("Unparsed bytes at the end of the DeviceTree")
    return nodes


def load_vma2_identity(ipsw):
    """Return the real 23G93 virtual-platform boot identity properties."""
    with zipfile.ZipFile(ipsw) as archive:
        check(archive.namelist().count(VMA2_DEVICE_TREE) == 1,
              "Missing or ambiguous vma2macosap DeviceTree")
        blob = archive.read(VMA2_DEVICE_TREE)
    check(blob[:2] == b"\x30\x82" and blob[6:10] == b"IM4P", "Unexpected DeviceTree IM4P header")
    pos = 10
    check(blob[pos:pos + 2] == b"\x16\x04" and blob[pos + 2:pos + 6] == b"dtre",
          "Unexpected DeviceTree IM4P tag")
    pos += 6
    check(blob[pos] == 0x16, "Unexpected DeviceTree IM4P description header")
    pos += 2 + blob[pos + 1]
    check(blob[pos] == 0x04 and blob[pos + 1] == 0x82, "Unexpected DeviceTree IM4P payload header")
    length = int.from_bytes(blob[pos + 2:pos + 4], "big")
    payload = blob[pos + 4:pos + 4 + length]
    check(pos + 4 + length <= len(blob) <= pos + 4 + length + 64, "Unexpected DeviceTree IM4P extent")
    raw = lzfse_decode(payload)
    check(sha(raw) == VMA2_IDENTITY_SHA256, "The vma2 DeviceTree differs from the pinned 23G93 identity")
    root = read_adt_nodes(raw)["/device-tree"]
    identity = {}
    for name in ("compatible", "model", "target-type", "target-sub-type", "manufacturer"):
        value = root[name]
        check(value.endswith(b"\0") and value[:-1].rstrip(b"\0") == value[:-1],
              "Malformed vma2 identity string: " + name)
        identity[name] = value
    # The restore-time tree names the target "VMA2MACOS"; the booted virtual
    # platform answers to "vma2macosap", which is also the personalized ticket
    # name on this disk. Keep every other value exactly as Apple shipped it.
    check(identity["target-sub-type"].rstrip(b"\0").upper().endswith(b"AP"),
          "Unexpected vma2 target sub type")
    identity["target-type"] = identity["target-sub-type"].lower()
    return identity


def prepare_adt(original, build, payload, installed=None, cryptexes=False, seed=None, select_root=False,
                *, writable_store=False, identity=None):
    """Round-trip the input tree before adding properties to /chosen only."""
    nodes = read_nodes(original)
    children = defaultdict(list)
    for key in nodes:
        children[key.rsplit("/", 1)[0]].append(key)

    def encode(key):
        fields = [(k, v) for k, v in nodes[key].items() if k != "name"]
        return node(key.rsplit("/", 1)[1], fields, [encode(child) for child in children[key]])

    check(encode("/device-tree") == original, "Unexpected ADT encoding")
    if identity is not None:
        check(set(identity) == {"compatible", "model", "target-type", "target-sub-type", "manufacturer"},
              "Unexpected vma2 identity properties")
        root = nodes["/device-tree"]
        for key, value in identity.items():
            check(key not in root or key in ("compatible", "model", "manufacturer"),
                  "Refusing to replace DeviceTree property " + key)
            root[key] = value
    chosen = nodes[CHOSEN]
    expected = IOS_ROOT if build == "21H461" else str(macos_volume.OS_UUID).upper()
    if select_root and "root-matching" not in chosen:
        matching = {"IOProviderClass": "IOMedia", "IOPropertyMatch": {"UUID": expected}}
        plist = plistlib.dumps(matching, sort_keys=False)
        chosen["root-matching"] = plist.split(b'<plist version="1.0">', 1)[1].split(b"</plist>", 1)[0].strip() + b"\0"
    match = chosen["root-matching"]
    check(plistlib.loads(b"<plist>" + match.removesuffix(b"\0") + b"</plist>") ==
          {"IOProviderClass": "IOMedia", "IOPropertyMatch": {"UUID": expected}},
          "This ADT selects a different root volume")
    check("system-volume-auth-blob" not in chosen and "root-snapshot-name" not in chosen,
          "Refusing to replace existing APFS boot properties")
    chosen["system-volume-auth-blob"] = payload
    if select_root:
        secure_path = CHOSEN + "/secure-boot-hashes"
        if secure_path not in nodes:
            nodes[secure_path] = {"name": b"secure-boot-hashes\0"}
            children[CHOSEN].append(secure_path)
        nodes[secure_path]["system-volume-auth-blob"] = payload
    if cryptexes:
        check(installed and build == "23G93", "Cryptexes require an inspected 23G93 System store")
        preboot = str(uuid.UUID(installed["preboot_uuid"])).upper()
        check(preboot != installed["volume_uuid"] and uuid.UUID(preboot).int != 0, "Invalid Preboot UUID")
        chosen["t70-23g93-preboot-uuid"] = preboot.encode("ascii") + b"\0"
    if installed:
        check(build == "23G93" and installed["sealed"] and installed["build"] == build,
              "Expected an installed, sealed 23G93 System volume")
        name = installed["snapshot"]
        check(name == "com.apple.os.update-" + payload[16:48].hex().upper(),
              "The installed System snapshot does not match this SystemVolume")
        target = str(uuid.UUID(installed["volume_uuid"])).upper()
        check(match.count(expected.encode()) == 1, "Ambiguous root volume selector")
        chosen["root-matching"] = match.replace(expected.encode(), target.encode())
        chosen["root-snapshot-name"] = name.encode("ascii") + b"\0"
    if writable_store:
        check(select_root and installed and seed is None, "Writable storage needs the installed arm64e System")
        store = installed["identity"]
        offset, length = store["store_offset"], store["store_bytes"]
        check(offset % 512 == length % 512 == 0 and
              offset >= 34 * 512 and 0 < length <= store["image_bytes"] - offset - 33 * 512,
              "Invalid installed APFS store extent")
        group = str(uuid.UUID(installed["volume_group_uuid"])).upper()
        check(uuid.UUID(group).int != 0 and group not in (target, installed["preboot_uuid"]),
              "Invalid installed APFS volume group")
        # libignition reads kern.bootuuid to choose the directory inside
        # Preboot. The System volume itself is selected by root-matching.
        group_bytes = group.encode("ascii") + b"\0"
        chosen["apfs-preboot-uuid"] = group_bytes
        chosen["boot-uuid"] = group_bytes
        chosen["t70-qemu-usb-write-range"] = struct.pack("<QQ", offset // 512, length // 512)
    if seed is not None:
        check(cryptexes and seed["build"] == build and seed["os_uuid"] == target and
              seed["volume_uuid"] not in (target, preboot), "Mismatched 23G93 RAM Data")
        memory = nodes[CHOSEN + "/memory-map"]
        check("PackedRAMDisk" not in memory and
              ("TrustCache" not in memory or memory["TrustCache"] == bytes(16)),
              "Unexpected ADT sidecars")
        memory["PackedRAMDisk"] = bytes(16)
        memory["TrustCache"] = bytes(16)
        chosen["data-volume-uuid"] = seed["volume_uuid"].encode("ascii") + b"\0"
        chosen["data-seed-sha256"] = bytes.fromhex(seed["sha256"])
    elif select_root:
        memory = nodes[CHOSEN + "/memory-map"]
        check("TrustCache" not in memory or memory["TrustCache"] == bytes(16),
              "Unexpected trust cache placeholder")
        memory["TrustCache"] = bytes(16)
    result = encode("/device-tree")
    check(read_nodes(result) == nodes, "ADT volume input readback mismatch")
    return result


def original_trust_caches(ipsw):
    """Verify and concatenate only the three original 23G93 release caches."""
    keys = {
        "StaticTrustCache": "c90b149bc382c2c318b4e38d6a8dbedd76e67a94ead828e8371cbdfdbc22dcf9",
        "Cryptex1,SystemTrustCache": "78a16fd08eade1a6ca0228106cd2642e36e36429537b3630103f9b116e772690",
        "Cryptex1,AppTrustCache": "f3be806f68f0386c73dae7f2ea3250941e7c6293993f176c8319ebd76de07bc5",
    }
    caches, counts = [], []
    with zipfile.ZipFile(ipsw) as archive:
        raw = archive.read("BuildManifest.plist")
        check(sha(raw) == macos_volume.MANIFEST, "Unexpected 23G93 trust cache manifest")
        identities = [i["Manifest"] for i in plistlib.loads(raw)["BuildIdentities"]
                      if i["Info"]["DeviceClass"] == "vma2macosap"]
        check(len(identities) == 3, "Missing release identities")
        for name, pin in keys.items():
            path = identities[0][name]["Info"]["Path"]
            check(archive.namelist().count(path) == 1 and archive.getinfo(path).file_size < 16 << 20,
                  "Missing or ambiguous original trust cache")
            blob = archive.read(path)
            digest = hashlib.sha384(blob).digest()
            check(all(i[name]["Info"]["Path"] == path and i[name]["Digest"] == digest for i in identities),
                  "Release cache does not match the restore manifest")
            cache = im4p_payload(blob)
            check(sha(cache) == pin and struct.unpack_from("<I", cache)[0] == 2, "Wrong release trust cache")
            count, = struct.unpack_from("<I", cache, 20)
            check(len(cache) == 24 * (count + 1), "Truncated cache")
            counts.append(count)
            caches.append(cache)
    return (struct.pack("<4I", 3, 16, 16 + len(caches[0]), 16 + len(caches[0]) + len(caches[1])) +
            b"".join(caches)), counts
