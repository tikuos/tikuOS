/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_timer_arch.c - MSP430 timer architecture implementation
 *
 * The system clock: Timer A0 from ACLK raises one interrupt per tick, which
 * advances the tick and second counts and polls the timer process; inside a
 * tickless stretch only the deadline's tick polls.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_timer_arch.h"
#include "tiku_cpu_freq_boot_arch.h"
#include <tiku.h>
#include <hal/tiku_clock_hal.h>
#include <kernel/timers/tiku_crit.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/process/tiku_process.h>
#include <hal/tiku_compiler.h>
#include <stdio.h>

/*---------------------------------------------------------------------------*/
/* DEBUG CONFIGURATION                                                       */
/*---------------------------------------------------------------------------*/

#if DEBUG_CLOCK_ARCH
#define CLOCK_PRINTF(...) TIKU_PRINTF("[CLOCK_ARCH] " __VA_ARGS__)
#else
#define CLOCK_PRINTF(...)
#endif

/*---------------------------------------------------------------------------*/
/* CS MODULE ABSTRACTION                                                     */
/*---------------------------------------------------------------------------*/

#if TIKU_DEVICE_CS_HAS_KEY
#define TIKU_CS_UNLOCK()    do { CSCTL0_H = CSKEY_H; } while(0)
#define TIKU_CS_LOCK()      do { CSCTL0_H = 0; } while(0)
#else
#define TIKU_CS_UNLOCK()    do { } while(0)
#define TIKU_CS_LOCK()      do { } while(0)
#endif

/*---------------------------------------------------------------------------*/
/* CONFIGURATION CHECKS                                                      */
/*---------------------------------------------------------------------------*/

/* TIKU_CLOCK_ARCH_CONF_SECOND must be a power of two: the ISR's modulo then
 * compiles to a mask. */
#if (TIKU_CLOCK_ARCH_CONF_SECOND & (TIKU_CLOCK_ARCH_CONF_SECOND - 1)) != 0
#error TIKU_CLOCK_ARCH_CONF_SECOND must be a power of two (e.g., 128, 256)
#endif

/*---------------------------------------------------------------------------*/
/* A BOARD WHOSE CRYSTAL MAY BE ABSENT                                       */
/*---------------------------------------------------------------------------*/

#if (TIKU_BOARD_LFXT_OPTIONAL + 0)
/** @brief Polls of 10000 MCLK cycles the crystal gets to start: 0.8 s at
 *         8 MHz.  Without it ACLK runs from the VLO. */
#define CLOCK_LFXT_POLLS    640U

/** @brief VLO periods timed against SMCLK / 16 to measure its rate. */
#define CLOCK_VLO_PERIODS   256U

/* ACLK's rate in Hz, and the ACLK counts of a tick period: the rate over the
 * tick rate, rounded.  The period stays fixed while the timer runs: the CCR0
 * interrupt comes while TA0R still equals CCR0, and a write of an equal or
 * larger value then matches again and raises a second interrupt. */
static unsigned long clock_aclk_hz = VLO_FREQ_NOMINAL_HZ;
static unsigned int clock_period = TIKU_CLOCK_ARCH_INTERVAL;

/* 1 once ACLK's source is chosen, and 1 when it is the VLO. */
static unsigned char clock_chosen, clock_on_vlo;
#endif

/*---------------------------------------------------------------------------*/
/* CONSTANTS                                                                 */
/*---------------------------------------------------------------------------*/

/* Half the tick range, and a wrap-safe a < b on 16-bit counts (unused in
 * this file). */
#define TIKU_ARCH_MAX_TICKS (~((tiku_clock_arch_time_t)0) / 2)
#define TIKU_CLOCK_ARCH_LT(a, b) ((signed short)((a)-(b)) < 0)

/*---------------------------------------------------------------------------*/
/* MODULE STATE                                                              */
/*---------------------------------------------------------------------------*/

/* Seconds and ticks since init, TA0R at the last tick, and the ACLK fault
 * code tiku_clock_arch_fault() returns. */
static volatile unsigned long tiku_arch_seconds = 0;
static volatile tiku_clock_arch_time_t tiku_arch_count = 0;
static volatile unsigned short tiku_arch_last_tar = 0;

/* Ticks left in a tickless stretch, the deadline's included; 0 while none is
 * open. */
static volatile tiku_clock_time_t tiku_arch_stretch_left = 0;
static unsigned char tiku_arch_clock_fault = TIKU_CLOCK_ARCH_FAULT_NONE;

/*---------------------------------------------------------------------------*/
/* INTERNAL FUNCTIONS                                                        */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read timer register with double-read for stability
 * @return Stable timer value
 */
static inline unsigned short
tiku_arch_read_tar(void)
{
    unsigned short t1, t2;

    do {
        t1 = TA0R;
        t2 = TA0R;
    } while(t1 != t2);

    return t1;
}

#if (TIKU_BOARD_LFXT_OPTIONAL + 0)
/**
 * @brief The VLO's rate in Hz: CLOCK_VLO_PERIODS of its periods, counted by
 *        Timer A0 on ACLK, timed by Timer A2 on SMCLK / 16.
 * @return The rate, or VLO_FREQ_NOMINAL_HZ when Timer A2 wraps first.
 * @note ACLK must select the VLO.  Both timers are stopped on return.
 */
static unsigned long clock_vlo_measure(void)
{
    unsigned short c0, t0, dt;
    unsigned long hz = VLO_FREQ_NOMINAL_HZ;

    TA2EX0 = TAIDEX_1;
    TA2CTL = TASSEL__SMCLK | ID__8 | MC__CONTINUOUS | TACLR;
    TA0CTL = TASSEL__ACLK | MC__CONTINUOUS | TACLR;
    c0 = tiku_arch_read_tar();
    while (tiku_arch_read_tar() == c0 && (TA2CTL & TAIFG) == 0u) {
    }
    t0 = TA2R;
    c0 = tiku_arch_read_tar();
    while ((unsigned short)(tiku_arch_read_tar() - c0) < CLOCK_VLO_PERIODS &&
           (TA2CTL & TAIFG) == 0u) {
    }
    dt = (unsigned short)(TA2R - t0);
    if ((TA2CTL & TAIFG) == 0u && dt != 0u) {
        hz = ((unsigned long)CLOCK_VLO_PERIODS * (g_smclk_hz / 16UL) +
              dt / 2u) / dt;
    }
    TA0CTL = 0;
    TA2CTL = 0;
    TA2EX0 = 0;
    return hz;
}

/**
 * @brief Configure clock source for Timer A0, once.
 *
 * ACLK runs from the LFXT crystal if it starts within CLOCK_LFXT_POLLS, or
 * from the VLO at its measured rate with TIKU_CLOCK_ARCH_FAULT_LFXT_VLO.
 * A later call keeps the choice.
 */
static void tiku_configure_aclk_source(void)
{
    unsigned int polls = 0;

    if (clock_chosen == 0u) {
        clock_chosen = 1u;
        TIKU_DEVICE_LFXT_PSEL_REG |= TIKU_DEVICE_LFXT_PSEL_BITS;
        TIKU_CS_UNLOCK();
        CSCTL4 &= ~LFXTOFF;
        CSCTL4 = (CSCTL4 & ~LFXTDRIVE_3) | LFXTDRIVE_3;
        do {
            CSCTL5 &= ~LFXTOFFG;
            SFRIFG1 &= ~OFIFG;
            __delay_cycles(10000);
        } while ((CSCTL5 & LFXTOFFG) && ++polls < CLOCK_LFXT_POLLS);
        if (CSCTL5 & LFXTOFFG) {
            CSCTL4 |= LFXTOFF;
            CSCTL2 = SELA__VLOCLK | SELS__DCOCLK | SELM__DCOCLK;
            TIKU_CS_LOCK();
            clock_aclk_hz = clock_vlo_measure();
            clock_on_vlo = 1u;
        } else {
            CSCTL4 = (CSCTL4 & ~LFXTDRIVE_3) | TIKU_BOARD_LFXT_DRIVE;
            CSCTL2 = SELA__LFXTCLK | SELS__DCOCLK | SELM__DCOCLK;
            TIKU_CS_LOCK();
            clock_aclk_hz = XT1_FREQ_32KHZ;
        }
        clock_period = (unsigned int)((clock_aclk_hz +
                                       TIKU_CLOCK_ARCH_SECOND / 2u) /
                                      TIKU_CLOCK_ARCH_SECOND);
    }
    g_aclk_hz = clock_aclk_hz;
    if (clock_on_vlo != 0u) {
        tiku_arch_clock_fault = TIKU_CLOCK_ARCH_FAULT_LFXT_VLO;
    }
}
#else
/**
 * @brief Configure clock source for Timer A0.
 *
 * ACLK runs from the 32.768 kHz LFXT crystal, or from VLOCLK with fault code
 * TIKU_CLOCK_ARCH_FAULT_LFXT_VLO when it still faults after 50000 polls.
 */
static void tiku_configure_aclk_source(void)
{
#if TIKU_DEVICE_HAS_LFXT
    /* Configure XT1 crystal oscillator (32.768 kHz) */
    TIKU_DEVICE_LFXT_PSEL_REG |= TIKU_DEVICE_LFXT_PSEL_BITS;

    TIKU_CS_UNLOCK();

    CSCTL4 &= ~LFXTOFF;
    CSCTL4 = (CSCTL4 & ~LFXTDRIVE_3) | LFXTDRIVE_3; /* Max drive for startup */

    unsigned int xt1_timeout = 0;
    do {
        CSCTL5 &= ~LFXTOFFG;
        SFRIFG1 &= ~OFIFG;
        __delay_cycles(10000); /* Give crystal time to settle */
        if (++xt1_timeout > 50000U) {
            CLOCK_PRINTF("XT1 fault timeout, falling back to VLO\n");
            CSCTL4 |= LFXTOFF;
            CSCTL2 = SELA__VLOCLK | SELS__DCOCLK | SELM__DCOCLK;
            g_aclk_hz = VLO_FREQ_NOMINAL_HZ;
            TIKU_CS_LOCK();
            tiku_arch_clock_fault = TIKU_CLOCK_ARCH_FAULT_LFXT_VLO;
            return;
        }
    } while (CSCTL5 & LFXTOFFG);

    CSCTL4 = (CSCTL4 & ~LFXTDRIVE_3) | TIKU_BOARD_LFXT_DRIVE; /* once stable */

    CSCTL2 = SELA__LFXTCLK | SELS__DCOCLK | SELM__DCOCLK;
    g_aclk_hz = XT1_FREQ_32KHZ;

    TIKU_CS_LOCK();

    CLOCK_PRINTF("XT1 crystal configured (32.768 kHz)\n");

#else
#error "Timer A0 runs ACLK from the LFXT crystal, which every supported part has"
#endif
}
#endif /* TIKU_BOARD_LFXT_OPTIONAL */

/*---------------------------------------------------------------------------*/
/* INTERRUPT HANDLER                                                         */
/*---------------------------------------------------------------------------*/

/**
 * @brief Timer A0 CCR0 ISR: one system tick.
 *
 * Advances the tick and second counts; inside a tickless stretch it returns
 * there until the deadline's tick or a queued event.  Then it polls the timer
 * process outside a tiku_crit window and leaves LPM3 on exit.
 */
TIKU_ISR(TIMER0_A0_VECTOR, timer0_a0_isr)
{
    tiku_arch_last_tar = TA0R;

    ++tiku_arch_count;

    if ((tiku_arch_count % TIKU_CLOCK_ARCH_CONF_SECOND) == 0) {
        ++tiku_arch_seconds;
    }

    if (tiku_arch_stretch_left != 0u) {
        if (--tiku_arch_stretch_left != 0u && tiku_process_queue_empty()) {
            return;
        }
        tiku_arch_stretch_left = 0u;
    }

    /* During a tiku_crit window, suppress the timer-process poll so
     * the dispatcher does not run between bit-bang edges. The tick
     * counter still advances; the catch-up poll fires on
     * tiku_crit_end(). */
    if (!tiku_crit_active()) {
        tiku_timer_request_poll();
    }

    __bic_SR_register_on_exit(LPM3_bits);
}

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/

void tiku_clock_arch_init(void)
{
    unsigned int state;

    CLOCK_PRINTF("Initializing system clock architecture\n");

    tiku_arch_clock_fault = TIKU_CLOCK_ARCH_FAULT_NONE;

    CLOCK_PRINTF("Configuring ACLK source\n");
    tiku_configure_aclk_source();

    /* Interrupts are off while Timer A0 is set up, and the caller's GIE
     * state comes back afterwards; the application or test runner decides
     * when to set GIE.  TA0R counts whatever GIE is; only the CCR0 ISR
     * needs it. */
    state = __get_interrupt_state();
    __disable_interrupt();

    TA0CTL = 0;

    TA0CTL = TASSEL_1 | MC_0 | TACLR;

#if (TIKU_BOARD_LFXT_OPTIONAL + 0)
    TA0CCR0 = clock_period - 1u;
#else
    TA0CCR0 = TIKU_CLOCK_ARCH_INTERVAL - 1;
#endif

    TA0CCTL0 = CCIE;

    tiku_arch_count = 0;
    tiku_arch_seconds = 0;
    tiku_arch_last_tar = 0;

    TA0CTL |= MC_1;

    __set_interrupt_state(state);

    /* Two TA0R reads 10000 cycles apart show the counter running; only
     * DEBUG_CLOCK_ARCH builds print them.  The reads and the delay run in
     * every build, so every build spends the same time here after init;
     * the (void) casts cover builds where CLOCK_PRINTF is empty. */
    unsigned short tar1 = TA0R;
    __delay_cycles(10000);
    unsigned short tar2 = TA0R;

    CLOCK_PRINTF("Timer verification: TAR changed from %d to %d\n",
                 tar1, tar2);
    (void)tar1;
    (void)tar2;
}

/*---------------------------------------------------------------------------*/

tiku_clock_arch_time_t tiku_clock_arch_time(void)
{
    tiku_clock_arch_time_t t1, t2;

    /* A tick that lands between the two 16-bit halves of a read tears the
     * 32-bit count; reads repeat until two agree. */
    do {
        t1 = tiku_arch_count;
        t2 = tiku_arch_count;
    } while(t1 != t2);

    return t1;
}

/*---------------------------------------------------------------------------*/

unsigned long tiku_clock_arch_seconds(void)
{
    unsigned long t1, t2;

    do {
        t1 = tiku_arch_seconds;
        t2 = tiku_arch_seconds;
    } while(t1 != t2);

    return t1;
}

/*---------------------------------------------------------------------------*/

void tiku_clock_arch_set(tiku_clock_arch_time_t clock,
                         tiku_clock_arch_time_t fclock)
{
    unsigned int state;

    state = __get_interrupt_state();
    __disable_interrupt();

    TA0R = fclock;
    tiku_arch_count = clock;

    __set_interrupt_state(state);
}

/*---------------------------------------------------------------------------*/

void tiku_clock_arch_set_seconds(unsigned long sec)
{
    unsigned int state;

    state = __get_interrupt_state();
    __disable_interrupt();

    tiku_arch_seconds = sec;

    __set_interrupt_state(state);
}

/*---------------------------------------------------------------------------*/

void tiku_clock_arch_wait(tiku_clock_arch_time_t t)
{
    tiku_clock_arch_time_t start;

    start = tiku_clock_arch_time();
    while((tiku_clock_arch_time() - start) < t);
}

/*---------------------------------------------------------------------------*/

void tiku_clock_arch_delay(unsigned int i)
{
    while(i--) {
        __no_operation();
        __no_operation();
        __no_operation();
        __no_operation();
    }
}

/*---------------------------------------------------------------------------*/

unsigned short tiku_clock_arch_fine(void)
{
    unsigned short t;

    t = tiku_arch_last_tar;

    return (unsigned short)(TA0R - t);
}

/*---------------------------------------------------------------------------*/

int tiku_clock_arch_fine_max(void)
{
#if (TIKU_BOARD_LFXT_OPTIONAL + 0)
    return (int)clock_period;
#else
    return TIKU_CLOCK_ARCH_INTERVAL;
#endif
}

#if (TIKU_BOARD_LFXT_OPTIONAL + 0)
unsigned long tiku_clock_arch_aclk_hz(void)
{
    return clock_aclk_hz;
}
#endif

/*---------------------------------------------------------------------------*/

tiku_clock_arch_counter_t tiku_clock_arch_counter(void)
{
    return tiku_arch_read_tar();
}

/*---------------------------------------------------------------------------*/

unsigned char tiku_clock_arch_fault(void)
{
    /* TIKU_CLOCK_ARCH_FAULT_LFXT_VLO: LFXT did not start and ACLK runs from
     * VLOCLK.  With TIKU_BOARD_LFXT_OPTIONAL the tick follows the VLO's
     * measured rate; otherwise it runs about three times slow. */
    return tiku_arch_clock_fault;
}

/*---------------------------------------------------------------------------*/

/*---------------------------------------------------------------------------*/
/* TICKLESS IDLE                                                             */
/*---------------------------------------------------------------------------*/

/*
 * Timer A0 keeps its period, so the UART's gap compare and the fine count
 * stay within one tick; a stretch only stops the tick interrupts in between
 * from polling and from ending the sleep.
 */

int tiku_clock_tickless_begin(tiku_clock_time_t ticks_ahead)
{
    tiku_arch_stretch_left = ticks_ahead;
    return 1;
}

void tiku_clock_tickless_end(void)
{
    tiku_arch_stretch_left = 0u;
}

int tiku_clock_tickless_available(void)
{
    return 1;
}
