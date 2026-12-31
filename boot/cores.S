/* The way in for every core but the first: the firmware starts it here, at EL2 with the MMU off and the core's number in x0
 * (cpu_on() in el2.c). The first one comes through Malum's rk3588_el2.S, whose exception vectors serve all of them. */
    .text
    .global core_start
core_start:
    adrp    x1, stacks
    add     x1, x1, :lo12:stacks
    add     x1, x1, x0, lsl #13     /* the stack of core n ends here: core 0 has another one */
    mov     sp, x1
    adrp    x1, g_vectors
    ldr     x1, [x1, :lo12:g_vectors]
    msr     vbar_el2, x1
    msr     hstr_el2, xzr
    msr     cnthp_ctl_el2, xzr
    msr     cntp_ctl_el0, xzr
    msr     cntv_ctl_el0, xzr
    isb
    bl      el2_core_main           /* where to go in x0, for its x0 in x1 */
    msr     elr_el2, x0
    mov     x2, #0x3c5              /* EL1 with its own stack pointer, all exceptions masked */
    msr     spsr_el2, x2
    mov     x0, x1
    mov     x1, xzr
    mov     x2, xzr
    mov     x3, xzr
    isb
    eret

    .bss
    .balign 16
stacks:
    .space  0x2000 * (CORES_MAX - 1)
