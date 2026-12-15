#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and check the stock T70 Pro Himax pen selector without installing it."""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
TREE = runpy.run_path(str(HERE.parent / "Linux/platform-modules.py"))["tree"]
TOUCH = "/soc/i2c@11e00000/himax_ts@48"


def inventory(data):
    return {key: node["properties"] for key, node in TREE(data)[0].items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", type=Path)
    parser.add_argument("firmware", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    stock = args.dtb.read_bytes()
    fw = args.firmware.read_bytes()
    if hashlib.sha256(stock).hexdigest() != "a3dd45e28ee284f1995374091eca9634f68c88dfddc5ecd27a37cdcc877dd391":
        parser.error("expected the validated T70 Pro effective DTB")
    if hashlib.sha256(fw).hexdigest() != "49852ca3bcc829247f319372003a7c12fac2b3b9a517d61a50c066a24df26add":
        parser.error("expected the T70 Pro HX83132-D firmware")
    if fw[0x25619] != 1 or fw[0x25678:0x2567a] != bytes([1, 10]):
        parser.error("unexpected stylus configuration")
    expected = inventory(stock)
    node = expected[TOUCH]
    if node["compatible"] != b"himax,hxcommon\0" or "himax,proj-name" in node:
        parser.error("unexpected Himax property prefix")
    node["himax,stylus-func"] = (1).to_bytes(4, "big")
    with tempfile.TemporaryDirectory() as temp:
        overlay = Path(temp) / "pen.dtbo"
        merged = Path(temp) / "merged.dtb"
        subprocess.run(["dtc", "-@", "-I", "dts", "-O", "dtb", "-o", overlay,
                        HERE / "t70pro-himax-pen.dtso"], check=True)
        subprocess.run(["fdtoverlay", "-i", args.dtb, "-o", merged, overlay], check=True)
        if inventory(merged.read_bytes()) != expected:
            parser.error("unexpected change outside the single stylus property")
        content = overlay.read_bytes()
    with args.output.open("xb") as out:
        out.write(content)
    print(json.dumps(dict(status="pass", nodes=len(expected), target=TOUCH,
                          property="himax,stylus-func", value=1,
                          overlay_sha256=hashlib.sha256(content).hexdigest())))


if __name__ == "__main__":
    main()
