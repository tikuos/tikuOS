/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_internal.h - what the files of kernel/crypto share.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRYPTO_INTERNAL_H_
#define TIKU_CRYPTO_INTERNAL_H_

#include "tiku_crypto.h"
#include <hal/tiku_crypto_engine.h>

/**
 * @brief Keep the engine on for @p len bytes of hashing with @p alg, when
 *        they cost less there than in software.
 * @return 1 for a hold that tiku_crypto_release() ends, or 0
 */
int tiku_crypto_hash_hold(tiku_crypto_hash_alg_t alg, size_t len);

/*---------------------------------------------------------------------------*/
/* PUBLIC KEY                                                                */
/*---------------------------------------------------------------------------*/

/**
 * @brief Run @p job with the engine's arithmetic, and in software when there
 *        is no engine or it failed.
 *
 * One job runs at a time.  @p job may run twice with the same @p arg, and
 * returns TIKU_CRYPTO_ERR_ENGINE for a result it cannot use.
 *
 * @return what @p job returned last
 */
int tiku_crypto_pk_do(int (*job)(const tiku_crypto_pk_t *m, void *arg),
                      void *arg);

/** @brief A random number from 1 to @p n - 1 to hide a secret's points; 1 in
 *         a build without tiku_crypto_random(). */
void tiku_crypto_pk_blind(uint32_t *by, const uint32_t *n, size_t words);

/** @brief The big-endian number of @p len bytes in @p words words. */
void tiku_crypto_pk_words(uint32_t *w, size_t words, const uint8_t *be,
                          size_t len);

/** @brief The reverse: the low @p len bytes of @p w, big-endian. */
void tiku_crypto_pk_bytes(uint8_t *be, size_t len, const uint32_t *w);

/** @brief @p d = @p a - @p b, but for the bits @p keep has, which stay.  The
 *         three may be one.  @return 1 when @p a is below @p b */
uint32_t tiku_crypto_pk_minus(uint32_t *d, const uint32_t *a,
                              const uint32_t *b, size_t words, uint32_t keep);

/** @brief @p priv = @p seed, less the order of @p c when that is not
 *         negative. */
void tiku_crypto_ec_reduce(const tiku_crypto_curve_t *c, const uint8_t *seed,
                           uint8_t *priv);

/** @brief Work to do 64 times in a multiplication on P-256, and 96 times on
 *         P-384; it must not use the crypto service. */
typedef struct {
    void (*call)(void *context);
    void *context;
} tiku_crypto_progress_t;

/** @brief tiku_crypto_ec_public() with @p progress, which may be NULL. */
int tiku_crypto_ec_public_progress(const tiku_crypto_curve_t *c,
                                   const uint8_t *priv, uint8_t *pub,
                                   const tiku_crypto_progress_t *progress);

/** @brief tiku_crypto_ecdh() with @p progress, which may be NULL. */
int tiku_crypto_ecdh_progress(const tiku_crypto_curve_t *c,
                              const uint8_t *priv, const uint8_t *peer,
                              uint8_t *secret,
                              const tiku_crypto_progress_t *progress);

/** @brief A nonce source: a candidate for the reduced hash @p h1, as many
 *         bytes as the order; @p again is 1 after one that was refused. */
typedef void (*tiku_crypto_nonce_fn)(void *ctx, const uint8_t *h1, int again,
                                     uint8_t *k);

/** @brief Sign with nonces from @p nonce, each secret and used once. */
int tiku_crypto_ecdsa_sign_nonce(const tiku_crypto_curve_t *c,
                                 const uint8_t *priv, const uint8_t *hash,
                                 size_t hash_len, tiku_crypto_nonce_fn nonce,
                                 void *ctx, uint8_t *sig);

/** @brief Sign as RFC 6979 does, @p extra being its additional data. */
int tiku_crypto_ecdsa_sign_extra(const tiku_crypto_curve_t *c,
                                 const uint8_t *priv, const uint8_t *hash,
                                 size_t hash_len, const uint8_t *extra,
                                 size_t extra_len, uint8_t *sig);

#endif /* TIKU_CRYPTO_INTERNAL_H_ */
