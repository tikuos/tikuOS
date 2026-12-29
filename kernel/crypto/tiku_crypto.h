/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto.h - cryptography on the chip's own engine.
 *
 * Calls are synchronous and run from a process or a worker, never from an
 * ISR.  The caller owns every buffer and context.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRYPTO_H_
#define TIKU_CRYPTO_H_

#include <stddef.h>
#include <stdint.h>

/*---------------------------------------------------------------------------*/
/* RESULTS                                                                   */
/*---------------------------------------------------------------------------*/

#define TIKU_CRYPTO_OK               0
#define TIKU_CRYPTO_ERR_PARAM       -1  /**< bad argument                    */
#define TIKU_CRYPTO_ERR_UNSUPPORTED -2  /**< no engine runs this operation   */
#define TIKU_CRYPTO_ERR_ENGINE      -3  /**< the engine failed; no result    */
#define TIKU_CRYPTO_ERR_AUTH        -4  /**< the tag does not match          */

/*---------------------------------------------------------------------------*/
/* HASH                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Hash algorithms. */
typedef enum {
    TIKU_CRYPTO_SHA1 = 0,            /**< 20-byte digest                    */
    TIKU_CRYPTO_SHA224,              /**< 28-byte digest                    */
    TIKU_CRYPTO_SHA256               /**< 32-byte digest                    */
} tiku_crypto_hash_alg_t;

/** @brief Longest digest, in bytes. */
#define TIKU_CRYPTO_HASH_MAX    32u

/** @brief Block length of every hash above, in bytes. */
#define TIKU_CRYPTO_HASH_BLOCK  64u

/**
 * @brief A hash in progress.  Assigning it copies the hash, so one prefix
 *        can end in several digests.
 */
typedef struct {
    uint64_t total;                  /**< message bytes so far              */
    uint32_t state[8];               /**< chaining value                    */
    uint8_t  block[TIKU_CRYPTO_HASH_BLOCK]; /**< bytes short of a block     */
    uint8_t  alg;                    /**< tiku_crypto_hash_alg_t            */
    int8_t   rc;                     /**< first error, returned by final    */
} tiku_crypto_hash_t;

/** @brief Digest length of @p alg in bytes; 0 for an unknown algorithm. */
size_t tiku_crypto_hash_size(tiku_crypto_hash_alg_t alg);

/**
 * @brief Hash one message.
 *
 * @param digest  tiku_crypto_hash_size(@p alg) bytes
 * @return TIKU_CRYPTO_OK or an error, with @p digest unchanged
 */
int tiku_crypto_hash(tiku_crypto_hash_alg_t alg, const void *msg, size_t len,
                     uint8_t *digest);

/** @brief Start a hash.  @return TIKU_CRYPTO_OK or an error */
int tiku_crypto_hash_init(tiku_crypto_hash_t *h, tiku_crypto_hash_alg_t alg);

/**
 * @brief Add @p len bytes to a hash.
 *
 * A call that completes a block powers the engine: bracket a run of short
 * updates with tiku_crypto_hold() and tiku_crypto_release().
 *
 * @return TIKU_CRYPTO_OK or an error, which the hash keeps
 */
int tiku_crypto_hash_update(tiku_crypto_hash_t *h, const void *msg,
                            size_t len);

/**
 * @brief End a hash and wipe @p h.
 * @return TIKU_CRYPTO_OK; else the hash's first error, @p digest unchanged
 */
int tiku_crypto_hash_final(tiku_crypto_hash_t *h, uint8_t *digest);

/*---------------------------------------------------------------------------*/
/* RANDOM NUMBERS                                                            */
/*---------------------------------------------------------------------------*/

/**
 * @brief Fill @p out with @p len random bytes fit for keys and nonces.
 *
 * A generator (NIST SP 800-90A CTR_DRBG, AES-256) seeded from the chip's
 * entropy source and seeded again every hour or 4096 generations; without a
 * usable engine, the entropy source itself.
 *
 * @return TIKU_CRYPTO_OK; else an error with @p out zeroed, and nothing in it
 *         to be used
 */
int tiku_crypto_random(void *out, size_t len);

/*---------------------------------------------------------------------------*/
/* KEYS                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Names a key.  The bytes stay the caller's, unchanged while a call
 *         uses them. */
typedef struct {
    const uint8_t *bytes;
    size_t         len;              /**< bytes                             */
} tiku_crypto_key_t;

/*---------------------------------------------------------------------------*/
/* CIPHERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief Ciphers without a tag, each with a 16, 24 or 32-byte key. */
typedef enum {
    TIKU_CRYPTO_AES_ECB = 0,         /**< whole blocks; no IV               */
    TIKU_CRYPTO_AES_CBC,             /**< whole blocks                      */
    TIKU_CRYPTO_AES_CTR              /**< any length; 128-bit counter       */
} tiku_crypto_cipher_alg_t;

/** @brief Block, IV and counter length of the ciphers above, in bytes. */
#define TIKU_CRYPTO_AES_BLOCK  16u

/**
 * @brief Encrypt or decrypt @p len bytes.
 *
 * A message may span calls that each pass whole blocks: @p iv comes back as
 * the next call needs it.
 *
 * @param iv   CBC's initialisation vector or CTR's first counter block;
 *             NULL for ECB
 * @param out  @p len bytes; @p in itself, or memory apart from it
 * @return TIKU_CRYPTO_OK or an error; after TIKU_CRYPTO_ERR_ENGINE @p out is
 *         zeroed and @p iv unchanged
 */
int tiku_crypto_cipher(tiku_crypto_cipher_alg_t alg, int decrypt,
                       const tiku_crypto_key_t *key, uint8_t *iv,
                       const void *in, void *out, size_t len);

/** @brief Ciphers with a tag, each with a 16, 24 or 32-byte key. */
typedef enum {
    TIKU_CRYPTO_AES_GCM = 0,         /**< 12-byte nonce; tag of 12 to 16    */
    TIKU_CRYPTO_AES_CCM              /**< nonce of 7 to 13; tag of 4, 6 .. 16 */
} tiku_crypto_aead_alg_t;

/** @brief Longest tag, in bytes. */
#define TIKU_CRYPTO_TAG_MAX    16u

/** @brief One message for tiku_crypto_aead_seal() or _open(). */
typedef struct {
    const uint8_t *nonce;            /**< never twice under one key         */
    size_t         nonce_len;
    const void    *aad;              /**< authenticated, not encrypted      */
    size_t         aad_len;
    const void    *in;
    void          *out;              /**< len bytes; in itself, or apart    */
    size_t         len;
} tiku_crypto_msg_t;

/**
 * @brief Encrypt a message and make its tag.
 * @return TIKU_CRYPTO_OK or an error, with the output and the tag zeroed
 *         after TIKU_CRYPTO_ERR_ENGINE
 */
int tiku_crypto_aead_seal(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, uint8_t *tag,
                          size_t tag_len);

/**
 * @brief Check a message's tag and decrypt it.
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_AUTH or _ENGINE with the output
 *         zeroed; another error
 */
int tiku_crypto_aead_open(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, const uint8_t *tag,
                          size_t tag_len);

/*---------------------------------------------------------------------------*/
/* POWER                                                                     */
/*---------------------------------------------------------------------------*/

/**
 * @brief Keep the engine powered across a batch of calls.
 *
 * Without a hold each call powers the engine up and down.  A hold that
 * returned TIKU_CRYPTO_OK needs one tiku_crypto_release().
 *
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_UNSUPPORTED in software mode or
 *         without a usable engine, with nothing held
 */
int tiku_crypto_hold(void);

/** @brief End one tiku_crypto_hold(). */
void tiku_crypto_release(void);

/*---------------------------------------------------------------------------*/
/* FOR SOFTWARE IMPLEMENTATIONS                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief 1 when @p bytes of hashing cost less on the engine than in
 *        software: the engine is held, or @p bytes covers its power-up.
 */
int tiku_crypto_hash_pays(size_t bytes);

/**
 * @brief Offer whole blocks of a software hash to the engine.
 *
 * The caller compresses the blocks itself on any error.  Each such call
 * counts as software in tiku_crypto_stats().
 *
 * @param state  Chaining value, native-endian words; unchanged on an error
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_UNSUPPORTED when
 *         tiku_crypto_hash_pays() is 0; TIKU_CRYPTO_ERR_ENGINE
 */
int tiku_crypto_hash_blocks(tiku_crypto_hash_alg_t alg, uint32_t state[8],
                            const void *data, size_t blocks);

/*---------------------------------------------------------------------------*/
/* STATUS                                                                    */
/*---------------------------------------------------------------------------*/

/** @brief Which provider runs an operation. */
typedef enum {
    TIKU_CRYPTO_MODE_AUTO = 0,       /**< the engine where it pays          */
    TIKU_CRYPTO_MODE_SW              /**< never the engine                  */
} tiku_crypto_mode_t;

/** @brief Counts since boot. */
typedef struct {
    uint32_t engine;                 /**< operations the engine ran         */
    uint32_t software;               /**< operations left to software       */
    uint32_t errors;                 /**< engine failures                   */
    uint32_t power_ups;              /**< times the engine was powered      */
    unsigned holders;                /**< holds open at this moment         */
} tiku_crypto_stats_t;

/** @brief The mode; TIKU_CRYPTO_MODE_AUTO after boot. */
tiku_crypto_mode_t tiku_crypto_mode(void);

/** @brief Set the mode for every later operation. */
void tiku_crypto_mode_set(tiku_crypto_mode_t mode);

/** @brief Copy the counts to @p out. */
void tiku_crypto_stats(tiku_crypto_stats_t *out);

/** @brief The engine's name, or "none" once it failed its check. */
const char *tiku_crypto_engine_name(void);

#endif /* TIKU_CRYPTO_H_ */
