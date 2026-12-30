/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sha256_arch.S - one block into the SHA-256 state (FIPS 180-4, 6.2.2).
 *
 * The CPU turns a word one bit at a time, and by 8 or 16 bits at once, so
 * each rotation is a step of 8 or 16 with up to three single bits.  The time
 * depends on nothing in the block.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* A 32-bit word is in two registers, lo and hi. */
    .macro  ror1 lo, hi
    bit.w   #1, \lo
    rrc.w   \hi
    rrc.w   \lo
    .endm

    .macro  rol1 lo, hi
    rla.w   \lo
    rlc.w   \hi
    adc.w   \lo
    .endm

    .macro  rol8 lo, hi, tmp
    swpb    \lo
    swpb    \hi
    xor.w   \hi, \lo
    mov.b   \lo, \tmp               /* the bytes that change words */
    xor.w   \tmp, \hi
    xor.w   \hi, \lo
    .endm

/* The frame: w[32], of which the rounds read the first 16; then the state as
 * a row of 24 words, h first.  Each round adds a new a at the end and moves
 * one word on, and d becomes the next e in place. */
#define W       0
#define ROW     128
#define STATE   224
#define FRAME   228

    .section .either.rodata.tiku_sha256_k, "a"
    .balign 64                      /* 16 rounds end where 6 bits are 0 */
tiku_sha256_k:
    .long   0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5
    .long   0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5
    .long   0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3
    .long   0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174
    .long   0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc
    .long   0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da
    .long   0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7
    .long   0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967
    .long   0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13
    .long   0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85
    .long   0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3
    .long   0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070
    .long   0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5
    .long   0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3
    .long   0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208
    .long   0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2

/* void tiku_crypto_arch_sha256_block(uint32_t state[8], const uint8_t *block) */
    .section .either.text.tiku_crypto_arch_sha256_block, "ax", @progbits
    .global tiku_crypto_arch_sha256_block
    .type   tiku_crypto_arch_sha256_block, @function
tiku_crypto_arch_sha256_block:
    pushm.a #7, r10
    suba    #FRAME, r1
    mova    r12, STATE(r1)

    /* w[0] to w[15]: big-endian, at any address */
    mova    r1, r8
    mov.w   #16, r9
1:  mov.b   @r13+, r15
    swpb    r15
    mov.b   @r13+, r11
    bis.w   r11, r15
    mov.b   @r13+, r14
    swpb    r14
    mov.b   @r13+, r11
    bis.w   r11, r14
    mov.w   r14, 0(r8)
    mov.w   r15, 2(r8)
    adda    #4, r8
    dec.w   r9
    jnz     1b

    /* the row's first 8 words: h to a */
    adda    #32, r12
    adda    #ROW - W - 64, r8
    mov.w   #8, r9
2:  suba    #4, r12
    mov.w   @r12, 0(r8)
    mov.w   2(r12), 2(r8)
    adda    #4, r8
    dec.w   r9
    jnz     2b

    mova    #tiku_sha256_k, r10

/* 16 rounds.  r8 the row, r9 w, r10 k; r7:r6 b ^ c; r15:r14 the sum */
.Lrounds:
    mova    r1, r8
    adda    #ROW, r8
    mova    r1, r9
    mov.w   24(r8), r6
    mov.w   26(r8), r7
    xor.w   20(r8), r6
    xor.w   22(r8), r7
.Lround:
    mov.w   @r8+, r14               /* h + w + k */
    mov.w   @r8+, r15
    add.w   @r9+, r14
    addc.w  @r9+, r15
    add.w   @r10+, r14
    addc.w  @r10+, r15
    mov.w   @r8+, r12               /* + Ch = ((g ^ f) & e) ^ g */
    mov.w   @r8+, r13
    xor.w   @r8+, r12
    xor.w   @r8+, r13
    and.w   @r8+, r12
    and.w   @r8+, r13
    xor.w   -12(r8), r12
    xor.w   -10(r8), r13
    add.w   r12, r14
    addc.w  r13, r15
    mov.w   -4(r8), r12             /* + e turned by 6, 11 and 25: by 8 */
    mov.w   -2(r8), r13             /*   more than -2, 3 and 17 */
    mov.w   r12, r4
    mov.w   r13, r5
    rol1    r4, r5
    rol1    r4, r5
    ror1    r12, r13
    xor.w   r13, r4
    xor.w   r12, r5
    ror1    r12, r13
    ror1    r12, r13
    xor.w   r12, r4
    xor.w   r13, r5
    rol8    r4, r5, r11
    add.w   r5, r14
    addc.w  r4, r15
    add.w   r14, 0(r8)              /* d + the sum is the next e */
    addc.w  r15, 2(r8)
    mov.w   12(r8), r12             /* + Maj = a ^ ((a ^ b) & ~(b ^ c)) */
    mov.w   14(r8), r13
    mov.w   r12, r4
    mov.w   r13, r5
    xor.w   8(r8), r4
    xor.w   10(r8), r5
    inv.w   r6
    inv.w   r7
    and.w   r4, r6
    and.w   r5, r7
    xor.w   r12, r6
    xor.w   r13, r7
    add.w   r6, r14
    addc.w  r7, r15
    mov.w   r4, r6                  /* a ^ b is the next b ^ c */
    mov.w   r5, r7
    rol1    r12, r13                /* + a turned by 2, 13 and 22: 13 is */
    rol1    r12, r13                /*   16 - 3 and 22 is 32 - 2 - 8 */
    mov.w   r12, r4
    mov.w   r13, r5
    rol1    r12, r13
    rol8    r4, r5, r11
    xor.w   r13, r4
    xor.w   r12, r5
    mov.w   12(r8), r12
    mov.w   14(r8), r13
    ror1    r12, r13
    ror1    r12, r13
    xor.w   r12, r4
    xor.w   r13, r5
    add.w   r4, r14
    addc.w  r5, r15
    mov.w   r14, 16(r8)             /* the next a */
    mov.w   r15, 18(r8)
    suba    #12, r8
    bit.w   #63, r10
    jnz     .Lround

    cmpa    #tiku_sha256_k + 256, r10
    jeq     .Lend

    /* the last 8 words are the next 16 rounds' first */
    mova    r8, r12
    suba    #64, r12
    mov.w   #16, r9
3:  mov.w   @r8+, 0(r12)
    adda    #2, r12
    dec.w   r9
    jnz     3b

    /* 16 more of w: each goes 16 words on, where the next ones look for it,
     * and in the place of the oldest, for the rounds */
    mova    r1, r8
    mov.w   #16, r9
4:  mov.w   @r8+, r14               /* w[i - 16] */
    mov.w   @r8+, r15
    mov.w   @r8, r12                /* + w[i - 15] turned by 7 and 18, */
    mov.w   2(r8), r13              /*   and moved down 3 */
    mov.w   r12, r4
    mov.w   r13, r5
    rol1    r4, r5
    rol8    r4, r5, r11
    ror1    r12, r13
    ror1    r12, r13
    xor.w   r12, r4
    xor.w   r13, r5
    ror1    r12, r13
    and.w   #0x1fff, r13
    xor.w   r13, r4
    xor.w   r12, r5
    add.w   r5, r14
    addc.w  r4, r15
    add.w   32(r8), r14             /* + w[i - 7] */
    addc.w  34(r8), r15
    mov.w   52(r8), r12             /* + w[i - 2] turned by 17 and 19, */
    mov.w   54(r8), r13             /*   and moved down 10 */
    ror1    r12, r13
    ror1    r12, r13
    mov.w   r12, r4
    mov.w   r13, r5
    rol8    r4, r5, r11
    and.w   #0x003f, r4
    xor.w   52(r8), r12
    xor.w   54(r8), r13
    ror1    r12, r13
    xor.w   r12, r4
    xor.w   r13, r5
    add.w   r5, r14
    addc.w  r4, r15
    mov.w   r14, 60(r8)
    mov.w   r15, 62(r8)
    mov.w   r14, -4(r8)
    mov.w   r15, -2(r8)
    dec.w   r9
    jnz     4b
    jmp     .Lrounds

.Lend:
    mova    STATE(r1), r12          /* the state gains a to h */
    adda    #32, r12
    mov.w   #8, r9
5:  suba    #4, r12
    add.w   @r8+, 0(r12)
    addc.w  @r8+, 2(r12)
    dec.w   r9
    jnz     5b
    adda    #FRAME, r1
    popm.a  #7, r10
#ifdef __MSP430X_LARGE__
    reta
#else
    ret
#endif
    .size   tiku_crypto_arch_sha256_block, . - tiku_crypto_arch_sha256_block
