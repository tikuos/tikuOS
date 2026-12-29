/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_sw_hash.c - SHA-1 and SHA-256 compression (FIPS 180-4).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_sw.h"

#define ROTL(x, n)  ((x) << (n) | (x) >> (32 - (n)))
#define ROTR(x, n)  ((x) >> (n) | (x) << (32 - (n)))

/** @brief The big-endian word at @p p. */
static uint32_t load_be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

/** @brief One block into the SHA-1 state (6.1.2). */
static void sha1_block(uint32_t state[8], const uint8_t *block)
{
    uint32_t w[16], a, b, c, d, e, f, k, t;
    uint8_t i;

    for (i = 0u; i < 16u; i++) {
        w[i] = load_be(block + 4u * i);
    }
    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    for (i = 0u; i < 80u; i++) {
        if (i >= 16u) {
            /* W[t] from W[t-3], W[t-8], W[t-14] and W[t-16], in place. */
            t = w[(i + 13u) & 15u] ^ w[(i + 8u) & 15u] ^ w[(i + 2u) & 15u] ^
                w[i & 15u];
            w[i & 15u] = ROTL(t, 1);
        }
        if (i < 20u) {
            f = (b & c) | (~b & d);
            k = 0x5a827999u;
        } else if (i < 40u) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1u;
        } else if (i < 60u) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6u;
        }
        t = ROTL(a, 5) + f + e + k + w[i & 15u];
        e = d;
        d = c;
        c = ROTL(b, 30);
        b = a;
        a = t;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

/** @brief One block into the SHA-256 state (6.2.2). */
static void sha256_block(uint32_t state[8], const uint8_t *block)
{
    /* The first 32 bits of the fractional parts of the cube roots of the
     * first 64 primes. */
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    uint8_t i;

    for (i = 0u; i < 16u; i++) {
        w[i] = load_be(block + 4u * i);
    }
    for (; i < 64u; i++) {
        t1 = w[i - 15];
        t2 = w[i - 2];
        w[i] = w[i - 16] + (ROTR(t1, 7) ^ ROTR(t1, 18) ^ t1 >> 3) +
               w[i - 7] + (ROTR(t2, 17) ^ ROTR(t2, 19) ^ t2 >> 10);
    }
    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    f = state[5];
    g = state[6];
    h = state[7];
    for (i = 0u; i < 64u; i++) {
        t1 = h + (ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25)) +
             ((e & f) ^ (~e & g)) + k[i] + w[i];
        t2 = (ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22)) +
             ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void tiku_crypto_sw_hash_blocks(tiku_crypto_arch_hash_t alg, uint32_t state[8],
                                const void *data, size_t blocks)
{
    const uint8_t *p = data;

    for (; blocks != 0u; blocks--, p += TIKU_CRYPTO_ARCH_HASH_BLOCK) {
        if (alg == TIKU_CRYPTO_ARCH_SHA1) {
            sha1_block(state, p);
        } else {
            sha256_block(state, p);
        }
    }
}
