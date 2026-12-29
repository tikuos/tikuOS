/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_arch.h - Apollo510 CryptoCell-312 engine constants.
 *
 * The calls are those of hal/tiku_crypto_engine.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_AMBIQ_CRYPTO_ARCH_H_
#define TIKU_AMBIQ_CRYPTO_ARCH_H_

#include <hal/tiku_crypto_engine.h>

/** @brief Engine name /sys/crypto/engine reports. */
#define TIKU_CRYPTO_ARCH_NAME      "CryptoCell-312"

/**
 * @brief Shortest message, in bytes, that costs less on an engine that is
 *        off than in software.
 *
 * Measured on the TikuComputer-Apollo at 96 MHz and 5 V, software against
 * engine: SHA-256 of 256 bytes 3.1 and 2.8 uJ, ECB of 32 bytes 1.8 and
 * 2.0 uJ and of 64 bytes 2.9 and 2.0 uJ, GCM of 16 bytes 4.1 and 2.5 uJ.
 */
#define TIKU_CRYPTO_ARCH_HASH_MIN  256u
#define TIKU_CRYPTO_ARCH_AES_MIN   48u     /**< ECB, CBC and CTR */
#define TIKU_CRYPTO_ARCH_AEAD_MIN  1u      /**< GCM and CCM      */

#endif /* TIKU_AMBIQ_CRYPTO_ARCH_H_ */
