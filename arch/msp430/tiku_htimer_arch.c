/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_htimer_arch.c - MSP430 hardware timer architecture implementation
 *
 * Timer A1-based single-shot compare-match timer for the htimer subsystem,
 * in continuous mode; on SMCLK it stops for LPM3 and LPM4 while no htimer is
 * pending.  The CCR0 compare interrupt runs the next htimer.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include <tiku.h>
#include "tiku_htimer_arch.h"
#include <hal/tiku_compiler.h>
#include <msp430.h>
#include <stdio.h>
#include "tiku_cpu_freq_boot_arch.h"     /* SMCLK's rate and its users */
#include <kernel/timers/tiku_htimer.h>   /* tiku_htimer_is_scheduled() */

/*---------------------------------------------------------------------------*/
/* INTERRUPT HANDLER                                                         */
/*---------------------------------------------------------------------------*/

/** @brief Timer A1 CCR0 compare ISR: runs the next htimer. */
TIKU_ISR(TIMER1_A0_VECTOR, tiku_htimer_isr)
{
    HTIMER_ARCH_PRINTF("Timer interrupt fired at %u\n",
                       tiku_htimer_arch_now());

    tiku_htimer_run_next();
}

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/

#if TIKU_HTIMER_CLOCK_SOURCE == TIKU_HTIMER_SOURCE_SMCLK
/**
 * @brief ID and TAIDEX values that divide an SMCLK of @p smclk_hz to the rate
 *        the preset's dividers give from TIKU_HTIMER_SMCLK_HZ.
 * @return 1, or 0 when no pair of dividers gives that rate
 */
static int htimer_dividers(unsigned long smclk_hz, uint16_t *id, uint16_t *idex)
{
    unsigned long div = (unsigned long)TIKU_HTIMER_DIV_VALUE *
                        (unsigned long)TIKU_HTIMER_EXDIV_VALUE;
    unsigned long total;
    unsigned int d, e;

    if (smclk_hz == 0UL || (div * smclk_hz) % TIKU_HTIMER_SMCLK_HZ != 0UL) {
        return 0;
    }
    total = div * smclk_hz / TIKU_HTIMER_SMCLK_HZ;
    /* ID from /8 down, so an 8 MHz SMCLK keeps the preset's own pair. */
    for (d = 4u; d-- > 0u; ) {               /* ID: /8, /4, /2, /1 */
        for (e = 1u; e <= 8u; e++) {         /* TAIDEX: /1 to /8 */
            if ((1UL << d) * e == total) {
                *id = (uint16_t)(d << 6);
                *idex = (uint16_t)(e - 1u);
                return 1;
            }
        }
    }
    return 0;
}

int tiku_htimer_arch_smclk_ready(unsigned long smclk_hz)
{
    uint16_t id, idex;

    /* A compare set at the old rate would come early or late. */
    return htimer_dividers(smclk_hz, &id, &idex) && !tiku_htimer_is_scheduled();
}

void tiku_htimer_arch_smclk_set(void)
{
    uint16_t id, idex, count;

    if (!htimer_dividers(tiku_cpu_msp430_smclk_get_hz(), &id, &idex)) {
        return;
    }
    /* TACLR resets the divider logic and the count; the count goes back. */
    count = TA1R;
    TA1CTL = (uint16_t)((TA1CTL & ~(ID__8 | MC__UPDOWN)) | id);
    TA1EX0 = idex;
    TA1CTL |= TACLR;
    TA1R = count;
    TA1CTL |= MC__CONTINUOUS;
}

/** Set while an LPM3 or LPM4 entry has Timer A1 stopped. */
static volatile uint8_t htimer_slept;

int tiku_htimer_arch_sleep_begin(void)
{
    unsigned int sr = __get_interrupt_state();
    int stopped = 0;

    /* With interrupts masked an interrupt cannot schedule an htimer between
     * the check and the stop. */
    __disable_interrupt();
    if ((TA1CTL & MC__UPDOWN) != 0u && !tiku_htimer_is_scheduled()) {
        TA1CTL &= (uint16_t)~MC__UPDOWN;
        htimer_slept = 1u;
        stopped = 1;
    }
    __set_interrupt_state(sr);
    return stopped;
}

void tiku_htimer_arch_sleep_end(void)
{
    if (htimer_slept) {
        htimer_slept = 0u;
        TA1CTL |= MC__CONTINUOUS;
    }
}
#endif

void tiku_htimer_arch_init(void)
{
    /* Timer A1 counts in continuous mode from the tiku_htimer_config.h
     * source and dividers, with the CCR0 compare interrupt enabled.
     * Interrupts are masked while it is set up. */
    unsigned int sr = __get_interrupt_state();
    __disable_interrupt();

    HTIMER_ARCH_PRINTF("Initializing Timer A1 for hardware timer\n");

    TA1CTL = 0;

    {
        uint16_t id = TIKU_HTIMER_ID_VALUE, idex = TIKU_HTIMER_TAIDEX_VALUE;

#if TIKU_HTIMER_CLOCK_SOURCE == TIKU_HTIMER_SOURCE_SMCLK
        /* Before clock setup SMCLK reads 0 and the preset's dividers stay. */
        (void)htimer_dividers(tiku_cpu_msp430_smclk_get_hz(), &id, &idex);
#endif
        TA1CTL = TIKU_HTIMER_TASSEL_VALUE | id | MC__CONTINUOUS | TACLR;
        TA1EX0 = idex;
    }

    TA1CCTL0 = CCIE;

    TA1CCTL0 &= ~CCIFG;

    HTIMER_ARCH_PRINTF("Timer A1 initialization complete\n");

    /* Restore the caller's GIE state. */
    __set_interrupt_state(sr);
}

/*---------------------------------------------------------------------------*/

void tiku_htimer_arch_configure_aclk(void)
{
    /* ACLK is shared with Timer A0 and configured by tiku_clock_arch_init. */
}

/*---------------------------------------------------------------------------*/

tiku_htimer_clock_t tiku_htimer_arch_now(void)
{
#if TIKU_HTIMER_CLOCK_SOURCE == TIKU_HTIMER_SOURCE_SMCLK
    /* SMCLK and MCLK both come from the DCO, so TA1R changes on an MCLK edge
     * and one read is whole.  In the 1 MHz mode TA1R counts every MCLK
     * cycle and two reads never match. */
    return TA1R;
#else
    tiku_htimer_clock_t t1, t2;

    /* With the timer clock asynchronous to MCLK one read of TA1R can catch
     * it mid-update; TA1R is read in pairs until both reads match. */
    do {
        t1 = TA1R;
        t2 = TA1R;
    } while (t1 != t2);

    return t1;
#endif
}

/*---------------------------------------------------------------------------*/

void tiku_htimer_arch_schedule(tiku_htimer_clock_t t)
{
    /* Timer A1 CCR0 matches when the 16-bit TA1R next equals t; a t that
     * has already passed matches after the counter wraps. */
    HTIMER_ARCH_PRINTF("Scheduling hardware interrupt: target=%u, now=%u\n",
                       t, tiku_htimer_arch_now());

    TA1CCR0 = t;

    TA1CCTL0 &= ~CCIFG;

    TA1CCTL0 |= CCIE;

#if TIKU_HTIMER_CLOCK_SOURCE == TIKU_HTIMER_SOURCE_SMCLK
    /* An htimer set in an interrupt taken in LPM3 or LPM4 finds Timer A1
     * stopped. */
    tiku_htimer_arch_sleep_end();
#endif
}

/*---------------------------------------------------------------------------*/

/** @brief Disable the Timer A1 CCR0 compare interrupt. */
void tiku_htimer_arch_disable_interrupt(void)
{
    TA1CCTL0 &= ~CCIE;
    HTIMER_ARCH_PRINTF("Hardware timer interrupts disabled\n");
}

/*---------------------------------------------------------------------------*/

/** @brief Enable the Timer A1 CCR0 compare interrupt. */
void tiku_htimer_arch_enable_interrupt(void)
{
    TA1CCTL0 |= CCIE;
    HTIMER_ARCH_PRINTF("Hardware timer interrupts enabled\n");
}

/*---------------------------------------------------------------------------*/

int tiku_htimer_arch_interrupt_pending(void)
{
    return (TA1CCTL0 & CCIFG) ? 1 : 0;
}

/*---------------------------------------------------------------------------*/

unsigned int tiku_htimer_arch_get_timer_config(void)
{
    return TA1CTL;
}

/*---------------------------------------------------------------------------*/

void tiku_htimer_arch_print_config(void)
{
    tiku_htimer_config_t config;
    tiku_htimer_get_config(&config);

    HTIMER_ARCH_PRINTF("Htimer Configuration:\n");

    HTIMER_ARCH_PRINTF("  Clock source: ");
    switch(config.clock_source) {
        case TIKU_HTIMER_SOURCE_SMCLK:
            HTIMER_ARCH_PRINTF("SMCLK\n");
            break;
        case TIKU_HTIMER_SOURCE_ACLK:
            HTIMER_ARCH_PRINTF("ACLK\n");
            break;
        case TIKU_HTIMER_SOURCE_EXTERNAL:
            HTIMER_ARCH_PRINTF("External\n");
            break;
        case TIKU_HTIMER_SOURCE_INCLK:
            HTIMER_ARCH_PRINTF("INCLK\n");
            break;
    }

    if (config.clock_source == TIKU_HTIMER_SOURCE_ACLK) {
        HTIMER_ARCH_PRINTF("  ACLK source: ");
        switch(config.aclk_source) {
            case TIKU_ACLK_SOURCE_VLOCLK:
                HTIMER_ARCH_PRINTF("VLOCLK (~10kHz, varies)\n");
                break;
            case TIKU_ACLK_SOURCE_XT1CLK:
                HTIMER_ARCH_PRINTF("XT1CLK (32.768kHz crystal)\n");
                break;
            case TIKU_ACLK_SOURCE_REFOCLK:
                HTIMER_ARCH_PRINTF("REFOCLK (32.768kHz internal)\n");
                break;
        }
    }

    HTIMER_ARCH_PRINTF("  Primary divider: /%d\n",
                       TIKU_HTIMER_DIV_VALUE);
    HTIMER_ARCH_PRINTF("  Extended divider: /%d\n",
                       TIKU_HTIMER_EXDIV_VALUE);
    HTIMER_ARCH_PRINTF("  Total divider: /%d\n",
                       TIKU_HTIMER_DIV_VALUE * TIKU_HTIMER_EXDIV_VALUE);
    HTIMER_ARCH_PRINTF("  Base frequency: %d Hz\n",
                       config.base_frequency);
    HTIMER_ARCH_PRINTF("  Timer frequency: %d Hz\n",
                       config.timer_frequency);
    HTIMER_ARCH_PRINTF("  Timer period: %d us\n",
                       1000000L / config.timer_frequency);

    if (config.timer_frequency >= 1000000) {
        HTIMER_ARCH_PRINTF("  Resolution: %d ns\n",
                           1000000000L / config.timer_frequency);
    } else {
        HTIMER_ARCH_PRINTF("  Resolution: %d us\n",
                           1000000L / config.timer_frequency);
    }
    HTIMER_ARCH_PRINTF("  Max delay: %d ms\n",
                       65535000L / config.timer_frequency);
}

/*---------------------------------------------------------------------------*/

void tiku_htimer_arch_reset_counter(void)
{
    uint16_t gie = __get_SR_register() & GIE;
    __disable_interrupt();
    TA1CTL |= TACLR;
    if (gie != 0u) {
        __enable_interrupt();
    }
    HTIMER_ARCH_PRINTF("Timer counter reset to 0\n");
}

/*---------------------------------------------------------------------------*/
