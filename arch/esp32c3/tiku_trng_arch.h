/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_arch.h - ESP32-C3 random words from the RNG.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_TRNG_ARCH_H_
#define TIKU_ESP32C3_TRNG_ARCH_H_

#include <stddef.h>
#include <stdint.h>

#define TIKU_TRNG_OK             0  /**< Random data delivered */
#define TIKU_TRNG_ERR_INVALID   -1  /**< NULL output pointer */
#define TIKU_TRNG_ERR_TIMEOUT   -2  /**< Not returned on this port */
#define TIKU_TRNG_ERR_NOT_READY -3  /**< Not returned on this port */

/** @brief Give the generator the RC_FAST clock; the reads start the ADC. */
void tiku_trng_arch_init(void);

/**
 * @brief Read one word, with the ADC's noise mixed in.
 *
 * @return TIKU_TRNG_OK, or TIKU_TRNG_ERR_INVALID for a NULL @p out
 */
int tiku_trng_arch_read_u32(uint32_t *out);

/** @brief Fill @p buf with random bytes: 100 us, then 4 us a word.
 *  @return TIKU_TRNG_OK or TIKU_TRNG_ERR_INVALID */
int tiku_trng_arch_read_bytes(uint8_t *buf, size_t len);

#endif /* TIKU_ESP32C3_TRNG_ARCH_H_ */
