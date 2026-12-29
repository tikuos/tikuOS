/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto.c - hashes on the chip's engine, provider choice and counts.
 *
 * The engine compresses whole blocks (hal/tiku_crypto_engine.h); buffering,
 * padding and byte order are here.  A known answer is checked before the
 * engine's first use, and an engine that fails it stays unused.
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
static int engine_check(void)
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

/** @brief 1 when the mode allows the engine and it passed its check, which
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
            if (engine_check()) {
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

/** @brief Compress @p blocks blocks on the engine and count the call. */
static int engine_blocks(tiku_crypto_hash_alg_t alg, uint32_t state[8],
                         const void *data, size_t blocks)
{
    int rc;

    ENGINE_LOCK();
    rc = tiku_crypto_arch_hash_blocks(arch_hash(alg), state, data, blocks);
    ENGINE_UNLOCK();
    count(rc == 0 ? &s_engine_ops : &s_errors);
    return rc == 0 ? TIKU_CRYPTO_OK : TIKU_CRYPTO_ERR_ENGINE;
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
