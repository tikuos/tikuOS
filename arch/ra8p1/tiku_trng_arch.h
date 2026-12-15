/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_arch.h - RA8P1 entropy source.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_RA8P1_TRNG_ARCH_H_
#define TIKU_RA8P1_TRNG_ARCH_H_

#include <stddef.h>
#include <stdint.h>

/** @brief Result codes; negative values are failures. */
#define TIKU_TRNG_OK             0
#define TIKU_TRNG_ERR_INVALID   -1   /**< NULL buffer or zero length       */
#define TIKU_TRNG_ERR_TIMEOUT   -2   /**< RSIP or CAC wait expired         */
#define TIKU_TRNG_ERR_NOT_READY -3   /**< RSIP busy or unavailable         */

/** @brief Seed RSIP at startup with CPUCLK0 equal to ICLK. Idempotent. */
void tiku_trng_arch_init(void);

/**
 * @brief Read one conditioned random word.
 *
 * @param out  Receives the word
 * @return TIKU_TRNG_OK, or a negative error
 */
int tiku_trng_arch_read_u32(uint32_t *out);

/**
 * @brief Fill a buffer from the RSIP-E50D random generator.
 *
 * A generator error during a read clears the entire destination.
 *
 * @param buf  Destination
 * @param len  Bytes wanted
 * @return TIKU_TRNG_OK, or a negative error
 */
int tiku_trng_arch_read_bytes(uint8_t *buf, size_t len);

/**
 * @brief Measure MOCO against LOCO for oscillator diagnostics.
 *
 * @param out    Destination counts
 * @param n      How many to take
 * @return TIKU_TRNG_OK, or a negative error
 */
int tiku_trng_arch_raw_counts(uint16_t *out, size_t n);

#endif /* TIKU_RA8P1_TRNG_ARCH_H_ */
