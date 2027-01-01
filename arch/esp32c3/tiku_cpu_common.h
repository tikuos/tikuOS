/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_common.h - ESP32-C3 delays, resets and identity.
 *
 * Delays count core cycles against the measured core clock, so they hold at
 * whatever rate the clock tree runs.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_CPU_COMMON_H_
#define TIKU_ESP32C3_CPU_COMMON_H_

#include <stdint.h>

/**
 * @brief Busy-wait for a whole number of microseconds.
 *
 * @param us  Microseconds to wait
 */
void tiku_cpu_esp32c3_delay_us(unsigned int us);

/**
 * @brief Busy-wait for a whole number of milliseconds.
 *
 * @param ms  Milliseconds to wait
 */
void tiku_cpu_esp32c3_delay_ms(unsigned int ms);

/**
 * @brief Copy the factory MAC, the part's identity, most significant first.
 *
 * @param buf  Destination
 * @param len  Space available
 * @return Bytes written, at most 6
 */
uint8_t tiku_cpu_esp32c3_unique_id(uint8_t *buf, uint8_t len);

/**
 * @brief Why the part last reset, as an MSP430 SYSRSTIV-style code.
 *
 * The ROM's own code, which says more, is tiku_cpu_esp32c3_reset_code().
 */
uint16_t tiku_cpu_esp32c3_reset_reason(void);

/** @brief The ROM's reset code (ESP32C3_RESET_* in the register header). */
uint32_t tiku_cpu_esp32c3_reset_code(void);

/** @brief Order instruction fetches after code written to SRAM (fence.i). */
void tiku_cpu_esp32c3_icache_invalidate(void);

/** @brief Hand the USB FIFO to the host and give it at most 20 ms to take it:
 *         a host that is not reading holds nothing up. */
void tiku_cpu_esp32c3_console_drain(void);

/**
 * @brief Reset the chip once the console has had 20 ms to drain.
 *
 * @param by_watchdog  Non-zero: a timer group 0 watchdog bite, which the next
 *                     boot reads as a watchdog reset; zero: the ROM's
 *                     software reset
 */
__attribute__((noreturn)) void tiku_cpu_esp32c3_restart(int by_watchdog);

#endif /* TIKU_ESP32C3_CPU_COMMON_H_ */
