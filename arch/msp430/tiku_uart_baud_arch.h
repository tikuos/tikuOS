/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_uart_baud_arch.h - eUSCI_A baud registers for the SMCLK rates the
 * clock modes give (1, 4 and 8 MHz), from TI SLAU367 Table 30-5.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_UART_BAUD_ARCH_H_
#define TIKU_UART_BAUD_ARCH_H_

#include <stdint.h>

/**
 * @brief The UCAxBRW and UCAxMCTLW values for @p baud from an SMCLK of
 *        @p smclk_hz.
 *
 * The registers depend only on the divisor SMCLK / baud, so the table holds
 * TI's settings by the rate an 8 MHz SMCLK needs for each divisor.
 *
 * @return 1 with @p brw and @p mctlw set; 0 when the table has no row, or
 *         when 8 MHz is not a whole multiple of @p smclk_hz
 */
int tiku_uart_msp430_baud(unsigned long smclk_hz, uint32_t baud,
                          uint16_t *brw, uint16_t *mctlw);

#endif /* TIKU_UART_BAUD_ARCH_H_ */
