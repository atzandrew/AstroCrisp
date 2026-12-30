/* The first code of the boot image: the header of a Linux arm64 Image, for kexec, and the way to loader.c.
 * After Malum's rk3588_start.S (MIT, LICENSE.malum).
 *
 * kexec enters at EL2 with the MMU off and the device tree in x0. A kernel that used VHE leaves HCR_EL2.E2H set.
 * With it, accesses to *_EL1 registers go to the EL2 ones, and some EL2 registers have another layout. So it goes first. */
    .section .text.head, "ax"
    .global _start
_start:
    b       entry                   /* code0 */
    .long   0                       /* code1 */
    .quad   0                       /* text_offset */
    .quad   0                       /* image_size: written by pack.py, payloads included */
    .quad   0xa                     /* flags: little-endian, 4 KiB pages as far as Linux cares, any 2 MiB-aligned base */
    .quad   0, 0, 0
    .ascii  "ARM\x64"
    .long   0

    .text
entry:
    msr     daifset, #0xf
    mrs     x3, hcr_el2             /* for the log */
    mov     x4, #(1 << 31)          /* RW: EL1 is 64-bit. Nothing else */
    msr     hcr_el2, x4
    isb
    /* What the old kernel may have left on. S3_4_C14_C3_1 is CNTHV_CTL_EL2. */
    msr     hstr_el2, xzr
    msr     cnthp_ctl_el2, xzr
    msr     S3_4_C14_C3_1, xzr
    msr     cntp_ctl_el0, xzr
    msr     cntv_ctl_el0, xzr
    isb
    adr     x1, stack_end
    mov     sp, x1
    mov     x2, x0                  /* the device tree */
    adr     x0, _start
    mrs     x1, sctlr_el2
    bl      loader_main             /* does not return */
1:  wfe
    b       1b

    .bss
    .balign 16
    .space  0x2000
stack_end:
