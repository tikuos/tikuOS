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

/* Numbers modulo 2^130 - 5 in five limbs of 26 bits, low limb first. */
#define LIMB       0x3ffffffu
#define MUL(a, b)  ((uint64_t)(a) * (b))

/** @brief @p h += the 16 bytes at @p p, with @p high for the bits above. */
static void poly_add(uint32_t h[5], const uint8_t *p, uint32_t high)
{
    h[0] += load_le(p) & LIMB;
    h[1] += load_le(p + 3) >> 2 & LIMB;
    h[2] += load_le(p + 6) >> 4 & LIMB;
    h[3] += load_le(p + 9) >> 6;
    h[4] += load_le(p + 12) >> 8 | high;
}

void tiku_crypto_sw_poly1305_init(tiku_crypto_sw_poly1305_t *c,
                                  const uint8_t key[32])
{
    uint8_t r[16], i;

    memcpy(r, key, sizeof r);
    for (i = 3u; i < 16u; i += 4u) {
        r[i] &= 15u;
    }
    for (i = 4u; i < 16u; i += 4u) {
        r[i] &= 252u;
    }
    memset(c->r, 0, sizeof c->r);
    memset(c->h, 0, sizeof c->h);
    poly_add(c->r, r, 0u);
    memcpy(c->s, key + 16, sizeof c->s);
    tiku_crypto_sw_wipe(r, sizeof r);
}

void tiku_crypto_sw_poly1305_padded(tiku_crypto_sw_poly1305_t *c,
                                    const void *data, size_t len)
{
    const uint8_t *p = data;
    const uint32_t *r = c->r;
    const uint32_t r1 = r[1] * 5u, r2 = r[2] * 5u, r3 = r[3] * 5u,
                   r4 = r[4] * 5u;
    uint32_t *h = c->h;
    uint64_t d0, d1, d2, d3, d4;
    uint8_t block[16];
    size_t n;

    for (; len != 0u; len -= n, p += n) {
        n = 16u;
        if (len < 16u) {
            n = len;
            memset(block, 0, sizeof block);
            memcpy(block, p, n);
        }
        poly_add(h, n < 16u ? block : p, 1ul << 24);
        /* h * r: a product at or above 2^130 comes back times 5. */
        d0 = MUL(h[0], r[0]) + MUL(h[1], r4) + MUL(h[2], r3) +
             MUL(h[3], r2) + MUL(h[4], r1);
        d1 = MUL(h[0], r[1]) + MUL(h[1], r[0]) + MUL(h[2], r4) +
             MUL(h[3], r3) + MUL(h[4], r2);
        d2 = MUL(h[0], r[2]) + MUL(h[1], r[1]) + MUL(h[2], r[0]) +
             MUL(h[3], r4) + MUL(h[4], r3);
        d3 = MUL(h[0], r[3]) + MUL(h[1], r[2]) + MUL(h[2], r[1]) +
             MUL(h[3], r[0]) + MUL(h[4], r4);
        d4 = MUL(h[0], r[4]) + MUL(h[1], r[3]) + MUL(h[2], r[2]) +
             MUL(h[3], r[1]) + MUL(h[4], r[0]);
        d1 += d0 >> 26;
        d2 += d1 >> 26;
        d3 += d2 >> 26;
        d4 += d3 >> 26;
        d0 = (d0 & LIMB) + (d4 >> 26) * 5u;
        h[0] = (uint32_t)d0 & LIMB;
        h[1] = ((uint32_t)d1 & LIMB) + (uint32_t)(d0 >> 26);
        h[2] = (uint32_t)d2 & LIMB;
        h[3] = (uint32_t)d3 & LIMB;
        h[4] = (uint32_t)d4 & LIMB;
    }
}

void tiku_crypto_sw_poly1305_final(tiku_crypto_sw_poly1305_t *c,
                                   uint8_t tag[16])
{
    uint32_t *h = c->h, g[5], carry, keep;
    uint64_t sum = 0u;
    uint8_t i, pass;

    for (pass = 0u; pass < 2u; pass++) {
        for (carry = 0u, i = 0u; i < 5u; i++) {
            h[i] += carry;
            carry = h[i] >> 26;
            h[i] &= LIMB;
        }
        h[0] += carry * 5u;
    }
    /* h - p = h + 5 - 2^130, taken when it is not negative. */
    for (carry = 5u, i = 0u; i < 5u; i++) {
        g[i] = h[i] + carry;
        carry = g[i] >> 26;
        g[i] &= LIMB;
    }
    keep = carry - 1u;                   /* all ones when h is below p */
    for (i = 0u; i < 5u; i++) {
        h[i] = (h[i] & keep) | (g[i] & ~keep);
    }
    h[0] |= h[1] << 26;
    h[1] = h[1] >> 6 | h[2] << 20;
    h[2] = h[2] >> 12 | h[3] << 14;
    h[3] = h[3] >> 18 | h[4] << 8;
    for (i = 0u; i < 4u; i++) {
        sum += (uint64_t)h[i] + load_le(c->s + 4u * i);
        store_le(tag + 4u * i, (uint32_t)sum);
        sum >>= 32;
    }
    tiku_crypto_sw_wipe(c, sizeof *c);
    tiku_crypto_sw_wipe(g, sizeof g);
}
