# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check original 21H461 members, and transport complete disks on external GPT."""
import hashlib
import json
from pathlib import Path
import plistlib
import struct
import sys
import tomllib
from types import SimpleNamespace

COMMON = Path(__file__).resolve().parents[5] / "xnu-sources/UniXNU"
sys.path.insert(0, str(COMMON / "scripts"))
from unixnu.ipsw import Ipsw, im4p_payload

MANIFEST = "199fb5de41c26d86c080b4e8e402c40309c5f42e7bda18c210451b09bcb49bf7"
IOS_ROOT = "04769D26-2CA0-4825-B443-E2E5F88300F2"
MEMBERS = {
    "StaticTrustCache": "044-76040-038.dmg.trustcache",
    "Cryptex1,SystemTrustCache": "044-76034-038.dmg.trustcache",
    "SystemVolume": "044-76040-038.dmg.root_hash",
    "Cryptex1,SystemVolume": "044-76034-038.dmg.root_hash",
}
CACHE_HASHES = ("da88460e6e513438d5307e5c526f76497a74754476a24da29f239f0c90120fc2",
                "d121ba89167e03aafd00fa687c30cd8ebc4ccafd10c1408adb2ba3de12403651")
DISKS = (("OS", 1048576, 6077580800, "e5634d04a8ac35f024845f583394e0a35deb26a04cb0c00286a8674e25a9a4f2"),
         ("SystemOS", 6079643648, 3303014400, "b4908cde41d23e6bc05e6af51a2c9eeb00cf0f863a6a18b1600c96a3fd70414f"))


def check(condition, message):
    if not condition:
        raise ValueError(message)


def original_inputs(out, fetch=False):
    root = out / "tools/xnu-os-ios"
    folder = root / "ipsw/21H461"
    profile = tomllib.loads((COMMON / "profiles/os/ipados-17.7.11-21H461/profile.toml").read_text())
    source = None
    if fetch:
        source = Ipsw(SimpleNamespace(board=profile, out_root=root), spec=profile["ipsw"]["url"])
        folder.mkdir(parents=True, exist_ok=True)

    def read(name):
        dst = folder / Path(name).name
        if source is None or dst.exists():
            return dst.read_bytes()
        check(0 < source.zip.getinfo(name).file_size <= 8 << 20, "Unexpected IPSW member size")
        return source.zip.read(name)

    saved = {"BuildManifest.plist": read("BuildManifest.plist")}
    check(hashlib.sha256(saved["BuildManifest.plist"]).hexdigest() == MANIFEST, "21H461 manifest changed")
    manifest = plistlib.loads(saved["BuildManifest.plist"])
    identities = [i for i in manifest["BuildIdentities"] if i["Info"]["DeviceClass"] == "j120ap"]
    check(manifest["ProductBuildVersion"] == "21H461" and len(identities) == 2 and
          {i["Info"]["RestoreBehavior"] for i in identities} == {"Erase", "Update"},
          "Expected both j120ap identities")
    modules, evidence = [], {}
    for key, name in MEMBERS.items():
        path = "Firmware/" + name
        raw = read(path)
        checksum = hashlib.sha384(raw).digest()
        entries = [identity["Manifest"][key] for identity in identities]
        check(all(e["Info"]["Path"] == path and e["Digest"] == checksum for e in entries),
              "Mismatched 21H461 component: " + key)
        saved[name] = raw
        content = im4p_payload(raw)
        evidence[key] = dict(path=path, sha384=checksum.hex(), bytes=len(raw),
                             personalize=entries[0]["Info"].get("Personalize"), container="IM4P")
        if key.endswith("TrustCache"):
            check(hashlib.sha256(content).hexdigest() == CACHE_HASHES[len(modules)] and
                  struct.unpack_from("<I", content)[0] == 2 and
                  len(content) == 24 + 24 * struct.unpack_from("<I", content, 20)[0],
                  "Only the unchanged release trust caches are supported")
            modules.append(content)
    if fetch:
        for name, raw in saved.items():
            if not (folder / name).exists():
                with (folder / name).open("xb") as handle:
                    handle.write(raw)
    # Do not put a restore IM4P in the DT's runtime volume authentication field.
    bundle = struct.pack("<3I", 2, 12, 12 + len(modules[0])) + b"".join(modules)
    report = dict(build="21H461", members=evidence, manifest_sha256=MANIFEST,
                  trust_cache_sha256=hashlib.sha256(bundle).hexdigest(),
                  trust_cache_entries=[(len(m) - 24) // 24 for m in modules],
                  runtime_volume_auth_blob_supplied=False, snapshot_name_supplied=False)
    return bundle, report


def system_volume_auth_blob(out):
    # Return only the verified 21H461 runtime SystemVolume payload.
    _, evidence = original_inputs(out)
    member = Path("tools/xnu-os-ios/ipsw/21H461/044-76040-038.dmg.root_hash")
    raw = (out / member).read_bytes()
    payload = im4p_payload(raw)
    check(evidence["members"]["SystemVolume"]["bytes"] == len(raw) and
          len(payload) == 208 and struct.unpack_from("<4I", payload) == (2, 0, 1, 32),
          "Unexpected 21H461 SystemVolume authentication payload")
    return payload


def build_layout():
    """Produce the UniXNU v1 two-window directory from the pinned original disk hashes."""
    header = bytearray(4096)
    struct.pack_into("<8sIIQ", header, 0, b"SHNGROOT", 1, 2, 9382658048)
    for index, (name, start, length, digest) in enumerate(DISKS):
        struct.pack_into("<32sQQII32s", header, 24 + 128 * index, name.encode(), start, length,
                         512, 1, bytes.fromhex(digest))
    header[-32:] = hashlib.sha256(header[:-32]).digest()
    check(hashlib.sha256(header).hexdigest() == "bc908a6cf66491055077798550660f40128bfe6dce2fdc0db56e6af96511208d",
          "Unexpected UniXNU directory hash")
    return header


def restore_layout(source, offset, image_sizes):
    # The first 1 MiB holds the UniXNU layout, not a boot-authentication blob.
    header = source.read(4096) if source else build_layout()
    size = 9382658048
    check(len(header) == 4096 and hashlib.sha256(header[:-32]).digest() == header[-32:] and
          struct.unpack_from("<8sIIQ", header) == (b"SHNGROOT", 1, 2, size) and
          (source is None or source.seek(0, 2) == size), "Expected a complete two-window SHNGROOT v1 image")
    windows = {}
    for index, (name, start, length, digest) in enumerate(DISKS):
        record = struct.unpack_from("<32sQQII32s", header, 24 + 128 * index)
        check(record == (name.encode().ljust(32, b"\0"), start, length, 512, 1, bytes.fromhex(digest))
              and image_sizes[name] == length, "Unexpected whole disk window: " + name)
        windows[name] = dict(offset=offset + start, bytes=length, sha256=digest)
    if source:
        source.seek(0)
    return dict(name="userdata", offset=offset, bytes=size, windows=windows)


if __name__ == "__main__":
    import argparse
    from xnu_paths import OUT
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fetch", action="store_true", help="Read missing small members from the pinned restore archive")
    args = parser.parse_args()
    _, report = original_inputs(OUT, args.fetch)
    print(json.dumps(report, indent=2))
