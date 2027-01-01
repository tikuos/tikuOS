/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_sw_chacha.c - ChaCha20 and Poly1305 (RFC 8439).
 *
 * Additions, rotations and multiplications alone: the time depends on the
 * lengths, not on the key or the data.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_sw.h"
#include <string.h>

/** @brief The little-endian word at @p p. */
static uint32_t load_le(const uint8_t *p)
{
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
           (uint32_t)p[1] << 8 | p[0];
}

/** @brief Store @p v little-endian at @p p. */
static void store_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/*---------------------------------------------------------------------------*/
/* CHACHA20                                                                  */
/*---------------------------------------------------------------------------*/

#define ROL(x, n)  ((x) << (n) | (x) >> (32 - (n)))
#define QUARTER(a, b, c, d) do {                                            \
    (a) += (b); (d) = ROL((d) ^ (a), 16);                                   \
    (c) += (d); (b) = ROL((b) ^ (c), 12);                                   \
    (a) += (b); (d) = ROL((d) ^ (a), 8);                                    \
    (c) += (d); (b) = ROL((b) ^ (c), 7);                                    \
} while (0)

void tiku_crypto_sw_chacha20(const uint8_t key[32], const uint8_t nonce[12],
                             uint32_t counter, const void *in, void *out,
                             size_t len)
{
    uint32_t s[16] = { 0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u };
    uint32_t x[16];
    const uint8_t *p = in;
    uint8_t *q = out, ks[64], i;
    size_t n;

    for (i = 0u; i < 8u; i++) {
        s[4u + i] = load_le(key + 4u * i);
    }
    s[12] = counter;
    for (i = 0u; i < 3u; i++) {
        s[13u + i] = load_le(nonce + 4u * i);
    }
#if TIKU_CRYPTO_VECTOR
    if (len >= TIKU_CRYPTO_ARCH_CHACHA20_MIN) {
        tiku_crypto_arch_chacha20_mix(s, p, q, len);
        tiku_crypto_sw_wipe(s, sizeof s);
        return;
    }
#endif
    for (; len != 0u; len -= n, p += n, q += n, s[12]++) {
        memcpy(x, s, sizeof x);
        for (i = 0u; i < 10u; i++) {
            QUARTER(x[0], x[4], x[8],  x[12]);
            QUARTER(x[1], x[5], x[9],  x[13]);
            QUARTER(x[2], x[6], x[10], x[14]);
            QUARTER(x[3], x[7], x[11], x[15]);
            QUARTER(x[0], x[5], x[10], x[15]);
            QUARTER(x[1], x[6], x[11], x[12]);
            QUARTER(x[2], x[7], x[8],  x[13]);
            QUARTER(x[3], x[4], x[9],  x[14]);
        }
        for (i = 0u; i < 16u; i++) {
            store_le(ks + 4u * i, x[i] + s[i]);
        }
        n = len < sizeof ks ? len : sizeof ks;
        for (i = 0u; i < n; i++) {
            q[i] = p[i] ^ ks[i];
        }
    }
    tiku_crypto_sw_wipe(s, sizeof s);
    tiku_crypto_sw_wipe(x, sizeof x);
    tiku_crypto_sw_wipe(ks, sizeof ks);
}

/*---------------------------------------------------------------------------*/
/* POLY1305                                                                  */
/*---------------------------------------------------------------------------*/

/* Numbers modulo 2^130 - 5 in four words, low word first, and a fifth of a few
 * bits. */
#define MUL(a, b)  ((uint64_t)(a) * (b))

void tiku_crypto_sw_poly1305_init(tiku_crypto_sw_poly1305_t *c,
                                  const uint8_t key[32])
{
    uint8_t i;

    for (i = 0u; i < 4u; i++) {
        c->r[i] = load_le(key + 4u * i) & (i == 0u ? 0x0fffffffu : 0x0ffffffcu);
    }
    memset(c->h, 0, sizeof c->h);
    memcpy(c->s, key + 16, sizeof c->s);
}

/** @brief h = (h + @p p + 2^128) * r for one block of 16 bytes. */
static void poly_block(uint32_t h[5], const uint32_t r[4], const uint8_t *p)
{
    /* r[1] to r[3] are multiples of 4, so a product at or above 2^130 comes
     * back times 5 / 4. */
    const uint32_t s1 = r[1] + (r[1] >> 2), s2 = r[2] + (r[2] >> 2),
                   s3 = r[3] + (r[3] >> 2);
    uint32_t h0, h1, h2, h3, h4;
    uint64_t d0, d1, d2, d3;

    d0 = (uint64_t)h[0] + load_le(p);
    d1 = (uint64_t)h[1] + load_le(p + 4) + (d0 >> 32);
    d2 = (uint64_t)h[2] + load_le(p + 8) + (d1 >> 32);
    d3 = (uint64_t)h[3] + load_le(p + 12) + (d2 >> 32);
    h0 = (uint32_t)d0;
    h1 = (uint32_t)d1;
    h2 = (uint32_t)d2;
    h3 = (uint32_t)d3;
    h4 = h[4] + 1u + (uint32_t)(d3 >> 32);          /* at most 6 */

    d0 = MUL(h0, r[0]) + MUL(h1, s3) + MUL(h2, s2) + MUL(h3, s1);
    d1 = MUL(h0, r[1]) + MUL(h1, r[0]) + MUL(h2, s3) + MUL(h3, s2) + h4 * s1 +
         (d0 >> 32);
    d2 = MUL(h0, r[2]) + MUL(h1, r[1]) + MUL(h2, r[0]) + MUL(h3, s3) + h4 * s2 +
         (d1 >> 32);
    d3 = MUL(h0, r[3]) + MUL(h1, r[2]) + MUL(h2, r[1]) + MUL(h3, r[0]) +
         h4 * s3 + (d2 >> 32);
    h4 = h4 * r[0] + (uint32_t)(d3 >> 32);

    /* The bits from 2^130 up come back times 5. */
    d0 = (uint64_t)(uint32_t)d0 + (h4 >> 2) + (h4 & ~3u);
    d1 = (uint64_t)(uint32_t)d1 + (d0 >> 32);
    d2 = (uint64_t)(uint32_t)d2 + (d1 >> 32);
    d3 = (uint64_t)(uint32_t)d3 + (d2 >> 32);
    h[0] = (uint32_t)d0;
    h[1] = (uint32_t)d1;
    h[2] = (uint32_t)d2;
    h[3] = (uint32_t)d3;
    h[4] = (h4 & 3u) + (uint32_t)(d3 >> 32);
}

void tiku_crypto_sw_poly1305_padded(tiku_crypto_sw_poly1305_t *c,
                                    const void *data, size_t len)
{
    const uint8_t *p = data;
    uint8_t block[16];

#if TIKU_CRYPTO_VECTOR
    if (len >= TIKU_CRYPTO_ARCH_POLY1305_MIN) {
        const size_t groups = len / 64u;

        tiku_crypto_arch_poly1305(c->h, c->r, p, groups);
        p += 64u * groups;
        len -= 64u * groups;
    }
#endif
    for (; len >= 16u; len -= 16u, p += 16) {
        poly_block(c->h, c->r, p);
    }
    if (len != 0u) {
        memset(block, 0, sizeof block);
        memcpy(block, p, len);
        poly_block(c->h, c->r, block);
    }
}

void tiku_crypto_sw_poly1305_final(tiku_crypto_sw_poly1305_t *c,
                                   uint8_t tag[16])
{
    uint32_t *h = c->h, g[4], keep;
    uint64_t sum = 5u;
    uint8_t i;

    /* h is below 2p.  h - p = h + 5 - 2^130, taken when it is not negative. */
    for (i = 0u; i < 4u; i++) {
        sum += h[i];
        g[i] = (uint32_t)sum;
        sum >>= 32;
    }
    keep = ((h[4] + (uint32_t)sum) >> 2) - 1u;  /* all ones when h is below p */
    for (sum = 0u, i = 0u; i < 4u; i++) {
        sum += (uint64_t)((h[i] & keep) | (g[i] & ~keep)) + load_le(c->s + 4u * i);
        store_le(tag + 4u * i, (uint32_t)sum);
        sum >>= 32;
    }
    tiku_crypto_sw_wipe(c, sizeof *c);
    tiku_crypto_sw_wipe(g, sizeof g);
}
