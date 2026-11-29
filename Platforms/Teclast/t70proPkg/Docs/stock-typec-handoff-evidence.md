# Stock Type-C host handoff and HUSB311 evidence

## Scope

Read-only examination of the shipped `extcon-mtk-usb.ko` and `tcpc_husb311.ko`, plus the existing Unicorn run of one original HUSB311 routine. No source or binary was modified, and no tablet-side execution was performed. `objdump` symbol/disassembly data and REA/Hopper dossiers are static evidence; the Unicorn model substitutes regmap/kernel calls and is not a hardware result.

## Type-C source-role notification

Artifact: `analysis/stock-binaries/vendor_boot_a_0/extcon-mtk-usb.ko`, SHA-256 `c69b1b3932e0008b847967745000e732bdf8b5dad59b484c1c0ef2a607201c99`.

The original ELF symbol `mtk_extcon_tcpc_notifier` is `.text+0x132c`, size `0x254` (file offset `0x232c`; function-byte SHA-256 `ffd7d9964ef4a40d0e6d5cac31dc0b87c5b24f3ba1aebbcc44317ec8ba74308b`). In the SRC-plug branch, the code logs the Type-C SRC plug-in message, sets role argument `1`, and calls `mtk_usb_extcon_set_role` at `.text+0x14e8`. This notifier branch does not call `mtk_usb_extcon_set_hub`. REA/Hopper notifier dossier: `ev_36037af0f46f2ecdfbe63e87e17586f55b721879becedc4ac0f7c68986f3c5d0` (provider-normalized function address `0x1944`). The ELF symbol coordinate and Hopper address are distinct address spaces; use the `.text+...` coordinate for the raw ELF offsets below.

The stock hub helper is `mtk_usb_extcon_set_hub` at `.text+0x1208`, size `0x120` (file offset `0x2208`; function-byte SHA-256 `2cc77df11dbe15903d02dc655e2a290e8e4a8f9f1624c5ae6bc93881c3eac69c`). Existing test record `analysis/USB-stock-session-hub-binary-tests.json` identifies this helper and `mtk_usb_extcon_detect_cable` (`.text+0x10e8`, size `0xe4`), reports 31 sequence cases and 12 logical-ID cases, and records the stock policy that logical ID 0 requests host/hub-on. Its observed hub-on sequence is GPIO99=1, wait 1000us, GPIO4=1, wait 1000us, GPIO104=1; hub-off is GPIO104=0, GPIO4=0, GPIO99=0.

**Bounded conclusion:** the stock Type-C SRC notifier asks the role-switch path for host role without invoking the shared hub helper. This supports a separate Type-C host-role request path that leaves hub pins alone. It does not prove the electrical meaning of GPIO99 low, that the board's Type-C-only adapter works, or that UEFI host/storage operation succeeds. The stock logical-ID path is separate and may manipulate the hub.

## HUSB311 VCONN and low-power register sequence

Artifact: `analysis/stock-binaries/vendor_boot_a_0/tcpc_husb311.ko`, SHA-256 `1224c8fa0fcec8ef8979f9ad81157d2fdd27124e6d17838b5fb141e5b9a2f0df`; `.text` begins at file offset `0x2000`.

`husb311_set_vconn` is `.text+0x2150`, size `0x134` (file offset `0x4150`; function-byte SHA-256 `92a85e739b5aa26848e3022eae29d609878cfc6d2a2d93b28d249d147be99772`). Its instructions read register `0x1c`, clear bit 0 when the second argument is 0 (set bit 0 when nonzero), write `0x1c`, then write register `0x9b` (`0x38` for argument 0, `0x30` for nonzero). This function itself has no call to `husb311_set_low_power_mode` or `husb311_set_clock_gating` before the `0x1c` read/write. It also does not read back `0x1c`. REA/Hopper dossier: `ev_cc5ef68b3253a46f11601dd53a218edfc36607f438200ee93190c0e17d880f58`.

`husb311_set_low_power_mode` is `.text+0x24c0`, size `0x1d8` (file offset `0x44c0`; function-byte SHA-256 `65eda33e8b04154f99158c0af8c4edca8f86af668e925fd63cff740142ee3b7a`). Raw instructions show the second argument's low bit controls these writes:

- Argument bit 0 clear: write `0x9b=0x38`; read `0x99`; write `(old & 0xfd) | 0x02` (set bit 1); write `0x90=0x07`.
- Argument bit 0 set: write `0x9b=0x30`; read `0x99`; write `old & 0xfd` (clear bit 1); then write `0x90=0x0e` when third argument bit 0 is clear, or `0x90=0x1e` when it is set.

The function name and callback role suggest argument 0 disables low-power mode and argument 1 enables it; that semantic label is an inference. The register values and bit operations above are directly visible in the original instructions. REA/Hopper dossier: `ev_ac257cc8309a38af387b2dab28948e38d9244acd6224732455b926f047fe4367`.

The existing record `analysis/husb311-sense-wake-arm64.json` reports the original function bytes, 23 symbol relocations applied, zero instruction patches, 256 initial `0x99` values exercised, and four injected bus-failure cases. Its modeled argument-0 trace is `9b=38`, read/modify/write `99` setting bit 1, `90=07`; this matches the opcode-derived branch. The record states physical execution was false. Therefore the `0x99 | 0x02` result is not a conflict, but the model does not establish that a sleeping physical controller accepts a VCONN-off write.

`husb311_set_clock_gating` is `.text+0x2c74`, size `0xe8` (file offset `0x4c74`; function-byte SHA-256 `bc4d814440ae647843d7e78feffb8f187c5231897bd386a98f1492cc0b0b0b52`). Its presence elsewhere in the module does not show that it is called before `husb311_set_vconn`; callback ordering in the TCPC core remains unverified. REA/Hopper dossier: `ev_2999cd4326f692bed80c3be2c72779957777a1e00c1a262f36afb08962ee9ba9`.

## Implementation boundary

The binary evidence supports recognizing Type-C source attach from the TCPC's role notification independently of the pogo/ID hub helper, and not changing shared hub GPIOs on that route. A safe implementation still needs its own observed source-role/VBUS and host-controller readiness checks, and must handle the matching detach before retiring host ownership. These binaries do not establish GPIO electrical routing, host-controller success, USB mass-storage enumeration, SD-card behavior, or bootability of any installation media.

The repeated hardware observation `0x1c` write `0x00` followed by read `0x01` is not explained by this evidence. The stock VCONN callback performs a read/modify/write of `0x1c` before writing `0x9b`, but it does not verify the write; the Unicorn tests did not emulate an asleep-chip rejection. Changing call order based only on that observation remains unproven.
