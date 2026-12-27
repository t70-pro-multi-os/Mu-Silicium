// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <AsmMacroLib.h>

// The T70 firmware uses EL2 to receive physical interrupts. Keep the
// standalone firmware path separate from any active virtual machine.
.set HCR_SWIO,               0x2
.set HCR_RW,                 0x80000000
.set HCR_INTERRUPT_ROUTING,  0x38
.set HCR_TGE,                0x08000000
.set HCR_E2H,                0x400000000
.set SCTLR_EL1_MMU_OFF,      0x30d00800 // AArch64 RES1 bits, little endian
.set SPSR_MASKED_EL1H,       0x3c5

// Accept only the known firmware bits. In particular, VM must be clear.
.macro RejectOtherHcrBits value, scratch, failure
  bic \scratch, \value, #HCR_SWIO
  bic \scratch, \scratch, #HCR_RW
  bic \scratch, \scratch, #HCR_INTERRUPT_ROUTING
  bic \scratch, \scratch, #HCR_TGE
  bic \scratch, \scratch, #HCR_E2H
  cbnz \scratch, \failure
.endm

ASM_FUNC(T70DarwinHandoffAllowed)
  mrs x1, CurrentEL
  cmp x1, #4
  b.eq .Lallowed
  cmp x1, #8
  b.ne .Lunsupported

  mrs x1, hcr_el2
  RejectOtherHcrBits x1, x2, .Lunsupported

  // ICC_SRE_EL2 is accessible only on a system register GIC CPU interface.
  mrs x1, id_aa64pfr0_el1
  ubfx x1, x1, #24, #4
  cbz x1, .Lunsupported
  mrs x1, S3_4_C12_C9_5 // ICC_SRE_EL2
  tbz x1, #0, .Lunsupported
.Lallowed:
  mov x0, #1
  ret
.Lunsupported:
  mov x0, #0
  ret

// Called by DarwinEnter after ExitBootServices and cache maintenance.
// x0 is the physical boot_args address and x1 the physical kernel entry.
ASM_FUNC(T70DarwinEnterEl1)
  mrs x4, hcr_el2
  RejectOtherHcrBits x4, x5, .Lpark
  and x6, x4, #HCR_E2H

  // Preserve the firmware's SWIO policy and VHE address translation format.
  // Clear general exception routing to EL2 and start the 64-bit EL1 kernel.
  bic x4, x4, #HCR_INTERRUPT_ROUTING
  bic x4, x4, #HCR_TGE
  orr x4, x4, #HCR_RW
  msr hcr_el2, x4
  isb

  // EL1 physical counter and timer enables move when E2H is set.
  mov x4, #3
  cbz x6, .Lwrite_timer
  lsl x4, x4, #10
.Lwrite_timer:
  msr cnthctl_el2, x4
  msr cntvoff_el2, xzr
  mrs x4, S3_4_C12_C9_5 // ICC_SRE_EL2
  orr x4, x4, #8 // Permit EL1 to access its GIC system register interface
  msr S3_4_C12_C9_5, x4
  isb

  movz x4, #(SCTLR_EL1_MMU_OFF & 0xffff)
  movk x4, #(SCTLR_EL1_MMU_OFF >> 16), lsl #16
  cbz x6, .Lwrite_sctlr_el1
  msr S3_5_C1_C0_0, x4 // SCTLR_EL12 names the EL1 bank from VHE EL2.
  b .Lsync_sctlr
.Lwrite_sctlr_el1:
  msr sctlr_el1, x4
.Lsync_sctlr:
  isb
  tlbi vmalle1
  dsb sy
  isb

  // Keep executing under the firmware's EL2 mapping until ERET. The
  // kernel entry sets its own stack and page tables at EL1.
  msr elr_el2, x1
  mov x4, #SPSR_MASKED_EL1H
  msr spsr_el2, x4
  eret

.Lpark:
  wfe
  b .Lpark
