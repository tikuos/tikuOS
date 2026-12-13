/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_cores_arch.c - CPU1 of the P4 as a worker core.
 *
 * The first start releases CPU1 through the ROM into tiku_p4_core1_entry
 * (tiku_crt_early.S); it arms CPU0's guards, routes its switch line and waits
 * in its idle loop, where a stop parks it.  Release order: ESP-IDF 4d59230d.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <hal/tiku_cpu_cores.h>
#include "tiku_esp32p4_regs.h"
#include "tiku_irq_arch.h"
#include "tiku_mpu_arch.h"
#include "tiku_thread_arch.h"
#include "tiku_timer_arch.h"

#if TIKU_CPU_CORES != 2
#error "The ESP32-P4 has two main cores: TIKU_CPU_CORES is 1 or 2"
#endif

#define PMU_CPU_SW_STALL 0x50115200UL      /* CPU1's code in bits 23:16 */
#define STALL_RELEASE (0xFFu << 16)
#define CORE1_CLOCKS ((1u << 4) | (1u << 1))   /* CPU1, CPU1's CLIC */
#define CORE1_RESET (1u << 8)
#define ROM_SET_APPCPU_BOOT_ADDR ((void (*)(uint32_t))0x4fc000a8u)
/* CPU1 reports within 36 M cycles of CPU0 at 360 MHz (0.1 s) or not at all. */
#define START_CYCLES 36000000u

enum { CORE_OFF, CORE_IDLE, CORE_PARKED, CORE_WAKING };

static volatile uint8_t s_state = CORE_OFF;
static volatile uint8_t s_stop;
static volatile int s_init_result;
extern void tiku_p4_core1_entry(void);

uint8_t tiku_cpu_core_id(void)
{
    uint32_t hart;

    __asm__ volatile("csrr %0, mhartid" : "=r"(hart));
    return (uint8_t)hart;
}

/** @brief Wait for CPU1 to report @p state; 0 once it has, else -1. */
static int await_state(uint8_t state)
{
    uint32_t start, now;

    __asm__ volatile("csrr %0, mcycle" : "=r"(start));
    while (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != state) {
        __asm__ volatile("csrr %0, mcycle" : "=r"(now));
        if ((uint32_t)(now - start) >= START_CYCLES) return -1;
    }
    return 0;
}

int tiku_cpu_core_start(uint8_t core)
{
    uint32_t value;

    if (core != 1u) return -1;
    if (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) == CORE_PARKED) {
        __atomic_store_n(&s_state, CORE_WAKING, __ATOMIC_RELEASE);
        __atomic_store_n(&s_stop, 0u, __ATOMIC_RELEASE);
        tiku_cpu_core_signal(core);
        return await_state(CORE_IDLE);
    }
    if (s_state != CORE_OFF) return -1;
    value = TIKU_P4_REG_READ(PMU_CPU_SW_STALL);
    TIKU_P4_REG_WRITE(PMU_CPU_SW_STALL, value | STALL_RELEASE);
    value = TIKU_P4_REG_READ(TIKU_P4_SOC_CLK0);
    TIKU_P4_REG_WRITE(TIKU_P4_SOC_CLK0, value | CORE1_CLOCKS);
    value = TIKU_P4_REG_READ(TIKU_P4_HP_RESET0);
    TIKU_P4_REG_WRITE(TIKU_P4_HP_RESET0, value & ~CORE1_RESET);
    ROM_SET_APPCPU_BOOT_ADDR((uint32_t)(uintptr_t)tiku_p4_core1_entry);
    if (await_state(CORE_IDLE) != 0) {
        TIKU_P4_REG_WRITE(TIKU_P4_HP_RESET0,
                          TIKU_P4_REG_READ(TIKU_P4_HP_RESET0) | CORE1_RESET);
        return -1;
    }
    return s_init_result;
}

int tiku_cpu_core_quiet(uint8_t core)
{
    uint8_t state = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);

    return core != 1u || state == CORE_OFF || state == CORE_PARKED;
}

volatile uint8_t tiku_p4_halt_request;

void tiku_p4_cores_stall_others(void)
{
    uint32_t value;

    if (tiku_cpu_core_id() != 0u) {
        /* A stall of CPU0 outlasts the reset a USB host gives the chip:
         * CPU0 halts itself at its switch interrupt instead. */
        __atomic_store_n(&tiku_p4_halt_request, 1u, __ATOMIC_RELEASE);
        tiku_cpu_core_signal(0u);
        return;
    }
    /* Code 0x86 stalls CPU1 (bits 23:16); its next start releases it. */
    value = TIKU_P4_REG_READ(PMU_CPU_SW_STALL);
    TIKU_P4_REG_WRITE(PMU_CPU_SW_STALL,
                      (value & ~(0xFFu << 16)) | (0x86u << 16));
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
 *         each pass takes back a switch request first, so one raised after
 *         the check ends the WFI. */
static void park(void)
{
    __atomic_store_n(&s_state, CORE_PARKED, __ATOMIC_RELEASE);
    for (;;) {
        TIKU_P4_REG_WRITE(TIKU_P4_CORE_REQUEST(1u), 0);
        (void)TIKU_P4_REG_READ(TIKU_P4_CORE_REQUEST(1u));
        if (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) return;
        __asm__ volatile("wfi" ::: "memory");
    }
}

/**
 * @brief CPU1's C entry: guards, C-library states and switch line, then the
 *        idle loop.  Masked, it parks on a stop request or waits for its
 *        switch; unmasked, it takes the switch, which runs its workers.
 */
void tiku_p4_core1_main(void) __attribute__((noreturn));
void tiku_p4_core1_main(void)
{
    ROM_SET_APPCPU_BOOT_ADDR(0);
    tiku_p4_mpu_core_init();
    s_init_result = tiku_p4_switch_core_init();
    for (;;) {
        (void)TIKU_P4_IRQ_SAVE();
        if (__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
            park();
            continue;
        }
        __atomic_store_n(&s_state, CORE_IDLE, __ATOMIC_RELEASE);
        __asm__ volatile("wfi" ::: "memory");
        TIKU_P4_IRQ_RESTORE(8u);
    }
}
