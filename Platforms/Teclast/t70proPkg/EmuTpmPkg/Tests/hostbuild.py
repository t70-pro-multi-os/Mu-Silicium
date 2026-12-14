#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the firmware TPM engine for the host (Linux, system OpenSSL static).

Same engine, configuration, crypto glue and platform layer as the firmware;
only the hooks (time, entropy, storage, failure trap) differ. Objects go to
the given build directory, never into the repository.
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import platform
import subprocess
import sys

PKG = Path(__file__).resolve().parents[1]
LIB = PKG / "Library" / "TpmRefLib"
REF = LIB / "ms-tpm-20-ref" / "TPMCmd" / "tpm"

DEFINES = ["-DHASH_LIB=OsslLite", "-DSYM_LIB=OsslLite", "-DMATH_LIB=TpmBigNum",
           "-DBN_MATH_LIB=OsslLite", "-DNDEBUG", "-D_GNU_SOURCE"]
INCLUDES = [LIB / "Config", LIB, LIB / "Platform", LIB / "Support", PKG / "Include",
            REF / "include", REF / "include/platform_interface",
            REF / "include/platform_interface/prototypes", REF / "include/private",
            REF / "include/private/prototypes", REF / "include/public",
            REF / "cryptolibs", REF / "cryptolibs/common/include",
            REF / "cryptolibs/TpmBigNum/include", REF / "cryptolibs/TpmBigNum"]


def library_sources():
    """The sources of TpmRefLib.inf, in its order."""
    files = sorted((REF / "src").rglob("*.c")) + sorted((REF / "cryptolibs/TpmBigNum").glob("*.c"))
    files += [LIB / "OsslLite/BnToOsslLiteMath.c", LIB / "Platform/EmuTpmPlatform.c",
              LIB / "Platform/EmuTpmPcr.c", LIB / "Platform/EmuTpmEngine.c",
              LIB / "Support/EmuTpmHeap.c"]
    return files


def engine_sources():
    """Everything the firmware links around the engine: TpmRefLib, the NV
    image code and the OpenSSL error stubs (an object of the runtime driver)."""
    return library_sources() + [LIB / "Support/OsslErrStub.c", LIB / "Support/OsslThreadStub.c",
                                PKG / "Library/EmuTpmNvLib/NvImage.c"]


def inf_source_block():
    return "".join(f"  {p.relative_to(LIB).as_posix()}\n" for p in library_sources())


def check_inf():
    """TpmRefLib.inf must list exactly the pinned tree's sources."""
    text = (LIB / "TpmRefLib.inf").read_text()
    begin, end = "  # BEGIN GENERATED SOURCES\n", "  # END GENERATED SOURCES\n"
    listed = text[text.index(begin) + len(begin):text.index(end)]
    return listed == inf_source_block()


def compile_one(cc, flags, source, out):
    obj = out / (str(source.relative_to(PKG)).replace("/", "_") + ".o")
    cmd = [cc, *flags, "-c", str(source), "-o", str(obj)]
    result = subprocess.run(cmd, capture_output=True, text=True)
    return obj, result


def build(out, cc="cc", extra=()):
    out.mkdir(parents=True, exist_ok=True)
    flags = ["-std=gnu11", "-O2", "-g", "-fstack-usage", "-Wall", "-Wno-unused-function",
             "-Wno-deprecated-declarations", "-Wno-unknown-pragmas", *DEFINES,
             *[f"-I{p}" for p in INCLUDES], *extra]
    sources = engine_sources() + [PKG / "Tests/Host/HostHooks.c"]
    objs, failed = [], False
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        for obj, result in pool.map(lambda s: compile_one(cc, flags, s, out), sources):
            if result.returncode != 0:
                failed = True
                sys.stderr.write(result.stderr)
            objs.append(obj)
    if failed:
        sys.exit("host compile failed")
    lib = out / "libemutpm.a"
    lib.unlink(missing_ok=True)
    subprocess.check_call(["ar", "rcs", str(lib), *map(str, objs)])
    host_objs = []
    for source in ("Tests/Host/MssimServer.c",):
        obj, result = compile_one(cc, flags, PKG / source, out)
        if result.returncode != 0:
            sys.exit(result.stderr)
        host_objs.append(str(obj))
    # The OpenSSL stubs are linked as objects, as in the firmware module.
    stubs = [str(out / f"Library_TpmRefLib_Support_{name}.c.o") for name in ("OsslErrStub", "OsslThreadStub")]
    server = out / "emutpm-server"
    subprocess.check_call([cc, "-o", str(server), *host_objs, *stubs, str(lib),
                           "-Wl,-Bstatic", "-lcrypto", "-Wl,-Bdynamic", "-lpthread",
                           f"-Wl,-Map={out / 'emutpm-server.map'}"])
    check_map(out / "emutpm-server.map")
    return server


def build_nv_crash_test(out, cc="cc"):
    out.mkdir(parents=True, exist_ok=True)
    binary = out / "nv-crash-test"
    subprocess.check_call([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{PKG / 'Include'}",
                           str(PKG / "Tests/Host/NvCrashTest.c"),
                           str(PKG / "Library/EmuTpmNvLib/NvImage.c"), "-o", str(binary)])
    return binary


def build_event_log_test(out, cc="cc"):
    out.mkdir(parents=True, exist_ok=True)
    binary = out / "event-log-test"
    subprocess.check_call([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{PKG / 'Include'}",
                           str(PKG / "Tests/Host/EventLogTest.c"), "-lcrypto", "-o", str(binary)])
    return binary



def build_store_dxe_test(out, cc="cc"):
    """EmuTpmStoreDxe itself, with fake boot services, engine, Tcg2 and TPM
    commands (Tests/Host/StoreDxeTest.c), against the Mu_Basecore headers."""
    out.mkdir(parents=True, exist_ok=True)
    mde = PKG.parents[3] / "Mu_Basecore"
    arch = {"aarch64": "AArch64", "arm64": "AArch64", "x86_64": "X64", "amd64": "X64"}[platform.machine().lower()]
    flags = ["-std=gnu11", "-O1", "-g", "-fshort-wchar", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    nv = out / "store-nvimage.o"
    subprocess.check_call([cc, *flags, f"-I{PKG / 'Include'}", "-c", str(PKG / "Library/EmuTpmNvLib/NvImage.c"),
                           "-o", str(nv)])
    includes = [mde / "MdePkg/Include", mde / "MdePkg/Include" / arch, mde / "MdeModulePkg/Include",
                mde / "SecurityPkg/Include", PKG / "Include"]
    binary = out / "store-dxe-test"
    subprocess.check_call([cc, *flags, "-DMDEPKG_NDEBUG", "-include", "Base.h", *[f"-I{p}" for p in includes],
                           str(PKG / "Tests/Host/StoreDxeTest.c"), str(nv), "-o", str(binary)])
    return binary

# Members that would mean OpenSSL keeps state of its own between commands.
FORBIDDEN_MEMBERS = ("-err.o", "-err_blocks.o", "-err_mark.o", "-rand_lib.o", "-drbg.o",
                     "-ec_lib.o", "-init.o", "-threads_pthread.o", "-context.o")


def check_map(path):
    pulled = [line.split("(")[1].split(")")[0] for line in path.read_text().splitlines()
              if line.startswith("/") and "libcrypto.a(" in line]
    bad = sorted({m for m in pulled if m.endswith(FORBIDDEN_MEMBERS)})
    if bad:
        sys.exit(f"static libcrypto pulled stateful members: {bad}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path, nargs="?")
    parser.add_argument("--write-inf", action="store_true",
                        help="rewrite the generated [Sources] block of TpmRefLib.inf")
    args = parser.parse_args()
    if args.write_inf:
        inf = LIB / "TpmRefLib.inf"
        text = inf.read_text()
        begin, end = "  # BEGIN GENERATED SOURCES\n", "  # END GENERATED SOURCES\n"
        head, rest = text.split(begin)
        inf.write_text(head + begin + inf_source_block() + end + rest.split(end)[1])
    elif args.out:
        print(build(args.out))
    else:
        parser.error("give an output directory or --write-inf")
