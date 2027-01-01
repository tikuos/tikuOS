/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_poly1305_mve.c - Poly1305 over groups of four blocks on MVE.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <kernel/crypto/sw/tiku_crypto_sw.h>
#if TIKU_CRYPTO_VECTOR
#include <arm_mve.h>
#include <string.h>
#include <string.h>

#if defined(PLATFORM_AMBIQ)
#include <arch/ambiq/tiku_cpu_freq_boot_arch.h>
#endif

/* A number modulo 2^130 - 5 is five limbs of 26 bits here, low limb first. */
#define LIMB  0x3ffffffu

/* Lane k of each vector belongs to block k of a group, which is multiplied by
 * r^(4 - k).  times[4] to times[8] are the limbs of these powers; times[0] to
 * times[3] are limbs 1 to 4 times 5, for products at or above 2^130. */
typedef struct {
    uint32_t times[9][4];
    uint32_t r[9], back[5];        /* r as times has a power; a factor, high
                                    * limb first */
    uint32_t pad[2];
    uint32_t sum[5][4];            /* h in lane 0; 2^24 for the bit above each
                                    * block in the last */
} poly_t;
_Static_assert(sizeof(poly_t) % 16u == 0u, "wiped by whole vectors");

/** @brief Split four words and a fifth of a few bits into limbs. */
static void to_limbs(uint32_t out[5], const uint32_t w[4], uint32_t top)
{
    out[0] = w[0] & LIMB;
    out[1] = (w[0] >> 26 | w[1] << 6) & LIMB;
    out[2] = (w[1] >> 20 | w[2] << 12) & LIMB;
    out[3] = (w[2] >> 14 | w[3] << 18) & LIMB;
    out[4] = w[3] >> 8 | top << 24;
}

/** @brief Put the power @p a in lane @p k. */
static void put_power(poly_t *s, const uint32_t a[5], uint32_t k)
{
    uint32_t i;

    s->times[4][k] = a[0];
    for (i = 1u; i < 5u; i++) {
        s->times[4u + i][k] = a[i];
        s->times[i - 1u][k] = 5u * a[i];
    }
}

/** @brief a = a * r; each limb but the second is below 2^26, and that one
 *         below 2^26 + 2^8. */
static void times_r(uint32_t a[5], poly_t *s)
{
    uint64_t d = 0u;
    uint32_t k;

    for (k = 0u; k < 5u; k++) {
        s->back[k] = a[4u - k];
    }
    for (k = 0u; k < 5u; k++) {
        d = vmlaldavaq_u32(d, vldrwq_u32(s->back), vldrwq_u32(s->r + k));
        d += (uint64_t)s->back[4] * s->r[4u + k];
        a[k] = (uint32_t)d & LIMB;
        d >>= 26;
    }
    d = a[0] + d * 5u;
    a[0] = (uint32_t)d & LIMB;
    a[1] += (uint32_t)(d >> 26);
}

/* For the blocks m0 to m3 of a group, h becomes (h + m0) * r^4 + m1 * r^3 +
 * m2 * r^2 + m3 * r.  Each limb of it is a sum of 20 products, below 2^60. */
void tiku_crypto_arch_poly1305(uint32_t h[5], const uint32_t r[4],
                               const uint8_t *data, size_t groups)
{
    uint32_t aligned[16], limb[5], i, k;
    uint64_t d;
    poly_t s;

#if defined(PLATFORM_AMBIQ)
    tiku_ambiq_vector_hold();
#endif
    to_limbs(limb, r, 0u);
    put_power(&s, limb, 3u);
    for (i = 0u; i < 9u; i++) {
        s.r[i] = s.times[i][3];
    }
    for (k = 3u; k-- != 0u; ) {
        times_r(limb, &s);
        put_power(&s, limb, k);
    }
    to_limbs(limb, h, h[4]);
    for (i = 0u; i < 5u; i++) {
        vstrwq_u32(s.sum[i], vdupq_n_u32(i == 4u ? 1u << 24 : 0u));
        s.sum[i][0] += limb[i];
    }

    for (; groups != 0u; groups--, data += 64) {
        const uint32_t *in = (const uint32_t *)(const void *)data;
        const uint32_t *c = s.times[4];
        uint32_t *out = s.sum[0];
        uint32x4x4_t w;
        uint32x4_t m0, m1, m2, m3, m4;

        /* The load that takes words apart needs an aligned address. */
        if (((uintptr_t)data & 3u) != 0u) {
            for (i = 0u; i < 64u; i += 16u) {
                vstrbq_u8((uint8_t *)aligned + i, vldrbq_u8(data + i));
            }
            in = aligned;
        }
        w = vld4q_u32(in);
        /* The shifts to the left are multiplications, which the unit does
         * beside the shifts to the right. */
        m4 = vshrq_n_u32(w.val[3], 8);
        m3 = vmlaq_n_u32(vshrq_n_u32(w.val[2], 14), w.val[3], 1u << 18);
        m2 = vmlaq_n_u32(vshrq_n_u32(w.val[1], 20), w.val[2], 1u << 12);
        m1 = vmlaq_n_u32(vshrq_n_u32(w.val[0], 26), w.val[1], 1u << 6);
        m0 = vandq_u32(w.val[0], vdupq_n_u32(LIMB));
        m4 = vaddq_u32(m4, vldrwq_u32(s.sum[4]));
        m1 = vandq_u32(m1, vdupq_n_u32(LIMB));
        m0 = vaddq_u32(m0, vldrwq_u32(s.sum[0]));
        m2 = vandq_u32(m2, vdupq_n_u32(LIMB));
        m1 = vaddq_u32(m1, vldrwq_u32(s.sum[1]));
        m3 = vandq_u32(m3, vdupq_n_u32(LIMB));
        m2 = vaddq_u32(m2, vldrwq_u32(s.sum[2]));
        m3 = vaddq_u32(m3, vldrwq_u32(s.sum[3]));
        /* A loop: unrolled, GCC keeps the factors and spills the limbs. */
        d = 0u;
#pragma GCC unroll 0
        for (k = 5u; k != 0u; k--) {
            d = vmlaldavaq_u32(d, m0, vldrwq_u32(c));
            d = vmlaldavaq_u32(d, m1, vldrwq_u32(c - 4));
            d = vmlaldavaq_u32(d, m2, vldrwq_u32(c - 8));
            d = vmlaldavaq_u32(d, m3, vldrwq_u32(c - 12));
            d = vmlaldavaq_u32(d, m4, vldrwq_u32(c - 16));
            *out = (uint32_t)d & LIMB;
            d >>= 26;
            out += 4;
            c += 4;
        }
        d = s.sum[0][0] + d * 5u;
        s.sum[0][0] = (uint32_t)d & LIMB;
        s.sum[1][0] += (uint32_t)(d >> 26);
        s.sum[4][0] += 1u << 24;
    }

    /* Back to words; limb 1 may be above 2^26. */
    d = s.sum[0][0] + ((uint64_t)s.sum[1][0] << 26);
    h[0] = (uint32_t)d;
    d = (d >> 32) + ((uint64_t)s.sum[2][0] << 20);
    h[1] = (uint32_t)d;
    d = (d >> 32) + ((uint64_t)s.sum[3][0] << 14);
    h[2] = (uint32_t)d;
    d = (d >> 32) + ((uint64_t)(s.sum[4][0] - (1u << 24)) << 8);
    h[3] = (uint32_t)d;
    h[4] = (uint32_t)(d >> 32);
    /* The key's powers and the sum go; the barrier keeps the stores. */
    for (i = 0u; i < sizeof s / 16u; i++) {
        vstrwq_u32((uint32_t *)(void *)&s + 4u * i, vdupq_n_u32(0u));
    }
    memset(limb, 0, sizeof limb);
    __asm__ volatile ("" :: "r" (&s), "r" (limb) : "memory");
}
#endif
