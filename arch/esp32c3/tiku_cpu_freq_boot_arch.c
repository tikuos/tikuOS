/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_freq_boot_arch.c - ESP32-C3 boot: watchdogs and the core clock.
 *
 * The boot stops every watchdog it finds running and records which they were.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_esp32c3_regs.h"
#include "tiku_irq_arch.h"
#include "tiku_start_arch.h"

/* Wait for an interrupt; a host model defines its own. */
#ifndef TIKU_ESP32C3_IDLE_WFI
#define TIKU_ESP32C3_IDLE_WFI() __asm__ volatile ("wfi" ::: "memory")
#endif

static unsigned long cpu_hz = TIKU_ESP32C3_CPU_HZ;
static int           cpu_hz_fault = 1;
static uint8_t       wdt_found;

/** @brief Stop one timer group's watchdog, noting whether it was running. */
static void mwdt_off(uint32_t base, uint8_t bit) {
    uint32_t cfg = TIKU_REG32(ESP32C3_TIMG_WDTCONFIG0(base));

    if (cfg & ESP32C3_TIMG_WDT_EN) {
        wdt_found |= bit;
    }
    TIKU_REG32(ESP32C3_TIMG_WDTWPROTECT(base)) = ESP32C3_WDT_WKEY;
    cfg &= ~(ESP32C3_TIMG_WDT_EN | ESP32C3_TIMG_WDT_FLASHBOOT);
    TIKU_REG32(ESP32C3_TIMG_WDTCONFIG0(base)) = cfg;
    /* The new config only takes effect once latched across clock domains. */
    TIKU_REG32(ESP32C3_TIMG_WDTCONFIG0(base)) = cfg | ESP32C3_TIMG_WDT_UPDATE;
    TIKU_REG32(ESP32C3_TIMG_WDTWPROTECT(base)) = 0UL;
}

/**
 * @brief Stop the RTC watchdog and have hardware feed the super watchdog.
 *
 * The RTC watchdog keeps running while it times this start
 * (tiku_start_arch.c).
 */
static void rtc_wdt_off(void) {
    uint32_t cfg = TIKU_REG32(ESP32C3_RWDT_CONFIG0);

    if (!tiku_esp32c3_start_guarded()) {
        if (cfg & ESP32C3_RWDT_EN) {
            wdt_found |= TIKU_ESP32C3_WDT_RWDT;
        }
        TIKU_REG32(ESP32C3_RWDT_WPROTECT) = ESP32C3_WDT_WKEY;
        TIKU_REG32(ESP32C3_RWDT_CONFIG0) =
            cfg & ~(ESP32C3_RWDT_EN | ESP32C3_RWDT_FLASHBOOT);
        TIKU_REG32(ESP32C3_RWDT_WPROTECT) = 0UL;
    }

    cfg = TIKU_REG32(ESP32C3_SWD_CONFIG);
    if ((cfg & (ESP32C3_SWD_DISABLE | ESP32C3_SWD_AUTO_FEED)) == 0UL) {
        wdt_found |= TIKU_ESP32C3_WDT_SWD;
    }
    TIKU_REG32(ESP32C3_SWD_WPROTECT) = ESP32C3_SWD_WKEY;
    TIKU_REG32(ESP32C3_SWD_CONFIG) = cfg | ESP32C3_SWD_AUTO_FEED;
    TIKU_REG32(ESP32C3_SWD_WPROTECT) = 0UL;
}

uint64_t tiku_cpu_esp32c3_systimer(void) {
    /* One snapshot serves both halves, so an interrupt that took its own
     * between them would tear the value: hold MIE off across the pair. */
    uint32_t s = tiku_esp32c3_mie_off();
    uint64_t v = 0ULL;

    TIKU_REG32(ESP32C3_SYSTIMER_UNIT0_OP) = ESP32C3_SYSTIMER_UPDATE;
    for (unsigned spins = 1000U; spins > 0U; spins--) {
        if (TIKU_REG32(ESP32C3_SYSTIMER_UNIT0_OP) & ESP32C3_SYSTIMER_VALID) {
            v = (uint64_t)(TIKU_REG32(ESP32C3_SYSTIMER_UNIT0_HI) & 0xFFFFFUL);
            v = (v << 32) | TIKU_REG32(ESP32C3_SYSTIMER_UNIT0_LO);
            break;
        }
    }
    tiku_esp32c3_mie_restore(s);
    return v;
}

/**
 * @brief Count core cycles across 2 ms of SYSTIMER time.
 *
 * If SYSTIMER never latches, or never moves within the bounded wait, cpu_hz
 * keeps the rate the clock tree implies and the fault flag stays set.
 */
static void measure_cpu_hz(void) {
    uint64_t t0, t;
    uint32_t c0, c1;
    unsigned long spins;
    tiku_esp32c3_clock_t tree;

    cpu_hz_fault = 1;
    tiku_cpu_esp32c3_clock_probe(&tree);
    if (tree.cpu_hz != 0UL) {
        cpu_hz = tree.cpu_hz;
    }
    TIKU_REG32(ESP32C3_SYSTIMER_CONF) |=
        ESP32C3_SYSTIMER_CLK_EN | ESP32C3_SYSTIMER_UNIT0_EN;
    t0 = tiku_cpu_esp32c3_systimer();
    c0 = ESP32C3_CYCLES();
    spins = 50000000UL;
    do {
        t = tiku_cpu_esp32c3_systimer();
    } while (t != 0ULL && t - t0 < 2UL * (ESP32C3_SYSTIMER_HZ / 1000UL) &&
             --spins > 0UL);
    c1 = ESP32C3_CYCLES();
    if (t0 == 0ULL || t == 0ULL || spins == 0UL || t == t0) {
        return;
    }
    cpu_hz = (unsigned long)(((uint64_t)(c1 - c0) * ESP32C3_SYSTIMER_HZ) /
                             (t - t0));
    cpu_hz_fault = 0;
}

/** @brief A trim field of @p bits bits whose top bit is its sign. */
static int32_t trim(uint32_t v, unsigned bits) {
    uint32_t sign = 1UL << (bits - 1U);

    v &= (sign << 1) - 1UL;
    return (v & sign) ? -(int32_t)(v & (sign - 1UL)) : (int32_t)v;
}

/**
 * @brief Raise the digital and RTC regulators to what 160 MHz needs.
 *
 * The fuses hold the digital setting this chip passed 160 MHz at, 0 where
 * none was burned, and both regulators' slope and offset.  The digital one is
 * set four steps above, the RTC one to within 25 mV of it.
 */
static void core_voltage_set(void) {
    uint32_t s4 = TIKU_REG32(ESP32C3_EFUSE_SYS4);
    uint32_t s5 = TIKU_REG32(ESP32C3_EFUSE_SYS5);
    uint32_t dig = (s5 >> 5) & 0x1FUL;
    uint32_t rtc = 28UL;

    if (dig == 0UL) {
        dig = 28UL;
    } else {
        /* In 0.1 mV: a step of each regulator, and its output at 20. */
        int32_t k_rtc = 215 + trim(s4 >> 7, 7U);
        int32_t k_dig = 213 + trim(s4 >> 14, 7U);
        int32_t v_rtc = 10800 + trim(s4 >> 21, 8U) * 20;
        int32_t v_dig = 10860 + trim((s4 >> 29) | (s5 << 3), 8U) * 20;

        dig = (dig + 4UL > 31UL) ? 31UL : dig + 4UL;
        v_dig += k_dig * ((int32_t)dig - 20);
        for (rtc = 15UL; rtc < 31UL; rtc++) {
            if (v_rtc + k_rtc * ((int32_t)rtc - 20) >= v_dig - 250) {
                break;
            }
        }
    }
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_REGULATOR, 0U, ESP32C3_ANA_RTC_LEVEL,
                          4U, 0U, (uint8_t)rtc);
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_REGULATOR, 0U, ESP32C3_ANA_DIG_LEVEL,
                          4U, 0U, (uint8_t)dig);
}

/** @brief Write one register of the PLL. */
static void pll_reg(uint8_t reg, uint8_t v) {
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_PLL, 0U, reg, 7U, 0U, v);
}

void tiku_cpu_esp32c3_pll_on(void) {
    TIKU_REG32(ESP32C3_RTC_OPTIONS0) &= ~ESP32C3_RTC_PLL_FORCE_OFF;
    TIKU_REG32(ESP32C3_CPU_PER_CONF) |= ESP32C3_PLL_FREQ_480;
    TIKU_REG32(ESP32C3_ANA_PLL_CAL) =
        (TIKU_REG32(ESP32C3_ANA_PLL_CAL) & ~ESP32C3_ANA_PLL_CAL_STOP) |
        ESP32C3_ANA_PLL_CAL_RUN;
    pll_reg(4U, 0x6BU);                 /* the 480 MHz range */
    pll_reg(2U, 0x50U);                 /* charge pump 5, no reference divider */
    pll_reg(3U, 8U);                    /* the feedback divider */
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_PLL, 0U, 5U, 2U, 0U, 0U);
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_PLL, 0U, 5U, 6U, 4U, 0U);
    pll_reg(6U, (1U << 6) | (2U << 4) | 3U);    /* loop currents */
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_PLL, 0U, 9U, 1U, 0U, 2U);
    tiku_cpu_esp32c3_delay_us(100U);
}

void tiku_cpu_boot_esp32c3_init(void) {
    mwdt_off(ESP32C3_TIMG0_BASE, TIKU_ESP32C3_WDT_MWDT0);
    mwdt_off(ESP32C3_TIMG1_BASE, TIKU_ESP32C3_WDT_MWDT1);
    rtc_wdt_off();
    tiku_esp32c3_irq_init();
    core_voltage_set();
    /* A deep sleep forces the PLL off and takes the clock of the analog
     * bias down, and both settings outlast the wake, which resets the
     * digital part alone.  The USB port takes its clock from the PLL. */
    if ((TIKU_REG32(ESP32C3_RTC_OPTIONS0) & ESP32C3_RTC_PLL_FORCE_OFF) !=
        0UL) {
        ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_BIAS, 0U, 0U, 2U, 2U, 1U);
        tiku_cpu_esp32c3_pll_on();
    }
    (void)tiku_cpu_freq_esp32c3_set(TIKU_ESP32C3_CPU_HZ / 1000000UL);
}

void tiku_cpu_boot_esp32c3_power_wfi_enter(void) {
    /* Entered with MIE off by the scheduler: a pending enabled line still
     * ends the wfi, and is taken once the caller's atomic section closes. */
    TIKU_ESP32C3_IDLE_WFI();
}

unsigned long tiku_cpu_esp32c3_clock_get_hz(void) {
    return cpu_hz;
}

unsigned long tiku_cpu_esp32c3_smclk_get_hz(void) {
    return cpu_hz < 80000000UL ? cpu_hz : 80000000UL;
}

int tiku_cpu_esp32c3_clock_has_fault(void) {
    return cpu_hz_fault;
}

uint8_t tiku_cpu_esp32c3_wdt_found(void) {
    return wdt_found;
}

/*---------------------------------------------------------------------------*/
/* CORE FREQUENCY                                                            */
/*---------------------------------------------------------------------------*/

void tiku_cpu_esp32c3_clock_probe(tiku_esp32c3_clock_t *out) {
    uint32_t sys = TIKU_REG32(ESP32C3_SYSCLK_CONF);
    uint32_t per = TIKU_REG32(ESP32C3_CPU_PER_CONF) & ESP32C3_CPU_PERIOD_MSK;

    out->root = (uint8_t)((sys & ESP32C3_SYSCLK_SEL_MSK) >>
                          ESP32C3_SYSCLK_SEL_POS);
    out->div = (uint16_t)((sys & ESP32C3_SYSCLK_DIV_MSK) + 1UL);
    if (out->root == ESP32C3_SYSCLK_PLL) {
        out->cpu_hz = (per == ESP32C3_CPU_PERIOD_160) ? 160000000UL
                                                      : 80000000UL;
        out->apb_hz = 80000000UL;
    } else {
        out->cpu_hz = ((out->root == ESP32C3_SYSCLK_XTAL) ? 40000000UL
                                                          : 17500000UL) /
                      out->div;
        out->apb_hz = out->cpu_hz;
    }
}

int tiku_cpu_freq_esp32c3_supported(unsigned int mhz) {
    return mhz == 160U || mhz == 80U || mhz == 40U || mhz == 20U ||
           mhz == 10U;
}

int tiku_cpu_freq_esp32c3_set(unsigned int mhz) {
    uint32_t sys = TIKU_REG32(ESP32C3_SYSCLK_CONF) &
                   ~(ESP32C3_SYSCLK_SEL_MSK | ESP32C3_SYSCLK_DIV_MSK);

    if (!tiku_cpu_freq_esp32c3_supported(mhz)) {
        return -1;
    }
    if (mhz >= 80U) {
        TIKU_REG32(ESP32C3_CPU_PER_CONF) =
            (TIKU_REG32(ESP32C3_CPU_PER_CONF) & ~ESP32C3_CPU_PERIOD_MSK) |
            ((mhz == 160U) ? ESP32C3_CPU_PERIOD_160 : ESP32C3_CPU_PERIOD_80);
        TIKU_REG32(ESP32C3_SYSCLK_CONF) =
            sys | (ESP32C3_SYSCLK_PLL << ESP32C3_SYSCLK_SEL_POS);
    } else {
        TIKU_REG32(ESP32C3_SYSCLK_CONF) =
            sys | (ESP32C3_SYSCLK_XTAL << ESP32C3_SYSCLK_SEL_POS) |
            (40UL / mhz - 1UL);
    }
    ESP32C3_ROM_SET_CPU_MHZ(mhz);
    measure_cpu_hz();
    return 0;
}
