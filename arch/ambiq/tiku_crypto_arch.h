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
 * On the TikuComputer-Apollo a SHA-256 of 256 bytes takes 2.8 uJ either way
 * and one of 4096 bytes 34.4 uJ in software and 6.1 uJ on the engine (96 MHz,
 * 5 V input).
 */
#define TIKU_CRYPTO_ARCH_HASH_MIN  256u

#endif /* TIKU_AMBIQ_CRYPTO_ARCH_H_ */
