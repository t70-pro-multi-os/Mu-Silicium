# WMT launcher and Linux bring-up evidence

Date: 2026-11-17

## Scope and source

Read-only static analysis of the stock module:
- Artifact: `analysis/stock-binaries/vendor_dlkm_a/wmt_drv.ko`
- SHA-256: `d395f5249bdeb2b5f6134f70c64e156bd682ba895a6da2d4c2544836a27b91e3`
- Analysis used ELF symbols, ARM64 disassembly, and ET_REL relocations. No source files, calibration, NVRAM, MAC address, credentials, or device state were read.

The stock Android startup file is `device-backup/drm-analysis/vendor_a/etc/init/hw/init_connectivity.rc`. It starts `/vendor/bin/wmt_loader`, then `/vendor/bin/wmt_launcher -p /vendor/firmware/ -o 1`, as `early_hal` services.

## SoC chip ID callback

The `wmt_detect_unlocked_ioctl` dispatcher at `.text+0x1234` maps:
- `0x80047703` to `wmt_plat_get_soc_chipid()`
- `0x40047701` to `mtk_wcn_wmt_set_chipid(arg)`
- `0x80047704` to `mtk_wcn_common_drv_init()`
- `0x8004770a` to `wmt_plat_consys_hw_init()`
- `0x80047709` to `wmt_plat_get_adie_chipid()`

For the `mediatek,mt6789-consys` row, the `.rela.rodata` relocation at `r_offset=0x33f0` selects `consys_ic_ops_mt6789` at `.data+0x2338`. Its SoC-ID callback slot is `ops+0xb0`; the `.rela.data` relocation at `r_offset=0x23e8` resolves to `consys_soc_chipid_get` at `.text+0x5c4ac`. That function is `mov w0,#0x6789; ret`.

Therefore, when this DT compatible is the effective match, ioctl `0x80047703` returns `0x6789`, and that returned value is the argument for `0x40047701`. The repository kernel-reference DTS contains this compatible, but the effective DT on the physical tablet was not inspected.

## Cold SoC bootstrap sequence

The static driver and loader evidence supports this order on a cold SoC path:
1. Open `/dev/wmtdetect`.
2. Call `0x8004770a` with a null argument and require status 0.
3. Call `0x80047703` with a null argument; validate the returned SoC ID against the supported DT match.
4. Call `0x40047701` with the returned ID as a 32-bit value.
5. Call `0x80047704` with a null argument and require status 0.
6. Wait for/open `/dev/stpwmt`; common initialization creates this node.

Do not treat the return from `0x40047701` as the setter result: the dispatcher returns its own detector-state status. The 0x02/0x05/0x07/0x08 operations are SDIO detector or no-op paths and are not SoC common-init prerequisites.

Common initialization has a guard at `.bss+0x72788`: nonzero returns success; it writes 1 while initializing, 2 after success, and clears the guard on failure. This makes ioctl 0x80047704 idempotent within one loaded module instance. Module initialization creates `/dev/wmtdetect`; common init creates `/dev/stpwmt`.

## Launcher ABI evidence

- The launcher command table has no MT6789-specific row. Its unmatched/default branch uses mode argument `0x23` with ioctl `0x4004a005` and submits a 256-byte zeroed config buffer using `0xc008a015`.
- The launcher writes the successful WMT response `ok` as exactly two bytes: no NUL terminator or newline.
- The ROM patch request path queries ADIE chip ID using `0x80047709`. The driver checks its ADIE cache first; on a cache miss it calls the matched platform callback. Query/cache at controlled daemon startup rather than in the patch-request handler.
- The stock Android launcher uses `/vendor/firmware/`; a Linux port must supply the Linux firmware directory while preserving the verified filename selection.

## Limits

This report establishes static stock-binary control flow and ABI only. The live tablet DT match, Linux module loading, firmware delivery, Wi-Fi/BT radio operation, and actual cold boot were not exercised here.
