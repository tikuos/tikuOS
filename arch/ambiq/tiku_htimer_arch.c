/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_htimer_arch.c - Apollo510 STIMER one-shot plus the kernel tick.
 *
 * Bare-metal STIMER off the 32.768 kHz crystal: compares take a DELTA, the
 * async counter is triple-read and voted, and compare writes are spaced.  It
 * hosts the kernel tick too: SysTick stops during WFI, the STIMER does not.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku.h"
#include "tiku_htimer_config.h"
#include "kernel/timers/tiku_htimer.h"
#include "apollo510.h"       /* CMSIS register map (STIMER, MCUCTRL) */

/**
 * @defgroup HTIMER_REGS STIMER and NVIC register accessors
 * @brief Direct register addresses used by the bare-metal STIMER driver.
 * @{
 */
#ifndef NVIC_ISER                 /* a host model defines its own */
#define NVIC_ISER ((volatile uint32_t *)0xE000E100UL)
#endif
#define AMBIQ_IRQ_STIMER_CMPR0  32
#define AMBIQ_IRQ_STIMER_CMPR1  33   /**< periodic kernel tick (compare-B) */

/** STIMER STCFG (apollo510.h): CLKSEL=3 selects XTAL_32KHZ, 7 the output of
 *  TIMER0; COMPAREAEN=bit 8, COMPAREBEN=bit 9 */
#define STIMER_CLKSEL_XTAL_32KHZ  3u
#define STIMER_CLKSEL_TIMER0      7u

/** @brief 1 when every board of the kind has the 32.768 kHz crystal.  A
 *         board header says 0 (TIKU_BOARD_STIMER_XTAL) when not every board
 *         has it; the tick then starts on TIMER0 and looks for it. */
#ifndef TIKU_BOARD_STIMER_XTAL
#define TIKU_BOARD_STIMER_XTAL    1
#endif

#if TIKU_BOARD_STIMER_XTAL
/** @brief The STIMER's clock while the core is awake. */
#define STIMER_CLKSEL_AWAKE       STIMER_CLKSEL_XTAL_32KHZ
#else
/** @brief The STIMER's clock while the core is awake: TIMER0's output, or
 *         the crystal once a check has found it counting. */
static uint32_t s_clksel_awake = STIMER_CLKSEL_TIMER0;
#define STIMER_CLKSEL_AWAKE       s_clksel_awake
/** @brief TIMER0 counts of the HFRC's 6 MHz tap per STIMER count: 6 MHz /
 *         183 = 32,786.9 Hz, 0.06 % above the crystal's rate. */
#define STIMER_HFRC_DIVIDE        183u
/** @brief The crystal check: TIMER0 periods a first count may take, STIMER
 *         counts then let pass, counts then timed, and how far the TIMER0
 *         periods across the timed counts may differ from their number. */
#define STIMER_XTAL_FIRST         8u
#define STIMER_XTAL_SETTLE        32u
#define STIMER_XTAL_TIMED         128u
#define STIMER_XTAL_SLACK         8u
/** @brief Checks after a tick start, and the STIMER counts before the first;
 *         each later check waits twice as long as the one before it. */
#define STIMER_XTAL_TRIES         6u
#define STIMER_XTAL_WAIT          8192u
/** @brief Checks left, the count the next is due at and the wait after it. */
static uint8_t  s_xtal_tries;
static uint32_t s_xtal_due, s_xtal_wait;
#endif
#define STIMER_COMPAREAEN         (1u << 8)
#define STIMER_COMPAREBEN         (1u << 9)
#define STIMER_INT_COMPAREA       (1u << 0)   /* STMINT{EN,STAT,CLR}.COMPAREA */
#define STIMER_INT_COMPAREB       (1u << 1)   /* STMINT{EN,STAT,CLR}.COMPAREB */
/** @} */

/** @brief Counter snapshot at the last COMPARE write, to space the next write.
 *  Shared by the one-shot (SCMPR0) and the periodic tick (SCMPR1). */
static uint32_t s_last_cmpr;

/** @brief Periodic-tick reload in STIMER counts (timebase Hz / tick rate). */
static uint32_t s_tick_period;

/**
 * @brief STIMER count at the last accounted tick boundary.
 *
 * Every accounting point derives elapsed whole ticks from (counter - anchor) /
 * period and advances the anchor by the counts it credits.  The unsigned math
 * survives the counter's wrap, so a late ISR loses no time.
 */
static uint32_t s_tick_anchor;

/** @brief Non-zero while a tickless stretch window is open. */
static volatile uint8_t s_stretched;

/** @brief The count a driver asked to be awake at, and 1 while it is ahead. */
static volatile uint32_t s_until;
static volatile uint8_t  s_until_set;

/** @brief STIMER timebase rate in Hz: 32768 on XTAL, measured on LFRC. */
static uint32_t s_stimer_hz = 32768u;

/** @brief Kernel tick rate in Hz, captured at tick_start so a timebase
 *  reclock can recompute s_tick_period for the new clock. */
static uint32_t s_tick_rate_hz = 128u;

/** @brief Core clock in Hz, for the LFRC calibration. */
extern unsigned long tiku_cpu_ambiq_clock_get_hz(void);
#if !TIKU_BOARD_STIMER_XTAL
/** @brief Record a crystal that does not count as the clock fault; in
 *         tiku_cpu_freq_boot_arch.c. */
extern void tiku_cpu_ambiq_clock_fault_set(int missing);
#endif

/** @brief Advance the kernel tick by one; in tiku_timer_arch.c. */
extern void tiku_ambiq_tick_advance(void);
/** @brief Advance the kernel tick by @p n; in tiku_timer_arch.c. */
extern void tiku_ambiq_tick_advance_n(unsigned long n);

/**
 * @brief Triple-read the async 32 kHz STIMER counter and vote
 *
 * As am_hal_stimer_counter_get does: if the first two reads agree, neither was
 * caught mid-ripple across the clock-domain boundary.  Otherwise the third
 * read, taken after the ripple has settled, is returned.
 *
 * @return Current 32-bit STIMER counter value
 */
static uint32_t stimer_counter(void) {
    uint32_t v0 = STIMER->STTMR;
    uint32_t v1 = STIMER->STTMR;
    uint32_t v2 = STIMER->STTMR;
    return (v0 == v1) ? v0 : v2;
}

/**
 * @brief Power up the 32.768 kHz crystal oscillator via MCUCTRL
 *
 * The functional core of am_hal_mcuctrl_control(EXTCLK32K_ENABLE): powers up
 * the oscillator core and comparator, routes through (not bypasses) the
 * comparator, and asserts the software-override enable bit.
 */
static void stimer_xtal_enable(void) {
    MCUCTRL->XTALCTRL_b.XTALPDNB       = 1u;  /* power up XTAL core       */
    MCUCTRL->XTALCTRL_b.XTALCOMPPDNB   = 1u;  /* power up the comparator  */
    MCUCTRL->XTALCTRL_b.XTALCOMPBYPASS = 0u;  /* use the comparator       */
    MCUCTRL->XTALCTRL_b.XTALCOREDISFB  = 0u;  /* enable comparator feedbk */
    MCUCTRL->XTALCTRL_b.XTALSWE        = 1u;  /* software override enable */
}

#if TIKU_BOARD_STIMER_XTAL
/** @brief Bring up the STIMER's awake clock: the crystal. */
static void stimer_awake_clock_enable(void) {
    stimer_xtal_enable();
}

/** @brief Choose the STIMER's awake clock: the crystal. */
static void stimer_awake_clock_find(void) {
    stimer_xtal_enable();
}
#else
/**
 * @brief Start TIMER0 as the STIMER's clock on a board with no crystal.
 *
 * TIMER0 counts the HFRC's 6 MHz tap up to STIMER_HFRC_DIVIDE and starts
 * again; the STIMER counts once per period.  A TIMER0 that already runs this
 * way is left alone, so its count does not restart.
 */
static void stimer_timer0_start(void) {
    uint32_t run = ((uint32_t)TIMER_CTRL0_TMR0CLK_HFRC_DIV16 << TIMER_CTRL0_TMR0CLK_Pos) |
                   ((uint32_t)TIMER_CTRL0_TMR0FN_UPCOUNT << TIMER_CTRL0_TMR0FN_Pos) |
                   TIMER_CTRL0_TMR0EN_Msk;

    if (TIMER->CTRL0 == run && TIMER->TMR0CMP0 == STIMER_HFRC_DIVIDE) {
        return;
    }
    TIMER->CTRL0    = 0u;
    TIMER->TMR0CMP0 = STIMER_HFRC_DIVIDE;
    TIMER->TMR0CMP1 = STIMER_HFRC_DIVIDE / 2u;
    TIMER->MODE0    = 0u;
    TIMER->CTRL0    = (run & ~TIMER_CTRL0_TMR0EN_Msk) | TIMER_CTRL0_TMR0CLR_Msk;
    TIMER->CTRL0    = run;
    TIMER->GLOBEN  |= TIMER_GLOBEN_ENB0_Msk;
}

/**
 * @brief Count TIMER0's periods while the STIMER advances @p counts.
 *
 * @param counts  STIMER counts to wait for
 * @param most    Periods after which the wait ends early
 * @return The periods counted; above @p most when the STIMER did not advance
 *         @p counts within them
 */
static uint32_t stimer_timer0_periods(uint32_t counts, uint32_t most) {
    uint32_t c0 = stimer_counter();
    uint32_t prev = TIMER->TIMER0;
    uint32_t now, periods = 0u, spin = 4000000u;

    while ((uint32_t)(stimer_counter() - c0) < counts) {
        now = TIMER->TIMER0;
        if (now < prev) {
            periods++;
        }
        prev = now;
        if (periods > most || --spin == 0u) {
            return most + 1u;
        }
    }
    return periods;
}

/**
 * @brief Time the crystal against TIMER0 with the STIMER on it.
 *
 * A first count within STIMER_XTAL_FIRST periods, STIMER_XTAL_SETTLE counts
 * let pass, then STIMER_XTAL_TIMED counts across as many TIMER0 periods,
 * give or take STIMER_XTAL_SLACK.
 *
 * @param spent  Set to the TIMER0 periods the check took
 * @return 1 when the crystal counts at its rate, else 0
 */
static int stimer_xtal_counts(uint32_t *spent) {
    uint32_t most = 2u * STIMER_XTAL_TIMED;
    uint32_t periods = stimer_timer0_periods(1u, STIMER_XTAL_FIRST);

    *spent = periods;
    if (periods > STIMER_XTAL_FIRST) {
        return 0;
    }
    periods = stimer_timer0_periods(STIMER_XTAL_SETTLE, most);
    *spent += periods;
    if (periods > most) {
        return 0;
    }
    periods = stimer_timer0_periods(STIMER_XTAL_TIMED, most);
    *spent += periods;
    return periods >= STIMER_XTAL_TIMED - STIMER_XTAL_SLACK &&
           periods <= STIMER_XTAL_TIMED + STIMER_XTAL_SLACK;
}

/** @brief Choose the STIMER's awake clock at a tick start: TIMER0, which is
 *         the clock fault until a check finds the crystal. */
static void stimer_awake_clock_find(void) {
    s_clksel_awake = STIMER_CLKSEL_TIMER0;
    stimer_timer0_start();
    tiku_cpu_ambiq_clock_fault_set(1);
    s_xtal_tries = STIMER_XTAL_TRIES;
    s_xtal_wait  = STIMER_XTAL_WAIT;
    s_xtal_due   = stimer_counter() + STIMER_XTAL_WAIT;
}

/** @brief Bring up the awake clock in use. */
static void stimer_awake_clock_enable(void) {
    if (s_clksel_awake == STIMER_CLKSEL_XTAL_32KHZ) {
        stimer_xtal_enable();
    } else {
        stimer_timer0_start();
    }
}
#endif

/**
 * @brief Write a compare register with the spacing the async STIMER requires.
 *
 * Waits until the COUNTER has passed the previous compare write (tracked in
 * s_last_cmpr), writes the DELTA, and records it.  Its own PRIMASK section, so
 * it is safe from thread or ISR context and serialises SCMPR0 against SCMPR1.
 *
 * @param scmpr  Pointer to the SCMPR0/SCMPR1 compare register
 * @param delta  DELTA value (hardware adds the COUNTER); floored to 1
 */
static void stimer_arm(volatile uint32_t *scmpr, uint32_t delta) {
    uint32_t primask, cur, guard;

    if (delta == 0u) {
        delta = 1u;
    }

    __asm__ volatile ("mrs %0, primask" : "=r" (primask));
    __asm__ volatile ("cpsid i" ::: "memory");

    guard = 1000000u;
    do {
        cur = stimer_counter();
        if ((cur != s_last_cmpr) && (cur != (s_last_cmpr + 1u))) {
            break;
        }
    } while (--guard);

    *scmpr      = delta;            /* DELTA; hardware adds the counter */
    s_last_cmpr = stimer_counter();

    if ((primask & 1u) == 0u) {
        __asm__ volatile ("cpsie i" ::: "memory");
    }
}

/**
 * @brief Credit every whole tick that has elapsed since the anchor.
 *
 * Converts the distance from s_tick_anchor into whole ticks, credits them in
 * one call, and advances the anchor by those ticks' counts (n periods), so
 * the sub-tick remainder carries over and the tick keeps its phase.
 *
 * @note Idempotent, so any wake path may call it defensively.  Must run with
 *       interrupts masked (ISR, or the scheduler's atomic idle section).
 */
static void stimer_tick_account(void) {
    uint32_t elapsed = stimer_counter() - s_tick_anchor;
    uint32_t n = elapsed / s_tick_period;

    if (n != 0u) {
        s_tick_anchor += n * s_tick_period;
        tiku_ambiq_tick_advance_n((unsigned long)n);
    }
}

/**
 * @brief Re-arm compare-B for the next tick boundary after the anchor.
 *
 * delta = period - (counter - anchor), floored to 1: the next tick
 * interrupt falls on the next tick boundary after the anchor, so the
 * interrupts stay in phase with the accounting.
 */
static void stimer_tick_rearm_boundary(void) {
    uint32_t into  = stimer_counter() - s_tick_anchor;
    uint32_t delta = (into >= s_tick_period) ? 1u : (s_tick_period - into);
    stimer_arm(&STIMER->SCMPR1, delta);
}

#if !TIKU_BOARD_STIMER_XTAL
/**
 * @brief Move the STIMER from TIMER0 to the crystal once it counts at its
 *        rate.
 *
 * For the tick's ISR, before it credits the elapsed ticks.  A check that is
 * due selects the crystal and times it: the crystal stays and TIMER0 stops,
 * or TIMER0 is selected again and the next check waits twice as long.
 *
 * @note The anchor moves back by the TIMER0 periods the check took, so the
 *       kernel clock loses none of them.
 */
static void stimer_xtal_seek(void) {
    uint32_t stcfg, xtalctrl, into, spent;

    if (s_xtal_tries == 0u || (int32_t)(stimer_counter() - s_xtal_due) < 0) {
        return;
    }
    stcfg = STIMER->STCFG;
    if ((stcfg & 0xFu) != STIMER_CLKSEL_TIMER0) {
        return;                         /* on the LFRC: at a later tick */
    }
    xtalctrl = MCUCTRL->XTALCTRL;
    into = stimer_counter() - s_tick_anchor;
    stimer_xtal_enable();
    STIMER->STCFG = (stcfg & ~0xFu) | STIMER_CLKSEL_XTAL_32KHZ;
    if (stimer_xtal_counts(&spent)) {
        s_clksel_awake = STIMER_CLKSEL_XTAL_32KHZ;
        s_xtal_tries = 0u;
        TIMER->CTRL0 = 0u;
        tiku_cpu_ambiq_clock_fault_set(0);
    } else {
        STIMER->STCFG = stcfg;
        MCUCTRL->XTALCTRL = xtalctrl;   /* as the check found it */
        s_xtal_tries--;
        s_xtal_wait <<= 1;
    }
    s_tick_anchor = stimer_counter() - (into + spent);
    s_xtal_due    = stimer_counter() + s_xtal_wait;
}
#endif

void tiku_htimer_arch_init(void) {
    /* The STIMER keeps the awake clock in use.  COMPAREBEN stays set:
     * tiku_clock_arch_init() runs first and armed the kernel tick on
     * compare B. */
    stimer_awake_clock_enable();

    STIMER->STCFG     = STIMER_CLKSEL_AWAKE |
                        STIMER_COMPAREAEN | STIMER_COMPAREBEN;
    /* COMPAREA stays masked in STMINTEN until a schedule, so a stale SCMPR0
     * match cannot fire first. */
    STIMER->STMINTCLR = STIMER_INT_COMPAREA;
    s_last_cmpr = stimer_counter();

    NVIC_ISER[AMBIQ_IRQ_STIMER_CMPR0 >> 5] = (1u << (AMBIQ_IRQ_STIMER_CMPR0 & 31u));
}

void tiku_htimer_arch_schedule(tiku_htimer_clock_t t) {
    uint32_t snap0 = stimer_counter();
    /* A target behind the counter wraps to up to 65535 counts ahead, 2 s on
     * the crystal. */
    uint32_t delta = (uint32_t)(uint16_t)((uint16_t)t - (uint16_t)snap0);
    uint32_t primask, cur, guard, adj;

    if (delta == 0u) {
        delta = 1u;   /* never schedule a zero delta */
    }

    __asm__ volatile ("mrs %0, primask" : "=r" (primask));
    __asm__ volatile ("cpsid i" ::: "memory");

    /* Space this compare write from the previous one, as stimer_arm() does. */
    guard = 1000000u;
    do {
        cur = stimer_counter();
        if ((cur != s_last_cmpr) && (cur != (s_last_cmpr + 1u))) {
            break;
        }
    } while (--guard);

    /* 3 counts cover the 2-count COMPARE write latency and the 1-count
     * interrupt delay; cur - snap0 is the time spent since the snapshot. */
    adj   = 3u + (cur - snap0);
    delta = (delta > adj) ? (delta - adj) : 1u;

    STIMER->SCMPR0    = delta;          /* DELTA; hardware adds the counter */
    s_last_cmpr       = stimer_counter();
    /* OR-ed, so the kernel tick's COMPAREB enable stays set. */
    STIMER->STMINTEN |= STIMER_INT_COMPAREA;

    if ((primask & 1u) == 0u) {
        __asm__ volatile ("cpsie i" ::: "memory");
    }
}

tiku_htimer_clock_t tiku_htimer_arch_now(void) {
    /* The low 16 bits of the voted 32-bit counter.  A count is 1/32768 s on
     * the crystal, about 1/900 s while tiku_ambiq_stimer_reclock() has the
     * LFRC selected. */
    return (tiku_htimer_clock_t)(stimer_counter() & 0xFFFFu);
}

/**
 * @brief STIMER compare-0 ISR (vector slot 16+32 in tiku_crt_early.c)
 *
 * Clears the COMPAREA pending flag and calls tiku_htimer_run_next().  During a
 * tickless stretch the kernel clock is resynced first, so a callback reading
 * tiku_clock_time() never sees a value stale by the stretch length.
 */
void tiku_ambiq_stimer_cmpr0_isr(void) {
    STIMER->STMINTCLR = STIMER_INT_COMPAREA;
    if (s_stretched) {
        stimer_tick_account();
    }
    tiku_htimer_run_next();
}

/**
 * @brief Start the always-on periodic kernel tick on STIMER compare-B (IRQ 33).
 *
 * Called once from tiku_clock_arch_init(), which runs before the htimer init,
 * so it does the full STIMER bring-up: awake clock chosen and running,
 * compare-B armed one period ahead, COMPAREB unmasked, NVIC IRQ 33 enabled.
 *
 * @param period_counts  STIMER counts per kernel tick (32768 / tick rate)
 */
void tiku_ambiq_stimer_tick_start(uint32_t period_counts) {
    s_tick_period = period_counts ? period_counts : 1u;
    s_tick_rate_hz = 32768u / s_tick_period;      /* tick_start runs on XTAL */
    if (s_tick_rate_hz == 0u) { s_tick_rate_hz = 1u; }

    stimer_awake_clock_find();
    STIMER->STCFG     = STIMER_CLKSEL_AWAKE |
                        STIMER_COMPAREAEN | STIMER_COMPAREBEN;
    STIMER->STMINTCLR = STIMER_INT_COMPAREA | STIMER_INT_COMPAREB;
    s_last_cmpr   = stimer_counter();
    s_tick_anchor = stimer_counter();   /* tick boundary 0 = right now */
    s_stretched   = 0u;

    stimer_arm(&STIMER->SCMPR1, s_tick_period);
    STIMER->STMINTEN |= STIMER_INT_COMPAREB;

    NVIC_ISER[AMBIQ_IRQ_STIMER_CMPR1 >> 5] = (1u << (AMBIQ_IRQ_STIMER_CMPR1 & 31u));
}

/**
 * @brief STIMER compare-1 ISR (vector slot 16+33) -- the periodic kernel tick.
 *
 * A board that looks for its crystal first makes a check that is due.  Then
 * clears the COMPAREB flag, credits every whole tick elapsed since the anchor,
 * closes any stretch window and re-arms compare-B at the next tick boundary.
 */
void tiku_ambiq_stimer_cmpr1_isr(void) {
#if !TIKU_BOARD_STIMER_XTAL
    stimer_xtal_seek();
#endif
    STIMER->STMINTCLR = STIMER_INT_COMPAREB;
    stimer_tick_account();
    s_stretched = 0u;
    stimer_tick_rearm_boundary();
}

/*---------------------------------------------------------------------------*/
/* TIMEBASE RECLOCK -- deep sleep support                                    */
/*---------------------------------------------------------------------------*/

/**
 * @brief Bounded check that the STIMER counter is actually advancing.
 *
 * The reclock and the tickless stretch call it before relying on the
 * timebase.  Exits as soon as the counter moves; the bound covers several
 * counts even at the ~900 Hz LFRC rate.
 *
 * @return 1 if the counter advanced, 0 if it is frozen
 */
static int stimer_verify_counting(void) {
    uint32_t c0 = stimer_counter();
    uint32_t spin = 4000000u;
    while (stimer_counter() == c0 && --spin != 0u) { }
    return stimer_counter() != c0;
}

/* The trace enable and the DWT cycle counter; a host model defines its own. */
#ifndef TIKU_AMBIQ_DEMCR_PTR
#define TIKU_AMBIQ_DEMCR_PTR   ((volatile uint32_t *)0xE000EDFCUL)
#define TIKU_AMBIQ_DWTCTL_PTR  ((volatile uint32_t *)0xE0001000UL)
#define TIKU_AMBIQ_CYCCNT_PTR  ((volatile uint32_t *)0xE0001004UL)
#endif

/**
 * @brief Measure the actual LFRC rate against the DWT cycle counter.
 *
 * The datasheet gives the LFRC as "approximately 900 Hz (uncalibrated)".
 * Times 4 LFRC counts against DWT CYCCNT at the known core clock, enabling
 * TRCENA/CYCCNT for the measurement and restoring both.
 *
 * @return measured Hz, or 900 when the result is outside 500..2000 Hz
 */
static uint32_t stimer_lfrc_calibrate(void) {
    volatile uint32_t *demcr  = TIKU_AMBIQ_DEMCR_PTR;
    volatile uint32_t *dwtctl = TIKU_AMBIQ_DWTCTL_PTR;
    volatile uint32_t *cyccnt = TIKU_AMBIQ_CYCCNT_PTR;
    uint32_t demcr0 = *demcr, ctl0 = *dwtctl;
    uint32_t c0, cyc0, cyc1, hz, spin;
    unsigned long core = tiku_cpu_ambiq_clock_get_hz();

    *demcr |= (1u << 24);            /* TRCENA   */
    *dwtctl |= 1u;                   /* CYCCNTENA */

    spin = 8000000u;                                 /* edge-align */
    c0 = stimer_counter();
    while (stimer_counter() == c0 && --spin != 0u) { }
    cyc0 = *cyccnt;
    c0 = stimer_counter();
    spin = 32000000u;                                /* 4 counts ~ 4.4 ms */
    while ((uint32_t)(stimer_counter() - c0) < 4u && --spin != 0u) { }
    cyc1 = *cyccnt;

    *dwtctl = ctl0;
    *demcr  = demcr0;

    hz = (cyc1 != cyc0)
             ? (uint32_t)(((uint64_t)core * 4u) / (uint32_t)(cyc1 - cyc0))
             : 0u;
    if (hz < 500u || hz > 2000u) {
        hz = 900u;                   /* implausible measurement: use nominal */
    }
    return hz;
}

uint32_t tiku_ambiq_stimer_reclock(int use_lfrc) {
    uint32_t primask, hz, old_clksel;
    uint32_t clksel = use_lfrc ? 6u /* LFRC_NOMINAL */
                               : STIMER_CLKSEL_AWAKE;

    if (s_stretched) {
        return 0u;
    }

    __asm__ volatile ("mrs %0, primask" : "=r" (primask));
    __asm__ volatile ("cpsid i" ::: "memory");

    stimer_tick_account();                 /* settle time at the old rate */

    /* The XTALSWE override does not survive SLEEPDEEP without a debugger
     * attached, so a return to the crystal sets it again. */
    if (!use_lfrc) {
        stimer_awake_clock_enable();       /* re-assert the SWE override  */
    }
    old_clksel = STIMER->STCFG & 0xFu;
    STIMER->STCFG = (STIMER->STCFG & ~0xFu) | clksel;

    if (!stimer_verify_counting()) {
        STIMER->STCFG = (STIMER->STCFG & ~0xFu) | old_clksel;
        (void)stimer_verify_counting();
        if ((primask & 1u) == 0u) {
            __asm__ volatile ("cpsie i" ::: "memory");
        }
        return 0u;
    }

    hz = use_lfrc ? stimer_lfrc_calibrate() : 32768u;

    s_stimer_hz   = hz;
    /* Rounded to the nearest count: on the LFRC hz / rate is not a whole
     * number (6.91 counts at 884 Hz and 128 ticks/s, which rounds to 7).
     * On the crystal the period is exact (32768/128). */
    s_tick_period = (hz + s_tick_rate_hz / 2u) / s_tick_rate_hz;
    if (s_tick_period == 0u) { s_tick_period = 1u; }
    s_tick_anchor = stimer_counter();
    /* The verify above took >= 1 count of the new clock since the last
     * compare write, so the inter-write spacing is already met; s_last_cmpr
     * is back-dated so the re-arm does not spin a full count. */
    s_last_cmpr   = s_tick_anchor - 2u;
    stimer_tick_rearm_boundary();

    if ((primask & 1u) == 0u) {
        __asm__ volatile ("cpsie i" ::: "memory");
    }
    return hz;
}

uint32_t tiku_ambiq_stimer_rate_hz(void) {
    return s_stimer_hz;
}

/*---------------------------------------------------------------------------*/
/* TICKLESS IDLE                                                             */
/*---------------------------------------------------------------------------*/

void tiku_ambiq_tickless_until(uint32_t count) {
    s_until = count;
    s_until_set = 1u;
}

int tiku_clock_tickless_begin(tiku_clock_time_t ticks_ahead) {
    uint32_t now, into, span, delta;

    /* On a stopped timebase the far compare never fires and a stretched
     * sleep has no alarm; the crystal can stop under SLEEPDEEP.  So no
     * stretch opens unless the counter is seen moving, which costs about
     * one timebase count (~30 us on the crystal); the caller then keeps
     * the per-tick cadence. */
    if (!stimer_verify_counting()) {
        return 0;
    }

    /* No ticks are credited here: a credit posts the timer poll
     * (sched_notify) after the scheduler checked has_pending, and the WFI
     * then sleeps on queued work.  The target is
     * anchor-relative: ticks_ahead counts from the last accounted tick,
     * and the deadline is anchor + ticks_ahead * period in counts.  If a
     * boundary has passed, its compare-B interrupt is already pending
     * (interrupts are masked in the scheduler's idle section), the WFI
     * returns at once, and tiku_clock_tickless_end() credits it. */
    now   = stimer_counter();
    into  = now - s_tick_anchor;
    span  = (uint32_t)ticks_ahead * s_tick_period;
    delta = (span > into) ? (span - into) : 1u;        /* to the target */
    if (s_until_set != 0u) {
        uint32_t left = s_until - now;

        if (left == 0u || left > 0x7FFFFFFFu) {
            s_until_set = 0u;
        } else if (left < delta) {
            delta = left;
        }
    }

    s_stretched = 1u;
    stimer_arm(&STIMER->SCMPR1, delta);
    return 1;
}

void tiku_clock_tickless_end(void) {
    /* s_stretched is clear when the stretched compare fired: its ISR has
     * credited the ticks and re-armed the cadence. */
    if (!s_stretched) {
        return;
    }
    s_stretched = 0u;
    stimer_tick_account();
    stimer_tick_rearm_boundary();
}

int tiku_clock_tickless_available(void) {
    return 1;
}
