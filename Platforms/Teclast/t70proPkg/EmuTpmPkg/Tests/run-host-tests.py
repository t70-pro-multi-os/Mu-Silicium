#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests of the firmware TPM engine through tpm2-tools (mssim transport).

Also runs the NV crash test, the store driver test (fake boot services),
the PCR0 event log test, the ACPI table test (acpiexec) and the layout
cross-check.

Needs: cc, ar, static libcrypto (libssl-dev), tpm2-tools,
libtss2-tcti-mssim0t64 and acpica-tools. Builds into a temporary directory
unless --build-dir is given; nothing is written into the repository.
"""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import acpitest  # noqa: E402
import hostbuild  # noqa: E402

PASSED = []


def check(name, condition, detail=""):
    if not condition:
        sys.exit(f"FAIL {name} {detail}")
    PASSED.append(name)
    print(f"ok   {name}")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    return port if port % 2 == 0 else port + 1


class Server:
    def __init__(self, binary, state, port, work):
        self.binary, self.state, self.port, self.work = binary, state, port, work
        self.proc = None

    def start(self):
        self.err = open(self.work / "server.err", "a")
        self.proc = subprocess.Popen([str(self.binary), "--state", str(self.state), "--port", str(self.port)],
                                     stdout=subprocess.PIPE, stderr=self.err, text=True)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.1).close()
                return
            except OSError:
                time.sleep(0.05)
        sys.exit("server did not start")

    def kill(self):
        """Power is cut: the process dies without any orderly step."""
        self.proc.send_signal(signal.SIGKILL)
        self.proc.wait()

    def stop(self):
        with socket.create_connection(("127.0.0.1", self.port + 1)) as s:
            s.sendall(struct.pack(">I", 21))
            s.recv(4)
        out, _ = self.proc.communicate(timeout=30)
        return json.loads(out.strip().splitlines()[-1])


def tpm(work, *args, ok=True):
    """Run one tpm2-tools command. There is no resource manager in front of
    the engine (TBS plays that part on Windows), so transient objects are
    flushed after every command to stay within the three loaded slots."""
    result = subprocess.run(["tpm2_" + args[0], *args[1:]], cwd=work, capture_output=True, text=True)
    if args[0] != "flushcontext":
        subprocess.run(["tpm2_flushcontext", "-t"], cwd=work, capture_output=True)
    if ok and result.returncode != 0:
        sys.exit(f"tpm2_{args[0]} failed: {result.stderr}")
    return result


def pcr_value(work, spec):
    out = tpm(work, "pcrread", spec).stdout
    return out.strip().splitlines()[-1].split(":")[-1].strip().lower().removeprefix("0x")


def scenario(work, server):
    os.environ["TPM2TOOLS_TCTI"] = f"mssim:host=127.0.0.1,port={server.port}"

    tpm(work, "startup", "-c")
    fixed = tpm(work, "getcap", "properties-fixed").stdout
    check("startup+getcap", '"EMU "' in fixed and "1.83" in fixed)
    pcrs = tpm(work, "getcap", "pcrs").stdout
    check("pcr banks sha1+sha256 active", "sha1: [ 0, 1, 2" in pcrs and "sha256: [ 0, 1, 2" in pcrs, pcrs)
    algs = tpm(work, "getcap", "algorithms").stdout
    check("algorithms rsa/ecc/aes/sha256", all(a in algs for a in ("rsa:", "ecc:", "aes:", "sha256:")))
    curves = tpm(work, "getcap", "ecc-curves").stdout
    check("curves p256+p384", "TPM2_ECC_NIST_P256" in curves and "TPM2_ECC_NIST_P384" in curves, curves)

    (work / "msg").write_bytes(b"firmware tpm host test\n")
    tpm(work, "createprimary", "-C", "o", "-G", "rsa2048", "-c", "rsa.ctx")
    tpm(work, "create", "-C", "rsa.ctx", "-G", "rsa2048:rsassa-sha256", "-u", "k.pub", "-r", "k.priv")
    tpm(work, "load", "-C", "rsa.ctx", "-u", "k.pub", "-r", "k.priv", "-c", "k.ctx")
    tpm(work, "sign", "-c", "k.ctx", "-g", "sha256", "-o", "k.sig", "-f", "plain", "msg")
    tpm(work, "readpublic", "-c", "k.ctx", "-f", "pem", "-o", "k.pem")
    v = subprocess.run(["openssl", "dgst", "-sha256", "-verify", "k.pem", "-signature", "k.sig", "msg"],
                       cwd=work, capture_output=True, text=True)
    check("rsa2048 createprimary/create/load/sign, verified by openssl", v.returncode == 0, v.stdout + v.stderr)

    tpm(work, "createprimary", "-C", "e", "-G", "ecc256", "-c", "ecc.ctx")
    tpm(work, "create", "-C", "ecc.ctx", "-G", "ecc256:ecdsa-sha256", "-u", "e.pub", "-r", "e.priv")
    tpm(work, "load", "-C", "ecc.ctx", "-u", "e.pub", "-r", "e.priv", "-c", "e.ctx")
    tpm(work, "sign", "-c", "e.ctx", "-g", "sha256", "-o", "e.der", "-f", "plain", "msg")
    tpm(work, "readpublic", "-c", "e.ctx", "-f", "pem", "-o", "e.pem")
    v = subprocess.run(["openssl", "dgst", "-sha256", "-verify", "e.pem", "-signature", "e.der", "msg"],
                       cwd=work, capture_output=True, text=True)
    check("ecc p256 createprimary/create/load/sign, verified by openssl", v.returncode == 0, v.stdout + v.stderr)
    tpm(work, "sign", "-c", "e.ctx", "-g", "sha256", "-o", "e.tss", "msg")
    r = tpm(work, "verifysignature", "-c", "e.ctx", "-g", "sha256", "-m", "msg", "-s", "e.tss", ok=False)
    check("ecdsa verify inside the engine", r.returncode == 0, r.stderr)
    (work / "msg2").write_bytes(b"other message\n")
    r = tpm(work, "verifysignature", "-c", "e.ctx", "-g", "sha256", "-m", "msg2", "-s", "e.tss", ok=False)
    check("ecdsa verify rejects a wrong message", r.returncode != 0)

    # ECDH: the ephemeral side and the static side must reach the same point.
    tpm(work, "createprimary", "-C", "o", "-G", "ecc256:ecdh", "-c", "dh.ctx", "-a",
        "fixedtpm|fixedparent|sensitivedataorigin|userwithauth|decrypt")
    tpm(work, "ecdhkeygen", "-u", "eph.pub", "-o", "z1.bin", "-c", "dh.ctx")
    tpm(work, "ecdhzgen", "-u", "eph.pub", "-o", "z2.bin", "-c", "dh.ctx")
    check("ecdh keygen/zgen agree", (work / "z1.bin").read_bytes() == (work / "z2.bin").read_bytes())

    tpm(work, "nvdefine", "0x1500016", "-C", "o", "-s", "32", "-a", "ownerread|ownerwrite|authread|authwrite")
    data = hashlib.sha256(b"nv data").digest()
    (work / "nv.in").write_bytes(data)
    tpm(work, "nvwrite", "0x1500016", "-C", "o", "-i", "nv.in")
    tpm(work, "nvread", "0x1500016", "-C", "o", "-s", "32", "-o", "nv.out")
    check("nv define/write/read", (work / "nv.out").read_bytes() == data)

    before = bytes.fromhex(pcr_value(work, "sha256:16"))
    ext = hashlib.sha256(b"event").digest()
    tpm(work, "pcrextend", f"16:sha256={ext.hex()}")
    after = bytes.fromhex(pcr_value(work, "sha256:16"))
    check("pcr extend/read sha256", after == hashlib.sha256(before + ext).digest())
    ext1 = hashlib.sha1(b"event").digest()
    tpm(work, "pcrextend", f"0:sha1={ext1.hex()}")
    check("pcr extend/read sha1", bytes.fromhex(pcr_value(work, "sha1:0")) == hashlib.sha1(b"\0" * 20 + ext1).digest())
    rnd = tpm(work, "getrandom", "32", "--hex").stdout.strip()
    check("getrandom", len(rnd) == 64 and rnd != "0" * 64)

    tpm(work, "createprimary", "-C", "o", "-G", "rsa2048", "-c", "srk.ctx")
    tpm(work, "evictcontrol", "-C", "o", "-c", "srk.ctx", "0x81000001")
    tpm(work, "readpublic", "-c", "0x81000001", "-o", "srk.before")
    return data


def after_power_cut(work, data):
    tpm(work, "startup", "-c")
    tpm(work, "readpublic", "-c", "0x81000001", "-o", "srk.after")
    check("persistent key survives power cut", (work / "srk.before").read_bytes() == (work / "srk.after").read_bytes())
    tpm(work, "nvread", "0x1500016", "-C", "o", "-s", "32", "-o", "nv.again")
    check("nv index survives power cut", (work / "nv.again").read_bytes() == data)

    # Dictionary attack: 3 failures, then lockout until the lockout auth clears it.
    tpm(work, "dictionarylockout", "-s", "-n", "3", "-t", "3600", "-l", "3600")
    tpm(work, "nvdefine", "0x1500017", "-C", "o", "-s", "8", "-a", "authread|authwrite|ownerread|ownerwrite",
        "-p", "right")
    (work / "eight").write_bytes(b"12345678")
    tpm(work, "nvwrite", "0x1500017", "-P", "right", "-i", "eight")
    codes = []
    for _ in range(4):
        r = tpm(work, "nvread", "0x1500017", "-P", "wrong", "-s", "8", ok=False)
        codes.append(r.stderr)
    check("dictionary attack lockout", "lockout" in codes[-1].lower() or "0x921" in codes[-1], codes[-1])
    tpm(work, "dictionarylockout", "-c")
    r = tpm(work, "nvread", "0x1500017", "-P", "right", "-s", "8", ok=False)
    check("lockout reset by lockout auth", r.returncode == 0, r.stderr)

    # TPM clear through the lockout hierarchy (what Windows uses).
    tpm(work, "clear", "-c", "l")
    handles = tpm(work, "getcap", "handles-persistent").stdout
    nv = tpm(work, "getcap", "handles-nv-index").stdout
    check("clear removes owner objects and indexes", "0x81000001" not in handles and "0x1500016" not in nv)
    tpm(work, "createprimary", "-C", "o", "-G", "rsa2048", "-c", "srk2.ctx")
    tpm(work, "readpublic", "-c", "srk2.ctx", "-o", "srk.cleared")
    check("clear changes the storage seed", (work / "srk.cleared").read_bytes() != (work / "srk.before").read_bytes())
    # Platform-hierarchy clear, as firmware does for a physical-presence request.
    tpm(work, "clear", "-c", "p")
    check("platform clear", True)
    tpm(work, "shutdown", "-c")


def event_log(work, build_dir, binary):
    """PCR0 log of EmuTpmStoreDxe, replayed by tpm2_eventlog, against the engine."""
    image = work / "fd.bin"
    image.write_bytes(hashlib.sha256(b"firmware image stand-in").digest() * 2048)
    log = work / "eventlog.bin"
    made = subprocess.run([str(hostbuild.build_event_log_test(build_dir)), str(log), str(image), "4.1",
                           "0x5F000000"], capture_output=True, text=True, check=True)
    events = json.loads(made.stdout)
    server = Server(binary, work / "eventlog-state.bin", free_port(), work)
    server.start()
    os.environ["TPM2TOOLS_TCTI"] = f"mssim:host=127.0.0.1,port={server.port}"
    try:
        tpm(work, "startup", "-c")
        for event in events:
            tpm(work, "pcrextend", f"0:sha1={event['sha1']},sha256={event['sha256']}")
        engine = tpm(work, "pcrread", "sha1:0+sha256:0").stdout
    finally:
        server.stop()
    parsed = subprocess.run(["tpm2_eventlog", str(log)], capture_output=True, text=True, check=True).stdout
    check("event log decodes CRTM version and firmware blob",
          "EV_S_CRTM_VERSION" in parsed and "EV_EFI_PLATFORM_FIRMWARE_BLOB2" in parsed
          and "BlobDescription: \"" + b"Fv(2C099D7D-0E0A-4EA0-877A-3690F2CF52C7)".hex() + "\"" in parsed
          and "BlobBase: 0x5f000000" in parsed, parsed)
    replay = {bank: value.lower() for bank, value in
              re.findall(r"(sha1|sha256):\s*\n\s*0\s*:\s*0x([0-9a-fA-F]+)", parsed)}
    read = {bank: value.lower() for bank, value in
            re.findall(r"(sha1|sha256):\s*\n\s*0\s*:\s*0x([0-9a-fA-F]+)", engine)}
    check("log replay equals engine PCR0 in both banks", len(replay) == 2 and replay == read,
          f"{replay} {read}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    for tool in ("tpm2_startup", "tpm2_eventlog", "openssl", "cc", "iasl", "acpiexec"):
        if shutil.which(tool) is None:
            sys.exit(f"missing {tool}")
    temp = Path(tempfile.mkdtemp(prefix="emutpm-"))
    build_dir = args.build_dir or temp / "build"
    work = temp / "work"
    work.mkdir()
    try:
        nv = subprocess.run([str(hostbuild.build_nv_crash_test(build_dir))], capture_output=True, text=True)
        check("nv store survives a power cut at every write and flush", nv.returncode == 0,
              nv.stdout + nv.stderr)
        print(nv.stdout.strip())
        store = subprocess.run([str(hostbuild.build_store_dxe_test(build_dir))], capture_output=True, text=True,
                               timeout=120)
        check("store driver retires PPI first, checks PCR0, closes the platform hierarchy", store.returncode == 0,
              store.stdout + store.stderr)
        layout = subprocess.run([sys.executable, "-B", str(Path(__file__).resolve().parent / "check-layout.py")],
                                capture_output=True, text=True)
        check("ACPI tables and memory map match EmuTpm/Layout.h", layout.returncode == 0,
              layout.stdout + layout.stderr)
        failed, notifies, output = acpitest.run(temp / "acpi")
        check("ACPI _STA and start/PPI/MOR _DSM behave (acpiexec)", failed == 0, output)
        check("a commit notifies the store device once", notifies == 1, output)
        binary = hostbuild.build(build_dir)
        event_log(work, build_dir, binary)
        server = Server(binary, work / "state.bin", free_port(), work)
        server.start()
        data = scenario(work, server)
        server.kill()
        server.start()
        after_power_cut(work, data)
        stats = server.stop()
        check("no heap block outlives a command", stats["heap_leaked_resets"] == 0, stats)
        check("engine never entered failure mode", stats["failed"] == 0, stats)
        usage = sorted((int(line.split("\t")[1]), line.split("\t")[0])
                       for su in build_dir.glob("*.su") for line in su.read_text().splitlines()
                       if line.count("\t") == 2)[-5:]
        print(json.dumps({"stats": stats, "largest_frames": usage[::-1]}, indent=1))
        print(f"{len(PASSED)} checks passed")
    finally:
        if not args.keep:
            shutil.rmtree(temp, ignore_errors=True)
        else:
            print(f"kept {temp}")


if __name__ == "__main__":
    main()
