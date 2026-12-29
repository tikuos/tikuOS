/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_sw_aes.c - AES (FIPS 197) with its modes, GCM, CCM and CMAC.
 *
 * The state is four little-endian columns.  GHASH runs in the same time for
 * every key and message; the S-box lookups do not where a data cache holds
 * part of the table.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_sw.h"
#include <string.h>

/*---------------------------------------------------------------------------*/
/* TABLES                                                                    */
/*---------------------------------------------------------------------------*/

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
    0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
    0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
    0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
    0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
    0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
    0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
    0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
    0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
    0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

static const uint8_t inv_sbox[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38,
    0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87,
    0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d,
    0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2,
    0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16,
    0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda,
    0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a,
    0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02,
    0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea,
    0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85,
    0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89,
    0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20,
    0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31,
    0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d,
    0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0,
    0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26,
    0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d
};

/*---------------------------------------------------------------------------*/
/* BLOCK CIPHER                                                              */
/*---------------------------------------------------------------------------*/

#define ROR(x, n)  ((x) >> (n) | (x) << (32 - (n)))

void tiku_crypto_sw_wipe(void *p, size_t len)
{
    typedef unsigned int __attribute__((may_alias)) word_t;
    volatile uint8_t *b = p;

    for (; len != 0u && (uintptr_t)b % sizeof(word_t) != 0u; len--) {
        *b++ = 0u;
    }
    for (; len >= sizeof(word_t); len -= sizeof(word_t)) {
        *(volatile word_t *)b = 0u;
        b += sizeof(word_t);
    }
    for (; len != 0u; len--) {
        *b++ = 0u;
    }
}

/** @brief Each of the four bytes of @p x doubled in GF(2^8). */
static uint32_t twice(uint32_t x)
{
    return (x & 0x7f7f7f7fu) << 1 ^ (x >> 7 & 0x01010101u) * 0x1bu;
}

/** @brief MixColumns on one column: 2a + 3b + c + d down the bytes. */
static uint32_t mix(uint32_t c)
{
    uint32_t t = twice(c);

    return t ^ ROR(t ^ c, 8) ^ ROR(c, 16) ^ ROR(c, 24);
}

/** @brief The inverse of mix(): a multiplication by 5 + 4x^2 before it. */
static uint32_t unmix(uint32_t c)
{
    return mix(c ^ twice(twice(c ^ ROR(c, 16))));
}

void tiku_crypto_sw_aes_key(tiku_crypto_sw_aes_t *aes, const uint8_t *key,
                            size_t len)
{
    uint8_t nk = (uint8_t)(len / 4u), rcon = 1u, i, j, t[4], x;
    uint8_t *w = aes->rk;

    aes->rounds = (uint8_t)(nk + 6u);
    memcpy(w, key, len);
    w += len;
    for (i = nk; i < 4u * (aes->rounds + 1u); i++, w += 4) {
        memcpy(t, w - 4, sizeof t);
        if (i % nk == 0u) {
            x = t[0];
            t[0] = sbox[t[1]] ^ rcon;
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[x];
            rcon = (uint8_t)twice(rcon);
        } else if (nk == 8u && i % nk == 4u) {
            for (j = 0u; j < 4u; j++) {
                t[j] = sbox[t[j]];
            }
        }
        for (j = 0u; j < 4u; j++) {
            w[j] = w[(int)j - 4 * (int)nk] ^ t[j];
        }
    }
    tiku_crypto_sw_wipe(t, sizeof t);
}

void tiku_crypto_sw_aes_encrypt(const tiku_crypto_sw_aes_t *aes,
                                const uint8_t in[16], uint8_t out[16])
{
    uint32_t s[4], n[4], k[4];
    const uint8_t *b = (const uint8_t *)s, *rk = aes->rk;
    uint8_t *o = (uint8_t *)n;
    uint8_t r, i;

    memcpy(s, in, sizeof s);
    for (r = 0u; ; r++, rk += 16) {
        memcpy(k, rk, sizeof k);
        for (i = 0u; i < 4u; i++) {
            s[i] ^= k[i];
        }
        if (r == aes->rounds) {
            break;
        }
        /* SubBytes, and ShiftRows: row n comes n columns to the right. */
        for (i = 0u; i < 16u; i++) {
            o[i] = sbox[b[(i + 4u * (i & 3u)) & 15u]];
        }
        for (i = 0u; i < 4u; i++) {
            s[i] = r + 1u < aes->rounds ? mix(n[i]) : n[i];
        }
    }
    memcpy(out, s, sizeof s);
}

void tiku_crypto_sw_aes_decrypt(const tiku_crypto_sw_aes_t *aes,
                                const uint8_t in[16], uint8_t out[16])
{
    uint32_t s[4], n[4], k[4];
    const uint8_t *b = (const uint8_t *)s, *rk = aes->rk + 16u * aes->rounds;
    uint8_t *o = (uint8_t *)n;
    uint8_t r, i;

    memcpy(s, in, sizeof s);
    for (r = 0u; ; r++, rk -= 16) {
        memcpy(k, rk, sizeof k);
        for (i = 0u; i < 4u; i++) {
            s[i] ^= k[i];
            if (r != 0u && r < aes->rounds) {
                s[i] = unmix(s[i]);
            }
        }
        if (r == aes->rounds) {
            break;
        }
        for (i = 0u; i < 16u; i++) {
            o[i] = inv_sbox[b[(i + 12u * (i & 3u)) & 15u]];
        }
        memcpy(s, n, sizeof s);
    }
    memcpy(out, s, sizeof s);
}

/*---------------------------------------------------------------------------*/
/* MODES                                                                     */
/*---------------------------------------------------------------------------*/

/** @brief @p x ^= the @p n bytes at @p p, at most a block. */
static void xor_in(uint8_t x[16], const uint8_t *p, size_t n)
{
    size_t i;

    for (i = 0u; i < n; i++) {
        x[i] ^= p[i];
    }
}

/** @brief Counter mode over @p len bytes; the last @p wide bytes of @p ctr
 *         are the counter, left past the last block used. */
static void ctr_run(const tiku_crypto_sw_aes_t *aes, uint8_t ctr[16],
                    uint8_t wide, const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t ks[16], i;
    size_t n;

    for (; len != 0u; len -= n, in += n, out += n) {
        n = len < 16u ? len : 16u;
        tiku_crypto_sw_aes_encrypt(aes, ctr, ks);
        xor_in(ks, in, n);
        memcpy(out, ks, n);
        for (i = 16u; i > 16u - wide && ++ctr[i - 1u] == 0u; i--) {
        }
    }
    tiku_crypto_sw_wipe(ks, sizeof ks);
}

void tiku_crypto_sw_cipher(tiku_crypto_arch_cipher_t alg, int decrypt,
                           const uint8_t *key, size_t key_len,
                           uint8_t iv[16], const void *in, void *out,
                           size_t len)
{
    tiku_crypto_sw_aes_t aes;
    const uint8_t *p = in;
    uint8_t *q = out, keep[16];

    tiku_crypto_sw_aes_key(&aes, key, key_len);
    if (alg == TIKU_CRYPTO_ARCH_CTR) {
        ctr_run(&aes, iv, 16u, p, q, len);
        len = 0u;
    }
    for (; len >= 16u; len -= 16u, p += 16, q += 16) {
        if (alg == TIKU_CRYPTO_ARCH_ECB) {
            if (decrypt) {
                tiku_crypto_sw_aes_decrypt(&aes, p, q);
            } else {
                tiku_crypto_sw_aes_encrypt(&aes, p, q);
            }
        } else if (decrypt) {
            memcpy(keep, p, sizeof keep);        /* q may be p */
            tiku_crypto_sw_aes_decrypt(&aes, p, q);
            xor_in(q, iv, 16u);
            memcpy(iv, keep, sizeof keep);
        } else {
            xor_in(iv, p, 16u);
            tiku_crypto_sw_aes_encrypt(&aes, iv, iv);
            memcpy(q, iv, 16u);
        }
    }
    tiku_crypto_sw_wipe(&aes, sizeof aes);
}

/*---------------------------------------------------------------------------*/
/* GCM (SP 800-38D)                                                          */
/*---------------------------------------------------------------------------*/

/** @brief The big-endian word at @p p. */
static uint32_t load_be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

/**
 * @brief Add @p len bytes to the GHASH @p y under key @p h, the last block
 *        padded with zeros.
 *
 * Masks take the place of branches on the bits of @p y and of the running
 * product, which are secret.
 */
static void ghash(uint32_t y[4], const uint32_t h[4], const uint8_t *p,
                  size_t len)
{
    uint32_t v[4], z[4], w, m;
    uint8_t block[16], i, j;
    size_t n;

    for (; len != 0u; len -= n, p += n) {
        n = len < 16u ? len : 16u;
        memset(block, 0, sizeof block);
        memcpy(block, p, n);
        memcpy(v, h, sizeof v);
        memset(z, 0, sizeof z);
        for (i = 0u; i < 4u; i++) {
            w = y[i] ^ load_be(block + 4u * i);
            for (j = 0u; j < 32u; j++, w <<= 1) {
                m = 0u - (w >> 31);
                z[0] ^= v[0] & m;
                z[1] ^= v[1] & m;
                z[2] ^= v[2] & m;
                z[3] ^= v[3] & m;
                m = 0u - (v[3] & 1u);
                v[3] = v[3] >> 1 | v[2] << 31;
                v[2] = v[2] >> 1 | v[1] << 31;
                v[1] = v[1] >> 1 | v[0] << 31;
                v[0] = v[0] >> 1 ^ (0xe1000000u & m);
            }
        }
        memcpy(y, z, sizeof z);
    }
}

void tiku_crypto_sw_gcm(int decrypt, const uint8_t *key, size_t key_len,
                        const uint8_t j0[16], const uint8_t lengths[16],
                        const void *aad, size_t aad_len, const void *in,
                        void *out, size_t len, uint8_t tag[16])
{
    tiku_crypto_sw_aes_t aes;
    uint32_t h[4], y[4] = { 0u, 0u, 0u, 0u };
    uint8_t b[16], i;

    tiku_crypto_sw_aes_key(&aes, key, key_len);
    memset(b, 0, sizeof b);
    tiku_crypto_sw_aes_encrypt(&aes, b, b);
    for (i = 0u; i < 4u; i++) {
        h[i] = load_be(b + 4u * i);
    }
    ghash(y, h, aad, aad_len);
    if (decrypt) {
        ghash(y, h, in, len);            /* before out, which may be in */
    }
    memcpy(b, j0, sizeof b);
    b[15] = 2u;                          /* the counter after J0 */
    ctr_run(&aes, b, 4u, in, out, len);
    if (!decrypt) {
        ghash(y, h, out, len);
    }
    ghash(y, h, lengths, 16u);
    tiku_crypto_sw_aes_encrypt(&aes, j0, tag);
    for (i = 0u; i < 16u; i++) {
        tag[i] ^= (uint8_t)(y[i / 4u] >> (24u - 8u * (i % 4u)));
    }
    tiku_crypto_sw_wipe(&aes, sizeof aes);
    tiku_crypto_sw_wipe(h, sizeof h);
}

/*---------------------------------------------------------------------------*/
/* CCM (SP 800-38C)                                                          */
/*---------------------------------------------------------------------------*/

/** @brief Add @p len bytes to the CBC-MAC @p x, the last block padded with
 *         zeros. */
static void cbc_mac(const tiku_crypto_sw_aes_t *aes, uint8_t x[16],
                    const uint8_t *p, size_t len)
{
    size_t n;

    for (; len != 0u; len -= n, p += n) {
        n = len < 16u ? len : 16u;
        xor_in(x, p, n);
        tiku_crypto_sw_aes_encrypt(aes, x, x);
    }
}

void tiku_crypto_sw_ccm(int decrypt, const uint8_t *key, size_t key_len,
                        const uint8_t b0[16], const uint8_t a0[16],
                        const uint8_t *first, size_t first_len,
                        const void *aad, size_t aad_len, const void *in,
                        void *out, size_t len, uint8_t tag[16])
{
    tiku_crypto_sw_aes_t aes;
    uint8_t x[16], b[16];
    size_t n;

    tiku_crypto_sw_aes_key(&aes, key, key_len);
    tiku_crypto_sw_aes_encrypt(&aes, b0, x);
    if (aad_len != 0u) {
        /* The encoded length shares its block with the first bytes. */
        n = 16u - first_len < aad_len ? 16u - first_len : aad_len;
        memcpy(b, first, first_len);
        memcpy(b + first_len, aad, n);
        cbc_mac(&aes, x, b, first_len + n);
        cbc_mac(&aes, x, (const uint8_t *)aad + n, aad_len - n);
    }
    if (!decrypt) {
        cbc_mac(&aes, x, in, len);       /* before out, which may be in */
    }
    memcpy(b, a0, sizeof b);
    b[15] = 1u;                          /* A_1: the counter of A_0 is 0 */
    ctr_run(&aes, b, 16u, in, out, len);
    if (decrypt) {
        cbc_mac(&aes, x, out, len);
    }
    tiku_crypto_sw_aes_encrypt(&aes, a0, b);
    xor_in(x, b, sizeof x);
    memcpy(tag, x, sizeof x);
    tiku_crypto_sw_wipe(&aes, sizeof aes);
}

/*---------------------------------------------------------------------------*/
/* CMAC (SP 800-38B)                                                         */
/*---------------------------------------------------------------------------*/

/** @brief Double @p x in GF(2^128), the leftmost bit the highest. */
static void cmac_double(uint8_t x[16])
{
    uint8_t carry = (uint8_t)(0u - (x[0] >> 7)), i;

    for (i = 0u; i < 15u; i++) {
        x[i] = (uint8_t)(x[i] << 1 | x[i + 1u] >> 7);
    }
    x[15] = (uint8_t)(x[15] << 1 ^ (0x87u & carry));
}

void tiku_crypto_sw_cmac_last(uint8_t last[16], const uint8_t *tail,
                              size_t len)
{
    cmac_double(last);                   /* K1 */
    if (len != 16u) {
        cmac_double(last);               /* K2 */
        last[len] ^= 0x80u;
    }
    xor_in(last, tail, len);
}

void tiku_crypto_sw_cmac(const uint8_t *key, size_t key_len, const void *msg,
                         size_t len, uint8_t tag[16])
{
    tiku_crypto_sw_aes_t aes;
    const uint8_t *p = msg;
    uint8_t x[16], last[16];
    size_t whole = len == 0u ? 0u : (len - 1u) & ~(size_t)15u;

    tiku_crypto_sw_aes_key(&aes, key, key_len);
    memset(x, 0, sizeof x);
    tiku_crypto_sw_aes_encrypt(&aes, x, last);
    tiku_crypto_sw_cmac_last(last, len == 0u ? x : p + whole, len - whole);
    cbc_mac(&aes, x, p, whole);
    cbc_mac(&aes, x, last, sizeof last);
    memcpy(tag, x, sizeof x);
    tiku_crypto_sw_wipe(&aes, sizeof aes);
    tiku_crypto_sw_wipe(last, sizeof last);
}
