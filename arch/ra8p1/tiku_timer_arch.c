/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_timer_arch.c - RA8P1 kernel clock on SysTick.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_timer_arch.h"
#include "tiku_ra8p1_regs.h"
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_cpu_common.h"

#include <hal/tiku_clock_hal.h>

#ifndef TIKU_MINIMAL
#include <kernel/scheduler/tiku_sched.h>
#include "tiku_cpu_watchdog_arch.h"
#endif

#if (TIKU_RA8P1_SYSTICK_REFCLK + 0)
#define SYSTICK_CTRL (RA8P1_SYST_CSR_TICKINT | RA8P1_SYST_CSR_ENABLE)
#else
#define SYSTICK_CTRL (RA8P1_SYST_CSR_CLKSOURCE | RA8P1_SYST_CSR_TICKINT | \
                      RA8P1_SYST_CSR_ENABLE)
#endif

/** @brief Monotonic tick counter, advanced by the SysTick exception. */
static volatile tiku_clock_arch_time_t clock_ticks;
static volatile uint32_t clock_epochs;
static uint64_t clock_usec_floor;

/** @brief Reload in SysTick, which fine() uses to invert the down-counter. */
static uint32_t clock_reload = TIKU_CLOCK_ARCH_INTERVAL;

/**
 * @brief Right-shift applied to the sub-tick count.
 *
 * The HAL types fine() as unsigned short, and the reload grows with the
 * clock: 62500 at 8 MHz fits in 16 bits, 1875000 at 240 MHz does not.  The
 * shift keeps the count in range at reduced resolution.
 */
static uint8_t clock_fine_shift;

/**
 * @brief Smallest shift that brings @p reload inside 16 bits.
 *
 * @param reload  SysTick reload value
 * @return Shift to apply to sub-tick counts
 */
static uint8_t fine_shift_for(uint32_t reload)
{
    uint8_t sh = 0U;

    while ((reload >> sh) > 0xFFFFUL && sh < 24U) {
        sh++;
    }
    return sh;
}

/** @brief Start SysTick with @p reload counts per tick. */
static void systick_arm(uint32_t reload)
{
    TIKU_REG32(RA8P1_SYST_CSR) = 0UL;
    clock_reload = reload;
    clock_fine_shift = fine_shift_for(reload);
    TIKU_REG32(RA8P1_SYST_RVR) = reload - 1UL;
    TIKU_REG32(RA8P1_SYST_CVR) = 0UL;
    TIKU_REG32(RA8P1_SYST_CSR) = SYSTICK_CTRL;
}

void tiku_clock_arch_init(void)
{
#if (TIKU_RA8P1_SYSTICK_REFCLK + 0)
    /* SysTick counts MOCO/8. Measure MOCO over 8192 crystal cycles. */
    uint16_t count = 0U;
    if (TIKU_REG8(RA8P1_OSCSF) & RA8P1_OSCSF_MOSCSF) {
        count = tiku_cpu_ra8p1_cac_measure(RA8P1_CAC_CLK_MOCO,
                                          RA8P1_CAC_CLK_MAIN, 3U);
    }
    const unsigned long hz = count == 0U ? TIKU_RA8P1_MOCO_HZ / 8UL :
        (unsigned long)((uint64_t)count * TIKU_BOARD_MOSC_HZ / (8192UL * 8UL));
#else
    const unsigned long hz = tiku_cpu_ra8p1_clock_get_hz();
#endif
    unsigned long reload = hz / (unsigned long)TIKU_CLOCK_ARCH_SECOND;

    if (reload == 0UL || reload > 0x01000000UL) {
        reload = TIKU_CLOCK_ARCH_INTERVAL;
    }

    clock_ticks = 0UL;
    clock_epochs = 0U;
    clock_usec_floor = 0U;
    systick_arm((uint32_t)reload);
}

int tiku_ra8p1_clock_arch_retune(unsigned long iclk_hz)
{
#if (TIKU_RA8P1_SYSTICK_REFCLK + 0)
    (void)iclk_hz;
#else
    unsigned long reload = iclk_hz / (unsigned long)TIKU_CLOCK_ARCH_SECOND;

    /* SysTick's reload is 24 bits; a reload that does not fit is refused and
     * the tick is left as it was. */
    if (reload == 0UL || reload > 0x01000000UL) {
        return -1;
    }

    systick_arm((uint32_t)reload);
#endif
    return 0;
}

tiku_clock_arch_time_t tiku_clock_arch_time(void)
{
    return clock_ticks;
}

uint64_t tiku_clock_arch_usec(void)
{
    uint32_t primask;
    __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) :: "memory");
    uint64_t tick = ((uint64_t)clock_epochs << 32) | (uint32_t)clock_ticks;
    uint32_t counter = TIKU_REG32(RA8P1_SYST_CVR) & 0x00ffffffUL;
    uint32_t cycles = counter && counter < clock_reload ? clock_reload - counter : 0U;
    uint64_t now = (tick * 1000000U + (uint64_t)cycles * 1000000U / clock_reload) /
                   TIKU_CLOCK_ARCH_SECOND;
    if (now > clock_usec_floor) clock_usec_floor = now;
    now = clock_usec_floor;
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
    return now;
}

int tiku_ra8p1_clock_arch_running(void)
{
    return (TIKU_REG32(RA8P1_SYST_CSR) &
            (RA8P1_SYST_CSR_ENABLE | RA8P1_SYST_CSR_TICKINT)) ==
           (RA8P1_SYST_CSR_ENABLE | RA8P1_SYST_CSR_TICKINT);
}

unsigned short tiku_clock_arch_fine(void)
{
    /* SysTick counts down, so the elapsed count is the reload minus CVR. */
    uint32_t cvr = TIKU_REG32(RA8P1_SYST_CVR) & 0x00FFFFFFUL;
    return (unsigned short)((clock_reload - cvr) >> clock_fine_shift);
}

unsigned long tiku_clock_arch_seconds(void)
{
    return (unsigned long)(clock_ticks / (tiku_clock_arch_time_t)
                           TIKU_CLOCK_ARCH_SECOND);
}

int tiku_clock_arch_fine_max(void)
{
    return (int)(clock_reload >> clock_fine_shift);
}

unsigned char tiku_clock_arch_fault(void)
{
    /* SysTick has no clock-failure flag. */
    return TIKU_CLOCK_ARCH_FAULT_NONE;
}

uint32_t tiku_ra8p1_clock_arch_fine_hz(void)
{
    return (uint32_t)((unsigned long)TIKU_CLOCK_ARCH_SECOND *
                      (clock_reload >> clock_fine_shift));
}

void tiku_clock_arch_wait(tiku_clock_arch_time_t t)
{
    /* t is a duration in ticks, as the kernel contract defines it. */
    tiku_clock_arch_time_t target = clock_ticks + t;
    uint32_t primask;

    /*
     * With PRIMASK set the tick ISR cannot run and the counter never moves,
     * though a pending SysTick still ends each WFI.  Early boot holds
     * interrupts off, so with PRIMASK set or the tick stopped the wait is a
     * calibrated spin.
     */
    __asm__ volatile ("mrs %0, primask" : "=r" (primask));
    if (primask != 0UL || !tiku_ra8p1_clock_arch_running()) {
        while (t-- != 0U) {
            tiku_cpu_ra8p1_delay_us(1000000UL /
                                    (unsigned long)TIKU_CLOCK_ARCH_SECOND);
        }
        return;
    }

    while ((long)(target - clock_ticks) > 0) {
        /* Only the tick ISR advances the counter, so the core sleeps between
         * ticks, through the arch entry point: above 240 MHz, sleeping needs
         * the divider step-down done there. */
        tiku_cpu_boot_ra8p1_power_wfi_enter();
    }
}

void tiku_clock_arch_delay(unsigned int i)
{
    while (i-- != 0U) {
        __asm__ volatile ("nop");
    }
}

/**
 * @brief SysTick exception: advance the tick, feed an IWDT the caller has
 *        turned off, and wake the scheduler.
 *
 * Expired timers dispatch only after tiku_sched_notify().
 */
void tiku_ra8p1_systick_handler(void)
{
    clock_ticks++;
    if ((uint32_t)clock_ticks == 0U) clock_epochs++;
#ifndef TIKU_MINIMAL
    tiku_cpu_ra8p1_watchdog_tick_arch();
    tiku_sched_notify();
#endif
}
