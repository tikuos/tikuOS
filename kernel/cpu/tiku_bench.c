/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_bench.c - portable micro-benchmark timebase.
 *
 * RP2350 and Ambiq use the DWT cycle counter when init sees it advance, and
 * the htimer otherwise, as every other port does.  Nordic stays on the
 * htimer (TIMER20) because its DWT counter stops without a debugger attached.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_bench.h"
#include <hal/tiku_cpu.h>
#include "tiku.h"
#include <kernel/timers/tiku_htimer.h>

#define TIKU_DEMCR_ADDR       0xE000EDFCUL
#define TIKU_DWT_CTRL_ADDR    0xE0001000UL
#define TIKU_DWT_CYCCNT_ADDR  0xE0001004UL
#define TIKU_DEMCR_TRCENA     (1UL << 24)
#define TIKU_DWT_CYCCNTENA    (1UL << 0)

enum tiku_bench_backend {
    TIKU_BENCH_HTIMER = 0,
    TIKU_BENCH_DWT = 1,
};

static uint8_t s_backend = TIKU_BENCH_HTIMER;

/* The core cycle counter: Ambiq's port starts it whenever a read finds it
 * off; RP2350's stays on from tiku_bench_init(). */
#if defined(PLATFORM_AMBIQ)
#include <arch/ambiq/tiku_cpu_freq_boot_arch.h>
#define BENCH_HAS_CYCLES 1
#define bench_cycles_start() ((void)0)
#define bench_cycles()       tiku_ambiq_cycles()
#elif defined(PLATFORM_RP2350)
#define BENCH_HAS_CYCLES 1
static volatile uint32_t *const s_demcr =
    (volatile uint32_t *)(uintptr_t)TIKU_DEMCR_ADDR;
static volatile uint32_t *const s_dwt_ctrl =
    (volatile uint32_t *)(uintptr_t)TIKU_DWT_CTRL_ADDR;
static volatile uint32_t *const s_dwt_cyccnt =
    (volatile uint32_t *)(uintptr_t)TIKU_DWT_CYCCNT_ADDR;
#define bench_cycles()       (*s_dwt_cyccnt)

/** @brief Start the DWT cycle counter from zero. */
static void bench_cycles_start(void)
{
    *s_demcr |= TIKU_DEMCR_TRCENA;
    *s_dwt_cyccnt = 0u;
    *s_dwt_ctrl |= TIKU_DWT_CYCCNTENA;
}
#endif

void
tiku_bench_init(void)
{
    s_backend = TIKU_BENCH_HTIMER;
#if defined(BENCH_HAS_CYCLES)
    bench_cycles_start();
    {
        uint32_t before = bench_cycles();
        __asm__ volatile ("nop\n\tnop\n\tnop\n\tnop" ::: "memory");
        if (bench_cycles() != before) {
            s_backend = TIKU_BENCH_DWT;
        }
    }
#endif
}

tiku_bench_time_t
tiku_bench_now(void)
{
#if defined(BENCH_HAS_CYCLES)
    if (s_backend == TIKU_BENCH_DWT) {
        return bench_cycles();
    }
#endif
    return (tiku_bench_time_t)tiku_htimer_arch_now();
}

uint32_t
tiku_bench_delta(tiku_bench_time_t start, tiku_bench_time_t end)
{
    if (s_backend == TIKU_BENCH_DWT) {
        return end - start;
    }
    return (uint32_t)(uint16_t)((uint16_t)end - (uint16_t)start);
}

const char *
tiku_bench_unit(void)
{
    return s_backend == TIKU_BENCH_DWT ? "cycles" : "ticks";
}

const char *
tiku_bench_clock(void)
{
    return s_backend == TIKU_BENCH_DWT ? "dwt" : "htimer";
}

uint32_t
tiku_bench_hz(void)
{
    if (s_backend != TIKU_BENCH_DWT) {
        return (uint32_t)TIKU_HTIMER_ARCH_SECOND;
    }
#if defined(BENCH_HAS_CYCLES)
    /* The DWT counts core cycles at the clock tiku_cpu_mclk_hz() reports.
     * TIKU_MAIN_CPU_HZ is the boot frequency, used when that returns 0. */
    {
        unsigned long hz = tiku_cpu_mclk_hz();
        return (hz != 0UL) ? (uint32_t)hz : (uint32_t)TIKU_MAIN_CPU_HZ;
    }
#else
    return (uint32_t)TIKU_HTIMER_ARCH_SECOND;
#endif
}

uint32_t
tiku_bench_resolution(void)
{
    return 1u;
}
