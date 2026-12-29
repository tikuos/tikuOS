/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_rsa.c - checking RSA signatures (RFC 8017).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku_crypto_internal.h"
#include <string.h>

#define WORDS_MAX  (TIKU_CRYPTO_RSA_MAX / 4u)

/* Registers. */
enum { POWER = 0, BASE, REGS };

/* What a check works on; one at a time, under the lock below. */
static uint32_t work[TIKU_CRYPTO_PK_WORK(REGS, WORDS_MAX)];
static uint32_t number[WORDS_MAX], modulus[WORDS_MAX];
static uint8_t  em[TIKU_CRYPTO_RSA_MAX];

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/threads/tiku_thread.h>
static tiku_thread_lock_t rsa_lock;
#define RSA_LOCK()    tiku_thread_lock(&rsa_lock)
#define RSA_UNLOCK()  ((void)tiku_thread_unlock(&rsa_lock))
#else
#define RSA_LOCK()    ((void)0)
#define RSA_UNLOCK()  ((void)0)
#endif

/** @brief number = number ^ exponent modulo the modulus. */
typedef struct {
    const uint8_t *e;                    /* its first byte is not 0         */
    size_t e_len, words;
} power_t;

static int power_job(const tiku_crypto_pk_t *m, void *arg)
{
    static const tiku_crypto_pk_step_t start[] = {
        { TIKU_CRYPTO_PK_COPY, BASE, POWER, 0u }
    };
    static const tiku_crypto_pk_step_t square[] = {
        { TIKU_CRYPTO_PK_SQR, POWER, POWER, 1u }
    };
    static const tiku_crypto_pk_step_t times[] = {
        { TIKU_CRYPTO_PK_MUL, POWER, POWER, BASE }
    };
    const power_t *p = arg;
    size_t i;
    int bit, top = 7;

    m->open(modulus, p->words, REGS, work);
    m->load(POWER, number);
    m->run(start, 1u);
    while ((p->e[0] >> top & 1u) == 0u) {
        top--;
    }
    for (i = 0u; i < p->e_len; i++) {
        for (bit = i == 0u ? top - 1 : 7; bit >= 0; bit--) {
            m->run(square, 1u);
            if ((p->e[i] >> bit & 1u) != 0u) {
                m->run(times, 1u);
            }
        }
    }
    m->store(number, POWER);
    return m->close() != 0 ? TIKU_CRYPTO_ERR_ENGINE : TIKU_CRYPTO_OK;
}

/** @brief The hash's DigestInfo, up to the digest.  @return its length, 0
 *         for a hash there is none for here */
static size_t digest_info(tiku_crypto_hash_alg_t alg, uint8_t info[19])
{
    /* SEQUENCE { SEQUENCE { OID 2.16.840.1.101.3.4.2.x, NULL }, OCTET
     * STRING }: three bytes depend on the hash. */
    static const uint8_t sha2[19] = {
        0x30, 0x00, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
        0x65, 0x03, 0x04, 0x02, 0x00, 0x05, 0x00, 0x04, 0x00
    };
    size_t size = tiku_crypto_hash_size(alg);

    if (alg < TIKU_CRYPTO_SHA256 || size == 0u) {
        return 0u;
    }
    memcpy(info, sha2, sizeof sha2);
    info[1] = (uint8_t)(size + 17u);
    info[14] = (uint8_t)(alg - TIKU_CRYPTO_SHA256 + 1u);
    info[18] = (uint8_t)size;
    return sizeof sha2;
}

/** @brief 1 when em is 00 01 FF .. FF 00, the DigestInfo and @p hash. */
static int pkcs1_ok(tiku_crypto_hash_alg_t alg, const uint8_t *hash,
                    size_t len)
{
    uint8_t info[19], differ;
    size_t n = digest_info(alg, info), size = tiku_crypto_hash_size(alg), i;

    if (n == 0u || len < n + size + 11u) {
        return 0;
    }
    differ = em[0] | (em[1] ^ 1u) | em[len - size - n - 1u];
    for (i = 2u; i < len - size - n - 1u; i++) {
        differ |= em[i] ^ 0xffu;
    }
    return differ == 0u && memcmp(em + len - size - n, info, n) == 0 &&
           memcmp(em + len - size, hash, size) == 0;
}

/** @brief 1 when em is the PSS encoding (section 9.1.2) of @p hash, with a
 *         salt as long as the digest and MGF1 over the same hash. */
static int pss_ok(tiku_crypto_hash_alg_t alg, const uint8_t *hash, size_t len,
                  unsigned bits)
{
    static const uint8_t zeros[8];
    uint8_t d[TIKU_CRYPTO_HASH_MAX], count[4] = { 0u };
    uint8_t *db = em, *h;
    size_t size = tiku_crypto_hash_size(alg), n, i, at;
    tiku_crypto_hash_t c;

    /* The encoding is a bit shorter than the modulus. */
    if (bits % 8u == 1u) {
        if (db[0] != 0u) {
            return 0;
        }
        db++;
        len--;
    }
    if (size == 0u || len < 2u * size + 2u || db[len - 1u] != 0xbcu ||
        (bits % 8u != 1u && db[0] >> ((bits + 7u) % 8u) != 0u)) {
        return 0;
    }
    n = len - size - 1u;
    h = db + n;
    for (at = 0u; at < n; at += size) {
        (void)tiku_crypto_hash_init(&c, alg);
        (void)tiku_crypto_hash_update(&c, h, size);
        (void)tiku_crypto_hash_update(&c, count, sizeof count);
        (void)tiku_crypto_hash_final(&c, d);
        for (i = 0u; i < size && at + i < n; i++) {
            db[at + i] ^= d[i];
        }
        count[3]++;                      /* 512 bytes take 26 at the most */
    }
    if (bits % 8u != 1u) {
        db[0] &= (uint8_t)(0xffu >> (8u - (bits + 7u) % 8u));
    }
    for (i = 0u; i < n - size - 1u && db[i] == 0u; i++) {
    }
    if (i != n - size - 1u || db[i] != 1u) {
        return 0;
    }
    i++;                                 /* the salt is the rest */
    (void)tiku_crypto_hash_init(&c, alg);
    (void)tiku_crypto_hash_update(&c, zeros, sizeof zeros);
    (void)tiku_crypto_hash_update(&c, hash, size);
    (void)tiku_crypto_hash_update(&c, db + i, n - i);
    (void)tiku_crypto_hash_final(&c, d);
    return memcmp(d, h, size) == 0;
}

int tiku_crypto_rsa_verify(tiku_crypto_rsa_pad_t pad,
                           tiku_crypto_hash_alg_t alg,
                           const tiku_crypto_rsa_key_t *key,
                           const uint8_t *hash, const uint8_t *sig,
                           size_t sig_len)
{
    const uint8_t *n;
    size_t len;
    power_t p;
    unsigned bits;
    int rc = TIKU_CRYPTO_ERR_AUTH;

    if (key == NULL || key->n == NULL || key->e == NULL || hash == NULL ||
        sig == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    for (n = key->n, len = key->n_len; len != 0u && n[0] == 0u; n++, len--) {
    }
    p.e = key->e;
    for (p.e_len = key->e_len; p.e_len != 0u && p.e[0] == 0u; p.e_len--) {
        p.e++;
    }
    /* The modulus is odd; so is an exponent, and 1 would let any encoding
     * through. */
    if (len < 128u || len > TIKU_CRYPTO_RSA_MAX || (n[len - 1u] & 1u) == 0u ||
        p.e_len == 0u || p.e_len > len || (p.e[p.e_len - 1u] & 1u) == 0u ||
        (p.e_len == 1u && p.e[0] == 1u)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    if (sig_len != len) {
        return TIKU_CRYPTO_ERR_AUTH;
    }
    for (bits = 8u * (unsigned)len; (n[0] >> ((bits - 1u) % 8u) & 1u) == 0u;
         bits--) {
    }
    p.words = (len + 3u) / 4u;
    RSA_LOCK();
    tiku_crypto_pk_words(modulus, p.words, n, len);
    tiku_crypto_pk_words(number, p.words, sig, sig_len);
    if (tiku_crypto_pk_minus(work, number, modulus, p.words, 0u) != 0u) {
        rc = tiku_crypto_pk_do(power_job, &p);
        if (rc == TIKU_CRYPTO_OK) {
            tiku_crypto_pk_bytes(em, len, number);
            if (pad == TIKU_CRYPTO_RSA_PKCS1 ? !pkcs1_ok(alg, hash, len)
                                             : pad != TIKU_CRYPTO_RSA_PSS ||
                                               !pss_ok(alg, hash, len, bits)) {
                rc = TIKU_CRYPTO_ERR_AUTH;
            }
        }
    }
    RSA_UNLOCK();
    return rc;
}
