/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_arch.h - Ambiq true random number generator HAL.
 *
 * Wraps the CryptoCell-312 TRNG of the Apollo4 Lite, Apollo4 Plus and
 * Apollo510: blocking reads served from a 192-bit RAM cache, the API the
 * kit-side TLS binding calls.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_AMBIQ_TRNG_ARCH_H_
#define TIKU_AMBIQ_TRNG_ARCH_H_

#include <stdint.h>
#include <stddef.h>

/** @brief Return codes of the TRNG driver. */
#define TIKU_TRNG_OK            0
#define TIKU_TRNG_ERR_INVALID  -1   /**< NULL output pointer                */
#define TIKU_TRNG_ERR_TIMEOUT  -2   /**< EHR never valid in the retry budget */
#define TIKU_TRNG_ERR_NOT_READY -3  /**< not returned: reads call init      */

/**
 * @brief Power up the CRYPTO (CryptoCell-312) domain on the Apollo4 if it is
 *        off, waiting a bounded number of polls; no status.
 *
 * Does nothing on the Apollo510.  A read that collects powers the domain on
 * either part, so no caller needs this first.
 */
void tiku_trng_arch_init(void);

/**
 * @brief Block until a 32-bit random word is available; store it in @p out.
 *
 * The fast path returns the next of the 6 cached words; the slow path spins on
 * EHR_VALID for a bounded budget, re-arming on a health-test failure, and on
 * the Apollo510 drops its hold on the CryptoCell before it returns.
 *
 * @param out  Where to store the random word. Must not be NULL.
 * @return TIKU_TRNG_OK; TIKU_TRNG_ERR_INVALID for a NULL @p out;
 *         TIKU_TRNG_ERR_TIMEOUT with *out unchanged.
 */
int tiku_trng_arch_read_u32(uint32_t *out);

/**
 * @brief Fill a byte buffer with `len` cryptographically random bytes.
 *
 * One cached word per 4 bytes, low byte first; on the Apollo510 the CRYPTO
 * domain stays powered across the call's collections and goes down before it
 * returns.  On TIKU_TRNG_ERR_TIMEOUT the buffer may be partly written.
 *
 * @param buf  Destination buffer.
 * @param len  Number of bytes to write.
 * @return TIKU_TRNG_OK (also for @p len 0); TIKU_TRNG_ERR_INVALID for a NULL
 *         @p buf with a non-zero @p len; TIKU_TRNG_ERR_TIMEOUT.
 */
int tiku_trng_arch_read_bytes(uint8_t *buf, size_t len);

#endif /* TIKU_AMBIQ_TRNG_ARCH_H_ */
