# T70 Pro: LK-to-EFI boot power boundary

Scope: stock G3D1 V1.08 reconstructed LK source and the installed BootShim;
not a measurement on a tablet. Do not treat boot mode as power admission.

- LK `f_00d3d0`: selects off-mode charging (8) based on the boot reason and
  `off-mode-charge` configuration (`f_01b1e8`), after the recovery/factory
  checks. This branch is not a voltage threshold check.
- LK `f_00e6e8` inserts the 16-byte `/chosen/atag,boot` record: size,
  `0x41000802`, mode, and constant 2. It contains no measurement or
  successful power check flag. BootShim preserves the incoming FDT pointer.
- LK `f_004b5c` (`mt6358_set_bat_data`) copies battery history to
  `shutdown_time`, `fg_swocv_v`, and `fg_swocv_i`. None of these is proof
  of a fresh battery reading at the final jump. LK's separate AUXADC
  interface (`f_073de0`) is not called by the boot-mode publisher.
- Normal/recovery boot, off-mode charging, and RAM boot must not share an
  inferred power decision. A future paired LK build must explicitly sample
  the actual MT6366 BATADC via a verified calibrated path and publish a
  current, versioned decision immediately before the final FDT handoff.
  EFI should keep measuring or inhibit admission on absent, invalid,
  stale, low, or unsupported evidence; a mode alone cannot unlock the gate.

The v9 trial restarted during QEMU's unqualified charger recovery sequence;
it was not published. Keep the existing low-voltage hold and the fix that
prevents admission when a requested shutdown unexpectedly returns. Do not
retry unqualified input by repeatedly restarting LK.
