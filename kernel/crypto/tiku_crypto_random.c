/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_random.c - random bytes: CTR_DRBG over the entropy source.
 *
 * NIST SP 800-90A CTR_DRBG with AES-256 and the derivation function, seeded
 * from the port's entropy source, over the crypto service's AES.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku.h"
#include "sw/tiku_crypto_sw.h"          /* tiku_crypto_sw_wipe() */
#include <hal/tiku_trng_hal.h>
#include <kernel/timers/tiku_clock.h>
#include <string.h>

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/threads/tiku_thread.h>
static tiku_thread_lock_t r_lock;
#define RANDOM_LOCK()    tiku_thread_lock(&r_lock)
#define RANDOM_UNLOCK()  ((void)tiku_thread_unlock(&r_lock))
#else
#define RANDOM_LOCK()    ((void)0)
#define RANDOM_UNLOCK()  ((void)0)
#endif

/* Entropy taken for a seed: twice the 384 bits an instantiation at 256-bit
 * strength needs with its nonce, for a source that gives half a bit a bit. */
#define SEED_ENTROPY     96u
#define SEED_LEN         48u        /* key and counter block                */
#define KEY_LEN          32u
#define BLOCK            TIKU_CRYPTO_AES_BLOCK

/* A new seed after this many generations or this long, whichever is first. */
#define RESEED_CALLS     4096u
#define RESEED_SECONDS   3600u

/* Bytes generated ahead, so a run of short reads powers the engine once. */
#define POOL_LEN         128u

static uint8_t  r_key[KEY_LEN];
static uint8_t  r_next[BLOCK];      /* the counter block V, plus one        */
static uint8_t  r_pool[POOL_LEN];
static uint8_t  r_left;             /* unread bytes at the pool's end       */
static uint8_t  r_seeded;
static uint32_t r_calls;            /* generations since the seed           */
static tiku_clock_time_t r_seeded_at;

#define wipe(p, len)  tiku_crypto_sw_wipe((p), (len))

/** @brief XOR the generator's next @p len bytes into @p out. */
static int stream(void *out, size_t len)
{
    tiku_crypto_key_t key = { r_key, sizeof r_key };

    return tiku_crypto_cipher(TIKU_CRYPTO_AES_CTR, 0, &key, r_next, out, out,
                              len);
}

/** @brief CTR_DRBG_Update: a new key and counter from the generator's next
 *         48 bytes and @p seed, which is overwritten. */
static int update(uint8_t seed[SEED_LEN])
{
    int rc = stream(seed, SEED_LEN);
    uint8_t i;

    if (rc == TIKU_CRYPTO_OK) {
        memcpy(r_key, seed, KEY_LEN);
        memcpy(r_next, seed + KEY_LEN, BLOCK);
        for (i = BLOCK; i-- != 0u && ++r_next[i] == 0u; ) {
        }
    }
    wipe(seed, SEED_LEN);
    return rc;
}

/**
 * @brief Block_Cipher_df: condense @p entropy into the 48 bytes of @p seed.
 *
 * Three CBC-MACs over the lengths and the entropy, told apart by their first
 * block, give a key and a block whose encryptions are the seed.
 */
static int derive(const uint8_t entropy[SEED_ENTROPY], uint8_t seed[SEED_LEN])
{
    /* The first block, two lengths, the entropy, 0x80, and zeros. */
    uint8_t s[2u * BLOCK + SEED_ENTROPY], out[sizeof s], fixed[KEY_LEN];
    uint8_t mac[BLOCK];
    tiku_crypto_key_t key = { fixed, sizeof fixed };
    int rc = TIKU_CRYPTO_OK;
    uint8_t i;

    for (i = 0u; i < KEY_LEN; i++) {
        fixed[i] = i;
    }
    memset(s, 0, sizeof s);
    s[BLOCK + 3u] = SEED_ENTROPY;
    s[BLOCK + 7u] = SEED_LEN;
    memcpy(s + BLOCK + 8u, entropy, SEED_ENTROPY);
    s[BLOCK + 8u + SEED_ENTROPY] = 0x80u;
    for (i = 0u; i < 3u && rc == TIKU_CRYPTO_OK; i++) {
        s[3] = i;
        memset(mac, 0, sizeof mac);
        rc = tiku_crypto_cipher(TIKU_CRYPTO_AES_CBC, 0, &key, mac, s, out,
                                sizeof s);
        memcpy(seed + i * BLOCK, mac, BLOCK);
    }
    memcpy(fixed, seed, KEY_LEN);
    memcpy(mac, seed + KEY_LEN, BLOCK);
    for (i = 0u; i < 3u && rc == TIKU_CRYPTO_OK; i++) {
        rc = tiku_crypto_cipher(TIKU_CRYPTO_AES_ECB, 0, &key, NULL, mac, mac,
                                BLOCK);
        memcpy(seed + i * BLOCK, mac, BLOCK);
    }
    wipe(s, sizeof s);
    wipe(out, sizeof out);
    wipe(fixed, sizeof fixed);
    wipe(mac, sizeof mac);
    return rc;
}

/** @brief Seed the generator, or mix a new seed into it. */
static int reseed(void)
{
    uint8_t entropy[SEED_ENTROPY], seed[SEED_LEN];
    int rc = TIKU_CRYPTO_ERR_ENGINE;

    if (!r_seeded) {
        memset(r_key, 0, sizeof r_key);
        memset(r_next, 0, sizeof r_next);
        r_next[BLOCK - 1u] = 1u;
    }
    if (tiku_trng_arch_read_bytes(entropy, sizeof entropy) == TIKU_TRNG_OK) {
        rc = derive(entropy, seed);
        if (rc == TIKU_CRYPTO_OK) {
            rc = update(seed);
        }
    }
    wipe(entropy, sizeof entropy);
    if (rc == TIKU_CRYPTO_OK) {
        r_seeded = 1u;
        r_calls = 0u;
        r_seeded_at = tiku_clock_time();
    }
    return rc;
}

/**
 * @brief Fill @p out from the generator, which then forgets how: the key
 *        changes after each generation.
 *
 * A generator with one good seed goes on when a later seed fails, and asks
 * for it again at the next generation.
 */
static int generate_once(uint8_t *out, size_t len)
{
    uint8_t none[SEED_LEN];
    int rc = TIKU_CRYPTO_OK;

    if (!r_seeded || r_calls >= RESEED_CALLS ||
        (tiku_clock_time_t)(tiku_clock_time() - r_seeded_at) >=
            (tiku_clock_time_t)(RESEED_SECONDS * TIKU_CLOCK_SECOND)) {
        rc = reseed();
        if (r_seeded) {
            rc = TIKU_CRYPTO_OK;
        }
    }
    if (rc == TIKU_CRYPTO_OK) {
        memset(out, 0, len);
        rc = stream(out, len);
    }
    if (rc == TIKU_CRYPTO_OK) {
        memset(none, 0, sizeof none);
        rc = update(none);
        r_calls++;
    }
    return rc;
}

/** @brief generate_once(), again after an error: an engine that lost the
 *         bytes has a check to pass before it gets the second try. */
static int generate(uint8_t *out, size_t len)
{
    int rc = generate_once(out, len);

    return rc == TIKU_CRYPTO_OK ? rc : generate_once(out, len);
}

int tiku_crypto_random(void *out, size_t len)
{
    uint8_t *p = out;
    size_t n;
    int rc = TIKU_CRYPTO_OK, held;

    if (out == NULL && len != 0u) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    if (len == 0u) {
        return TIKU_CRYPTO_OK;
    }
    RANDOM_LOCK();
    /* Unread bytes first; each is erased as it is handed out. */
    n = len < r_left ? len : r_left;
    memcpy(p, r_pool + POOL_LEN - r_left, n);
    wipe(r_pool + POOL_LEN - r_left, n);
    r_left -= (uint8_t)n;
    p += n;
    len -= n;
    if (len != 0u) {
        held = tiku_crypto_hold() == TIKU_CRYPTO_OK;
        /* One generation gives at most 64 KB. */
        for (; len >= POOL_LEN && rc == TIKU_CRYPTO_OK; len -= n, p += n) {
            n = len < 0x10000u ? len : 0x10000u;
            rc = generate(p, n);
        }
        if (len != 0u && rc == TIKU_CRYPTO_OK) {
            rc = generate(r_pool, POOL_LEN);
            if (rc == TIKU_CRYPTO_OK) {
                memcpy(p, r_pool, len);
                wipe(r_pool, len);
                r_left = (uint8_t)(POOL_LEN - len);
            }
        }
        if (held) {
            tiku_crypto_release();
        }
        if (rc != TIKU_CRYPTO_OK) {
            r_seeded = 0u;               /* a step cut short: start over */
        }
    }
    RANDOM_UNLOCK();
    if (rc != TIKU_CRYPTO_OK) {
        wipe(out, (size_t)(p - (uint8_t *)out) + len);
    }
    return rc;
}
