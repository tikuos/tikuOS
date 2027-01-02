/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_string_cortexm.S - memcpy, memmove, memset and memcmp by words, for
 * Armv7-M and Armv8-M mainline.
 *
 * Words go to aligned addresses and may come from unaligned ones, which
 * device memory refuses: a driver copies to and from registers itself.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
    .syntax unified
    .thumb
    .text

/* void *memmove(void *d, const void *s, size_t n).  A destination inside the
 * source is filled from its end; any other order is memcpy's. */
    .balign 4
    .global memmove
    .type memmove, %function
memmove:
    subs    r3, r0, r1
    cmp     r3, r2
    bhs     memcpy                  @ d below s, or at or past its end
    push    {r4, lr}
    adds    r1, r1, r2
    add     r12, r0, r2
    cmp     r2, #8
    blo     .Lback_bytes
.Lback_head:                        @ bytes until the destination is aligned
    tst     r12, #3
    beq     .Lback_words
    ldrb    r3, [r1, #-1]!
    strb    r3, [r12, #-1]!
    subs    r2, r2, #1
    b       .Lback_head
.Lback_words:
    subs    r2, r2, #16
    blo     .Lback_rest
.Lback_16:
    ldr     r3, [r1, #-4]
    ldr     r4, [r1, #-8]
    str     r3, [r12, #-4]
    str     r4, [r12, #-8]
    ldr     r3, [r1, #-12]
    ldr     r4, [r1, #-16]!
    str     r3, [r12, #-12]
    str     r4, [r12, #-16]!
    subs    r2, r2, #16
    bhs     .Lback_16
.Lback_rest:
    adds    r2, r2, #16
.Lback_bytes:
    cbz     r2, .Lback_done
.Lback_byte:
    ldrb    r3, [r1, #-1]!
    strb    r3, [r12, #-1]!
    subs    r2, r2, #1
    bne     .Lback_byte
.Lback_done:
    pop     {r4, pc}
    .size memmove, . - memmove

/* void *memcpy(void *d, const void *s, size_t n).  d moves in r12; r0 is
 * returned. */
    .balign 4
    .global memcpy
    .type memcpy, %function
memcpy:
    mov     r12, r0
    cmp     r2, #8
    blo     .Lcpy_bytes
.Lcpy_head:                         @ bytes until the destination is aligned
    tst     r12, #3
    beq     .Lcpy_body
    ldrb    r3, [r1], #1
    strb    r3, [r12], #1
    subs    r2, r2, #1
    b       .Lcpy_head
.Lcpy_body:
    subs    r2, r2, #32
    blo     .Lcpy_under32
    push    {r4-r10}
    tst     r1, #3
    bne     .Lcpy_shifted
    .balign 8
.Lcpy_32:
    ldmia   r1!, {r3-r10}
    stmia   r12!, {r3-r10}
    subs    r2, r2, #32
    bhs     .Lcpy_32
    pop     {r4-r10}
    b       .Lcpy_under32
    .balign 8
.Lcpy_shifted:                      @ the load of many registers needs alignment
    ldr     r3, [r1]
    ldr     r4, [r1, #4]
    ldr     r5, [r1, #8]
    ldr     r6, [r1, #12]
    ldr     r7, [r1, #16]
    ldr     r8, [r1, #20]
    ldr     r9, [r1, #24]
    ldr     r10, [r1, #28]
    adds    r1, r1, #32
    stmia   r12!, {r3-r10}
    subs    r2, r2, #32
    bhs     .Lcpy_shifted
    pop     {r4-r10}
.Lcpy_under32:
    adds    r2, r2, #28             @ 32 back, less the first word
    bmi     .Lcpy_tail
.Lcpy_word:
    ldr     r3, [r1], #4
    str     r3, [r12], #4
    subs    r2, r2, #4
    bpl     .Lcpy_word
.Lcpy_tail:
    adds    r2, r2, #4
.Lcpy_bytes:
    cbz     r2, .Lcpy_done
.Lcpy_byte:
    ldrb    r3, [r1], #1
    strb    r3, [r12], #1
    subs    r2, r2, #1
    bne     .Lcpy_byte
.Lcpy_done:
    bx      lr
    .size memcpy, . - memcpy

/* void *memset(void *d, int value, size_t n). */
    .balign 4
    .global memset
    .type memset, %function
memset:
    mov     r12, r0
    cmp     r2, #8
    blo     .Lset_bytes
.Lset_head:
    tst     r12, #3
    beq     .Lset_body
    strb    r1, [r12], #1
    subs    r2, r2, #1
    b       .Lset_head
.Lset_body:
    uxtb    r1, r1
    orr     r1, r1, r1, lsl #8
    orr     r1, r1, r1, lsl #16
    mov     r3, r1
    subs    r2, r2, #32
    blo     .Lset_under32
    push    {r4-r5}
    mov     r4, r1
    mov     r5, r1
    .balign 8
.Lset_32:
    stmia   r12!, {r1, r3-r5}
    stmia   r12!, {r1, r3-r5}
    subs    r2, r2, #32
    bhs     .Lset_32
    pop     {r4-r5}
.Lset_under32:
    adds    r2, r2, #28
    bmi     .Lset_tail
.Lset_word:
    str     r1, [r12], #4
    subs    r2, r2, #4
    bpl     .Lset_word
.Lset_tail:
    adds    r2, r2, #4
.Lset_bytes:
    cbz     r2, .Lset_done
.Lset_byte:
    strb    r1, [r12], #1
    subs    r2, r2, #1
    bne     .Lset_byte
.Lset_done:
    bx      lr
    .size memset, . - memset

/* int memcmp(const void *a, const void *b, size_t n).  Words while they are
 * equal, then the bytes of the first that is not. */
    .balign 4
    .global memcmp
    .type memcmp, %function
memcmp:
    push    {r4, lr}
    subs    r2, r2, #4
    blo     .Lcmp_tail
    .balign 8
.Lcmp_word:
    ldr     r3, [r0], #4
    ldr     r4, [r1], #4
    cmp     r3, r4
    bne     .Lcmp_differ
    subs    r2, r2, #4
    bhs     .Lcmp_word
.Lcmp_tail:
    adds    r2, r2, #4
    beq     .Lcmp_equal
.Lcmp_byte:
    ldrb    r3, [r0], #1
    ldrb    r4, [r1], #1
    subs    r3, r3, r4
    bne     .Lcmp_out
    subs    r2, r2, #1
    bne     .Lcmp_byte
.Lcmp_equal:
    movs    r0, #0
    pop     {r4, pc}
.Lcmp_out:
    mov     r0, r3
    pop     {r4, pc}
.Lcmp_differ:                       @ the lowest address decides
    rev     r3, r3
    rev     r4, r4
    cmp     r3, r4
    ite     hi
    movhi   r0, #1
    movls   r0, #-1
    pop     {r4, pc}
    .size memcmp, . - memcmp
