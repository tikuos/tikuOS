/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto.h - cryptography, on the chip's engine or in software.
 *
 * Each operation runs on the engine where the chip has one and it costs less
 * energy.  Calls are synchronous, from a process or a worker, never from an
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
#define TIKU_CRYPTO_ERR_UNSUPPORTED -2  /**< there is no engine to hold      */
#define TIKU_CRYPTO_ERR_ENGINE      -3  /**< the engine lost the message     */
#define TIKU_CRYPTO_ERR_AUTH        -4  /**< the tag does not match          */

/*---------------------------------------------------------------------------*/
/* HASH                                                                      */
/*---------------------------------------------------------------------------*/

/**
 * @brief 1 builds SHA-384 and SHA-512, which run in software.
 *
 * Their 128-byte blocks and 64-bit words add 96 bytes to every
 * tiku_crypto_hash_t, so the MSP430 builds without them unless told.
 */
#ifndef TIKU_CRYPTO_SHA512_ENABLE
#if defined(PLATFORM_MSP430)
#define TIKU_CRYPTO_SHA512_ENABLE  0
#else
#define TIKU_CRYPTO_SHA512_ENABLE  1
#endif
#endif

/** @brief Hash algorithms. */
typedef enum {
    TIKU_CRYPTO_SHA1 = 0,            /**< 20-byte digest                    */
    TIKU_CRYPTO_SHA224,              /**< 28-byte digest                    */
    TIKU_CRYPTO_SHA256,              /**< 32-byte digest                    */
    TIKU_CRYPTO_SHA384,              /**< 48-byte digest                    */
    TIKU_CRYPTO_SHA512               /**< 64-byte digest                    */
} tiku_crypto_hash_alg_t;

/* The longest digest and the longest block of the hashes built, in bytes. */
#if TIKU_CRYPTO_SHA512_ENABLE
#define TIKU_CRYPTO_HASH_MAX        64u
#define TIKU_CRYPTO_HASH_BLOCK_MAX  128u
#else
#define TIKU_CRYPTO_HASH_MAX        32u
#define TIKU_CRYPTO_HASH_BLOCK_MAX  64u
#endif

/** @brief A chaining value: SHA-384 and SHA-512 keep theirs in @c d. */
typedef union {
    uint32_t w[8];
#if TIKU_CRYPTO_SHA512_ENABLE
    uint64_t d[8];
#endif
} tiku_crypto_hash_state_t;

/**
 * @brief A hash in progress.  Assigning it copies the hash, so one prefix
 *        can end in several digests.
 */
typedef struct {
    uint64_t total;                  /**< message bytes so far              */
    tiku_crypto_hash_state_t state;
    uint8_t  block[TIKU_CRYPTO_HASH_BLOCK_MAX]; /**< bytes short of a block */
    uint8_t  alg;                    /**< tiku_crypto_hash_alg_t            */
    uint8_t  open;                   /**< 1 from init to final              */
} tiku_crypto_hash_t;

/** @brief Digest length of @p alg in bytes; 0 for an algorithm that is
 *         unknown or not built. */
size_t tiku_crypto_hash_size(tiku_crypto_hash_alg_t alg);

/** @brief Block length of @p alg in bytes. */
size_t tiku_crypto_hash_block(tiku_crypto_hash_alg_t alg);

/**
 * @brief Hash one message.
 *
 * @param digest  tiku_crypto_hash_size(@p alg) bytes
 * @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM, with @p digest unchanged
 */
int tiku_crypto_hash(tiku_crypto_hash_alg_t alg, const void *msg, size_t len,
                     uint8_t *digest);

/** @brief Start a hash.  @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM */
int tiku_crypto_hash_init(tiku_crypto_hash_t *h, tiku_crypto_hash_alg_t alg);

/**
 * @brief Add @p len bytes to a hash.
 *
 * Short updates run in software unless tiku_crypto_hold() keeps the engine
 * powered across them.
 *
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM, also for a hash that ended
 */
int tiku_crypto_hash_update(tiku_crypto_hash_t *h, const void *msg,
                            size_t len);

/**
 * @brief End a hash and wipe @p h.
 * @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM, with @p digest unchanged
 */
int tiku_crypto_hash_final(tiku_crypto_hash_t *h, uint8_t *digest);

/*---------------------------------------------------------------------------*/
/* KEYED HASHES                                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief An HMAC in progress (FIPS 198-1).  Assigning it copies it: one that
 *        only had its key can start several messages.
 */
typedef struct {
    tiku_crypto_hash_t hash;         /**< the inner hash                    */
    tiku_crypto_hash_state_t outer;  /**< chaining value after the outer pad */
} tiku_crypto_hmac_t;

/**
 * @brief Authenticate one message.
 *
 * @param key  Any length; one longer than the hash's block is hashed first
 * @param mac  tiku_crypto_hash_size(@p alg) bytes
 * @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM, with @p mac unchanged
 */
int tiku_crypto_hmac(tiku_crypto_hash_alg_t alg, const void *key,
                     size_t key_len, const void *msg, size_t len,
                     uint8_t *mac);

/** @brief Start an HMAC.  @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM */
int tiku_crypto_hmac_init(tiku_crypto_hmac_t *h, tiku_crypto_hash_alg_t alg,
                          const void *key, size_t key_len);

/** @brief Add @p len bytes.  @return as tiku_crypto_hash_update() */
int tiku_crypto_hmac_update(tiku_crypto_hmac_t *h, const void *msg,
                            size_t len);

/** @brief End an HMAC and wipe @p h.  @return as tiku_crypto_hash_final() */
int tiku_crypto_hmac_final(tiku_crypto_hmac_t *h, uint8_t *mac);

/**
 * @brief HKDF's first step (RFC 5869): a key from uneven key material.
 *
 * @param salt  May be NULL with @p salt_len 0
 * @param prk   tiku_crypto_hash_size(@p alg) bytes
 * @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM
 */
int tiku_crypto_hkdf_extract(tiku_crypto_hash_alg_t alg, const void *salt,
                             size_t salt_len, const void *ikm, size_t ikm_len,
                             uint8_t *prk);

/**
 * @brief HKDF's second step: @p len bytes for the purpose @p info names.
 *
 * @param prk  A key of @p prk_len bytes, the digest length or longer
 * @param out  At most 255 digests; apart from @p prk and @p info
 * @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM
 */
int tiku_crypto_hkdf_expand(tiku_crypto_hash_alg_t alg, const void *prk,
                            size_t prk_len, const void *info, size_t info_len,
                            void *out, size_t len);

/*---------------------------------------------------------------------------*/
/* RANDOM NUMBERS                                                            */
/*---------------------------------------------------------------------------*/

/**
 * @brief Fill @p out with @p len random bytes fit for keys and nonces.
 *
 * A generator (NIST SP 800-90A CTR_DRBG, AES-256) seeded from the chip's
 * entropy source and seeded again every hour or 4096 generations.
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
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM; or, for a message in place
 *         that the engine lost, TIKU_CRYPTO_ERR_ENGINE with @p out zeroed
 */
int tiku_crypto_cipher(tiku_crypto_cipher_alg_t alg, int decrypt,
                       const tiku_crypto_key_t *key, uint8_t *iv,
                       const void *in, void *out, size_t len);

/**
 * @brief The AES-CMAC of one message (SP 800-38B).
 *
 * @param key  16, 24 or 32 bytes
 * @param tag  16 bytes
 * @return TIKU_CRYPTO_OK or TIKU_CRYPTO_ERR_PARAM, with @p tag unchanged
 */
int tiku_crypto_cmac(const tiku_crypto_key_t *key, const void *msg, size_t len,
                     uint8_t *tag);

/** @brief 1 builds ChaCha20-Poly1305: 6 KB of code on the MSP430, which
 *         builds without it unless told. */
#ifndef TIKU_CRYPTO_CHACHA_ENABLE
#if defined(PLATFORM_MSP430)
#define TIKU_CRYPTO_CHACHA_ENABLE  0
#else
#define TIKU_CRYPTO_CHACHA_ENABLE  1
#endif
#endif

/** @brief Ciphers with a tag; the AES ones take keys of 16, 24 or 32 bytes. */
typedef enum {
    TIKU_CRYPTO_AES_GCM = 0,         /**< 12-byte nonce; tag of 12 to 16    */
    TIKU_CRYPTO_AES_CCM,             /**< nonce of 7 to 13; tag of 4, 6 .. 16 */
    TIKU_CRYPTO_CHACHA20_POLY1305    /**< key of 32, nonce of 12, tag of 16 */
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
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM; or, for a message in place
 *         that the engine lost, TIKU_CRYPTO_ERR_ENGINE with the output and
 *         the tag zeroed
 */
int tiku_crypto_aead_seal(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, uint8_t *tag,
                          size_t tag_len);

/**
 * @brief Check a message's tag and decrypt it.
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM; TIKU_CRYPTO_ERR_AUTH, or
 *         _ENGINE as for a seal, with the output zeroed
 */
int tiku_crypto_aead_open(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, const uint8_t *tag,
                          size_t tag_len);

/*---------------------------------------------------------------------------*/
/* PUBLIC KEY                                                                */
/*---------------------------------------------------------------------------*/

/* Numbers are big-endian and as long as the curve's: 32 bytes on P-256 and 48
 * on P-384.  A public key is x and y; a signature is r and s.  Steps and
 * addresses do not depend on a private key.  One operation takes 10 to 100 ms
 * and runs alone: other threads' operations wait. */

/** @brief A curve; the two below are the ones there are. */
typedef struct tiku_crypto_curve tiku_crypto_curve_t;
extern const tiku_crypto_curve_t tiku_crypto_p256, tiku_crypto_p384;

/** @brief Length of a number on @p c, in bytes. */
size_t tiku_crypto_curve_size(const tiku_crypto_curve_t *c);

/**
 * @brief Check a signature (ECDSA, FIPS 186-5).
 * @param hash  The message's digest; its first bits count, as many as the
 *              order has
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_AUTH, also for a public key that is
 *         no point of the curve; TIKU_CRYPTO_ERR_PARAM for a NULL
 */
int tiku_crypto_ecdsa_verify(const tiku_crypto_curve_t *c, const uint8_t *pub,
                             const uint8_t *hash, size_t hash_len,
                             const uint8_t *sig);

/**
 * @brief Sign a digest.  The nonce is RFC 6979's with random bytes mixed in.
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM for a NULL or a key that is 0
 *         or not below the order; TIKU_CRYPTO_ERR_ENGINE
 */
int tiku_crypto_ecdsa_sign(const tiku_crypto_curve_t *c, const uint8_t *priv,
                           const uint8_t *hash, size_t hash_len,
                           uint8_t *sig);

/** @brief Make a key pair.  @return TIKU_CRYPTO_OK, or an error with @p priv
 *         zeroed */
int tiku_crypto_ec_keypair(const tiku_crypto_curve_t *c, uint8_t *priv,
                           uint8_t *pub);

/** @brief The public key of @p priv.  @return as tiku_crypto_ecdsa_sign() */
int tiku_crypto_ec_public(const tiku_crypto_curve_t *c, const uint8_t *priv,
                          uint8_t *pub);

/**
 * @brief The secret two key pairs share: the x of @p priv times @p peer.
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM for a NULL, a private key out
 *         of range or a @p peer that is no point of the curve
 */
int tiku_crypto_ecdh(const tiku_crypto_curve_t *c, const uint8_t *priv,
                     const uint8_t *peer, uint8_t *secret);

/**
 * @brief X25519 (RFC 7748); its 32-byte numbers are little-endian.
 * @param priv  Any 32 random bytes
 * @param peer  The other public key; NULL makes @p secret the public key of
 *              @p priv
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_PARAM, also for a @p peer that
 *         gives the secret 0
 */
int tiku_crypto_x25519(const uint8_t *priv, const uint8_t *peer,
                       uint8_t *secret);

/** @brief Longest RSA modulus, in bytes; the shortest is 128. */
#define TIKU_CRYPTO_RSA_MAX  512u

/** @brief How a signature holds the digest (RFC 8017). */
typedef enum {
    TIKU_CRYPTO_RSA_PKCS1 = 0,       /**< PKCS #1 v1.5; SHA-256 and longer  */
    TIKU_CRYPTO_RSA_PSS              /**< PSS with MGF1 over the same hash
                                          and a salt as long as the digest  */
} tiku_crypto_rsa_pad_t;

/** @brief An RSA public key: modulus and exponent. */
typedef struct {
    const uint8_t *n;
    size_t         n_len;
    const uint8_t *e;
    size_t         e_len;
} tiku_crypto_rsa_key_t;

/**
 * @brief Check an RSA signature.
 * @param hash  A digest of @p alg
 * @return TIKU_CRYPTO_OK; TIKU_CRYPTO_ERR_AUTH; TIKU_CRYPTO_ERR_PARAM for a
 *         NULL or a key no signature should be checked with
 */
int tiku_crypto_rsa_verify(tiku_crypto_rsa_pad_t pad,
                           tiku_crypto_hash_alg_t alg,
                           const tiku_crypto_rsa_key_t *key,
                           const uint8_t *hash, const uint8_t *sig,
                           size_t sig_len);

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
/* STATUS                                                                    */
/*---------------------------------------------------------------------------*/

/** @brief Which provider runs an operation. */
typedef enum {
    TIKU_CRYPTO_MODE_AUTO = 0,       /**< the engine where it pays          */
    TIKU_CRYPTO_MODE_SW              /**< never the engine; an AES unit
                                          (TIKU_CRYPTO_AES_UNIT) still runs */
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

/** @brief The engine's name; "none" without one, or once it failed its
 *         check. */
const char *tiku_crypto_engine_name(void);

/** @brief An algorithm as a listing names it. */
typedef struct {
    const char *name;
    uint16_t    from;                /**< message bytes from which the engine
                                          runs it; 0: software does         */
} tiku_crypto_alg_info_t;

/** @brief Fill @p out for the algorithm at @p index, counted from 0.
 *  @return 1, or 0 past the last one built */
int tiku_crypto_alg_info(unsigned index, tiku_crypto_alg_info_t *out);

#endif /* TIKU_CRYPTO_H_ */
