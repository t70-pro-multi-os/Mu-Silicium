// SPDX-License-Identifier: BSD-2-Clause-Patent
// QEMU fixture for the T70 firmware's non-VHE EL2 state.
.set T70_FIRMWARE_HCR, 0x8800003a
.set EXPECTED_KERNEL_HCR, 0x80000002
.set BOOT_ARGS_COOKIE, 0x51a
.set TEST_HVC, 0x46

.text
.global _start
_start:
  msr daifset, #15
  mrs x0, CurrentEL
  cmp x0, #8
  b.ne .Lbad_fixture

  adr x0, .Lvectors
  msr vbar_el2, x0
  mrs x0, S3_4_C12_C9_5 // ICC_SRE_EL2
  orr x0, x0, #1
  msr S3_4_C12_C9_5, x0

  movz w20, #(T70_FIRMWARE_HCR & 0xffff)
  movk w20, #(T70_FIRMWARE_HCR >> 16), lsl #16
  msr hcr_el2, x20
  isb
  mrs x0, hcr_el2
  cmp x0, x20
  b.ne .Lbad_fixture
  adr x1, .Lfixture
  mov x0, #4
  hlt #0xf000

  bl T70DarwinHandoffAllowed
  cbz x0, .Lbad_guard
  mrs x0, hcr_el2
  cmp x0, x20
  b.ne .Lbad_guard

  // Check refusal at EL2 without entering EL1 with stage-2 enabled.
  orr x0, x20, #1
  msr hcr_el2, x0
  isb
  bl T70DarwinHandoffAllowed
  cbnz x0, .Lbad_guard
  msr hcr_el2, x20
  isb

  mov x0, #BOOT_ARGS_COOKIE
  adr x1, .Lkernel_entry
  b T70DarwinEnterEl1

.Lkernel_entry:
  cmp x0, #BOOT_ARGS_COOKIE
  b.ne .Lbad_lower
  mrs x0, CurrentEL
  cmp x0, #4
  b.ne .Lbad_lower
  mrs x0, sctlr_el1
  tbnz x0, #0, .Lbad_lower
  tbnz x0, #2, .Lbad_lower
  tbnz x0, #12, .Lbad_lower
  mrs x0, cntpct_el0
  mrs x0, S3_0_C12_C12_5 // ICC_SRE_EL1 must be accessible
  hvc #TEST_HVC
  b .Lbad_lower

.Lreturned_from_el1:
  mrs x0, esr_el2
  ubfx x1, x0, #26, #6
  cmp x1, #0x16
  b.ne .Lunexpected
  and x0, x0, #0xffff
  cmp x0, #TEST_HVC
  b.ne .Lunexpected
  mrs x0, hcr_el2
  movz w1, #(EXPECTED_KERNEL_HCR & 0xffff)
  movk w1, #(EXPECTED_KERNEL_HCR >> 16), lsl #16
  cmp x0, x1
  b.ne .Lbad_hcr
  adr x1, .Lpass
  mov x19, #0
  b .Lexit

.Lbad_fixture:
  adr x1, .Lfixture_error
  b .Lfail
.Lbad_guard:
  adr x1, .Lguard_error
  b .Lfail
.Lbad_lower:
  adr x1, .Llower_error
  b .Lfail
.Lbad_hcr:
  adr x1, .Lhcr_error
  b .Lfail
.Lunexpected:
  adr x1, .Lexception_error
.Lfail:
  mov x19, #1
.Lexit:
  mov x0, #4
  hlt #0xf000
  adr x1, .Lexit_args
  str x19, [x1, #8]
  mov x0, #0x20
  hlt #0xf000
  b .

.balign 2048
.Lvectors:
  .rept 8
    b .Lunexpected
    .balign 128
  .endr
  b .Lreturned_from_el1
  .balign 128
  .rept 7
    b .Lunexpected
    .balign 128
  .endr

.section .rodata
.Lfixture:         .asciz "EL2 fixture HCR_EL2=0x8800003A\n"
.Lpass:            .asciz "PASS: EL1 entry, boot args, timer and GIC; HCR_EL2=0x80000002\n"
.Lfixture_error:   .asciz "FAIL: could not establish the T70 EL2 fixture\n"
.Lguard_error:     .asciz "FAIL: unexpected verdict from the EL2 preflight\n"
.Llower_error:     .asciz "FAIL: EL1 entry registers or mode\n"
.Lhcr_error:       .asciz "FAIL: HCR_EL2 after EL1 entry\n"
.Lexception_error: .asciz "FAIL: unexpected exception during the handoff\n"

.data
.balign 8
.Lexit_args: .quad 0x20026, 0
