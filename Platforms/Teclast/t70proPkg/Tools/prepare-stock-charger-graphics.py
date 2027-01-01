
from pathlib import Path
import argparse
import hashlib
import struct
import subprocess
import tempfile
import zlib

EXPECTED_LOGO_SHA256 = "284f1a853cd424a8e4cb10218385a90b3e933477f84501edd7eaa23935adc6e1"
CANVAS = (2240, 1400)
FRAME_COUNT = 61
HEADER = struct.Struct("<IHHHHI")
ENTRY = struct.Struct("<4H2I")
SIGNATURE = int.from_bytes(b"TCG1", "little")

FRAMES = {2: CANVAS, **{i: CANVAS for i in range(25, 31)}, 35: CANVAS, 37: CANVAS,
          **{i: CANVAS for i in range(42, 49)}}
SPRITES = {**{i: (84, 121) for i in range(4, 14)}, 14: (108, 121),
           **{i: (304, 52) for i in range(15, 21)}, 36: (304, 1),
           **{i: (96, 150) for i in range(49, 60)}}


def crop_black(raw, width, height):
    # Keep the exact B/G/R channels and store the rectangle that has ink.
    # The source is opaque BGRX, including the black padding.
    stride = width * 4
    black = bytes.fromhex("000000ff") * width
    top, bottom, left, right = height, 0, width, 0
    for y in range(height):
        row = raw[y * stride:(y + 1) * stride]
        if row == black:
            continue
        pixels = memoryview(row).cast("I")
        first = next(x for x, value in enumerate(pixels) if value & 0xFFFFFF)
        last = next(width - x for x, value in enumerate(reversed(pixels)) if value & 0xFFFFFF)
        top, bottom = min(top, y), max(bottom, y + 1)
        left, right = min(left, first), max(right, last)
    if right <= left or bottom <= top:
        raise ValueError("A stock frame is empty")
    pixels = b"".join(raw[(y * width + left) * 4:(y * width + right) * 4]
                      for y in range(top, bottom))
    return left, top, right - left, bottom - top, pixels


def make_pack(logo, compressor, work):
    if hashlib.sha256(logo).hexdigest() != EXPECTED_LOGO_SHA256:
        raise ValueError("T70 Pro G3D1 V1.08 logo.bin SHA-256 mismatch")
    magic, data_bytes = struct.unpack_from("<II", logo)
    if magic != 0x58881688 or 512 + data_bytes > len(logo):
        raise ValueError("Invalid MediaTek logo header")

    body = logo[512:512 + data_bytes]
    count, total = struct.unpack_from("<II", body)
    if count != FRAME_COUNT or total != len(body):
        raise ValueError("Unexpected stock logo frame table")
    offsets = struct.unpack_from(f"<{count}I", body, 8) + (total,)
    if offsets[0] < 8 + 4 * count or any(a >= b for a, b in zip(offsets, offsets[1:])):
        raise ValueError("Invalid stock logo frame offsets")

    table = [(0,) * 6] * count
    table_end = HEADER.size + count * ENTRY.size
    payload = bytearray()
    for index, (width, height) in sorted((FRAMES | SPRITES).items()):
        source = body[offsets[index]:offsets[index + 1]]
        raw = zlib.decompress(source)
        if len(raw) != width * height * 4:
            raise ValueError(f"Unexpected logo frame {index} dimensions")
        if index in FRAMES:
            left, top, width, height, raw = crop_black(raw, width, height)
        else:
            left = top = 0
        # The DXE decompression protocol decodes just the sprites the
        # current frame uses; the firmware volume holds only compact data.
        source_path = work / "sprite.raw"
        compressed_path = work / "sprite.uefi"
        source_path.write_bytes(raw)
        subprocess.run([str(compressor), "-e", "--uefi", "-q", "-o",
                        str(compressed_path), str(source_path)], check=True)
        compressed = compressed_path.read_bytes()
        stored_bytes, output_bytes = struct.unpack_from("<II", compressed)
        if stored_bytes + 8 != len(compressed) or output_bytes != len(raw):
            raise ValueError(f"Malformed UEFI compression for stock frame {index}")
        table[index] = (left, top, width, height, table_end + len(payload), len(compressed))
        payload.extend(compressed)
    header = HEADER.pack(SIGNATURE, *CANVAS, count, 1, table_end + len(payload))
    return header + b"".join(ENTRY.pack(*record) for record in table) + payload


def main():
    parser = argparse.ArgumentParser(description="Pack the T70 Pro stock charging artwork for the firmware volume")
    parser.add_argument("rar", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--compressor", type=Path, required=True)
    args = parser.parse_args()

    import sys
    if sys.byteorder != "little":
        raise SystemExit("The MediaTek logo decoder requires a little-endian build host")
    logo = subprocess.check_output(["unrar", "p", "-inul", str(args.rar.resolve()), "Firmware/logo.bin"])
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="stock-charging-sprites-", dir=args.output.parent) as directory:
        payload = make_pack(logo, args.compressor.resolve(), Path(directory))
        staged = Path(directory) / "StockChargerGraphics.bin"
        staged.write_bytes(payload)
        staged.replace(args.output)
    print(f"Packed {len(FRAMES) + len(SPRITES)} stock charging images ({len(payload)} bytes)")


if __name__ == "__main__":
    main()
