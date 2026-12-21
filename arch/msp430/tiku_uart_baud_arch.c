/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_uart_baud_arch.c - eUSCI_A baud registers by SMCLK rate and baud, for
 * the console and the link UART.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_uart_baud_arch.h"

/** @brief The rate the table is indexed at: an 8 MHz SMCLK. */
#define BAUD_TABLE_SMCLK  8000000UL

/** @brief UCOS16, bit 0 of UCAxMCTLW: oversampling. */
#define BAUD_OS16  0x0001u

/* TI SLAU367 Table 30-5 for an 8 MHz BRCLK: the rate, UCBRx, and UCBRSx,
 * UCBRFx and UCOS16 as UCAxMCTLW holds them.  76800 and 153600 are the 1 MHz
 * rows for 9600 and 19200, which share their divisors. */
static const struct {
    uint32_t baud;
    uint16_t brw;
    uint16_t mctlw;
} baud_rows[] = {
    {    9600UL, 52u, (uint16_t)((0x49u << 8) | (0x01u << 4) | BAUD_OS16) },
    {   19200UL, 26u, (uint16_t)((0xB6u << 8) | (0x00u << 4) | BAUD_OS16) },
    {   38400UL, 13u, (uint16_t)((0x84u << 8) | (0x00u << 4) | BAUD_OS16) },
    {   57600UL,  8u, (uint16_t)((0xF7u << 8) | (0x0Au << 4) | BAUD_OS16) },
    {   76800UL,  6u, (uint16_t)((0x20u << 8) | (0x08u << 4) | BAUD_OS16) },
    {  115200UL,  4u, (uint16_t)((0x55u << 8) | (0x05u << 4) | BAUD_OS16) },
    {  153600UL,  3u, (uint16_t)((0x02u << 8) | (0x04u << 4) | BAUD_OS16) },
    {  230400UL,  2u, (uint16_t)((0xBBu << 8) | (0x02u << 4) | BAUD_OS16) },
    {  250000UL,  2u, (uint16_t)BAUD_OS16 },
    {  460800UL, 17u, (uint16_t)(0x4Au << 8) },
    {  500000UL,  1u, (uint16_t)BAUD_OS16 },
    {  921600UL,  8u, (uint16_t)(0xD6u << 8) },
    { 1000000UL,  8u, 0u },
};

int
tiku_uart_msp430_baud(unsigned long smclk_hz, uint32_t baud,
                      uint16_t *brw, uint16_t *mctlw)
{
    uint32_t at;
    unsigned int i;

    if (smclk_hz == 0UL || smclk_hz > BAUD_TABLE_SMCLK ||
        (BAUD_TABLE_SMCLK % smclk_hz) != 0UL) {
        return 0;
    }
    /* The rate an 8 MHz SMCLK needs for the same divisor. */
    at = baud * (uint32_t)(BAUD_TABLE_SMCLK / smclk_hz);
    for (i = 0u; i < sizeof baud_rows / sizeof baud_rows[0]; i++) {
        if (baud_rows[i].baud == at) {
            *brw = baud_rows[i].brw;
            *mctlw = baud_rows[i].mctlw;
            return 1;
        }
    }
    return 0;
}
