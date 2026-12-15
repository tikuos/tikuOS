/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_cores_arch.c - CPU1 of the S31 as a worker core.
 *
 * The first start releases CPU1 through the ROM into tiku_s31_core1_entry
 * (tiku_crt_arch.S); it routes its switch lines and waits in its idle loop,
 * where a stop parks it.  Release order: ESP-IDF 4d59230d.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <hal/tiku_cpu_cores.h>
#include "tiku_runtime_arch.h"

#if TIKU_CPU_CORES != 2
#error "The ESP32-S31 has two main cores: TIKU_CPU_CORES is 1 or 2"
#endif

#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define PMU_CPU_STALL_SW 0x207041ECu       /* CPU1's code in bits 23:16 */
#define STALL_CODE (255u << 16)
#define STALL_RELEASE (0xFFu << 16)
#define HPCORE1_CTRL0 0x20587020u
#define CORE1_CLOCKS 3u                    /* CLIC (bit 0), CPU (bit 1) */
#define CORE1_RESET (1u << 2)
#define FROM_CPU1 0x20586014u              /* raises source 66 */
#define ROM_SET_APPCPU_BOOT_ADDR ((void (*)(uint32_t))0x2f8000a8u)
/* CPU1 reports within 32 M cycles of CPU0 at 320 MHz (0.1 s) or not at all. */
#define START_CYCLES 32000000u

enum { CORE_OFF, CORE_IDLE, CORE_PARKED, CORE_WAKING };

static volatile uint8_t s_state = CORE_OFF;
static volatile uint8_t s_stop;
static volatile int s_init_result;
extern void tiku_s31_core1_entry(void);
/* Optional per-core PMA setup: weak so SRAM-only images without PSRAM or
 * durable storage still link. */
extern int tiku_s31_psram_core_init(void) __attribute__((weak));
extern void tiku_s31_mpu_core_init(void) __attribute__((weak));

/** @brief Wait for CPU1 to report @p state; 0 once it has, else -1. */
static int await_state(uint8_t state)
{
    uint32_t start, now;

    __asm__ volatile ("csrr %0, mcycle" : "=r" (start));
    while (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != state) {
        __asm__ volatile ("csrr %0, mcycle" : "=r" (now));
        if ((uint32_t)(now - start) >= START_CYCLES) return -1;
    }
    return 0;
}

int tiku_cpu_core_start(uint8_t core)
{
    if (core != 1u) return -1;
    if (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) == CORE_PARKED) {
        __atomic_store_n(&s_state, CORE_WAKING, __ATOMIC_RELEASE);
        __atomic_store_n(&s_stop, 0u, __ATOMIC_RELEASE);
        tiku_cpu_core_signal(core);
        return await_state(CORE_IDLE);
    }
    if (s_state != CORE_OFF) return -1;
    REG(PMU_CPU_STALL_SW) = (REG(PMU_CPU_STALL_SW) & ~STALL_CODE) |
                            STALL_RELEASE;
    REG(HPCORE1_CTRL0) |= CORE1_CLOCKS;
    REG(HPCORE1_CTRL0) &= ~CORE1_RESET;
    ROM_SET_APPCPU_BOOT_ADDR((uint32_t)(uintptr_t)tiku_s31_core1_entry);
    if (await_state(CORE_IDLE) != 0) {
        REG(HPCORE1_CTRL0) |= CORE1_RESET;
        return -1;
    }
    if (s_init_result != 0) {
        tiku_cpu_core_stop(core);
        REG(HPCORE1_CTRL0) |= CORE1_RESET;
        __atomic_store_n(&s_state, CORE_OFF, __ATOMIC_RELEASE);
        return -1;
    }
    return 0;
}

int tiku_cpu_core_quiet(uint8_t core)
{
    uint8_t state = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);

    return core != 1u || state == CORE_OFF || state == CORE_PARKED;
}

volatile uint8_t tiku_s31_halt_request;

void tiku_s31_cores_stall_others(void)
{
    if (tiku_s31_hart() != 0u) {
        /* A stall of CPU0 outlasts a software reset of the chip: CPU0 halts
         * itself at its switch interrupt instead. */
        __atomic_store_n(&tiku_s31_halt_request, 1u, __ATOMIC_RELEASE);
        tiku_cpu_core_signal(0u);
        return;
    }
    /* Code 0x86 stalls CPU1 (bits 23:16); its next start releases it. */
    REG(PMU_CPU_STALL_SW) = (REG(PMU_CPU_STALL_SW) & ~(0xFFu << 16)) |
                            (0x86u << 16);
}

void tiku_cpu_core_stop(uint8_t core)
{
    if (core != 1u || s_state == CORE_OFF) return;
    __atomic_store_n(&s_stop, 1u, __ATOMIC_RELEASE);
    tiku_cpu_core_signal(core);
    while (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != CORE_PARKED) {
    }
}

/** @brief Report parked and wait masked until a start clears the request;
 *         each pass takes back a signal first, so one raised after the
 *         check ends the WFI. */
static void park(void)
{
    __atomic_store_n(&s_state, CORE_PARKED, __ATOMIC_RELEASE);
    for (;;) {
        REG(FROM_CPU1) = 0;
        (void)REG(FROM_CPU1);
        if (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) return;
        __asm__ volatile ("wfi" ::: "memory");
    }
}

/**
 * @brief CPU1's C entry: per-core PMA entries, C-library states and switch
 *        lines, then the idle loop.  Masked, it parks on a stop request or
 *        waits for its switch; unmasked, it takes the switch, which runs its
 *        workers.
 */
void tiku_s31_core1_main(void) __attribute__((noreturn));
void tiku_s31_core1_main(void)
{
    ROM_SET_APPCPU_BOOT_ADDR(0);
    s_init_result = (tiku_s31_psram_core_init != (int (*)(void))0)
                        ? tiku_s31_psram_core_init() : 0;
    if (tiku_s31_mpu_core_init != (void (*)(void))0) {
        tiku_s31_mpu_core_init();
    }
    tiku_s31_switch_core_init();
    for (;;) {
        (void)tiku_cpu_core_irq_save();
        if (__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
            park();
            continue;
        }
        __atomic_store_n(&s_state, CORE_IDLE, __ATOMIC_RELEASE);
        __asm__ volatile ("wfi" ::: "memory");
        tiku_cpu_core_irq_restore(8u);
    }
}
