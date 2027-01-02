/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_firmware.c - P4 CPU0 boot, frequency preferences and identity.
 *
 * Boots CPU0 (watchdogs, ROM, IRQs, clocks, sleep record, TRNG, flash, XIP,
 * LP payload), applies the saved CPU rate and syncs PSRAM data cache lines.
 * ROM and eFuse addresses: ESP-IDF 4d59230, ESP32-P4 hw_ver1/ECO2.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stddef.h>
#include <hal/tiku_cpu.h>
#include <hal/tiku_cpu_cores.h>
#include <kernel/cpu/tiku_cpu_settings.h>
#include "tiku_cpu_common.h"
#include "tiku_boot_arch.h"
#include "tiku_clock_arch.h"
#include "tiku_irq_arch.h"
#include "tiku_timer_arch.h"
#include "tiku_systimer_arch.h"
#include "tiku_flash_arch.h"
#include "tiku_xip_arch.h"
#include "tiku_psram_arch.h"
#include "tiku_mem_arch.h"
#include "tiku_esp32p4_regs.h"
#include "tiku_debug_arch.h"
#include "tiku_trng_arch.h"
#include "tiku_sleep_arch.h"
#include "tiku_pmu_arch.h"
#if TIKU_LPCORE_ENABLE
#include "tiku_lpcore_arch.h"
#endif
#include <services/console/tiku_usb_serial_jtag.h>

#ifndef TIKU_P4_FIRMWARE_SECTION
#define TIKU_P4_FIRMWARE_SECTION __attribute__((used, section(".p4.firmware")))
#endif
TIKU_P4_FIRMWARE_SECTION
const char tiku_p4_firmware_identity[] = "TIKU-P4-FIRMWARE-v1:00400000:00bf8000";

void tiku_p4_fatal(const char *reason)
{
    (void)TIKU_P4_IRQ_SAVE();
#if defined(TIKU_MINIMAL)
    const char *p = reason;
    while (*p) {
        if (tiku_usb_serial_jtag_write((const uint8_t *)p, 1)) ++p;
        tiku_usb_serial_jtag_poll();
    }
    for (;;) tiku_usb_serial_jtag_poll();
#else
    tiku_debug_arch_printf("P4 FATAL: %s\n", reason);
    for (;;) tiku_serial_jtag_poll();
#endif
}

void tiku_cpu_boot_init(void)
{
    tiku_esp32p4_boot_watchdogs_disable();
    if (TIKU_P4_REG_READ(TIKU_P4_ROM_CHIP_ID) != 18u ||
        TIKU_P4_REG_READ(TIKU_P4_ROM_ECO) != 2u)
        tiku_p4_fatal("unsupported ROM identity");
    tiku_p4_irq_init();
    if (tiku_p4_clock_pll_init() || tiku_p4_systimer_init())
        tiku_p4_fatal("CPU clock initialization");
    tiku_p4_sleep_boot();
    if (tiku_p4_brownout_init() != 0)
        tiku_p4_fatal("brownout detector");
    tiku_trng_arch_init();
    if (tiku_p4_flash_init() != TIKU_P4_FLASH_OK || tiku_p4_xip_init())
        tiku_p4_fatal("flash executable companion");
#if TIKU_LPCORE_ENABLE
    /* The payload's image is compared from the XIP window. */
    tiku_p4_lpcore_boot();
#endif
}

unsigned long tiku_cpu_mclk_hz(void)
{
    unsigned root = TIKU_P4_REG_READ(TIKU_P4_ROOT_SELECT) & 3u;
    unsigned div = ((TIKU_P4_REG_READ(TIKU_P4_ROOT_DIV0) >> 5) & 255u) + 1u;
    return (root == 1u ? TIKU_P4_CPLL_MHZ * 1000000UL : 40000000UL) / div;
}

unsigned long tiku_cpu_smclk_hz(void)
{
    unsigned mem = (TIKU_P4_REG_READ(TIKU_P4_ROOT_DIV1) & 255u) + 1u;
    unsigned apb = ((TIKU_P4_REG_READ(TIKU_P4_ROOT_DIV2) >> 16) & 255u) + 1u;
    return tiku_cpu_mclk_hz() / mem / apb;
}

unsigned long tiku_cpu_aclk_hz(void) { return 0; }
int tiku_cpu_clock_has_fault(void)
{
    return (TIKU_P4_REG_READ(TIKU_P4_ROOT_SELECT) & 3u) > 1u;
}

void tiku_cpu_freq_init(unsigned int mhz)
{
    if (mhz != 40 && mhz != TIKU_P4_CPLL_MHZ / 4u &&
        mhz != TIKU_P4_CPLL_MHZ / 2u && mhz != TIKU_P4_CPLL_MHZ) return;
    if (tiku_p4_clock_set_mhz(mhz)) tiku_p4_fatal("CPU frequency");
}
unsigned long tiku_cpu_freq_available(unsigned int index)
{
    static const unsigned long rates[] = {40000000UL, TIKU_P4_CPLL_MHZ * 250000UL,
                                          TIKU_P4_CPLL_MHZ * 500000UL, TIKU_P4_CPLL_MHZ * 1000000UL};
    return index < sizeof rates / sizeof rates[0] ? rates[index] : 0;
}
const char *tiku_cpu_freq_change_mode(void) { return "reboot"; }
unsigned long tiku_cpu_freq_target_hz(void) { return tiku_cpu_settings_target(); }
int tiku_cpu_freq_target_set(unsigned long hz) { return tiku_cpu_settings_save(hz); }
void tiku_cpu_freq_boot_apply(void) { tiku_cpu_settings_boot(); }
void tiku_cpu_freq_boot_set(unsigned long hz)
{
    if (hz % 1000000UL || tiku_p4_clock_set_mhz(hz / 1000000UL))
        tiku_p4_fatal("saved CPU frequency");
}

void tiku_cpu_p4_delay_us(unsigned int us) { tiku_clock_arch_delay(us); }
void tiku_cpu_p4_delay_ms(unsigned int ms)
{
    while (ms--) tiku_cpu_p4_delay_us(1000);
}
uint8_t tiku_cpu_p4_unique_id(uint8_t *data, uint8_t length)
{
    uint32_t low, high;
    unsigned i;
    if (!data) return 0;
    if (length > 6) length = 6;
    low = TIKU_P4_REG_READ(0x5012d044u);
    high = TIKU_P4_REG_READ(0x5012d048u);
    for (i = 0; i < length; i++)
        data[i] = (uint8_t)(i < 2 ? high >> ((1u - i) * 8u)
                                 : low >> ((5u - i) * 8u));
    return length;
}
uint16_t tiku_cpu_p4_reset_reason(void)
{
    unsigned cause = ((unsigned (*)(unsigned))0x4fc00018u)(0);
    switch (cause) {
    case 3: case 12: return 0x06;
    case 5: return 0x08;
    case 15: return 0x02;
    case 7: case 8: case 9: case 11: case 13: case 16: case 17: case 18:
        return 0x16;
    default: return 0;
    }
}
#ifndef TIKU_P4_CACHE_FENCE
#define TIKU_P4_CACHE_FENCE() __asm__ volatile("fence iorw, iorw" ::: "memory")
#endif
#ifndef TIKU_P4_ICACHE_FENCE
#define TIKU_P4_ICACHE_FENCE() __asm__ volatile("fence.i" ::: "memory")
#endif
#ifndef TIKU_P4_WFI
#define TIKU_P4_WFI() __asm__ volatile("wfi")
#endif

/** @brief Run a bounded cache command, halting rather than returning stale data. */
static void cache_sync(uint32_t map, uint32_t start, uint32_t size, uint32_t op)
{
    unsigned tries;
    TIKU_P4_REG_WRITE(0x3ff1009cu, map);
    TIKU_P4_REG_WRITE(0x3ff100a0u, start);
    TIKU_P4_REG_WRITE(0x3ff100a4u, size);
    TIKU_P4_REG_WRITE(0x3ff10098u, op);
    for (tries = 0; tries < 1000000u; tries++)
        if (TIKU_P4_REG_READ(0x3ff10098u) & 16u) return;
    tiku_p4_fatal("cache synchronization");
}
#define DCACHE_SYNC_CHUNK 32768u

#if TIKU_CPU_CORES > 1
static uint8_t cache_lock;

/** @brief Take the cache's one set of command registers from the other core;
 *         the caller has its interrupts off. */
static void cache_acquire(void)
{
    while (__atomic_exchange_n(&cache_lock, 1u, __ATOMIC_ACQUIRE)) { }
}

/** @brief Let the other core have the command registers. */
static void cache_release(void)
{
    __atomic_store_n(&cache_lock, 0u, __ATOMIC_RELEASE);
}
#else
#define cache_acquire() ((void)0)
#define cache_release() ((void)0)
#endif

/** @brief Synchronize aligned PSRAM or HP SRAM lines without losing adjacent
 *         dirty bytes; HP SRAM has only the L1 in front of it. */
static void dcache_sync(const void *address, unsigned long length, int invalidate)
{
    uintptr_t start = (uintptr_t)address, end, limit;
    uint32_t state;
    int psram = start >= TIKU_P4_PSRAM_BASE &&
                start < TIKU_P4_PSRAM_BASE + TIKU_P4_PSRAM_BYTES;
    if (psram) limit = TIKU_P4_PSRAM_BASE + TIKU_P4_PSRAM_BYTES;
    else if (start >= TIKU_P4_SRAM_LOW_START && start < TIKU_P4_SRAM_HIGH_END)
        limit = TIKU_P4_SRAM_HIGH_END;
    else return;
    if (!length) return;
    if (length > limit - start) tiku_p4_fatal("cache range");
    end = (start + length + 63u) & ~(uintptr_t)63u;
    start &= ~(uintptr_t)63u;
    int chunked = psram && !tiku_p4_in_isr();
    while (start < end) {
        uintptr_t span = end - start;
        if (chunked && span > DCACHE_SYNC_CHUNK) span = DCACHE_SYNC_CHUNK;
        state = TIKU_P4_IRQ_SAVE();
        cache_acquire();
        TIKU_P4_CACHE_FENCE();
        /* P4 writeback commands run twice to drain the writeback buffer. */
        cache_sync(0x10u, (uint32_t)start, (uint32_t)span, 4u);
        cache_sync(0x10u, (uint32_t)start, (uint32_t)span, 4u);
        if (psram) {
            cache_sync(0x20u, (uint32_t)start, (uint32_t)span, 4u);
            cache_sync(0x20u, (uint32_t)start, (uint32_t)span, 4u);
        }
        if (invalidate) {
            cache_sync(psram ? 0x30u : 0x10u, (uint32_t)start, (uint32_t)span, 1u);
        }
        TIKU_P4_CACHE_FENCE();
        cache_release();
        TIKU_P4_IRQ_RESTORE(state);
        start += span;
    }
}
void tiku_cpu_p4_restart(void)
{
    (void)TIKU_P4_IRQ_SAVE();
    TIKU_P4_CACHE_FENCE();
    cache_sync(0x10u, TIKU_P4_SRAM_LOW_START,
               TIKU_P4_SRAM_HIGH_END - TIKU_P4_SRAM_LOW_START, 4u);
    ((void (*)(void))0x4fc00094u)();
    for (;;) TIKU_P4_WFI();
}
void tiku_cpu_dcache_clean(const void *address, unsigned long length)
{
    dcache_sync(address, length, 0);
}
void tiku_cpu_dcache_invalidate(const void *address, unsigned long length)
{
    dcache_sync(address, length, 1);
}
void tiku_cpu_icache_invalidate(void)
{
    uint32_t state = TIKU_P4_IRQ_SAVE();
    cache_acquire();
#if TIKU_CPU_CORES > 1
    cache_sync(3u, 0, 0, 1u);
#else
    cache_sync(1u, 0, 0, 1u);
#endif
    cache_release();
    TIKU_P4_ICACHE_FENCE();
    TIKU_P4_IRQ_RESTORE(state);
}
