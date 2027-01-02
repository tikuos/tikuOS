/*
 * Tiku Operating System v0.07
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

/* Shortest message, in bytes, that costs less on an engine that is off than
 * in software.  Energy on the TikuComputer-Apollo at 96 MHz and 5 V, software
 * against engine: */
#define TIKU_CRYPTO_ARCH_HASH_MIN   256u /**< 256 B 3.1 to 2.8 uJ           */
#define TIKU_CRYPTO_ARCH_AES_MIN    48u  /**< 32 B 1.8 to 2.0, 64 B 2.9 to 2.0 */
#define TIKU_CRYPTO_ARCH_AEAD_MIN   1u   /**< GCM of 16 B 4.1 to 2.5 uJ     */
#define TIKU_CRYPTO_ARCH_CMAC_MIN   32u  /**< 16 B 1.8 to 2.2, 32 B 2.4 to 2.3 */
#define TIKU_CRYPTO_ARCH_CHACHA_MIN 1200u /**< 1 KB 3.2 to 3.4, 1.5 KB 4.7 to 4.2 */

#endif /* TIKU_AMBIQ_CRYPTO_ARCH_H_ */
