#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate current single-core VM evidence and run the physical UFS host tests."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from xnu_paths import KERNEL, OUT, RELEASE

HERE = Path(__file__).resolve().parent
MU = HERE.parents[3]
REPORTS = OUT / "analysis"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read(stem):
    return json.loads((REPORTS / (stem + ".json")).read_text())


def host_tests():
    src = HERE / "Drivers/T70Ufs"
    soc = MU / "Silicon/MediaTek/MediaTekPkg"
    fdt = MU / "Mu_Basecore/MdePkg/Library/BaseFdtLib/libfdt/libfdt"
    transport = [soc / "Library/UfsCoreLib" / name for name in ("MtkUfsCore.c", "MtkUfsTransport.c")]
    dt = [fdt / f"fdt{suffix}.c" for suffix in ("", "_ro", "_rw", "_sw", "_wip", "_check", "_addresses")]
    stock = OUT / "stock-fdt/effective.dtb"
    require(sha(stock) == read("xnu-stock-platform")["input_sha256"]["effective.dtb"], "Changed stock DT")
    flags = ["-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
             "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-I", soc / "Include"]
    results = {}
    with tempfile.TemporaryDirectory(prefix="ufs-checks-", dir=OUT) as work:
        core = Path(work) / "MtkUfsCore.o"
        subprocess.run(["gcc", "-std=gnu11", *flags, "-c", transport[0], "-o", core], check=True)
        for case, sources in (
            ("Memory", []),
            ("DeviceTree", ["-I", fdt, "T70UfsDeviceTree.c", *dt]),
            ("Adapter", ["T70UfsReadOnly.c", *transport]),
            ("Host", ["T70UfsHost.c", "T70UfsReadOnly.c", *transport]),
            ("BlockMethod", ["-I", "TestSupport", core]),
        ):
            binary = Path(work) / case
            cpp = case == "BlockMethod"
            compiler = ["g++", "-std=c++17"] if cpp else ["gcc", "-std=gnu11"]
            test = f"T70Ufs{case}Test." + ("cpp" if cpp else "c")
            subprocess.run([*compiler, *flags, test, *sources, "-o", binary], cwd=src, check=True)
            args = [stock] if case == "DeviceTree" else []
            results[case] = subprocess.check_output([binary, *args], text=True).strip()
            print(results[case], flush=True)
    return results


def verify():
    head = subprocess.check_output(["git", "-C", KERNEL, "rev-parse", "HEAD"], text=True).strip()
    require(not subprocess.check_output(["git", "-C", KERNEL, "status", "--porcelain"]), "Kernel tree changed")
    profile = read("profile")
    require(profile["baseline_commit"] == head and profile["status"] == "passed", "Rerun kernel profile tests")
    builds = {}
    for variant in ("", "-macos", "-t70-ufs"):
        build = read("xnu-kernel" + variant + "-build")
        expected = "driver_linked_kernel_built_runtime_unqualified" if variant == "-t70-ufs" else "passed"
        require(build["kernel_commit"] == head and not build["kernel_dirty"] and build["status"] == expected
                and not build["undefined_symbols"] and build["builder_script_sha256"] == sha(HERE / "build-kernel.py")
                and build["image"]["sha256"] == sha(build["image"]["stage"]), "Stale kernel build " + variant)
        require(all(sha(KERNEL / name) == value for name, value in build["kernel_source_sha256"].items()),
                "Kernel inputs changed " + variant)
        builds[variant] = build
    ufs = builds["-t70-ufs"]["t70_ufs"]
    for item in ufs["files"] + ufs["generated_fdt_files"]:
        require(sha(item["path"]) == item["sha256"], "Changed UFS source " + item["path"])
    for key in ("archive", "bindings", "catalogue_source", "catalogue_object", "storage_abi_audit"):
        require(sha(ufs[key]) == ufs[key + "_sha256"], "Changed UFS input " + key)
    require(ufs["linked_into_kernel"] and ufs["virtual_methods_checked"] == 190, "UFS ABI mismatch")
    prelink = read("xnu-ios-security-t70-ufs-hfs-prelink-build")
    require(prelink["ufs_driver_metadata"] == ufs and prelink["sha256"] == sha(prelink["path"])
            and prelink["builder_script_sha256"] == sha(HERE / "prelink-ios.py")
            and prelink["native_build_record_sha256"] == sha(REPORTS / "xnu-kernel-t70-ufs-build.json")
            and prelink["original_sha256"] == sha(prelink["original"]), "Changed iPadOS input")
    fixture = read("xnu-hfs-root-fixture")
    disk_hash = sha(fixture["path"])
    require(disk_hash == fixture["sha256"] and fixture["verification"]["empty_volume"]
            and fixture["builder_script_sha256"] == sha(HERE / "prepare-hfs-root-fixture.py"), "Changed HFS+ fixture")
    summary = {"kernel_commit": head, "device_boot": "not_run", "userspace": "not_run",
               "physical_ufs": "not_run", "native": {}, "empty_hfs": {}}

    def execution(suffix, variant, cpu, image, status="passed"):
        record = read("xnu-qemu" + suffix + "-execution")
        stage = "XnuStage-macos" if variant == "-macos" else "XnuStage"
        efi = {"vm_launcher": sha(RELEASE / "AARCH64/T70QemuXnu.efi"),
               "darwinboot": sha(RELEASE / stage / "EFI/Teclast/DarwinBoot.efi")}
        require(record["status"] == status and record["cpu"] == cpu and record["efi_sha256"] == efi
                and record["runner_sha256"] == sha(HERE / "qemu-check.py")
                and record["os_abi"] == builds[variant]["os_abi"] and record["native_4k_mmu_observed"]
                and record["native_kernel_sha256"] == builds[variant]["image"]["sha256"]
                and record["native_kernel_unchanged"] and record["staged_kernel_unchanged"]
                and record["executed_kernel_sha256"] == image and record["uefi_cpu"]["counter_hz"] == 13000000,
                "VM result does not match the current inputs " + suffix)
        return record

    for variant in ("", "-macos"):
        image = builds[variant]["image"]["sha256"]
        os_name = builds[variant]["os_abi"]
        summary["native"][os_name] = {}
        for label, cpu in (("", "cortex-a76"), ("-a55", "cortex-a55")):
            record = execution(variant + label, variant, cpu, image)
            observed = record["observation"]
            require(observed["stop"] == "kmem_crypto_init" and observed["source_crypto_status"] == 0
                    and observed["prng_ready"], "Incomplete native initialization")
            summary["native"][os_name][cpu] = record["uefi_cpu"]
        failure = execution(variant + "-bsd", variant, "cortex-a76", image, "failed")
        require(failure["observation"]["stop"] == "panic" and
                failure["observation"]["panic_format"].startswith("image4 interface not available"),
                "Native BSD boundary changed, inspect the new result")
        summary["native"][os_name]["bsd_failure"] = failure["error"]
    for label, cpu in (("", "cortex-a76"), ("-a55", "cortex-a55")):
        case = execution("-prelink-security-t70-ufs-hfs-init-enoent" + label, "-t70-ufs", cpu, prelink["sha256"])
        mount, io, obs = case["filesystem_mount"], case["virtio_block_io"], case["observation"]
        require(case["timer_interrupt_observed"] and case["platform_driver_initialization_complete"]
                and case["init_process"]["proof"]["verified"] and case["init_process"]["pid"] == 1
                and case["missing_init"]["verified"] and case["missing_init"]["errno"] == 2
                and not case["init_executable_loaded"] and case["t70_ufs_provider_refusal"]["verified"]
                and case["synthetic_root"]["sha256_before"] == disk_hash == case["synthetic_root"]["sha256_after"]
                and mount["read_only"] and mount["filesystem"] == "hfs" and mount["root_device"] == "disk0s1"
                and io["bytes_read"] > 0 and io["write_requests"] == io["read_failures"] == 0,
                "Incomplete HFS+ test " + cpu)
        summary["empty_hfs"][cpu] = {"read_bytes": io["bytes_read"], "read_requests": io["read_requests"],
                                    "writes": io["write_requests"], "timer_interrupts": obs["armcpu_timer_interrupts"],
                                    "pid": 1, "launchd_errno": 2}
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    if not parser.parse_args().locked:
        os.execv(str(MU / "Resources/Scripts/with-build-lock"),
                 ["with-build-lock", "T70Pro", "Validate XNU VM and UFS evidence", "--",
                  sys.executable, "-B", str(Path(__file__).resolve()), "--locked"])
    report = REPORTS / "xnu-offline.json"
    report.unlink(missing_ok=True)
    results = verify()
    results["host_sanitizers"] = host_tests()
    report.write_text(json.dumps(results, indent=2) + "\n")
    print("Verified virtual boot boundaries and host tests:", report)
