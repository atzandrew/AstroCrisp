/* The way into probe.c, in the kernel's place at EL1, and its exception vectors. */
    .section .text.head, "ax"
    .global _start
_start:
    adrp    x0, stack_end
    add     x0, x0, :lo12:stack_end
    mov     sp, x0
    adr     x0, vectors
    msr     vbar_el1, x0
    isb
    bl      probe_main
1:  wfe
    b       1b
    .balign 2048
vectors:
    .rept 16
    .balign 128
    mrs     x0, esr_el1
    mrs     x1, elr_el1
    mrs     x2, far_el1
    b       probe_exception
    .endr
    .bss
    .balign 16
    .space  0x2000
stack_end:
