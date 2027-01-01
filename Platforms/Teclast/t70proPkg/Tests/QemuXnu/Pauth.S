// SPDX-License-Identifier: BSD-2-Clause-Patent
// Positive test for the T70 QEMU virtual PAC monitor and architectural keys.
#include <arm64/t70_qemu_pauth.h>

.text
.global _start
_start:
    msr daifset, #15
    mrs x0, CurrentEL
    cmp x0, #8
    b.ne unexpected
    adr x0, el2_vectors
    msr vbar_el2, x0
    mrs x0, id_aa64isar1_el1
    ubfx x1, x0, #4, #8
    ubfx x2, x0, #24, #8
    cbz x1, check_isar2
    cbnz x2, switch_to_el1
check_isar2:
    mrs x0, S3_0_C0_C6_2
    ubfx x1, x0, #8, #4
    ubfx x2, x0, #12, #4
    cbz x1, unexpected
    cbz x2, unexpected
switch_to_el1:
    ldr x0, =(1 << 31) | (1 << 40) | (1 << 41)
    msr hcr_el2, x0
    ldr x0, =0x30d00800 | (1 << 31) | (1 << 30) | (1 << 27) | (1 << 13)
    msr sctlr_el1, x0
    adr x0, el1_vectors
    msr vbar_el1, x0
    ldr x0, =kernel_stack_top
    msr sp_el1, x0
    ldr x0, =user_stack_top
    msr sp_el0, x0
    adr x0, el1
    msr elr_el2, x0
    mov x0, #0x3c5
    msr spsr_el2, x0
    eret

el1:
    ldr x0, =T70_QEMU_PAC_INIT
    smc #0
    cbnz x0, unexpected
    ldr x0, =T70_QEMU_PAC_DEFAULTS
    smc #0
    cbnz x0, unexpected
    cbz x2, unexpected
    cbz x3, unexpected
    adr x19, pointer_target
    mov x20, #17
    pacga x21, x19, x20
    mov x28, #41
    pacga x25, x19, x28
    mov x22, x19
    pacib x22, x20
    cmp x22, x19
    b.eq unexpected
    mov x17, #0
prepare_user:
    adr x0, el0
    msr elr_el1, x0
    mov x0, #0
    msr spsr_el1, x0
    eret

el0:
    pacga x23, x19, x20
    pacga x26, x19, x28
    mov x1, x19
    pacib x1, x20
    mov x2, x1
    autib x2, x20
    cmp x2, x19
    b.ne user_failure
    bl signed_return
    cmp x0, #23
    b.ne user_failure
    svc #0x64
user_failure:
    svc #1
    b .

signed_return:
    pacibsp
    mov x0, #23
    retab

check_result:
    mrs x0, esr_el1
    ldr x3, =0x56000064
    cmp x0, x3
    b.ne unexpected
    mov x0, x22
    autib x0, x20
    cmp x0, x19
    b.ne unexpected
    pacga x0, x19, x20
    cmp x0, x21
    b.ne unexpected
    cmp x23, x21
    ccmp x26, x25, #0, eq
    b.eq unexpected
    cbnz x17, check_next_task
    mov x17, #1
    mov x24, x23
    mov x27, x26
    ldr x0, =T70_QEMU_PAC_SET_JOP
    mov x1, #32
    smc #0
    cbnz x0, unexpected
    b prepare_user
check_next_task:
    cmp x24, x23
    ccmp x27, x26, #0, eq
    b.eq unexpected
    adr x1, passed
    mov x19, #0
    b exit
unexpected:
    adr x1, failed
    mov x19, #1
exit:
    mov x0, #4
    hlt #0xf000
    adr x1, exit_args
    str x19, [x1, #8]
    mov x0, #0x20
    hlt #0xf000
    b .

.balign 2048
el1_vectors:
    .rept 8
    b unexpected
    .balign 128
    .endr
    b check_result
    .balign 128
    .rept 7
    b unexpected
    .balign 128
    .endr

.balign 2048
el2_vectors:
    .rept 16
    b unexpected
    .balign 128
    .endr

pointer_target:
    nop
passed: .asciz "PASS: emulated FEAT_PAuth, authenticated EL0 return and separate kernel and task keys\n"
failed: .asciz "FAIL: T70 virtual pointer authentication\n"

.data
.balign 8
exit_args: .quad 0x20026, 0

.bss
.balign 16
.space 4096
kernel_stack_top:
.space 4096
user_stack_top:
