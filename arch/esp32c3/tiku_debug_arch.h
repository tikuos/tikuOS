/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_debug_arch.h - ESP32-C3 debug output over the console.
 *
 * services/console/tiku_serial_jtag_io.c implements it over the chip's USB
 * Serial/JTAG port, the console of every build for this part.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_DEBUG_ARCH_H_
#define TIKU_ESP32C3_DEBUG_ARCH_H_

#include <stdint.h>

/** @brief Format at most 511 bytes and submit them to the console. */
void tiku_debug_arch_printf(const char *format, ...)
    __attribute__((format(printf, 1, 2)));

/** @brief Submit one byte, waiting at most 20 ms for room. */
void tiku_debug_arch_putc(char byte);

/** @brief Next received byte, or -1 when there is none. */
int tiku_debug_arch_getc(void);

/** @brief 1 when a received byte is waiting; also sends queued output. */
uint8_t tiku_debug_arch_rx_ready(void);

/** @brief Console bytes dropped because the host did not take them. */
uint32_t tiku_debug_arch_dropped(void);

/** @brief Send queued output without waiting. */
void tiku_debug_arch_poll(void);

#endif /* TIKU_ESP32C3_DEBUG_ARCH_H_ */
