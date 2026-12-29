/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_engine.h - contract between kernel/crypto and a port's engine.
 *
 * A port implements these in arch/<port>/tiku_crypto_arch.c.  kernel/crypto
 * makes the calls from process or worker context, one operation at a time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRYPTO_ENGINE_H_
#define TIKU_CRYPTO_ENGINE_H_

#include <stddef.h>
#include <stdint.h>

/** @brief Bytes in one block of every hash an engine runs. */
#define TIKU_CRYPTO_ARCH_HASH_BLOCK  64u

/** @brief Compression functions an engine may have. */
typedef enum {
    TIKU_CRYPTO_ARCH_SHA1 = 0,       /**< five state words                 */
    TIKU_CRYPTO_ARCH_SHA256          /**< eight state words; SHA-224 too   */
} tiku_crypto_arch_hash_t;

/**
 * @brief Power the engine, or add a holder when it is powered.
 *
 * Every call needs one tiku_crypto_arch_release(), whatever it returned.
 * Not from an ISR or inside an atomic section.
 *
 * @return 0 when the engine is ready, -1 when it did not come up
 */
int tiku_crypto_arch_hold(void);

/** @brief Drop one holder; the last one powers the engine down. */
void tiku_crypto_arch_release(void);

/** @brief Holders at this moment; 0 means the engine is off. */
unsigned tiku_crypto_arch_holders(void);

/** @brief Times the engine was powered up since boot. */
uint32_t tiku_crypto_arch_power_ups(void);

/**
 * @brief Run whole blocks through a compression function.
 *
 * Takes a hold of its own.  @p data may be at any address the CPU can read
 * and at any alignment.
 *
 * @param alg     Compression function
 * @param state   Chaining value, native-endian words; unchanged on an error
 * @param data    @p blocks * TIKU_CRYPTO_ARCH_HASH_BLOCK bytes
 * @param blocks  Block count; 0 does nothing
 * @return 0, or -1 on an engine error
 */
int tiku_crypto_arch_hash_blocks(tiku_crypto_arch_hash_t alg,
                                 uint32_t state[8], const void *data,
                                 size_t blocks);

/** @brief AES modes an engine runs over plain data. */
typedef enum {
    TIKU_CRYPTO_ARCH_ECB = 0,
    TIKU_CRYPTO_ARCH_CBC,
    TIKU_CRYPTO_ARCH_CTR             /**< 128-bit big-endian counter       */
} tiku_crypto_arch_cipher_t;

/**
 * @brief Encrypt or decrypt with AES.
 *
 * @param key_len  16, 24 or 32
 * @param iv       CBC's chaining block or CTR's counter, advanced past the
 *                 data; NULL for ECB
 * @param out      @p len bytes; may be @p in
 * @param len      A multiple of 16; any length for CTR
 * @return 0, or -1 on an engine error, with @p out undefined
 */
int tiku_crypto_arch_cipher(tiku_crypto_arch_cipher_t alg, int decrypt,
                            const uint8_t *key, size_t key_len,
                            uint8_t iv[16], const void *in, void *out,
                            size_t len);

/**
 * @brief AES-GCM over one message.
 *
 * @param j0       The first counter block, which ends in 0, 0, 0, 1
 * @param lengths  The bit lengths of @p aad and @p in, 64 bits each,
 *                 big-endian
 * @param out      @p len bytes; may be @p in
 * @param tag      The tag over @p aad and the ciphertext, in both directions
 * @return 0, or -1 on an engine error, with @p out and @p tag undefined
 */
int tiku_crypto_arch_gcm(int decrypt, const uint8_t *key, size_t key_len,
                         const uint8_t j0[16], const uint8_t lengths[16],
                         const void *aad, size_t aad_len, const void *in,
                         void *out, size_t len, uint8_t tag[16]);

/**
 * @brief AES-CCM over one message (SP 800-38C).
 *
 * @param b0     The first MAC block
 * @param a0     The counter block for the tag; its counter is 0
 * @param first  The encoded length of @p aad, @p first_len bytes
 * @param out    @p len bytes; may be @p in
 * @param tag    All 16 bytes of the tag, in both directions
 * @return 0, or -1 on an engine error, with @p out and @p tag undefined
 */
int tiku_crypto_arch_ccm(int decrypt, const uint8_t *key, size_t key_len,
                         const uint8_t b0[16], const uint8_t a0[16],
                         const uint8_t *first, size_t first_len,
                         const void *aad, size_t aad_len, const void *in,
                         void *out, size_t len, uint8_t tag[16]);

/**
 * @brief AES-CMAC over one message (SP 800-38B).
 *
 * @param len  0 is a message too
 * @param tag  All 16 bytes of the tag
 * @return 0, or -1 on an engine error, with @p tag unchanged
 */
int tiku_crypto_arch_cmac(const uint8_t *key, size_t key_len, const void *msg,
                          size_t len, uint8_t tag[16]);

/**
 * @brief Encrypt or decrypt with ChaCha20 (RFC 8439).
 *
 * @param counter  The number of the first 64-byte block
 * @param out      @p len bytes; may be @p in
 * @return 0, or -1 on an engine error, with @p out undefined
 */
int tiku_crypto_arch_chacha20(const uint8_t key[32], const uint8_t nonce[12],
                              uint32_t counter, const void *in, void *out,
                              size_t len);

#endif /* TIKU_CRYPTO_ENGINE_H_ */
