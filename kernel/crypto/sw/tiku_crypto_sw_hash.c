/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_sw_hash.c - the compression functions of SHA-1, SHA-256 and
 * SHA-512 (FIPS 180-4).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_sw.h"

#define ROTL(x, n)  ((x) << (n) | (x) >> (32 - (n)))
#if TIKU_CRYPTO_SHA256_BLOCK
#define sha256_block  tiku_crypto_arch_sha256_block
#else
#define ROTR(x, n)  ((x) >> (n) | (x) << (32 - (n)))
#endif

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

#if !TIKU_CRYPTO_SHA256_BLOCK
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
#endif /* !TIKU_CRYPTO_SHA256_BLOCK */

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

/*---------------------------------------------------------------------------*/
/* SHA-512                                                                   */
/*---------------------------------------------------------------------------*/

#define ROR64(x, n)  ((x) >> (n) | (x) << (64 - (n)))
#define V(n)         s[((n) - i) & 7u]

/** @brief One block into the SHA-512 state (6.4.2). */
static void sha512_block(uint64_t state[8], const uint8_t *block)
{
    /* The first 64 bits of the fractional parts of the cube roots of the
     * first 80 primes. */
    static const uint64_t k[80] = {
        0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full,
        0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull, 0x59f111f1b605d019ull,
        0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull, 0xd807aa98a3030242ull,
        0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
        0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull,
        0xc19bf174cf692694ull, 0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull,
        0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull, 0x2de92c6f592b0275ull,
        0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
        0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full,
        0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
        0x06ca6351e003826full, 0x142929670a0e6e70ull, 0x27b70a8546d22ffcull,
        0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
        0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull,
        0x92722c851482353bull, 0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull,
        0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull,
        0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
        0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull,
        0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull,
        0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull, 0x748f82ee5defb2fcull,
        0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
        0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull,
        0xc67178f2e372532bull, 0xca273eceea26619cull, 0xd186b8c721c0c207ull,
        0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull,
        0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
        0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull,
        0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull,
        0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull
    };
    uint64_t w[16], s[8], t1, t2;
    uint8_t i;

    for (i = 0u; i < 16u; i++) {
        w[i] = (uint64_t)load_be(block + 8u * i) << 32 |
               load_be(block + 8u * i + 4u);
    }
    for (i = 0u; i < 8u; i++) {
        s[i] = state[i];
    }
    for (i = 0u; i < 80u; i++) {
        if (i >= 16u) {
            /* W[t] from W[t-2], W[t-7], W[t-15] and W[t-16], in place. */
            t1 = w[(i + 1u) & 15u];
            t2 = w[(i + 14u) & 15u];
            w[i & 15u] += (ROR64(t1, 1) ^ ROR64(t1, 8) ^ t1 >> 7) +
                          w[(i + 9u) & 15u] +
                          (ROR64(t2, 19) ^ ROR64(t2, 61) ^ t2 >> 6);
        }
        /* a to h are V(0) to V(7): their places move down one a round, and
         * the values stay where they are. */
        t2 = V(4);
        t1 = V(7) + (ROR64(t2, 14) ^ ROR64(t2, 18) ^ ROR64(t2, 41)) +
             (V(6) ^ (t2 & (V(5) ^ V(6)))) + k[i] + w[i & 15u];
        V(3) += t1;
        t2 = V(0);
        V(7) = t1 + (ROR64(t2, 28) ^ ROR64(t2, 34) ^ ROR64(t2, 39)) +
               ((t2 & V(1)) | (V(2) & (t2 | V(1))));
    }
    for (i = 0u; i < 8u; i++) {
        state[i] += s[i];
    }
}

void tiku_crypto_sw_sha512_blocks(uint64_t state[8], const void *data,
                                  size_t blocks)
{
    const uint8_t *p = data;

    for (; blocks != 0u; blocks--, p += 128) {
        sha512_block(state, p);
    }
}
