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
 * makes the calls from process or worker context, one hash at a time.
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

#endif /* TIKU_CRYPTO_ENGINE_H_ */
