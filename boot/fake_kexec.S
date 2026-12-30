/* For run_qemu.py: enters the image as a Linux with VHE does through kexec. QEMU starts this as a kernel at EL2, with its
 * device tree in x0. The other registers get values that would hurt if the image did not reset them. */
    .global _start
_start:
    b       1f
    .long   0
    .quad   0, end - _start, 0xa, 0, 0, 0
    .ascii  "ARM\x64"
    .long   0
1:  ldr     x1, =0x480000000        /* HCR_EL2: E2H, RW */
    orr     x1, x1, #(1 << 27)      /* TGE */
    msr     hcr_el2, x1
    isb
    mov     x1, #0xffff
    msr     hstr_el2, x1            /* traps for 32-bit code */
    mov     x1, #0x0f00
    msr     mdcr_el2, x1            /* traps for debug registers */
    ldr     x1, =0x123456789
    msr     cntvoff_el2, x1
    mov     x1, #1
    msr     cntp_cval_el0, xzr      /* with E2H this is the EL2 timer: on, and due */
    msr     cntp_ctl_el0, x1
    msr     cntv_cval_el0, xzr
    msr     cntv_ctl_el0, x1
    mov     x1, #0xf
    msr     S3_4_C12_C9_5, x1       /* ICC_SRE_EL2 */
    isb
    mov     x1, #2
    msr     S3_0_C12_C12_4, x1      /* ICC_CTLR_EL1: EOImode, the end of an interrupt does not deactivate it */
    mov     x1, xzr
    mov     x2, xzr
    mov     x3, xzr
    isb
    ldr     x4, =IMAGE_AT
    br      x4
    .ltorg
end:
