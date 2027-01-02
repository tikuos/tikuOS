/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_chacha20_mve.c - ChaCha20 on MVE, four blocks at a time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <kernel/crypto/sw/tiku_crypto_sw.h>
#if TIKU_CRYPTO_VECTOR
#include <arm_mve.h>

#if defined(PLATFORM_AMBIQ)
#include <arch/ambiq/tiku_cpu_freq_boot_arch.h>
#endif

/* Each vector holds one word of the state for four blocks.  Sixteen do not fit
 * the eight registers, so a quarter round loads its four and stores them.  The
 * unit adds, multiplies and moves data beside each other but does one thing of
 * a kind at a time: a rotation is a multiplication and a shift, and the loads
 * of the next quarter round and the stores of the last stand between the
 * additions of this one. */
#define LOAD(i)      vldrwq_u32(x[i])
#define STORE(i, v)  vstrwq_u32(x[i], v)
#define ROL16(v)     vreinterpretq_u32_u16(vrev32q_u16(vreinterpretq_u16_u32(v)))

/** @brief A quarter round on a, b, c, d, loaded from words A to D.  It stores
 *         the b of the quarter round before, of word @p P, and loads the next
 *         one's words b to d from @p Bn to @p Dn; @p NEXT_A stores a and
 *         gives the next one's. */
#define QUARTER(P, A, C, D, Bn, Cn, Dn, NEXT_A) do {                        \
    a = vaddq_u32(a, b);                                                    \
    STORE(P, last);                                                         \
    d = veorq_u32(d, a);                                                    \
    cn = LOAD(Cn);                                                          \
    d = ROL16(d);                                                           \
    dn = LOAD(Dn);                                                          \
    c = vaddq_u32(c, d);                                                    \
    t = veorq_u32(b, c);                                                    \
    b = vmulq_n_u32(t, 1u << 12);                                           \
    b = vsriq_n_u32(b, t, 20);                                              \
    a = vaddq_u32(a, b);                                                    \
    t = veorq_u32(d, a);                                                    \
    d = vmulq_n_u32(t, 1u << 8);                                            \
    d = vsriq_n_u32(d, t, 24);                                              \
    NEXT_A(A);                                                              \
    c = vaddq_u32(c, d);                                                    \
    STORE(D, d);                                                            \
    t = veorq_u32(b, c);                                                    \
    STORE(C, c);                                                            \
    b = vmulq_n_u32(t, 1u << 7);                                            \
    last = vsriq_n_u32(b, t, 25);                                           \
    b = LOAD(Bn);                                                           \
    c = cn;                                                                 \
    d = dn;                                                                 \
} while (0)
/* The next quarter round has another a, or the same: then it stays. */
#define OTHER(next)  OTHER_##next
#define OTHER_0(A)   STORE(A, a); a = LOAD(0)
#define OTHER_1(A)   STORE(A, a); a = LOAD(1)
#define OTHER_2(A)   STORE(A, a); a = LOAD(2)
#define OTHER_3(A)   STORE(A, a); a = LOAD(3)
#define SAME(A)      do { } while (0)

void tiku_crypto_arch_chacha20_mix(uint32_t state[16], const uint8_t *in,
                                   uint8_t *out, size_t len)
{
    static const uint32_t count[4] = { 0u, 1u, 2u, 3u };
    uint32_t x[16][4], i, k;

#if defined(PLATFORM_AMBIQ)
    tiku_ambiq_vector_hold();
#endif
    for (;; state[12] += 4u) {
        uint32x4_t a, b, c, d, cn, dn, t, last;

        for (i = 0u; i < 16u; i++) {
            STORE(i, vdupq_n_u32(state[i]));
        }
        STORE(12, vaddq_n_u32(vldrwq_u32(count), state[12]));
        a = LOAD(2);
        b = LOAD(6);
        c = LOAD(10);
        d = LOAD(14);
        last = LOAD(7);                 /* what the first store writes back */
        for (i = 10u; i != 0u; i--) {
            /* Columns 2, 0, 1, 3, then the diagonals from 3, 0, 1, 2: each
             * half begins with the a its predecessor ended with, and no other
             * word loaded ahead is one still to be stored. */
            QUARTER(7, 2, 10, 14, 4, 8, 12, OTHER(0));
            QUARTER(6, 0, 8, 12, 5, 9, 13, OTHER(1));
            QUARTER(4, 1, 9, 13, 7, 11, 15, OTHER(3));
            QUARTER(5, 3, 11, 15, 4, 9, 14, SAME);
            QUARTER(7, 3, 9, 14, 5, 10, 15, OTHER(0));
            QUARTER(4, 0, 10, 15, 6, 11, 12, OTHER(1));
            QUARTER(5, 1, 11, 12, 7, 8, 13, OTHER(2));
            QUARTER(6, 2, 8, 13, 6, 10, 14, SAME);
        }
        STORE(2, a);
        STORE(7, last);

        /* Add the state.  The interleaving store turns four words of four
         * blocks into 16 bytes of each block. */
        for (i = 0u; i < 16u; i += 4u) {
            uint32x4x4_t w;

            w.val[0] = vaddq_n_u32(LOAD(i), state[i]);
            w.val[1] = vaddq_n_u32(LOAD(i + 1u), state[i + 1u]);
            w.val[2] = vaddq_n_u32(LOAD(i + 2u), state[i + 2u]);
            w.val[3] = vaddq_n_u32(LOAD(i + 3u), state[i + 3u]);
            if (i == 12u) {
                w.val[0] = vaddq_u32(w.val[0], vldrwq_u32(count));
            }
            vst4q_u32(x[i], w);
        }
        for (i = 0u; i < 4u; i++) {
            const uint32_t *key = x[i];

            for (k = 0u; k < 4u; k++, key += 16) {
                const mve_pred16_t here = vctp8q(len);

                vstrbq_p_u8(out, veorq_u8(vldrbq_z_u8(in, here),
                                          vreinterpretq_u8_u32(vldrwq_u32(key))),
                            here);
                if (len <= 16u) {
                    goto mixed;
                }
                len -= 16u;
                in += 16;
                out += 16;
            }
        }
    }
mixed:
    /* The key stream goes; the barrier keeps the stores. */
    for (i = 0u; i < 16u; i++) {
        STORE(i, vdupq_n_u32(0u));
    }
    __asm__ volatile ("" :: "r" (x) : "memory");
}
#endif
