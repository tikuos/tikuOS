/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_timer_arch.c - nRF54L system tick (GRTC, tickless-capable; TIMER10).
 *
 * The GRTC's 1 MHz SYSCOUNTER runs in the always-on domain, so the tick
 * survives deep sleep and tickless idle can stretch to the next deadline.
 * 1 MHz / 128 is fractional; accounting uses half-counts, 15625 per tick.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_timer_arch.h"
#include <arch/nordic/tiku_nordic_mdk.h>
#include <arch/nordic/tiku_nordic_core.h>
#include <arch/nordic/tiku_cpu_common.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/timers/tiku_clock.h>   /* tiku_clock_time_t, tickless decls */
#include <kernel/cpu/tiku_hang.h>       /* tiku_hang_tick, per-tick check    */
#include <stdint.h>

/* Tick source selection: GRTC by default, TIMER10 on request. */
#if defined(TIKU_NORDIC_TICK_TIMER10)
#define TIKU_NORDIC_TICK_GRTC   0
#else
#define TIKU_NORDIC_TICK_GRTC   1
#endif

/** @brief Tick counter, incremented by the tick ISR / tickless accounting. */
static volatile tiku_clock_arch_time_t g_ticks   = 0UL;
/** @brief Seconds counter (tracks second-boundaries; RTC-settable offset). */
static volatile unsigned long          g_seconds = 0UL;

#if TIKU_NORDIC_TICK_GRTC
/*===========================================================================*/
/* GRTC TICK (DEFAULT), TICKLESS-CAPABLE                                     */
/*===========================================================================*/

#define TIKU_GRTC             NRF_GRTC_S
#define TIKU_GRTC_IRQN        226            /* GRTC_0_IRQn (MDK enum)        */
#define TIKU_GRTC_TICK_CC     0              /* compare channel for the tick  */
#define TIKU_GRTC_CAP_TICK    2              /* capture channel, accounting   */
#define TIKU_GRTC_CAP_FINE    1              /* capture channel for fine()    */
#define TIKU_GRTC_ALARM_CC    3              /* compare channel for the alarm */
#define TIKU_GRTC_HZ          1000000UL      /* SYSCOUNTER counts at 1 MHz    */
/* Half-counts per tick: 2 * 1 MHz / 128 = 15625 (integer, exact 128 Hz). */
#define TIKU_GRTC_STEP_HALF   (2UL * TIKU_GRTC_HZ / TIKU_CLOCK_ARCH_SECOND)
#define TIKU_GRTC_CCEN_ENABLE 1UL
#define TIKU_GRTC_MODE_AUTOEN   (1UL << 0)   /* active while a CPU is awake   */
#define TIKU_GRTC_MODE_SYSCNTEN (1UL << 1)   /* MODE.SYSCOUNTEREN             */

/** @brief SYSCOUNTER count (x2) at the last accounted tick boundary. */
static volatile uint64_t s_anchor_half;
/** @brief Non-zero while a tickless stretch window is open. */
static volatile uint8_t  s_stretched;

/** @brief Atomically snapshot the 52-bit SYSCOUNTER via a capture channel. */
static uint64_t grtc_syscounter(uint8_t cap_ch)
{
    uint32_t lo, hi;

    TIKU_GRTC->TASKS_CAPTURE[cap_ch] = 1UL;   /* atomic snapshot into CC[ch]  */
    lo = TIKU_GRTC->CC[cap_ch].CCL;
    hi = TIKU_GRTC->CC[cap_ch].CCH;
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

/**
 * @brief Credit whole ticks elapsed since the anchor; return how many.
 *
 * Reads the live SYSCOUNTER, computes the whole ticks since s_anchor_half in
 * one 64-bit divide -- O(1) whether 1 tick or thousands elapsed -- and advances
 * g_ticks, g_seconds and the anchor by exactly that many.
 *
 * @note Never reentrant: called only from the ISR, or from tickless code with
 *       IRQs masked.
 */
static uint32_t grtc_account(void)
{
    uint64_t now_half = grtc_syscounter(TIKU_GRTC_CAP_TICK) << 1;
    uint64_t elapsed  = now_half - s_anchor_half;   /* wrap-safe (52-bit ctr) */
    uint32_t n;
    tiku_clock_arch_time_t old;

    if ((int64_t)elapsed < (int64_t)TIKU_GRTC_STEP_HALF) {
        return 0u;                                  /* less than one tick     */
    }
    n   = (uint32_t)(elapsed / TIKU_GRTC_STEP_HALF);
    old = g_ticks;
    g_ticks += (tiku_clock_arch_time_t)n;
    /* Add the seconds crossed; a recompute would drop a set_seconds base. */
    g_seconds += (unsigned long)((g_ticks / TIKU_CLOCK_ARCH_SECOND) -
                                 (old / TIKU_CLOCK_ARCH_SECOND));
    s_anchor_half += (uint64_t)n * TIKU_GRTC_STEP_HALF;
    return n;
}

/**
 * @brief Arm CC0 at the next (immediate) tick boundary after the anchor.
 *
 * The half-count boundary is rounded up to whole counts: rounded down, the
 * compare fires half a count early, grtc_account() can credit no tick, and
 * the ISR re-arms a compare already in the past, which fires again.
 */
static void grtc_rearm_immediate(void)
{
    uint64_t next = (s_anchor_half + TIKU_GRTC_STEP_HALF + 1u) >> 1; /* counts */

    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCL  = (uint32_t)next;
    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCH  = (uint32_t)(next >> 32);
    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCEN = TIKU_GRTC_CCEN_ENABLE;
}

void tiku_clock_arch_init(void)
{
    uint64_t now;
    uint32_t old_mode;

    g_ticks     = 0UL;
    g_seconds   = 0UL;
    s_stretched = 0u;

    /* Keep SYSCOUNTER active whenever the CPU is awake.  TASKS_CAPTURE is not
     * functional while SYSCOUNTER is in its automatic low-power sleep state;
     * without AUTOEN, accounting reads could therefore return the previous
     * capture even during an awake busy-delay.  AUTOEN still lets GRTC use its
     * LF-timer sleep path while all CPUs are in WFI, preserving tickless power.
     * The boot ROM normally enables SYSCOUNTER; it is started here if not. */
    old_mode = TIKU_GRTC->MODE;
    TIKU_GRTC->MODE = old_mode | TIKU_GRTC_MODE_AUTOEN |
                      TIKU_GRTC_MODE_SYSCNTEN;
    if ((old_mode & TIKU_GRTC_MODE_SYSCNTEN) == 0UL) {
        TIKU_GRTC->TASKS_START = 1UL;
    }

    now = grtc_syscounter(TIKU_GRTC_CAP_TICK);
    s_anchor_half = now << 1;

    /* The GRTC keeps its state over a reset of the CPU: an alarm the last
     * run left armed is disarmed. */
    tiku_nordic_grtc_alarm(0u, (void (*)(void))0);

    /* Disarm + clear the tick channel, then arm it at the next boundary. */
    TIKU_GRTC->INTENCLR0 = (1UL << TIKU_GRTC_TICK_CC);
    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCEN = 0UL;
    TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_TICK_CC] = 0UL;
    grtc_rearm_immediate();
    TIKU_GRTC->INTENSET0 = (1UL << TIKU_GRTC_TICK_CC);

    /* IRQs are still globally masked (reset handler ran cpsid i); the scheduler
     * unmasks at the top of its loop, so the first tick cannot fire early. */
    tiku_nordic_nvic_clear_pending(TIKU_GRTC_IRQN);
    tiku_nordic_nvic_set_priority(TIKU_GRTC_IRQN, 3u);
    tiku_nordic_nvic_enable(TIKU_GRTC_IRQN);
}

/** @brief The alarm's call, 0 while none is armed. */
static void (*volatile grtc_alarm_fn)(void);

/* SYSCOUNTERH's flags: not ready for a read yet, as after a wake, and the
 * low word wrapped between the two reads. */
#define TIKU_GRTC_SYSCOUNTERH_BUSY      (1UL << 30)
#define TIKU_GRTC_SYSCOUNTERH_OVERFLOW  (1UL << 31)

uint64_t tiku_nordic_grtc_now(void)
{
    uint32_t lo, hi, spin = 100000u;

    /* A capture just after a wake returns the count the SYSCOUNTER slept
     * at, up to a tick period old.  This read keeps it active and waits out
     * BUSY, which the counter shows until it runs again. */
    TIKU_GRTC->SYSCOUNTER[0].ACTIVE = 1UL;
    do {
        lo = TIKU_GRTC->SYSCOUNTER[0].SYSCOUNTERL;
        hi = TIKU_GRTC->SYSCOUNTER[0].SYSCOUNTERH;
    } while ((hi & (TIKU_GRTC_SYSCOUNTERH_BUSY |
                    TIKU_GRTC_SYSCOUNTERH_OVERFLOW)) != 0UL && --spin != 0u);
    TIKU_GRTC->SYSCOUNTER[0].ACTIVE = 0UL;
    return ((uint64_t)(hi & 0xFFFFFUL) << 32) | (uint64_t)lo;
}

int tiku_nordic_grtc_alarm_available(void)
{
    return 1;
}

int tiku_nordic_grtc_due_within(uint32_t us)
{
    uint64_t now, at;
    uint8_t  ch[2] = { TIKU_GRTC_TICK_CC, TIKU_GRTC_ALARM_CC };
    uint32_t i, lo, hi;

    /* One read, no wait: the caller has interrupts masked.  A counter still
     * busy after a wake counts as a compare due, and the caller's next pass
     * asks again. */
    lo = TIKU_GRTC->SYSCOUNTER[0].SYSCOUNTERL;
    hi = TIKU_GRTC->SYSCOUNTER[0].SYSCOUNTERH;
    if ((hi & (TIKU_GRTC_SYSCOUNTERH_BUSY |
               TIKU_GRTC_SYSCOUNTERH_OVERFLOW)) != 0UL) {
        return 1;
    }
    now = ((uint64_t)(hi & 0xFFFFFUL) << 32) | (uint64_t)lo;
    for (i = 0u; i < 2u; i++) {
        if (TIKU_GRTC->CC[ch[i]].CCEN != 0UL) {
            at = ((uint64_t)TIKU_GRTC->CC[ch[i]].CCH << 32) |
                 (uint64_t)TIKU_GRTC->CC[ch[i]].CCL;
            if ((int64_t)(at - now) < (int64_t)us) {
                return 1;
            }
        }
    }
    return 0;
}

void tiku_nordic_grtc_alarm(uint64_t at, void (*fn)(void))
{
    TIKU_GRTC->INTENCLR0 = (1UL << TIKU_GRTC_ALARM_CC);
    TIKU_GRTC->CC[TIKU_GRTC_ALARM_CC].CCEN = 0UL;
    TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_ALARM_CC] = 0UL;
    grtc_alarm_fn = fn;
    if (fn != (void (*)(void))0) {
        TIKU_GRTC->CC[TIKU_GRTC_ALARM_CC].CCL  = (uint32_t)at;
        TIKU_GRTC->CC[TIKU_GRTC_ALARM_CC].CCH  = (uint32_t)(at >> 32);
        TIKU_GRTC->CC[TIKU_GRTC_ALARM_CC].CCEN = TIKU_GRTC_CCEN_ENABLE;
        TIKU_GRTC->INTENSET0 = (1UL << TIKU_GRTC_ALARM_CC);
    }
}

/**
 * @brief GRTC ISR: for COMPARE0 credit elapsed ticks, re-arm and wake the
 *        poll; for the alarm's compare, disarm it and make its call.
 *
 * Overrides the weak alias installed by the crt vector table (IRQn 226).
 */
void tiku_nordic_grtc_isr(void)
{
    if (TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_ALARM_CC] != 0UL) {
        void (*fn)(void) = grtc_alarm_fn;

        tiku_nordic_grtc_alarm(0u, (void (*)(void))0);
        (void)TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_ALARM_CC];  /* flush clear */
        if (fn != (void (*)(void))0) {
            fn();
        }
    }
    if (TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_TICK_CC] != 0UL) {
        uint32_t n;

        TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_TICK_CC] = 0UL;
        (void)TIKU_GRTC->EVENTS_COMPARE[TIKU_GRTC_TICK_CC];   /* flush clear */

        n = grtc_account();
        grtc_rearm_immediate();
        tiku_hang_tick();               /* per-tick wedge check (idle = NULL) */
        if (n != 0u) {
            tiku_sched_notify();
        }
    }
}

unsigned short tiku_clock_arch_fine(void)
{
    uint32_t now, base, pos, span;
    uint64_t anchor;
    uint32_t primask;

    /* s_anchor_half is a 64-bit value updated by the GRTC ISR; snapshot it
     * (and the matching syscounter) with interrupts masked, so the two LDRs
     * of the 64-bit load cannot tear against a mid-read ISR update. */
    __asm__ volatile ("mrs %0, primask" : "=r" (primask));
    __asm__ volatile ("cpsid i" ::: "memory");
    anchor = s_anchor_half;
    now    = (uint32_t)grtc_syscounter(TIKU_GRTC_CAP_FINE);
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");

    base = (uint32_t)(anchor >> 1);                    /* current boundary    */
    pos  = now - base;                                /* counts into the tick */
    span = (uint32_t)(TIKU_GRTC_STEP_HALF >> 1) + 1u;  /* ~7813 */

    if (pos >= span) {
        pos = span - 1u;                               /* clamp (best-effort) */
    }
    return (unsigned short)((pos * 0xFFFFUL) / span);
}

/*---------------------------------------------------------------------------*/
/* TICKLESS BACKEND                                                          */
/*---------------------------------------------------------------------------*/
/* Strong overrides of the weak defaults in tiku_clock.c.  Building with
 * -DTIKU_NORDIC_NO_TICKLESS leaves the defaults: one wake per tick. */
#if !defined(TIKU_NORDIC_NO_TICKLESS)

int tiku_clock_tickless_begin(tiku_clock_time_t ticks_ahead)
{
    /* GRTC CC0 moves to the boundary ticks_ahead ticks past the anchor, and
     * the call always returns 1.  g_ticks stays at the anchor;
     * tiku_clock_tickless_end() credits the elapsed ticks. */
    uint64_t target_half = s_anchor_half +
                           (uint64_t)ticks_ahead * TIKU_GRTC_STEP_HALF;
    uint64_t target      = (target_half + 1u) >> 1;  /* rounded up, as above */

    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCL  = (uint32_t)target;
    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCH  = (uint32_t)(target >> 32);
    TIKU_GRTC->CC[TIKU_GRTC_TICK_CC].CCEN = TIKU_GRTC_CCEN_ENABLE;

    s_stretched = 1u;
    return 1;
}

void tiku_clock_tickless_end(void)
{
    uint32_t n;

    if (!s_stretched) {
        return;
    }
    s_stretched = 0u;

    n = grtc_account();
    /* Re-arming CC0 at the next boundary cancels the far compare, so an
     * early non-tick wake leaves no stale deadline armed. */
    grtc_rearm_immediate();
    if (n != 0u) {
        tiku_sched_notify();
    }
}

int tiku_clock_tickless_available(void)
{
    return 1;
}

#endif /* !TIKU_NORDIC_NO_TICKLESS */

#else /* !TIKU_NORDIC_TICK_GRTC */
/*===========================================================================*/
/* TIMER10 TICK (-DTIKU_NORDIC_TICK_TIMER10, NO TICKLESS BACKEND)            */
/*===========================================================================*/

#define TIKU_TIMER10             NRF_TIMER10_S
#define TIKU_TIMER10_IRQN        133   /* TIMER10_IRQn (MDK enum) */

/* No GRTC alarm beside this tick: the GRTC is left as the boot ROM set it. */
uint64_t tiku_nordic_grtc_now(void)
{
    return 0u;
}

int tiku_nordic_grtc_alarm_available(void)
{
    return 0;
}

int tiku_nordic_grtc_due_within(uint32_t us)
{
    (void)us;
    return 0;
}

void tiku_nordic_grtc_alarm(uint64_t at, void (*fn)(void))
{
    (void)at;
    (void)fn;
}
#define TIKU_TIMER_HZ            16000000UL
/* Counts per tick: 16 MHz / 128 Hz = 125000. */
#define TIKU_TIMER_INTERVAL      (TIKU_TIMER_HZ / TIKU_CLOCK_ARCH_SECOND)
#define TIMER_MODE_TIMER         0UL
#define TIMER_BITMODE_32BIT      3UL
#define TIMER_PRESCALER_16MHZ    1UL  /* TIMER10 PCLK is 32 MHz. */
#define TIMER_SHORTS_C0_CLEAR    (1UL << 0)
#define TIMER_INTENSET_COMPARE0  (1UL << 16)

void tiku_clock_arch_init(void)
{
    g_ticks   = 0UL;
    g_seconds = 0UL;

    TIKU_TIMER10->TASKS_STOP  = 1UL;
    TIKU_TIMER10->TASKS_CLEAR = 1UL;

    TIKU_TIMER10->MODE      = TIMER_MODE_TIMER;
    TIKU_TIMER10->BITMODE   = TIMER_BITMODE_32BIT;
    TIKU_TIMER10->PRESCALER = TIMER_PRESCALER_16MHZ;      /* 16 MHz          */
    TIKU_TIMER10->CC[0]     = TIKU_TIMER_INTERVAL;        /* 125000 => 128Hz */
    TIKU_TIMER10->SHORTS    = TIMER_SHORTS_C0_CLEAR;      /* auto-wrap       */

    TIKU_TIMER10->EVENTS_COMPARE[0] = 0UL;
    TIKU_TIMER10->INTENSET = TIMER_INTENSET_COMPARE0;

    tiku_nordic_nvic_clear_pending(TIKU_TIMER10_IRQN);
    tiku_nordic_nvic_set_priority(TIKU_TIMER10_IRQN, 3u);
    tiku_nordic_nvic_enable(TIKU_TIMER10_IRQN);

    TIKU_TIMER10->TASKS_START = 1UL;
}

/** @brief TIMER10 compare ISR (crt vector IRQn 133). */
void tiku_nordic_timer10_isr(void)
{
    if (TIKU_TIMER10->EVENTS_COMPARE[0] != 0UL) {
        TIKU_TIMER10->EVENTS_COMPARE[0] = 0UL;
        (void)TIKU_TIMER10->EVENTS_COMPARE[0];   /* read-back: flush clear */

        g_ticks++;
        if ((g_ticks % (tiku_clock_arch_time_t)TIKU_CLOCK_ARCH_SECOND) == 0UL) {
            g_seconds++;
        }
        tiku_hang_tick();
        tiku_sched_notify();
    }
}

unsigned short tiku_clock_arch_fine(void)
{
    uint32_t count;

    TIKU_TIMER10->TASKS_CAPTURE[1] = 1UL;
    count = TIKU_TIMER10->CC[1];
    if (count >= TIKU_TIMER_INTERVAL) {
        return 0xFFFFu;
    }
    return (unsigned short)((count * 0xFFFFUL) / TIKU_TIMER_INTERVAL);
}

#endif /* TIKU_NORDIC_TICK_GRTC */

/*===========================================================================*/
/* SHARED QUERIES (SOURCE-INDEPENDENT)                                       */
/*===========================================================================*/

tiku_clock_arch_time_t tiku_clock_arch_time(void)
{
    return g_ticks;
}

unsigned long tiku_clock_arch_seconds(void)
{
    return g_seconds;
}

void tiku_clock_arch_set_seconds(unsigned long sec)
{
    g_seconds = sec;
}

void tiku_clock_arch_wait(tiku_clock_arch_time_t t)
{
    /* @p t is a duration, as the kernel contract requires: spin until the
     * tick counter has advanced by @p t from now.  Wraparound-safe. */
    tiku_clock_arch_time_t target = g_ticks + t;

    while ((long)(target - g_ticks) > 0) {
        /* busy-wait for the tick ISR to advance g_ticks */
    }
}

void tiku_clock_arch_delay(unsigned int us)
{
    tiku_cpu_nordic_delay_us((uint32_t)us);
}

int tiku_clock_arch_fine_max(void)
{
    return 0xFFFF;
}

unsigned char tiku_clock_arch_fault(void)
{
    /* Always 0: the tick source (GRTC SYSCOUNTER or TIMER10) has no fallback
     * clock that would change its rate.  HFXO/PLL faults affect the UART's
     * reference, not the tick, and the /sys clock view reports them. */
    return 0;
}
