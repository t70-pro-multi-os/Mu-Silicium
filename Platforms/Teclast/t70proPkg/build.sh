#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
if [[ ${1:-} != --locked ]]; then
  exec "$repo/Resources/Scripts/with-build-lock" T70Pro "Build T70Pro resources" -- bash "$0" --locked "$@"
fi
shift
target=${1:-acpi}
mode=${2:-DEBUG}
module_args=()
host_args=()
xnu_args=()
xnu_os_args=()
xnu_stage=XnuStage
case "$target" in
  acpi) platform=Acpi.dsc ;;
  firmware|firmware-trial|firmware-no-modem) platform=t70pro.dsc; mode=RELEASE ;;
  module)
    platform=t70pro.dsc; mode=RELEASE
    [[ ${2:-} == MediaTekPkg/Drivers/*.inf || ${2:-} == t70proPkg/Drivers/*.inf ||
       ${2:-} == t70proPkg/EmuTpmPkg/Drivers/*.inf ||
       ${2:-} == PrmPkg/PrmConfigDxe/PrmConfigDxe.inf ||
       ${2:-} == PrmPkg/PrmLoaderDxe/PrmLoaderDxe.inf ]] || { echo "Provide a MediaTek, T70Pro or configured PRM driver module" >&2; exit 2; }
    module_args=(-m "$2") ;;
  firmware-update) platform=t70pro.dsc; mode=RELEASE; module_args=(-D T70_FIRMWARE_UPDATE=TRUE -m t70proPkg/Applications/FirmwareUpdate/T70FirmwareUpdate.inf) ;;
  devicecheck) platform=t70pro.dsc; mode=RELEASE; module_args=(-m t70proPkg/Applications/DeviceCheck/T70DeviceCheck.inf) ;;
  linuxboot) platform=t70pro.dsc; mode=RELEASE; module_args=(-m t70proPkg/Applications/LinuxBoot/LinuxBoot.inf) ;;
  xnuboot|xnuboot-macos) platform=t70pro.dsc; mode=RELEASE; xnu_args=(-D T70_XNU_BOOT=TRUE); module_args=(-m t70proPkg/Applications/XnuBoot/XnuBoot.inf) ;;
  xnuqemu) platform=t70pro.dsc; mode=RELEASE; xnu_args=(-D T70_XNU_BOOT=TRUE -D T70_XNU_QEMU_TEST=TRUE); module_args=(-m t70proPkg/Tests/QemuXnu/QemuXnu.inf) ;;
  *) echo "Usage: $0 [acpi [DEBUG|RELEASE]|firmware|firmware-trial|firmware-no-modem|devicecheck|firmware-update|linuxboot|xnuboot|xnuboot-macos|xnuqemu|module MediaTekPkg/Drivers/name/name.inf]" >&2; exit 2 ;;
esac
# Use one output root for both EDK2 and post-processing.
if ((${#xnu_args[@]})); then
  export PYTHONDONTWRITEBYTECODE=1
  T70_BUILD_OUTPUT=$("${PYTHON_COMMAND:-python3}" "$repo/Platforms/Teclast/t70proPkg/Xnu/xnu_paths.py")
  export T70_BUILD_OUTPUT
fi
build_output=${T70_BUILD_OUTPUT:-Build/t70proPkg}
output_args=()
if [[ -n ${T70_BUILD_OUTPUT:-} ]]; then
  if [[ $build_output != /* ]]; then
    [[ $build_output =~ ^Build/[A-Za-z0-9][A-Za-z0-9._-]*$ && ! -L $repo/$build_output ]] || {
      echo "Use an absolute output path or a non-symlink Build/name directory" >&2
      exit 2
    }
  fi
  output_args=(-D "T70_BUILD_OUTPUT_DIRECTORY=$build_output")
fi
if [[ $build_output != /* ]]; then
  build_output="$repo/$build_output"
fi
if [[ $target == xnuboot-macos ]]; then
  xnu_os_args=(--os macos)
  xnu_stage=XnuStage-macos
fi
[[ $mode == DEBUG || $mode == RELEASE ]] || { echo "Use DEBUG or RELEASE" >&2; exit 2; }
export WORKSPACE="$repo"
export EDK_TOOLS_PATH="$repo/Mu_Basecore/BaseTools"
export PYTHON_COMMAND="${PYTHON_COMMAND:-$(command -v python3)}"
export PACKAGES_PATH="$repo/Mu_Basecore:$repo/Common/Mu:$repo/Common/Mu_OEM_Sample:$repo/Silicon/Silicium:$repo/Silicon/MediaTek:$repo/Platforms/Teclast:$repo/Silicium-ACPI:$repo/Silicium-ACPI/Platforms/Teclast:$repo/Silicium-ACPI/Silicon/MediaTek"
# t70pro.dsc lists the emulated TPM, whose pinned reference sources live
# outside the repository: fetch them once if absent, verify them always.
if [[ $platform == t70pro.dsc ]]; then
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/EmuTpmPkg/Library/TpmRefLib/prepare-source.py" --locked
fi
if [[ $target == xnuboot || $target == xnuboot-macos || $target == xnuqemu ]]; then
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/Xnu/prepare-sources.py" --check
  export PACKAGES_PATH="$PACKAGES_PATH:$repo/../xnu-sources/UniXNU/package:$repo/../xnu-sources/DarwinBoot"
fi
native_bin="$EDK_TOOLS_PATH/Source/C/bin"
if [[ $(uname -s) == Darwin ]]; then
  native_bin="$repo/../tools/native-macos"
  # Metadata targets resolve the whole DSC/FDF graph but do not invoke a
  # compiler/linker. Do not demand Zig or rewrite tool wrappers for them.
  if [[ ${BUILD_ACTION:-all} != genc && ${BUILD_ACTION:-all} != genmake ]]; then
    [[ -x ${T70_EDK_ZIG:-} ]] || { echo "Set T70_EDK_ZIG to the existing Zig executable" >&2; exit 1; }
    [[ -x $native_bin/GenFw ]] || { echo "Build Mac BaseTools from the existing source first" >&2; exit 1; }
    # Separate host executables; the source and AARCH64 output tree remain one.
    for tool in lld-link llvm-lib ld.lld; do
      case "$tool" in llvm-lib) zig_tool=lib ;; lld-link) zig_tool='lld-link /threads:1' ;; ld.lld) zig_tool='ld.lld --threads=1' ;; esac
      { printf '%s\n' '#!/usr/bin/env bash'; printf 'exec "${T70_EDK_ZIG:?}" %s "$@"\n' "$zig_tool"; } > "$native_bin/$tool"
      chmod +x "$native_bin/$tool"
    done
    ln -sfn "$(command -v clang)" "$native_bin/clang"
    ln -sfn "$(command -v gmake)" "$native_bin/make"
  fi
  host_args=(-D T70_NO_LTO=TRUE)
  export CLANG_BIN="$native_bin/"
  export CLANG_HOST_BIN="$native_bin/"
  export IASL_PREFIX="$repo/../tools/acpica/generate/unix/bin/"
else
  export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
fi
export CONF_PATH="$repo/Conf"
export PATH="$native_bin:$PATH"
[[ -x $native_bin/GenFw ]] || { echo "Build native BaseTools first" >&2; exit 1; }
cd "$repo"
# BuildEnv uses optional variables that are unset on a fresh Linux environment.
mkdir -p "$CONF_PATH"
set +u
export RECONFIG=FALSE
source "$EDK_TOOLS_PATH/BuildEnv"
set -u
# BuildEnv prepends generic wrappers which select Linux executables on a shared tree.
export PATH="$native_bin:$PATH"
# The Teclast boot logo (Logo.bmp) is not kept in Git; without it the
# firmware shows the Silicium logo instead.
logo="$repo/Platforms/Teclast/t70proPkg/Drivers/T70PlatformLogoDxe/Logo.bmp"
[ -f "$logo" ] || cp "$repo/Silicon/Silicium/SiliciumPkg/Include/Resources/BootLogo.bmp" "$logo"
# Select a fixed URS profile or per-loader USB profile selection.
if [[ ${T70_WINDOWS_URS:-} == 1 && ${T70_WINDOWS_URS_AUTO:-} == 1 ]]; then
  echo "Choose one of T70_WINDOWS_URS and T70_WINDOWS_URS_AUTO" >&2
  exit 1
fi
[[ ${T70_WINDOWS_URS:-} != 1 ]] || host_args+=(-D T70_WINDOWS_URS=TRUE)
[[ ${T70_WINDOWS_URS_AUTO:-} != 1 ]] || host_args+=(-D T70_WINDOWS_URS_AUTO=TRUE)
camera_main_isp=$(printenv T70_CAMERA_MAIN_ISP || true)
case "$camera_main_isp" in
  ""|0) ;;
  1) host_args+=(-D T70_CAMERA_MAIN_ISP=1) ;;
  *) echo "Use T70_CAMERA_MAIN_ISP=0 or 1" >&2; exit 2 ;;
esac
# Only the Windows SD boot profile enables CMD24/CMD25 on MSDC1.
if [[ $target == firmware || $target == firmware-trial ]]; then
  [[ ${T70_WINDOWS_SD:-0} != 1 ]] || host_args+=(-D T70_WINDOWS_SD=TRUE)
fi
if [[ $target == firmware-no-modem ]]; then
  host_args+=(-D T70_DISABLE_MODEM=TRUE)
fi
# The platform defaults to Mali power-on at ReadyToBoot. Explicit opt-out
# is reserved for diagnostics; it does not change OS power management.
case "${T70_GPU_POWER_ON:-1}" in
  0) host_args+=(-D T70_GPU_POWER_ON=FALSE) ;;
  1) ;;
  *) echo "Use T70_GPU_POWER_ON=0 or 1" >&2; exit 2 ;;
esac
# Optional stock artwork is generated from the owner's firmware archive.
if [[ -n ${T70_CHARGER_STOCK_RAR:-} && $platform == t70pro.dsc && ${BUILD_ACTION:-all} == all ]]; then
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/Tools/prepare-stock-charger-graphics.py" \
    "$T70_CHARGER_STOCK_RAR" "$build_output/StockChargerGraphics.bin" --compressor "$native_bin/TianoCompress"
  output_args+=(-D "T70_STOCK_CHARGER_GRAPHICS=$build_output/StockChargerGraphics.bin")
fi
build -p "Platforms/Teclast/t70proPkg/$platform" -a AARCH64 -t CLANGPDB -b "$mode" -n 6 ${host_args[@]+"${host_args[@]}"} ${xnu_args[@]+"${xnu_args[@]}"} ${module_args[@]+"${module_args[@]}"} ${output_args[@]+"${output_args[@]}"} "${BUILD_ACTION:-all}"
if [[ $target == xnuboot || $target == xnuboot-macos || $target == xnuqemu ]]; then
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/Xnu/build-darwinboot.py" build \
    -p "Platforms/Teclast/t70proPkg/$platform" -a AARCH64 -t CLANGPDB -b "$mode" -n 6 ${host_args[@]+"${host_args[@]}"} ${xnu_args[@]+"${xnu_args[@]}"} -m DarwinBootPkg/Driver/DarwinBoot.inf "${output_args[@]}" "${BUILD_ACTION:-all}"
  [[ ${BUILD_ACTION:-all} == all && $target != xnuqemu ]] || exit 0
  output="$build_output/${mode}_CLANGPDB"
  stage="$output/$xnu_stage/EFI/Teclast"
  mkdir -p "$stage"
  cp "$output/AARCH64/T70XnuBoot.efi" "$stage/T70XnuBoot.efi"
  cp "$output/AARCH64/DarwinBoot.efi" "$stage/DarwinBoot.efi"
  cp "$repo/Platforms/Teclast/t70proPkg/Xnu/sources.json" "$output/$xnu_stage/sources.json"
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/Xnu/build-kernel.py" --locked ${xnu_os_args[@]+"${xnu_os_args[@]}"}
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/Xnu/verify.py" --locked ${xnu_os_args[@]+"${xnu_os_args[@]}"}
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/Xnu/verify-kernel.py" --locked ${xnu_os_args[@]+"${xnu_os_args[@]}"}
  echo "XNU stage verified: $output/$xnu_stage (EFI, kernel and runtime allocation ADT)"
  exit 0
fi

[[ ${BUILD_ACTION:-all} == all ]] || exit 0
[[ $target != linuxboot && $target != module && $target != devicecheck && $target != firmware-update ]] || exit 0

# GenFw emits the C data section, including a trailing reference pointer.
# Publish precisely Header.Length bytes and finalize the ACPI checksum.
"$PYTHON_COMMAND" - "$build_output/${mode}_CLANGPDB" \
  "$repo/Silicium-ACPI/Platforms/Teclast/t70pro/AcpiTables.inf" "$camera_main_isp" <<'FINALIZE'
from pathlib import Path
import struct
import sys
root = Path(sys.argv[1])
assert root.is_dir(), root
camera_table = root / "AARCH64/t70pro/AcpiTables/OUTPUT/Camera.aml"
expected_hid = "HANA67D1" if sys.argv[3] == "1" else "HANA67AF"
if expected_hid.encode("ascii") + b"\0" not in camera_table.read_bytes():
    raise SystemExit(f"{camera_table}: missing {expected_hid} for the selected camera profile")
sources = Path(sys.argv[2]).read_text().split("[Sources]", 1)[1].split("\n[", 1)[0]
tables = [line.partition("#")[0].strip() for line in sources.splitlines()]
files = list(root.rglob("*.acpi"))
# One .acpi per C table source listed in the platform's ACPI table module.
assert len(files) == sum(name.endswith(".aslc") for name in tables), (files, tables)
for p in files:
    data = bytearray(p.read_bytes())
    size = struct.unpack_from("<I", data, 4)[0]
    assert 36 <= size <= len(data), p
    data = data[:size]
    data[9] = 0
    data[9] = (-sum(data)) & 255
    if data != p.read_bytes():
        p.write_bytes(data)
FINALIZE

if [[ $target == firmware || $target == firmware-trial || $target == firmware-no-modem ]]; then
  output="$build_output/RELEASE_CLANGPDB"
  fd="$output/FV/SILICIUM_UEFI.fd"
  [[ $("$PYTHON_COMMAND" -c 'import os,sys;print(os.stat(sys.argv[1]).st_size)' "$fd") == 4194304 ]] || { echo "Unexpected FD size" >&2; exit 1; }
  "$PYTHON_COMMAND" "$repo/Platforms/Teclast/t70proPkg/EmuTpmPkg/Tests/check-firmware-build.py" "$output"
  stem=T70Pro-UEFI
  trial=0
  if [[ $target == firmware-trial ]]; then
    stem=T70Pro-UEFI-Trial
    trial=1
  elif [[ $target == firmware-no-modem ]]; then
    stem=T70Pro-UEFI-NoModem
  fi
  clang --target=aarch64-none-elf -c "$repo/Platforms/Teclast/t70proPkg/BootShim.S" \
    -DT70_RAM_TRIAL="$trial" -DFD_PATH="\"$fd\"" -o "$output/BootShim.o"
  ld.lld --image-base=0 -Ttext=0 --entry=_Head --oformat=binary "$output/BootShim.o" \
    -o "$output/$stem.Image"
  rm "$output/BootShim.o"
  # Match the stock kernel's legacy LZ4 stream and Android boot header v4.
  compressed="$output/$stem.Image.lz4"
  trap 'rm -f "$compressed"' EXIT
  lz4 -l -f "$output/$stem.Image" "$compressed"
  "$PYTHON_COMMAND" "$repo/Resources/Scripts/mkbootimg.py" --header_version 4 \
    --kernel "$compressed" --output "$output/$stem-boot.img"
fi
