/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_hal.h - platform routing for the port's entropy source.
 *
 * Includes the port's tiku_trng_arch.h, which declares
 * tiku_trng_arch_read_u32() and tiku_trng_arch_read_bytes(), and defines
 * TIKU_TRNG_HAVE to 1; a build without an entropy source has it 0.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_TRNG_HAL_H_
#define TIKU_TRNG_HAL_H_

#define TIKU_TRNG_HAVE 1

#if defined(PLATFORM_AMBIQ)
#include <arch/ambiq/tiku_trng_arch.h>
#elif defined(PLATFORM_NORDIC)
#include <arch/nordic/tiku_trng_arch.h>
#elif defined(PLATFORM_RP2350)
#include <arch/arm-rp2350/tiku_trng_arch.h>
#elif defined(PLATFORM_STM32N6)
#include <arch/stm32n6/tiku_trng_arch.h>
#elif defined(PLATFORM_RA8P1)
#include <arch/ra8p1/tiku_trng_arch.h>
#elif defined(PLATFORM_ESP32C61)
#include <arch/esp32c61/tiku_trng_arch.h>
#elif defined(PLATFORM_ESP32C3)
#include <arch/esp32c3/tiku_trng_arch.h>
#elif defined(PLATFORM_ESP32C6)
#include <arch/esp32c6/tiku_trng_arch.h>
#elif defined(PLATFORM_ESP32C5)
#include <arch/esp32c5/tiku_trng_arch.h>
#elif defined(PLATFORM_ESP32P4)
#include <arch/esp32p4/tiku_trng_arch.h>
#elif defined(PLATFORM_ESP32S31)
#include <arch/esp32s31/tiku_trng_arch.h>
#elif defined(PLATFORM_MSP430) && \
    ((TIKU_CRYPTO_ENABLE + 0) || (TIKU_KIT_CRYPTO_ENABLE + 0))
/* Clock jitter conditioned with the kernel's SHA-256. */
#include <arch/msp430/tiku_trng_arch.h>
#else
#undef TIKU_TRNG_HAVE
#define TIKU_TRNG_HAVE 0
#endif

#endif /* TIKU_TRNG_HAL_H_ */
