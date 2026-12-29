/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_keys.c - keys and signatures that take random numbers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku_crypto_internal.h"
#include "sw/tiku_crypto_sw.h"          /* tiku_crypto_sw_wipe() */

int tiku_crypto_ec_keypair(const tiku_crypto_curve_t *c, uint8_t *priv,
                           uint8_t *pub)
{
    int rc, tries;

    if (c == NULL || priv == NULL || pub == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    /* One number in 2^32 is not below P-256's order; P-384's, fewer. */
    for (rc = TIKU_CRYPTO_ERR_PARAM, tries = 0;
         rc == TIKU_CRYPTO_ERR_PARAM && tries < 8; tries++) {
        rc = tiku_crypto_random(priv, tiku_crypto_curve_size(c));
        if (rc == TIKU_CRYPTO_OK) {
            rc = tiku_crypto_ec_public(c, priv, pub);
        }
    }
    if (rc != TIKU_CRYPTO_OK) {
        tiku_crypto_sw_wipe(priv, tiku_crypto_curve_size(c));
    }
    return rc;
}

int tiku_crypto_ecdsa_sign(const tiku_crypto_curve_t *c, const uint8_t *priv,
                           const uint8_t *hash, size_t hash_len, uint8_t *sig)
{
    uint8_t extra[32];
    int rc;

    /* The nonce comes from the key and the hash, so a source that fails
     * makes no weak one: the random bytes hide the key from an observer of
     * equal signatures. */
    size_t n = tiku_crypto_random(extra, sizeof extra) == TIKU_CRYPTO_OK
                   ? sizeof extra : 0u;

    rc = tiku_crypto_ecdsa_sign_extra(c, priv, hash, hash_len, extra, n, sig);
    tiku_crypto_sw_wipe(extra, sizeof extra);
    return rc;
}
