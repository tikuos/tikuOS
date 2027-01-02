/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_mac.c - HMAC (FIPS 198-1) and HKDF (RFC 5869).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku_crypto_internal.h"
#include "sw/tiku_crypto_sw.h"          /* tiku_crypto_sw_wipe() */
#include <string.h>

/*---------------------------------------------------------------------------*/
/* HMAC                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Start the hash of @p h with a block of @p pad, each byte of it
 *         changed by @p with. */
static void start(tiku_crypto_hmac_t *h, tiku_crypto_hash_alg_t alg,
                  uint8_t *pad, size_t block, uint8_t with)
{
    size_t i;

    for (i = 0u; i < block; i++) {
        pad[i] ^= with;
    }
    (void)tiku_crypto_hash_init(&h->hash, alg);
    (void)tiku_crypto_hash_update(&h->hash, pad, block);
}

int tiku_crypto_hmac_init(tiku_crypto_hmac_t *h, tiku_crypto_hash_alg_t alg,
                          const void *key, size_t key_len)
{
    uint8_t pad[TIKU_CRYPTO_HASH_BLOCK_MAX];
    size_t block = tiku_crypto_hash_block(alg);

    if (h == NULL || (key == NULL && key_len != 0u) ||
        tiku_crypto_hash_size(alg) == 0u) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    memset(pad, 0, sizeof pad);
    if (key_len > block) {
        (void)tiku_crypto_hash(alg, key, key_len, pad);
    } else if (key_len != 0u) {
        memcpy(pad, key, key_len);
    }
    /* Both hashes start with a block of key: the outer one is kept as the
     * chaining value past it. */
    start(h, alg, pad, block, 0x5cu);
    h->outer = h->hash.state;
    start(h, alg, pad, block, 0x5cu ^ 0x36u);
    tiku_crypto_sw_wipe(pad, sizeof pad);
    return TIKU_CRYPTO_OK;
}

int tiku_crypto_hmac_update(tiku_crypto_hmac_t *h, const void *msg,
                            size_t len)
{
    return h == NULL ? TIKU_CRYPTO_ERR_PARAM
                     : tiku_crypto_hash_update(&h->hash, msg, len);
}

int tiku_crypto_hmac_final(tiku_crypto_hmac_t *h, uint8_t *mac)
{
    uint8_t inner[TIKU_CRYPTO_HASH_MAX];
    tiku_crypto_hash_alg_t alg;
    int rc;

    if (h == NULL || mac == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    alg = (tiku_crypto_hash_alg_t)h->hash.alg;
    rc = tiku_crypto_hash_final(&h->hash, inner);
    if (rc == TIKU_CRYPTO_OK) {
        (void)tiku_crypto_hash_init(&h->hash, alg);
        h->hash.state = h->outer;
        h->hash.total = tiku_crypto_hash_block(alg);
        (void)tiku_crypto_hash_update(&h->hash, inner,
                                      tiku_crypto_hash_size(alg));
        (void)tiku_crypto_hash_final(&h->hash, mac);
        tiku_crypto_sw_wipe(&h->outer, sizeof h->outer);
        tiku_crypto_sw_wipe(inner, sizeof inner);
    }
    return rc;
}

int tiku_crypto_hmac(tiku_crypto_hash_alg_t alg, const void *key,
                     size_t key_len, const void *msg, size_t len,
                     uint8_t *mac)
{
    tiku_crypto_hmac_t h;
    int rc, held;

    if ((msg == NULL && len != 0u) || mac == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    held = tiku_crypto_hash_hold(alg, len);
    rc = tiku_crypto_hmac_init(&h, alg, key, key_len);
    if (rc == TIKU_CRYPTO_OK) {
        (void)tiku_crypto_hmac_update(&h, msg, len);
        rc = tiku_crypto_hmac_final(&h, mac);
    }
    if (held) {
        tiku_crypto_release();
    }
    return rc;
}

/*---------------------------------------------------------------------------*/
/* HKDF                                                                      */
/*---------------------------------------------------------------------------*/

int tiku_crypto_hkdf_extract(tiku_crypto_hash_alg_t alg, const void *salt,
                             size_t salt_len, const void *ikm, size_t ikm_len,
                             uint8_t *prk)
{
    /* No salt is a digest's length of zeros, which HMAC pads to the same
     * block as an empty key. */
    return tiku_crypto_hmac(alg, salt, salt_len, ikm, ikm_len, prk);
}

int tiku_crypto_hkdf_expand(tiku_crypto_hash_alg_t alg, const void *prk,
                            size_t prk_len, const void *info, size_t info_len,
                            void *out, size_t len)
{
    tiku_crypto_hmac_t h;
    uint8_t t[TIKU_CRYPTO_HASH_MAX], count = 1u, *p = out;
    size_t size = tiku_crypto_hash_size(alg), n;
    int held;

    if (size == 0u || prk == NULL || prk_len < size ||
        (info == NULL && info_len != 0u) || out == NULL || len == 0u ||
        len > 255u * size) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    held = tiku_crypto_hash_hold(alg, info_len);
    /* T(n) is the MAC of T(n-1), the info and n; T(0) is empty. */
    for (; len != 0u; len -= n, p += n, count++) {
        (void)tiku_crypto_hmac_init(&h, alg, prk, prk_len);
        (void)tiku_crypto_hmac_update(&h, t, count == 1u ? 0u : size);
        (void)tiku_crypto_hmac_update(&h, info, info_len);
        (void)tiku_crypto_hmac_update(&h, &count, 1u);
        (void)tiku_crypto_hmac_final(&h, t);
        n = len < size ? len : size;
        memcpy(p, t, n);
    }
    if (held) {
        tiku_crypto_release();
    }
    tiku_crypto_sw_wipe(t, sizeof t);
    return TIKU_CRYPTO_OK;
}
