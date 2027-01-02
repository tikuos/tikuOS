/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_hal.h - platform routing for the hardware crypto engines.
 *
 * TIKU_CRYPTO_ENGINE: kernel/crypto drives the engine (Apollo510).
 * TIKU_CRYPTO_AES_UNIT, _SHA256_BLOCK: the port runs one block (MSP430).
 * TIKU_CRYPTO_HW: the crypto kit calls the port itself (Nordic, ESP32-P4).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRYPTO_HAL_H_
#define TIKU_CRYPTO_HAL_H_

#if defined(TIKU_CRYPTO_ENABLE) && TIKU_CRYPTO_ENABLE && \
    defined(TIKU_DEVICE_APOLLO510)
#include <arch/ambiq/tiku_crypto_arch.h>
#define TIKU_CRYPTO_ENGINE 1
#else
#define TIKU_CRYPTO_ENGINE 0
#endif

#ifndef TIKU_CRYPTO_AES_UNIT
#define TIKU_CRYPTO_AES_UNIT 0
#elif TIKU_CRYPTO_AES_UNIT
#define TIKU_CRYPTO_ARCH_NAME "aes256"
#endif

#ifndef TIKU_CRYPTO_SHA256_BLOCK
#define TIKU_CRYPTO_SHA256_BLOCK 0
#endif

/* 1 when the port runs ChaCha20 and Poly1305 on a vector unit (Cortex-M55,
 * Cortex-M85). */
#ifndef TIKU_CRYPTO_VECTOR
#define TIKU_CRYPTO_VECTOR 0
#endif

#if defined(PLATFORM_NORDIC)
#include <arch/nordic/tiku_crypto_arch.h>
#define TIKU_CRYPTO_HW 1
#elif defined(PLATFORM_ESP32P4) && defined(TIKU_BOARD_FIREBEETLE2_ESP32P4)
#include <arch/esp32p4/tiku_crypto_arch.h>
#define TIKU_CRYPTO_HW 1
#else
#define TIKU_CRYPTO_HW 0
#endif

#endif /* TIKU_CRYPTO_HAL_H_ */
