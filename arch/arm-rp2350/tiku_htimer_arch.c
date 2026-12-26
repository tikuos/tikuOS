/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_htimer_arch.c - RP2350 hardware-timer driver (TIMER0 alarm 0).
 *
 * The kernel's htimer clock is 16 bits wide, so a target is extended to 32
 * bits against the current counter.  The alarm disarms itself when it fires
 * and the ISR masks it, so each schedule fires once, a late target at once.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <kernel/timers/tiku_htimer.h>
#include <hal/tiku_cpu.h>
#include "tiku_rp2350_regs.h"
#include <stdint.h>

/** @brief Short local name for tiku_htimer_clock_t, the kernel's 16-bit
 *         (unsigned short) hardware-timer clock type. */
typedef tiku_htimer_clock_t htimer_t;

/** @brief TIMER0 alarm-0 interrupts taken since boot; the htimer tests read
 *         it to tell whether the ISR runs at all. */
volatile uint32_t tiku_htimer_arch_isr_count;

void tiku_htimer_arch_init(void) {
    /* Disarm any pre-existing ALARM0: ARMED bit 0 is write-1-to-disarm. */
    _RP2350_REG(RP2350_TIMER0_ARMED) = 0x1U;

    /* Mask the alarm 0 IRQ until something is scheduled. */
    _RP2350_REG_CLR(RP2350_TIMER0_INTE, 0x1U);

    /* Clear any latched IRQ.  INTR is write-1-to-clear; a direct write
     * clears bit 0 only. */
    _RP2350_REG(RP2350_TIMER0_INTR) = 0x1U;

    /* Enable TIMER0_IRQ_0 in the NVIC. */
    rp2350_nvic_clear_pending(RP2350_IRQ_TIMER0_0);
    rp2350_nvic_enable(RP2350_IRQ_TIMER0_0);
}

htimer_t tiku_htimer_arch_now(void) {
    /* The low 16 bits of TIMER0's 1 MHz count: one tick is 1 us, and the
     * value wraps every 65.536 ms. */
    return (htimer_t)_RP2350_REG(RP2350_TIMER0_TIMERAWL);
}

void tiku_htimer_arch_schedule(htimer_t t) {
    uint32_t now32;
    int16_t  delta16;
    uint32_t target;

    /* Masked from the counter read to the late-target check, so the ISR, and
     * a callback that schedules again, cannot run in between. */
    tiku_atomic_enter();

    /* Compose absolute 32-bit target from the kernel's 16-bit time
     * by adding the signed 16-bit delta to the current 32-bit reading. */
    now32   = _RP2350_REG(RP2350_TIMER0_TIMERAWL);
    delta16 = (int16_t)((uint16_t)t - (uint16_t)now32);
    target  = now32 + (int32_t)delta16;

    /* The Pico SDK's arming order: clear any latched IRQ, write ALARM0,
     * which arms the alarm, then unmask it in INTE.  A new ALARM0 value
     * replaces an armed one, so no disarm comes first. */
    _RP2350_REG(RP2350_TIMER0_INTR) = 0x1U;            /* W1C */
    _RP2350_REG(RP2350_TIMER0_ALARM0) = target;        /* arms */
    _RP2350_REG_SET(RP2350_TIMER0_INTE, 0x1U);         /* unmask */

    /* ALARM0 fires when TIMERAWL equals it, so an alarm still armed once the
     * count has reached its target would wait for the 32-bit wrap, about
     * 71.6 minutes.  It is disarmed and its IRQ pended instead, and the ISR
     * runs as soon as interrupts are unmasked. */
    if ((int32_t)(_RP2350_REG(RP2350_TIMER0_TIMERAWL) - target) >= 0 &&
        (_RP2350_REG(RP2350_TIMER0_ARMED) & 0x1U) != 0U) {
        _RP2350_REG(RP2350_TIMER0_ARMED) = 0x1U;       /* W1C: disarm */
        _RP2350_REG(RP2350_NVIC_ISPR0 + (RP2350_IRQ_TIMER0_0 / 32U) * 4U) =
            1U << (RP2350_IRQ_TIMER0_0 & 31U);
    }

    tiku_atomic_exit();
}

/*---------------------------------------------------------------------------*/
/* IRQ HANDLER                                                               */
/*---------------------------------------------------------------------------*/

/** @brief TIMER0 alarm-0 IRQ handler (ISR context).  Increments the
 *         diagnostic fire counter, masks and clears the alarm interrupt,
 *         then dispatches the pending htimer callback via
 *         tiku_htimer_run_next(). */
void tiku_rp2350_timer0_alarm0_isr(void) {
    tiku_htimer_arch_isr_count++;

    /* Mask and acknowledge before the callback: a callback that does not
     * reschedule leaves the alarm masked.  INTR is write-1-to-clear; a
     * direct write clears bit 0 only. */
    _RP2350_REG_CLR(RP2350_TIMER0_INTE, 0x1U);
    _RP2350_REG(RP2350_TIMER0_INTR) = 0x1U;

    tiku_htimer_run_next();
}

/*---------------------------------------------------------------------------*/
/* DIAGNOSTICS                                                               */
/*---------------------------------------------------------------------------*/

/** @brief Diagnostic: read the raw 32-bit lower word of the TIMER0
 *         free-running counter (TIMERAWL).
 * @return Current TIMERAWL register value. */
uint32_t tiku_htimer_arch_diag_timerawl(void) {
    return _RP2350_REG(RP2350_TIMER0_TIMERAWL);
}
