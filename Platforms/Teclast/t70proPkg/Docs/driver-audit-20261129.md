# T70 Pro driver audit against Linux (onn/mindone 6.12) and the stock DT — 2026-11-29

Six parallel read-only audits. Paths are relative to Mu-Silicium; ONN = mtk-src/onn-kernel_device_modules-6.12; DT = ~/.tmp/teclast-t70pro/acpi-audit-dtb/merged.dts. Status: [ ] open, [x] fixed in the tree (11-29, MtkUfs 0.3.0.0 / MtkSd 0.2.6.0 / MtkUsb 0.3.5.0, firmware Build/fix-20261129), [~] partial.

## UFS (blocks install)
- [x] U1 A residual without the UNDERFLOW flag is fatal (MtkUfsTransport.c Poll). Linux ufshcd.c:5507 counts a residual unless OVERFLOW is set. Windows classpnp sends VPD INQUIRY 00/B0/B1/B2/8F with alloc 0xFF right after BusChangeDetected → fault → UfsStop. **Most likely cause of the 11-28 device failure.**
- [x] U2 Header checks are stricter than Linux: OVERFLOW, bytes 4/5/8, the response byte, NOP byte 9 (exception event).
- [x] U3 Every error IS bit is fatal and UEC is never read. Linux: INT_FATAL (DFES, HCFES, SBFES, CEFES, ULLS) plus UIC errors only on DL PA_INIT. Linux does not enable UDEPRI/UTPES. UfsNote reads UEC 0x38-0x48 (read-to-clear) on every note.
- [ ] U4 No recovery path: every fault clears HCE; no host reset, link startup or power mode. DT resets <&infracfg_rst 1 2 3>, VEMC; the UEFI cold path has the sequence (MtkUfsPlatform.c, MtkUfsColdHost.c).
- [x] U5 MODE SENSE(6) is forwarded unchanged. Linux sets use_10_for_ms + set_dbd_for_ms. Without the translation disk.sys never learns about the write cache, so no SYNCHRONIZE CACHE is sent.
- [ ] U6 Windows never negotiates the power mode. A UEFI cold start stays in PWM-G1.
- [ ] U7 START STOP UNIT is not retried on UNIT ATTENTION (Linux retries twice).
- [ ] U8 Exception events and BKOPS are ignored. Prepare clears bAutoBkopsEn and nothing sets it again.
- [ ] U9 AHIT=0, no clock gating, no WriteBooster.
- [x] U10 UNMAP is rejected (no TRIM).
- [ ] U11 One request at a time through a 128 KiB bounce buffer.
- [x] U12 (11-29 evening device run, UFS 0.3.0.0: disk 119 GB GPT present) MODE SENSE(10) from the class driver went out with DBD=0 and the device answered 05/24/00. Linux scsi_mode_sense sets cmd[1]=dbd&0x18 with dbd=8 for UFS. Fixed in 0.3.1.0: DBD set, LLBAA clear.

## SD
- [x] S1 (corrected: the 11-28 record HAD T70Slot; it failed in T70SdResetHost, fixed by the vendor sequence + SDTC write-trigger bit) No slot record means sdport never started the device: SlotInitialize runs early and our checks pass with the DSDT resources (sdport 26300 disassembly). Suspects: the GPIO7 card-detect interrupt needs GPO0 (MtkGpio), _DEP on GPO0, or a PnP problem code. Check ACPI\HANA6792 in T70-devices.txt (/problem, /resources). With 0.2.5.0: T70SdEntry present and T70SdSlots absent = a PnP issue.
- [x] S2 SDC_STS (0x3c) bit 30 NOT_WAIT_ACK is never set (mtk-mmc.c:2643-2653; mt6789 has no infra_check and no spm-hw-supp). Every DMA data command (CMD6, SCR, reads) can time out.
- [ ] S3 Card power never turns off: release restores the inherited rails; acquire refuses inherited VMCH/VMC voltages other than 3.3 V; no pull_down pin state (mtk-mmc.c:2814-2821).
- [ ] S4 Source clock forced to 26 MHz (stock 208 MHz); caps 3.3 V only, no HS/UHS (DT has cap-sd-highspeed, sd-uhs-*).
- [x] S5 SDC_CFG WRDTOC is not programmed (Linux 100, mtk-mmc.c:2625).
- [ ] S6 Hot-plug works only while the host is powered down (GPIO interrupt mode).
- [x] S8 (11-29 evening device run, SD 0.2.6.0: reset passes, card answers CMD0..CMD7) sdport SdhostBuildTransfer sets UseAutoCmd12 on every data command once AutoCmd12 is reported, including single-block CMD6 (64 B) and ACMD51 (8 B). The driver refused that (STATUS_INVALID_PARAMETER), so card init was abandoned. Fixed in 0.2.7.0: auto-stop only for multi-block, as the Microsoft sdhc sample.
- [x] S9 sdport SdhostSetBusWidthSd calls SetBusWidth with its stored width, still 0 (SdBusWidthUndefined) before the SCR is read, after ACMD6 argument 0. The driver returned STATUS_NOT_SUPPORTED. Fixed in 0.2.7.0: 0 means 1-bit, as the sdhc sample.
- [ ] S7 Minor: VMCH 3.3 vs 2.9 V; MSDC_CFG bit 1; SDTC TOP values; PATCH_BIT1/2 (POP_EN_CNT, SUPPORT_64G); DAT1_IRQ_TRIGGER; INF BootFlags 0x88 and the "(read-only)" text.

## USB
- [x] B1 Host start skips the PHY INVALID step (MtkMusbPlatformCore.c:2186 comment). Linux usb20_host.c:446-460 does: clear SESSION → set_usb_phy_mode(INVALID) → 5 ms → SESSION → HOST. Verified in onn source. Stock musb_hdrc.ko has do_host_work and the "force PHY to mode" string; disassembly still to check. A device session left by LK blocks host mode (charger boot, cold boot).
- [~] B2 (the inherited session is now ended by the B1 fix; BC1.2-based role choice still open) LK's device session is kept whenever VBUS is present. DT bypss-typec-sink=1; Linux picks device role only for SDP/CDP (BC1.2), so DCP → none. Use SC89890H REG0B VBUS_STAT.
- [ ] B3 No PD, no DR_Swap, source only. The DT HUSB311 role_def=5 (TRY_SNK); dpm caps accept DR_Swap. Template: tcpc_rt1711h.c.
- [ ] B4 No DMA: PIO on EP1 only. MUSB HSDMA registers 0x200+, channel ≥1, mode 1, 36-bit, ≤1 MiB.
- [ ] B5 Port reset has no controller reset and no ignore_disconnect (musb_virthub.c:123-143).
- [ ] B6 Windows writes bInterval to TXINTERVAL for bulk; Linux writes 0.

## GPIO / I2C / keys / touch
- [ ] G1 EINT masking covers only 0-125+137, but the resume check requires banks 3/4 fully masked. Stock masks all 160 (mtk-eint.c:461-475).
- [ ] G2 Keys cannot wake; the power key is polled every 20 ms (blocks deep idle). DT power key is wakeup-source via PMIC EINT137.
- [ ] G3 Touch has no reset GPIO152 and no recovery.
- [ ] G4 I2C reset skips the APDMA warm reset (i2c_mt65xx.c:683-693).
- [ ] G5 I2C breaks on ACKERR before TRANSAC_COMP.
- [ ] G6 Charger I2C runs at 100 kHz; the DT bus is 400 kHz.
- [ ] G7 The Type-C IRQ GPIO13 (falling edge) is not in ACPI.
- [ ] G8 PMIC long-press reset 0x14C is not programmed.
- [ ] G9 UEFI SetMode skips the EH bit for I2C pads 130-149.
- [ ] G10 generate-pin-map.py input is missing (PinMap.h itself is verified correct).

## Power / battery / thermal / CPU
- [ ] P1 Thermal rejects every LVTS sensor: it expects raw count_r. MT6789 feature_bitmap=0 writes (count_rc_now*count_r)>>14 (soc_temp_lvts.c:2414-2435, 6797). One bad sensor fails the maximum.
- [ ] P2 The battery profile is wrong: mindone table 2976 mAh vs DT battery0-profile-t0..t5 10502 mAh, 4342→3327 mV.
- [ ] P3 Charging-screen level uses loaded voltage (+200 mV while charging, 100 % during CV). Stock seeds from RTC fg-soc / PMIC 0x0D9A[15:9] SOC, then integrates CAR 0x0D14/16.
- [ ] P4 Nothing manages the charger (stock sc8989x init: AUTO_DPDM off, WDT/safety timer, IINDPM/ICHG, JEITA).
- [ ] P5 The CPU PEP refuses every idle state; _LPI lacks the cluster and system states in DT 182-280.
- [ ] P6 cpufreq-hw: we never write FREQ_ENABLE (+0x84); we require SVS bit 1; the CSRAM+0x4CC kHz path is missing.
- [ ] P7 No LVTS init, no HW thermal reboot, no GPU passive trip, no CPU junction target.
- [ ] P8 Charger-online detection: stock uses VBUS_GD REG11 bit 7, not PG/VBUS_STAT. Reading REG0C every 500 ms clears faults.
- [ ] P9 The Windows SOC algorithm differs: it re-anchors to loaded voltage, never writes the RTC/CON0 SOC, and does not use CAR.
- [ ] P10 Minor: critical battery at 3350 vs 3400 mV; NTC clamps; FG snapshot gate; LVTS efuse 0xFFFFFFFF; CPU fallback limits.

## Display / GPU / audio / radio (nothing found that crashes boot)
- [ ] M1 Mali PTE permissions are swapped (MaliJm.c:85-86,126): RW must be 1<<6, RO 3<<6.
- [ ] M2 The modem is never powered or released. Gen 6295 uses registers 0x1020E300/E700, not SMC (md_sys1_platform.c:297-320, 2378-2531).
- [ ] M3 CCCI smem/nc_smem/bank4/ccb regions are not reserved (ccci_util_md_mem.c:283-470).
- [ ] M4 Mali G57 workarounds (JM_CONFIG, SHADER_CONFIG SC_VAR_ALGORITHM, L2_MMU_CONFIG) are missing.
- [ ] M5 BT skips the WMT init sequence (reset, chip ID, co-clock, RF calibration, coex).
- [ ] M6 ACP disable INFRACFG_AO+0x290 bit 9 is missing.
- [ ] M7 No Windows driver enables its own clocks/power; MFG0 owns SPM/INFRA/TOPCK/APMIXED but offers no service.
- [ ] M8 Modem uplink must use SMEM_USER_MD_DATA + CCIF channel 23 on 6789.
- [ ] M9 GNSS never enumerates (no MTK\MT6789_GNSS child; STP ch2, LNA GPIO25/26).
- [ ] M10 MT6635 boards get no VCN33 for BT.
- [ ] M11 No backlight (disp_pwm 0x1100e000) or panel power control.
- [ ] M12 Minor: BTCVSD ack value; modem stop/CCIF start; WDT GSIV 142; modem_info stride is 32 not 24; GSIV 442/443; GPU DVFS uncalled (390 MHz fixed); GPU PLL ÷4; memattr idx; reserved-mem without no-map.

## Install launcher / installed Windows
- [x] K1 (11-29 evening device run) WinPE gave a drive letter to each of Android's GPT basic-data partitions on the UFS (124 volume entries) until none was left; :PickLetter failed with "No free drive letter" before Setup. Fixed: :ReleaseLetters frees the letters of volumes without a readable file system after the first dump (WinPE in-memory mount table only, no disk writes).
- [ ] K2 The installed Windows will do the same on first boot: a letter for every Android partition, and Explorer offers to format each RAW one. Needs a decision before an install to the device: e.g. mountmgr NoAutoMount in the new Windows' SYSTEM hive, or GPT attributes (a partition-table write, needs the owner's approval).
