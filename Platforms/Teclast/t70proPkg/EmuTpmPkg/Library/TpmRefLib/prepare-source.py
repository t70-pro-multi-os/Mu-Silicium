#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Fetch the pinned TPM 2.0 reference sources, or check them without changes.

The sources live outside this repository in their own directory
(<repository>/../tpm-sources/ms-tpm-20-ref). The firmware library reaches them
through the ignored link ms-tpm-20-ref next to this script. Both the commit
and a SHA-256 digest of every checked-out file are pinned in source.json.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
repo = next(p for p in here.parents if (p / "Mu_Basecore").exists() and (p / "Platforms").is_dir())
spec = json.loads((here / "source.json").read_text())["ms-tpm-20-ref"]
root = repo.parent / "tpm-sources" / "ms-tpm-20-ref"
link = here / "ms-tpm-20-ref"


def git(*args, capture=False):
    run = subprocess.check_output if capture else subprocess.check_call
    kwargs = {"text": True} if capture else {}
    return run(["git", "-C", str(root), *args], **kwargs)


def content_digest():
    """SHA-256 over the sorted (path, file SHA-256) list of tracked files."""
    # Skip-worktree ("S") entries are outside the sparse checkout.
    entries = git("ls-files", "-z", "-t", capture=True).split("\0")
    outer = hashlib.sha256()
    for name in sorted(e[2:] for e in entries if e.startswith("H ")):
        data = (root / name).read_bytes()
        outer.update(name.encode() + b"\0" + hashlib.sha256(data).hexdigest().encode() + b"\n")
    return outer.hexdigest()


def verify():
    if not (root / ".git").is_dir():
        sys.exit(f"Missing {root}; run {Path(__file__).name} first")
    head = git("rev-parse", "HEAD", capture=True).strip()
    dirty = git("status", "--porcelain", "--untracked-files=normal", capture=True).strip()
    if head != spec["commit"] or dirty:
        sys.exit(f"{root}: pinned commit mismatch or modified checkout; left unchanged")
    digest = content_digest()
    if digest != spec["sha256"]:
        sys.exit(f"{root}: content digest {digest} does not match source.json")
    target = os.path.relpath(root, here)
    if not link.is_symlink() or os.readlink(link) != target:
        sys.exit(f"{link} must link to {target}; run {Path(__file__).name} first")
    print(f"ms-tpm-20-ref: {head} sha256 {digest}")


def fetch():
    if not root.exists():
        root.mkdir(parents=True)
        if any(root.iterdir()):
            sys.exit(f"{root} is not empty")
        git("init", "-q")
        git("remote", "add", "origin", spec["url"])
        git("sparse-checkout", "set", "--no-cone", *spec["sparse"])
        git("fetch", "-q", "--depth=1", "origin", spec["commit"])
        git("checkout", "-q", "--detach", "FETCH_HEAD")
    target = os.path.relpath(root, here)
    if link.is_symlink() and os.readlink(link) != target:
        sys.exit(f"{link} points elsewhere; left unchanged")
    if not link.exists() and not link.is_symlink():
        link.symlink_to(target, target_is_directory=True)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--check", action="store_true", help="verify only; no fetch or link change")
parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
parser.add_argument("--print-digest", action="store_true", help=argparse.SUPPRESS)
args = parser.parse_args()
if args.print_digest:
    print(content_digest())
    sys.exit(0)
if not args.check and not args.locked:
    os.execv(str(repo / "Resources/Scripts/with-build-lock"),
             ["with-build-lock", "T70Pro", "Prepare pinned TPM reference sources", "--",
              sys.executable, str(Path(__file__).resolve()), "--locked"])
if not args.check:
    fetch()
verify()
