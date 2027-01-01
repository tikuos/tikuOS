/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_sw.h - the crypto service's operations in software.
 *
 * Each call takes what its namesake in hal/tiku_crypto_engine.h takes and
 * gives the same bytes; none can fail.  Programs call tiku_crypto.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRYPTO_SW_H_
#define TIKU_CRYPTO_SW_H_

#include <hal/tiku_crypto_engine.h>
#include <hal/tiku_crypto_hal.h>

/** @brief tiku_crypto_arch_hash_blocks() in software. */
void tiku_crypto_sw_hash_blocks(tiku_crypto_arch_hash_t alg, uint32_t state[8],
                                const void *data, size_t blocks);

/** @brief Compress @p blocks 128-byte blocks into a SHA-384 or SHA-512
 *         chaining value. */
void tiku_crypto_sw_sha512_blocks(uint64_t state[8], const void *data,
                                  size_t blocks);

/** @brief An AES key made ready. */
typedef struct {
#if TIKU_CRYPTO_AES_UNIT
    uint8_t key[32];                 /**< as given: the unit expands it     */
    uint8_t len;
#else
    uint8_t rk[240];                 /**< rounds + 1 blocks of 16 bytes     */
    uint8_t rounds;                  /**< 10, 12 or 14                      */
#endif
} tiku_crypto_sw_aes_t;

/** @brief Make a key of @p len 16, 24 or 32 bytes ready.  No AES call comes
 *         from an interrupt handler: the chip's unit does one at a time. */
void tiku_crypto_sw_aes_key(tiku_crypto_sw_aes_t *aes, const uint8_t *key,
                            size_t len);

/** @brief Encrypt one block; @p out may be @p in. */
void tiku_crypto_sw_aes_encrypt(const tiku_crypto_sw_aes_t *aes,
                                const uint8_t in[16], uint8_t out[16]);

/** @brief Decrypt one block; @p out may be @p in. */
void tiku_crypto_sw_aes_decrypt(const tiku_crypto_sw_aes_t *aes,
                                const uint8_t in[16], uint8_t out[16]);

/** @brief tiku_crypto_arch_cipher() in software. */
void tiku_crypto_sw_cipher(tiku_crypto_arch_cipher_t alg, int decrypt,
                           const uint8_t *key, size_t key_len,
                           uint8_t iv[16], const void *in, void *out,
                           size_t len);

/** @brief tiku_crypto_arch_gcm() in software. */
void tiku_crypto_sw_gcm(int decrypt, const uint8_t *key, size_t key_len,
                        const uint8_t j0[16], const uint8_t lengths[16],
                        const void *aad, size_t aad_len, const void *in,
                        void *out, size_t len, uint8_t tag[16]);

/** @brief tiku_crypto_arch_ccm() in software. */
void tiku_crypto_sw_ccm(int decrypt, const uint8_t *key, size_t key_len,
                        const uint8_t b0[16], const uint8_t a0[16],
                        const uint8_t *first, size_t first_len,
                        const void *aad, size_t aad_len, const void *in,
                        void *out, size_t len, uint8_t tag[16]);

/** @brief tiku_crypto_arch_cmac() in software; @p len may be 0. */
void tiku_crypto_sw_cmac(const uint8_t *key, size_t key_len, const void *msg,
                         size_t len, uint8_t tag[16]);

/**
 * @brief Make CMAC's last block of the message's last @p len bytes.
 * @param last  The zero block encrypted, replaced by the block
 * @param tail  @p len bytes, 0 to 16
 */
void tiku_crypto_sw_cmac_last(uint8_t last[16], const uint8_t *tail,
                              size_t len);

/** @brief tiku_crypto_arch_chacha20() in software. */
void tiku_crypto_sw_chacha20(const uint8_t key[32], const uint8_t nonce[12],
                             uint32_t counter, const void *in, void *out,
                             size_t len);

/** @brief A Poly1305 tag in progress. */
typedef struct {
    uint32_t r[4], h[5];
    uint8_t  s[16];
} tiku_crypto_sw_poly1305_t;

/** @brief Start a tag; a key makes one tag only. */
void tiku_crypto_sw_poly1305_init(tiku_crypto_sw_poly1305_t *c,
                                  const uint8_t key[32]);

/** @brief Add @p len bytes, and zeros up to a whole block. */
void tiku_crypto_sw_poly1305_padded(tiku_crypto_sw_poly1305_t *c,
                                    const void *data, size_t len);

/** @brief Write the tag and wipe @p c. */
void tiku_crypto_sw_poly1305_final(tiku_crypto_sw_poly1305_t *c,
                                   uint8_t tag[16]);

/** @brief Modular arithmetic in software, in the work memory it is given. */
extern const tiku_crypto_pk_t tiku_crypto_sw_pk;

/** @brief Zero @p len bytes with stores the compiler keeps. */
void tiku_crypto_sw_wipe(void *p, size_t len);

#endif /* TIKU_CRYPTO_SW_H_ */
