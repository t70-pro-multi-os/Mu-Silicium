# T70 SD reads after a failure

2026-12-22. `MsdcExecute` runs every command. After a failed one it resets the host
(MSDC_CFG.RST and FIFO clear), as stock does after every failed command and transfer
(`msdc_reset_hw`, mtk-mmc.c:830-848, called at 1643 and 2146). Stock then sends the
next command without setting clock or bus width again, and so does this driver.

A failed CMD17 or CMD18 is followed by CMD12, because the card may still be sending
(`mmc_blk_fix_state`, block.c:1796-1812). A card that has finished, or that AutoCMD12
has stopped, does not answer it. That is an error like any other and costs one more
reset.

A read with a CRC error is sent again, up to five times in all, as in
`SdMmcPassThruExecSyncTrb` (MdeModulePkg, SdMmcPciHcDxe.c). Every try has the caller's
full time budget. Other errors go to the caller at once, and its next read works. eMMC
reads are not repeated, because every CMD18 needs its own CMD23. A card that is removed
meanwhile is reported as EFI_NO_MEDIA, and nothing is sent to the empty slot.

Before this change one broken block in a CMD18 left the card sending, and every later
read timed out until the next start of the tablet.

`MsdcTest.ReadRecoveryTests` fails reads of one to eight blocks with each error the
host can report and with none, at three places, up to six times in a row, on SD cards
and eMMC. Its host stays busy until it is reset, and its card sends until CMD12 or has
finished by itself. In every test of the suite a command that follows an error without
a reset is a failure. No real card was used.
