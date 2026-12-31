/* macOS's memory in pieces. The kernel takes all that is before it as one, in two places: arm_vm_physmap_init maps it and
 * arm_vm_prot_finalize gives it to the virtual memory system. Both calls come here instead (patch_pieces in pack.py), and do the same
 * with the kernel's own functions once for each piece. What is between the pieces is never mapped. The table is PIECES in pack.py. */
    .arch armv8.2-a
    .text
    .global map_pieces, free_pieces

/* For arm_vm_physmap_slide(table of the physical map, address, bytes). In x1 is gVirtBase, which stands for PHYS_BASE */
map_pieces:
    hint    #27 /* pacibsp, nothing on cores without it */
    stp     x29, x30, [sp, #-48]!
    mov     x29, sp
    stp     x19, x20, [sp, #16]
    str     x21, [sp, #32]
    mov     x19, x0
    ldr     x20, =PHYS_BASE
    sub     x20, x1, x20
    adr     x21, pieces
1:  ldp     x1, x2, [x21], #16
    cbz     x2, 2f
    add     x1, x1, x20
    mov     x0, x19
    bl      arm_vm_physmap_slide
    b       1b
2:  ldr     x21, [sp, #32]
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #48
    autibsp
    ret

/* For ml_static_mfree(address in the physical map, bytes) */
free_pieces:
    hint    #27 /* pacibsp, nothing on cores without it */
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    stp     x19, x20, [sp, #16]
    adr     x19, pieces
1:  ldp     x0, x20, [x19], #16
    cbz     x20, 2f
    bl      phystokv
    mov     x1, x20
    bl      ml_static_mfree
    b       1b
2:  ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #32
    autibsp
    ret

    .ltorg
    .balign 8
pieces: /* where, bytes; the last is 0 */
    .quad   PIECES, 0, 0
