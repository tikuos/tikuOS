/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto.c - hashes and AES on the chip's engine, choice and counts.
 *
 * The engine takes blocks and formed counters (hal/tiku_crypto_engine.h);
 * padding, nonces and tag checks are here.  Known answers are checked before
 * the engine's first use, and an engine that fails one stays unused.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include <hal/tiku_cpu.h>
#include <hal/tiku_crypto_hal.h>
#include <string.h>

#if !TIKU_CRYPTO_ENGINE
#error "kernel/crypto needs a port with a crypto engine (hal/tiku_crypto_hal.h)"
#endif

/*---------------------------------------------------------------------------*/
/* STATE                                                                     */
/*---------------------------------------------------------------------------*/

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/threads/tiku_thread.h>
static tiku_thread_lock_t s_lock;
#define ENGINE_LOCK()    tiku_thread_lock(&s_lock)
#define ENGINE_UNLOCK()  ((void)tiku_thread_unlock(&s_lock))
#else
#define ENGINE_LOCK()    ((void)0)
#define ENGINE_UNLOCK()  ((void)0)
#endif

/** @brief What the known-answer check said of the engine. */
enum { ENGINE_UNTRIED = 0, ENGINE_GOOD, ENGINE_BAD };
static volatile uint8_t s_health;

static volatile uint8_t s_mode;                /* tiku_crypto_mode_t */
static uint32_t s_engine_ops, s_software_ops, s_errors;

/** @brief Add one to a count any thread may be adding to. */
static void count(uint32_t *n)
{
    tiku_atomic_enter();
    (*n)++;
    tiku_atomic_exit();
}

/** @brief Zero @p len bytes with stores the compiler keeps. */
static void wipe(void *p, size_t len)
{
    volatile uint8_t *b = p;

    while (len-- != 0u) {
        *b++ = 0u;
    }
}

tiku_crypto_mode_t tiku_crypto_mode(void)
{
    return (tiku_crypto_mode_t)s_mode;
}

void tiku_crypto_mode_set(tiku_crypto_mode_t mode)
{
    s_mode = (uint8_t)mode;
}

void tiku_crypto_stats(tiku_crypto_stats_t *out)
{
    out->engine = s_engine_ops;
    out->software = s_software_ops;
    out->errors = s_errors;
    out->power_ups = tiku_crypto_arch_power_ups();
    out->holders = tiku_crypto_arch_holders();
}

const char *tiku_crypto_engine_name(void)
{
    return s_health == ENGINE_BAD ? "none" : TIKU_CRYPTO_ARCH_NAME;
}

/*---------------------------------------------------------------------------*/
/* ENGINE                                                                    */
/*---------------------------------------------------------------------------*/

/* FIPS 180-4 initial values. */
static const uint32_t iv_sha1[8] = {
    0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u
};
static const uint32_t iv_sha224[8] = {
    0xc1059ed8u, 0x367cd507u, 0x3070dd17u, 0xf70e5939u,
    0xffc00b31u, 0x68581511u, 0x64f98fa7u, 0xbefa4fa4u
};
static const uint32_t iv_sha256[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
};

/** @brief The engine's compression function for @p alg. */
static tiku_crypto_arch_hash_t arch_hash(tiku_crypto_hash_alg_t alg)
{
    return alg == TIKU_CRYPTO_SHA1 ? TIKU_CRYPTO_ARCH_SHA1
                                   : TIKU_CRYPTO_ARCH_SHA256;
}

/** @brief 1 when the engine hashes "abc" to the FIPS 180-4 digests. */
static int hash_check(void)
{
    static const uint32_t sha1_abc[5] = {
        0xa9993e36u, 0x4706816au, 0xba3e2571u, 0x7850c26cu, 0x9cd0d89du
    };
    static const uint32_t sha256_abc[8] = {
        0xba7816bfu, 0x8f01cfeau, 0x414140deu, 0x5dae2223u,
        0xb00361a3u, 0x96177a9cu, 0xb410ff61u, 0xf20015adu
    };
    uint8_t block[TIKU_CRYPTO_HASH_BLOCK] = { 'a', 'b', 'c', 0x80u };
    uint32_t s1[8], s2[8];

    block[TIKU_CRYPTO_HASH_BLOCK - 1u] = 24u;          /* bits hashed */
    memcpy(s1, iv_sha1, sizeof s1);
    memcpy(s2, iv_sha256, sizeof s2);
    return tiku_crypto_arch_hash_blocks(TIKU_CRYPTO_ARCH_SHA1, s1, block,
                                        1u) == 0 &&
           tiku_crypto_arch_hash_blocks(TIKU_CRYPTO_ARCH_SHA256, s2, block,
                                        1u) == 0 &&
           memcmp(s1, sha1_abc, sizeof sha1_abc) == 0 &&
           memcmp(s2, sha256_abc, sizeof sha256_abc) == 0;
}

static int aead_run(tiku_crypto_aead_alg_t alg, int decrypt,
                    const tiku_crypto_key_t *key, const tiku_crypto_msg_t *m,
                    size_t tag_len, uint8_t full[16]);

/** @brief 1 when the engine seals GCM's second test case (128-bit key) and
 *         SP 800-38C's first example. */
static int aead_check(void)
{
    static const uint8_t gcm_out[32] = {
        0x03, 0x88, 0xda, 0xce, 0x60, 0xb6, 0xa3, 0x92,
        0xf3, 0x28, 0xc2, 0xb9, 0x71, 0xb2, 0xfe, 0x78,
        0xab, 0x6e, 0x47, 0xd4, 0x2c, 0xec, 0x13, 0xbd,
        0xf5, 0x3a, 0x67, 0xb2, 0x12, 0x57, 0xbd, 0xdf
    };
    static const uint8_t ccm_out[8] = {
        0x71, 0x62, 0x01, 0x5b, 0x4d, 0xac, 0x25, 0x5d
    };
    uint8_t bytes[16], nonce[12], aad[8], text[16], full[16];
    tiku_crypto_key_t key = { bytes, sizeof bytes };
    tiku_crypto_msg_t m = { nonce, 12u, NULL, 0u, text, text, 16u };
    uint8_t i;

    memset(bytes, 0, sizeof bytes);
    memset(nonce, 0, sizeof nonce);
    memset(text, 0, sizeof text);
    if (aead_run(TIKU_CRYPTO_AES_GCM, 0, &key, &m, 16u, full) != 0 ||
        memcmp(text, gcm_out, 16u) != 0 ||
        memcmp(full, gcm_out + 16, 16u) != 0) {
        return 0;
    }
    for (i = 0u; i < 16u; i++) {
        bytes[i] = (uint8_t)(0x40u + i);
        text[i] = (uint8_t)(0x20u + i);
        nonce[i % 12u] = (uint8_t)(0x10u + i % 12u);
        aad[i % 8u] = (uint8_t)(i % 8u);
    }
    m.nonce_len = 7u;
    m.aad = aad;
    m.aad_len = sizeof aad;
    m.len = 4u;
    return aead_run(TIKU_CRYPTO_AES_CCM, 0, &key, &m, 4u, full) == 0 &&
           memcmp(text, ccm_out, 4u) == 0 &&
           memcmp(full, ccm_out + 4, 4u) == 0;
}

/** @brief 1 when the mode allows the engine and it passed its checks, which
 *         the first call runs. */
static int engine_usable(void)
{
    if (s_mode != TIKU_CRYPTO_MODE_AUTO) {
        return 0;
    }
    if (s_health == ENGINE_UNTRIED) {
        ENGINE_LOCK();
        if (s_health == ENGINE_UNTRIED) {
            (void)tiku_crypto_arch_hold();
            if (hash_check() && aead_check()) {
                s_health = ENGINE_GOOD;
            } else {
                s_health = ENGINE_BAD;
                count(&s_errors);
            }
            tiku_crypto_arch_release();
        }
        ENGINE_UNLOCK();
    }
    return s_health == ENGINE_GOOD;
}

/** @brief Count an operation the engine ran.  @return its result code */
static int engine_done(int rc)
{
    count(rc == 0 ? &s_engine_ops : &s_errors);
    return rc == 0 ? TIKU_CRYPTO_OK : TIKU_CRYPTO_ERR_ENGINE;
}

/** @brief Compress @p blocks blocks on the engine and count the call. */
static int engine_blocks(tiku_crypto_hash_alg_t alg, uint32_t state[8],
                         const void *data, size_t blocks)
{
    int rc;

    ENGINE_LOCK();
    rc = tiku_crypto_arch_hash_blocks(arch_hash(alg), state, data, blocks);
    ENGINE_UNLOCK();
    return engine_done(rc);
}

int tiku_crypto_hold(void)
{
    if (!engine_usable()) {
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    if (tiku_crypto_arch_hold() != 0) {
        tiku_crypto_arch_release();
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    return TIKU_CRYPTO_OK;
}

void tiku_crypto_release(void)
{
    tiku_crypto_arch_release();
}

int tiku_crypto_hash_pays(size_t bytes)
{
    return (tiku_crypto_arch_holders() != 0u ||
            bytes >= TIKU_CRYPTO_ARCH_HASH_MIN) && engine_usable();
}

int tiku_crypto_hash_blocks(tiku_crypto_hash_alg_t alg, uint32_t state[8],
                            const void *data, size_t blocks)
{
    if (!tiku_crypto_hash_pays(blocks * TIKU_CRYPTO_HASH_BLOCK)) {
        count(&s_software_ops);
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    return engine_blocks(alg, state, data, blocks);
}

/*---------------------------------------------------------------------------*/
/* HASH                                                                      */
/*---------------------------------------------------------------------------*/

size_t tiku_crypto_hash_size(tiku_crypto_hash_alg_t alg)
{
    switch (alg) {
    case TIKU_CRYPTO_SHA1:   return 20u;
    case TIKU_CRYPTO_SHA224: return 28u;
    case TIKU_CRYPTO_SHA256: return 32u;
    default:                 return 0u;
    }
}

int tiku_crypto_hash_init(tiku_crypto_hash_t *h, tiku_crypto_hash_alg_t alg)
{
    const uint32_t *iv;

    if (h == NULL || tiku_crypto_hash_size(alg) == 0u) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    iv = alg == TIKU_CRYPTO_SHA1 ? iv_sha1 :
         alg == TIKU_CRYPTO_SHA224 ? iv_sha224 : iv_sha256;
    memset(h, 0, sizeof *h);
    memcpy(h->state, iv, sizeof h->state);
    h->alg = (uint8_t)alg;
    h->rc = engine_usable() ? TIKU_CRYPTO_OK : TIKU_CRYPTO_ERR_UNSUPPORTED;
    return h->rc;
}

int tiku_crypto_hash_update(tiku_crypto_hash_t *h, const void *msg, size_t len)
{
    const uint8_t *p = msg;
    size_t have, n;

    if (h == NULL || (msg == NULL && len != 0u)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    if (h->rc != TIKU_CRYPTO_OK || len == 0u) {
        return h->rc;
    }
    have = (size_t)(h->total % TIKU_CRYPTO_HASH_BLOCK);
    h->total += len;
    if (have + len >= TIKU_CRYPTO_HASH_BLOCK) {
        (void)tiku_crypto_arch_hold();       /* one power-up for both runs */
        if (have != 0u) {
            n = TIKU_CRYPTO_HASH_BLOCK - have;
            memcpy(h->block + have, p, n);
            h->rc = (int8_t)engine_blocks((tiku_crypto_hash_alg_t)h->alg,
                                          h->state, h->block, 1u);
            p += n;
            len -= n;
            have = 0u;
        }
        n = len / TIKU_CRYPTO_HASH_BLOCK;
        if (n != 0u && h->rc == TIKU_CRYPTO_OK) {
            h->rc = (int8_t)engine_blocks((tiku_crypto_hash_alg_t)h->alg,
                                          h->state, p, n);
        }
        p += n * TIKU_CRYPTO_HASH_BLOCK;
        len -= n * TIKU_CRYPTO_HASH_BLOCK;
        tiku_crypto_arch_release();
    }
    memcpy(h->block + have, p, len);
    return h->rc;
}

int tiku_crypto_hash_final(tiku_crypto_hash_t *h, uint8_t *digest)
{
    uint8_t tail[2u * TIKU_CRYPTO_HASH_BLOCK];
    uint64_t bits;
    size_t have, end, i, size;
    int rc;

    if (h == NULL || digest == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    /* The tail: the bytes short of a block, 0x80, zeros, and the message
     * length in bits, big-endian, in the last eight bytes of a block. */
    have = (size_t)(h->total % TIKU_CRYPTO_HASH_BLOCK);
    end = have + 9u <= TIKU_CRYPTO_HASH_BLOCK ? TIKU_CRYPTO_HASH_BLOCK
                                              : 2u * TIKU_CRYPTO_HASH_BLOCK;
    memset(tail, 0, sizeof tail);
    memcpy(tail, h->block, have);
    tail[have] = 0x80u;
    bits = h->total * 8u;
    for (i = 1u; i <= 8u; i++, bits >>= 8) {
        tail[end - i] = (uint8_t)bits;
    }
    rc = h->rc;
    if (rc == TIKU_CRYPTO_OK) {
        rc = engine_blocks((tiku_crypto_hash_alg_t)h->alg, h->state, tail,
                           end / TIKU_CRYPTO_HASH_BLOCK);
    }
    if (rc == TIKU_CRYPTO_OK) {
        size = tiku_crypto_hash_size((tiku_crypto_hash_alg_t)h->alg);
        for (i = 0u; i < size; i++) {
            digest[i] = (uint8_t)(h->state[i / 4u] >> (24u - 8u * (i % 4u)));
        }
    }
    wipe(tail, sizeof tail);
    wipe(h, sizeof *h);
    h->rc = TIKU_CRYPTO_ERR_PARAM;          /* until the next init */
    return rc;
}

int tiku_crypto_hash(tiku_crypto_hash_alg_t alg, const void *msg, size_t len,
                     uint8_t *digest)
{
    tiku_crypto_hash_t h;
    int rc;

    if ((msg == NULL && len != 0u) || digest == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    rc = tiku_crypto_hash_init(&h, alg);
    if (rc != TIKU_CRYPTO_OK) {
        return rc;
    }
    (void)tiku_crypto_arch_hold();           /* one power-up for the message */
    (void)tiku_crypto_hash_update(&h, msg, len);
    rc = tiku_crypto_hash_final(&h, digest);
    tiku_crypto_arch_release();
    return rc;
}

/*---------------------------------------------------------------------------*/
/* CIPHERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief 1 for a key AES takes. */
static int aes_key_ok(const tiku_crypto_key_t *key)
{
    return key != NULL && key->bytes != NULL &&
           (key->len == 16u || key->len == 24u || key->len == 32u);
}

/** @brief 1 when @p len bytes can go from @p in to @p out: both given, and
 *         the same memory or none in common. */
static int buffers_ok(const void *in, const void *out, size_t len)
{
    uintptr_t a = (uintptr_t)in, b = (uintptr_t)out;

    return len == 0u ||
           (in != NULL && out != NULL &&
            (a == b || (a < b ? b - a : a - b) >= len));
}

int tiku_crypto_cipher(tiku_crypto_cipher_alg_t alg, int decrypt,
                       const tiku_crypto_key_t *key, uint8_t *iv,
                       const void *in, void *out, size_t len)
{
    static const uint8_t arch[] = {
        [TIKU_CRYPTO_AES_ECB] = TIKU_CRYPTO_ARCH_ECB,
        [TIKU_CRYPTO_AES_CBC] = TIKU_CRYPTO_ARCH_CBC,
        [TIKU_CRYPTO_AES_CTR] = TIKU_CRYPTO_ARCH_CTR
    };
    int rc;

    if ((unsigned)alg >= sizeof arch || !aes_key_ok(key) ||
        !buffers_ok(in, out, len) ||
        (iv == NULL && alg != TIKU_CRYPTO_AES_ECB) ||
        (alg != TIKU_CRYPTO_AES_CTR && len % TIKU_CRYPTO_AES_BLOCK != 0u)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    if (!engine_usable()) {
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    ENGINE_LOCK();
    rc = tiku_crypto_arch_cipher((tiku_crypto_arch_cipher_t)arch[alg], decrypt,
                                 key->bytes, key->len, iv, in, out, len);
    ENGINE_UNLOCK();
    if (rc != 0) {
        wipe(out, len);
    }
    return engine_done(rc);
}

/** @brief Store @p v big-endian in the @p n bytes at @p p. */
static void store_be(uint8_t *p, uint64_t v, size_t n)
{
    while (n-- != 0u) {
        p[n] = (uint8_t)v;
        v >>= 8;
    }
}

/**
 * @brief Run one message through the engine; @p full gets the tag it makes.
 *
 * GCM: J0 is the nonce and a 32-bit 1.  CCM: B0 is the flags, the nonce and
 * the length in the q bytes left; A0 is the flags of q alone, the nonce and
 * a zero counter; additional data starts with its encoded length.
 *
 * @return 0, or -1 on an engine error
 */
static int aead_run(tiku_crypto_aead_alg_t alg, int decrypt,
                    const tiku_crypto_key_t *key, const tiku_crypto_msg_t *m,
                    size_t tag_len, uint8_t full[16])
{
    uint8_t first[16], ctr[16], enc[6];
    size_t q, enc_len;
    int rc;

    memset(first, 0, sizeof first);
    memset(ctr, 0, sizeof ctr);
    if (alg == TIKU_CRYPTO_AES_GCM) {
        memcpy(ctr, m->nonce, m->nonce_len);
        ctr[15] = 1u;
        store_be(first, (uint64_t)m->aad_len * 8u, 8u);
        store_be(first + 8, (uint64_t)m->len * 8u, 8u);
        ENGINE_LOCK();
        rc = tiku_crypto_arch_gcm(decrypt, key->bytes, key->len, ctr, first,
                                  m->aad, m->aad_len, m->in, m->out, m->len,
                                  full);
        ENGINE_UNLOCK();
        return rc;
    }
    q = 15u - m->nonce_len;
    ctr[0] = (uint8_t)(q - 1u);
    memcpy(ctr + 1, m->nonce, m->nonce_len);
    memcpy(first, ctr, sizeof first);
    first[0] |= (uint8_t)(((tag_len - 2u) / 2u) << 3 |
                          (m->aad_len != 0u ? 0x40u : 0u));
    store_be(first + 16u - q, m->len, q);
    if (m->aad_len < 0xFF00u) {
        store_be(enc, m->aad_len, 2u);
        enc_len = 2u;
    } else {
        enc[0] = 0xFFu;
        enc[1] = 0xFEu;
        store_be(enc + 2, m->aad_len, 4u);
        enc_len = 6u;
    }
    ENGINE_LOCK();
    rc = tiku_crypto_arch_ccm(decrypt, key->bytes, key->len, first, ctr, enc,
                              enc_len, m->aad, m->aad_len, m->in, m->out,
                              m->len, full);
    ENGINE_UNLOCK();
    return rc;
}

/** @brief 1 when @p alg takes the lengths of @p m and of its tag. */
static int aead_ok(tiku_crypto_aead_alg_t alg, const tiku_crypto_key_t *key,
                   const tiku_crypto_msg_t *m, const uint8_t *tag,
                   size_t tag_len)
{
    if (!aes_key_ok(key) || m == NULL || m->nonce == NULL || tag == NULL ||
        (m->aad == NULL && m->aad_len != 0u) ||
        !buffers_ok(m->in, m->out, m->len)) {
        return 0;
    }
    if (alg == TIKU_CRYPTO_AES_GCM) {
        return m->nonce_len == 12u && tag_len >= 12u && tag_len <= 16u;
    }
    return alg == TIKU_CRYPTO_AES_CCM && m->nonce_len >= 7u &&
           m->nonce_len <= 13u && tag_len >= 4u && tag_len <= 16u &&
           tag_len % 2u == 0u &&
           /* The length must fit the q bytes B0 has for it. */
           (15u - m->nonce_len >= sizeof(size_t) ||
            m->len >> (8u * (15u - m->nonce_len)) == 0u);
}

int tiku_crypto_aead_seal(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, uint8_t *tag,
                          size_t tag_len)
{
    uint8_t full[16];
    int rc;

    if (!aead_ok(alg, key, m, tag, tag_len)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    if (!engine_usable()) {
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    rc = engine_done(aead_run(alg, 0, key, m, tag_len, full));
    if (rc == TIKU_CRYPTO_OK) {
        memcpy(tag, full, tag_len);
    } else {
        wipe(m->out, m->len);
        wipe(tag, tag_len);
    }
    return rc;
}

int tiku_crypto_aead_open(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, const uint8_t *tag,
                          size_t tag_len)
{
    uint8_t full[16], differ = 0u;
    size_t i;
    int rc;

    if (!aead_ok(alg, key, m, tag, tag_len)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    if (!engine_usable()) {
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    rc = engine_done(aead_run(alg, 1, key, m, tag_len, full));
    if (rc == TIKU_CRYPTO_OK) {
        /* Every byte is compared, so the time says nothing of the tag. */
        for (i = 0u; i < tag_len; i++) {
            differ |= (uint8_t)(full[i] ^ tag[i]);
        }
        rc = differ == 0u ? TIKU_CRYPTO_OK : TIKU_CRYPTO_ERR_AUTH;
    }
    if (rc != TIKU_CRYPTO_OK) {
        wipe(m->out, m->len);
    }
    wipe(full, sizeof full);
    return rc;
}
