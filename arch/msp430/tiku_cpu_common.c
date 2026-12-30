/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_common.c - MSP430 CPU common functions
 *
 * Busy-wait delays scaled from the MCLK rate, the SYSRSTIV reset cause and
 * the TLV die-record unique ID.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_cpu_common.h"
#include "tiku_cpu_freq_boot_arch.h"
#include <string.h>
#include <hal/tiku_cpu.h>
#include <hal/tiku_compiler.h>

/*---------------------------------------------------------------------------*/
/* PRIVATE CONSTANTS                                                        */
/*---------------------------------------------------------------------------*/

/* Busy-delay loop counts scale with MCLK from a calibration at 8 MHz.  Loop
 * overhead keeps them approximate, worst at the lowest rates. */

/** @brief The rate to scale a busy delay by, 8 MHz before clock setup. */
static unsigned long delay_hz(void)
{
    unsigned long hz = tiku_cpu_mclk_hz();

    /* tiku_cpu_mclk_hz() reads 0 until cpu_freq_msp430_init() runs, and a
     * delay scaled from 0 is a thousand times too short; 8 MHz stands in. */
    return hz ? hz : 8000000UL;
}

/*---------------------------------------------------------------------------*/
/* PRIVATE TYPES                                                            */
/*---------------------------------------------------------------------------*/

/* None */

/*---------------------------------------------------------------------------*/
/* PRIVATE VARIABLES                                                        */
/*---------------------------------------------------------------------------*/

/* None */

/*---------------------------------------------------------------------------*/
/* PRIVATE FUNCTION PROTOTYPES                                              */
/*---------------------------------------------------------------------------*/

/* None */

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                         */
/*---------------------------------------------------------------------------*/

/* SMCLK users for builds without their drivers: accept a clock change and
 * do nothing after it (tiku_cpu_msp430_clock_set()). */
TIKU_WEAK int  tiku_uart_arch_smclk_ready(unsigned long hz) { (void)hz; return 1; }
TIKU_WEAK void tiku_uart_arch_smclk_set(void) { }
TIKU_WEAK int  tiku_uart_link_arch_smclk_ready(unsigned long hz) { (void)hz; return 1; }
TIKU_WEAK void tiku_uart_link_arch_smclk_set(void) { }
TIKU_WEAK int  tiku_htimer_arch_smclk_ready(unsigned long hz) { (void)hz; return 1; }
TIKU_WEAK void tiku_htimer_arch_smclk_set(void) { }
TIKU_WEAK void tiku_i2c_arch_smclk_set(void) { }
/* An htimer that leaves its timer running through LPM3 and LPM4. */
TIKU_WEAK int  tiku_htimer_arch_sleep_begin(void) { return 0; }
TIKU_WEAK void tiku_htimer_arch_sleep_end(void) { }
/*---------------------------------------------------------------------------*/

void tiku_cpu_msp430_delay_ms(unsigned int ms)
{
    unsigned int i, j;
    unsigned int loops = (unsigned int)(delay_hz() / 8000UL);
    if (!loops) loops = 1;

    for (i = 0; i < ms; i++) {

        for (j = 0; j < loops; j++) {

            __no_operation();

        }

    }
}

void tiku_cpu_msp430_delay_us(unsigned int us)
{
    /* MCLK in megahertz, rounded up; right to 16 without a division. */
    uint16_t mhz = (uint16_t)(((uint16_t)(delay_hz() >> 16) >> 4) + 1u);
    uint32_t turns = ((uint32_t)us * mhz) >> 2;

    __asm__ volatile (                       /* four cycles a turn */
        "1: sub.w  #1, %A0\n\t"
        "   subc.w #0, %B0\n\t"
        "   jc     1b"
        : "+r" (turns) : : "cc");
}

/*---------------------------------------------------------------------------*/

/** SYSRSTIV as read by the first tiku_cpu_msp430_reset_reason() call. */
static uint16_t boot_rstiv;

/** Set once boot_rstiv holds the captured value. */
static uint8_t  rstiv_captured;

uint16_t
tiku_cpu_msp430_reset_reason(void)
{
    if (!rstiv_captured) {
        boot_rstiv = SYSRSTIV;
        rstiv_captured = 1;
    }
    return boot_rstiv;
}

/*---------------------------------------------------------------------------*/

/*
 * MSP430 TLV die record: lot/wafer id at 0x01A0A (4 bytes), die X at 0x01A0E
 * and die Y at 0x01A10 (2 each).  Concatenated, they give an 8-byte unique id.
 */
uint8_t
tiku_cpu_msp430_unique_id(uint8_t *buf, uint8_t len)
{
    /* TLV die-record base address (same on the FR5969 and FR5994) */
    const uint8_t *die = (const uint8_t *)0x01A0AU;
    uint8_t n = (len < 8) ? len : 8;

    if (buf == (uint8_t *)0) {
        return 0;
    }
    memcpy(buf, die, n);
    return n;
}
