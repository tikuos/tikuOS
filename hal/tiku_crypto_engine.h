/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_engine.h - contract between kernel/crypto and a port's engine.
 *
 * A port implements what its engine has in arch/<port>/tiku_crypto_arch.c:
 * the operations, or an AES unit alone.  kernel/crypto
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

/*---------------------------------------------------------------------------*/
/* AN AES UNIT THAT TAKES ONE BLOCK AT A TIME                                */
/*---------------------------------------------------------------------------*/

/**
 * @brief Give the unit a key.
 *
 * A port with TIKU_CRYPTO_AES_UNIT has this call and the next two in place
 * of the ones above.  The unit needs no hold.
 *
 * @param key_len  16, 24 or 32
 * @param decrypt  1 when the blocks that follow are to be decrypted
 */
void tiku_crypto_arch_aes_key(const uint8_t *key, size_t key_len, int decrypt);

/** @brief Run one block under the unit's key; @p out may be @p in. */
void tiku_crypto_arch_aes_block(const uint8_t in[16], uint8_t out[16]);

/** @brief Clear the unit, its key with it. */
void tiku_crypto_arch_aes_clear(void);

/*---------------------------------------------------------------------------*/
/* SHA-256 IN THE PORT'S CODE                                                */
/*---------------------------------------------------------------------------*/

/** @brief Compress one 64-byte block, at any address, into a SHA-256 state.
 *         A port with TIKU_CRYPTO_SHA256_BLOCK has it for the software
 *         provider. */
void tiku_crypto_arch_sha256_block(uint32_t state[8], const uint8_t *block);

/*---------------------------------------------------------------------------*/
/* CHACHA20 AND POLY1305 ON A VECTOR UNIT                                    */
/*---------------------------------------------------------------------------*/

/* A port with TIKU_CRYPTO_VECTOR has these two for the software provider,
 * which calls them from the lengths given here. */
#define TIKU_CRYPTO_ARCH_CHACHA20_MIN  65u   /**< more than one block */
#define TIKU_CRYPTO_ARCH_POLY1305_MIN  256u

/**
 * @brief Mix ChaCha20's key stream into @p len bytes, at any address.
 *
 * @param state  The sixteen words the first block starts from; its counter is
 *               changed
 * @param in     The input
 * @param out    Gets the output; may be @p in
 * @param len    At least 1
 */
void tiku_crypto_arch_chacha20_mix(uint32_t state[16], const uint8_t *in,
                                   uint8_t *out, size_t len);

/**
 * @brief Run groups of four whole blocks into a Poly1305 sum.
 *
 * @param h       The sum, four words and a fifth of a few bits, low first
 * @param r       The key's first half, with its bits cleared, as words
 * @param data    64 bytes a group, at any address
 * @param groups  At least 1
 */
void tiku_crypto_arch_poly1305(uint32_t h[5], const uint32_t r[4],
                               const uint8_t *data, size_t groups);

/*---------------------------------------------------------------------------*/
/* MODULAR ARITHMETIC                                                        */
/*---------------------------------------------------------------------------*/

/** @brief What one step of a program does to registers below the modulus. */
enum {
    TIKU_CRYPTO_PK_MUL = 0,          /**< d = a * b                         */
    TIKU_CRYPTO_PK_SQR,              /**< d = a, squared b times            */
    TIKU_CRYPTO_PK_ADD,              /**< d = a + b                         */
    TIKU_CRYPTO_PK_SUB,              /**< d = a - b                         */
    TIKU_CRYPTO_PK_COPY              /**< d = a                             */
};

/** @brief One step; the registers may be the same. */
typedef struct {
    uint8_t op, d, a, b;
} tiku_crypto_pk_step_t;

/** @brief Registers a program names; the ones above hold tables. */
#define TIKU_CRYPTO_PK_NAMED  16u

/** @brief Words of work memory for @p regs registers of @p words words. */
#define TIKU_CRYPTO_PK_WORK(regs, words)  (((regs) + 2u) * (words) + 1u)

/**
 * @brief Arithmetic modulo one odd number, on numbered registers.
 *
 * One caller at a time, from open() to close().  Numbers go in and out as
 * little-endian words below the modulus.  Nothing but the count of steps,
 * registers and words sets the time of a call.
 */
typedef struct {
    /** Start with modulus @p n, whose top word is not 0; @p work has
     *  TIKU_CRYPTO_PK_WORK() words.  Every open() needs a close(). */
    void (*open)(const uint32_t *n, size_t words, unsigned regs,
                 uint32_t *work);
    void (*load)(unsigned r, const uint32_t *v);
    void (*store)(uint32_t *v, unsigned r);
    void (*run)(const tiku_crypto_pk_step_t *step, size_t count);
    /** Move named register @p r to table register @p t; @p r is undefined. */
    void (*keep)(unsigned t, unsigned r);
    /** Show entry @p index of a table of @p entries, each @p width registers
     *  from @p t on, in @p r and the ones after it.  Programs then only read
     *  those until close(). */
    void (*pick)(unsigned r, unsigned t, unsigned width, unsigned entries,
                 uint32_t index);
    /** Exchange two named registers when @p on is 1. */
    void (*swap)(unsigned a, unsigned b, uint32_t on);
    /** @return 1 when register @p r is 0 */
    int  (*zero)(unsigned r);
    /** Wipe the registers.  @return 0, or -1 when something failed since
     *  open() and no result can be used */
    int  (*close)(void);
} tiku_crypto_pk_t;

/** @brief The engine's arithmetic; the caller holds the engine. */
extern const tiku_crypto_pk_t tiku_crypto_arch_pk;

#endif /* TIKU_CRYPTO_ENGINE_H_ */
