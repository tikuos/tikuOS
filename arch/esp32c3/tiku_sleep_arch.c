/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sleep_arch.c - ESP32-C3 light sleep and deep sleep.
 *
 * The RTC block's state machine takes the power domains down and up; this
 * file says which, for how long and at what voltages, and puts back the
 * clocks and the time a light sleep stopped.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#include "tiku_sleep_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_esp32c3_regs.h"
#include "tiku_irq_arch.h"

/*---------------------------------------------------------------------------*/
/* THE RTC BLOCK'S REGISTERS                                                 */
/*---------------------------------------------------------------------------*/

#define RTC(offset)         TIKU_REG32(ESP32C3_RTC_BASE + (offset))
#define OPTIONS0            0x00U
#define   PLL_FORCE_OFF     ((1UL << 10) | (1UL << 8) | (1UL << 6))
#define   PLL_FORCE_ON      ((1UL << 11) | (1UL << 9) | (1UL << 7))
#define   XTAL_FORCE_ON     (1UL << 13)
#define ALARM_LO            0x04U
#define ALARM_HI            0x08U
#define   ALARM_ON          (1UL << 16)
#define TIME_UPDATE         0x0CU
#define TIME_LO             0x10U
#define TIME_HI             0x14U
#define STATE0              0x18U
#define   SLEEP_EN          (1UL << 31)
#define   REJECT_CLR        (1UL << 1)
#define TIMER1              0x1CU       /* PLL, crystal and RC_FAST waits */
#define TIMER3              0x24U       /* then the domains' power-up waits */
#define TIMER4              0x28U
#define TIMER5              0x2CU       /* shortest sleep, [15:8] */
#define TIMER6              0x30U
#define ANA_CONF            0x34U
#define WAKEUP_STATE        0x3CU       /* wake sources at [31:15] */
#define INT_ENA             0x40U
#define INT_RAW             0x44U
#define   INT_WAKE          (1UL << 0)
#define   INT_REJECT        (1UL << 1)
#define   INT_ALARM         (1UL << 10)
#define INT_CLR             0x4CU
#define REJECT_CONF         0x68U       /* sources that refuse, [29:12] */
#define   REJECT_ON         (3UL << 30)
#define CLK_CONF            0x70U
#define   RCFAST_FORCE_ON   ((1UL << 26) | (1UL << 16))
#define   XTAL_UNGATED      (1UL << 28)
#define SDIO_CONF           0x78U
#define   SDIO_FORCE        (1UL << 22)
#define   SDIO_OFF_IN_SLEEP (1UL << 21)
#define BIAS_CONF           0x7CU
#define REGULATOR           0x80U
#define   REGULATOR_ON      (1UL << 31)
#define   BOOST_FORCE_ON    (1UL << 29)
#define   BOOST_FORCE_OFF   (1UL << 28)
#define DIG_POWER           0x88U
#define   DIG_OFF_IN_SLEEP  (1UL << 31)
#define   DOMAINS_OFF_IN_SLEEP ((1UL << 30) | (1UL << 29) | (1UL << 28) | \
                             (1UL << 27))
#define   DOMAINS_FORCE_ON  ((1UL << 22) | (1UL << 20) | (1UL << 18) | \
                             (1UL << 14) | (1UL << 12))
#define   RADIOS_FORCE_OFF  ((1UL << 17) | (1UL << 11))
#define   MEMORY_KEPT       ((1UL << 16) | (1UL << 4))
#define DIG_ISOLATE         0x8CU
#define   DOMAINS_NO_ISOLATE ((1UL << 31) | (1UL << 29) | (1UL << 27) | \
                             (1UL << 25) | (1UL << 23))
#define   RADIOS_ISOLATED   ((1UL << 28) | (1UL << 22))
#define   PADS_FORCE        ((1UL << 14) | (1UL << 12))
#define WAKE_CAUSE          0xF8U

/* The analog blocks the sleep settings live in, beside the regulators. */
#define ANA_BIAS            0x61U       /* register 0, bit 2: its clock */
#define ANA_PLL             0x66U
#define ANA_RTC_SLEEP_LEVEL 5U
#define ANA_DIG_SLEEP_LEVEL 7U

/* The stage that resets the RTC block as well, for a sleep that hangs. */
#define RWDT_STG0_FULL_RESET (4UL << 28)

/* A light sleep shorter than this is not worth its entry and wake. */
#define SLEEP_MIN_US        1000ULL

static uint32_t lp_rate;
static uint32_t wake_cause;
static uint64_t boot_lp;
static uint8_t  domains_ready;

/** @brief Replace the bits of @p msk at @p offset with @p v. */
static void rtc_field(unsigned offset, uint32_t msk, uint32_t v) {
    RTC(offset) = (RTC(offset) & ~msk) | v;
}

/*---------------------------------------------------------------------------*/
/* THE RTC TIMER                                                             */
/*---------------------------------------------------------------------------*/

uint64_t tiku_esp32c3_lp_ticks(void) {
    RTC(TIME_UPDATE) = 1UL << 31;
    return ((uint64_t)(RTC(TIME_HI) & 0xFFFFUL) << 32) | RTC(TIME_LO);
}

/** @brief Wait for the RTC timer's next count. @return It */
static uint64_t lp_edge(void) {
    uint64_t t0 = tiku_esp32c3_lp_ticks(), t;

    do {
        t = tiku_esp32c3_lp_ticks();
    } while (t == t0);
    return t;
}

/** @brief Measure the RTC timer over about 2 ms of SYSTIMER time. */
static void lp_measure(void) {
    uint32_t s = tiku_esp32c3_mie_off();
    uint64_t l0 = lp_edge(), t0 = tiku_cpu_esp32c3_systimer(), l1, t1;

    while (tiku_cpu_esp32c3_systimer() - t0 < ESP32C3_SYSTIMER_HZ / 500UL) {
    }
    l1 = lp_edge();
    t1 = tiku_cpu_esp32c3_systimer();
    lp_rate = (uint32_t)(((l1 - l0) * ESP32C3_SYSTIMER_HZ) / (t1 - t0));
    tiku_esp32c3_mie_restore(s);
}

uint32_t tiku_esp32c3_lp_hz(void) {
    if (lp_rate == 0UL) {
        lp_measure();
    }
    return lp_rate;
}

/** @brief Set the RTC alarm @p us from now. */
static void lp_alarm(uint64_t us) {
    uint64_t at = tiku_esp32c3_lp_ticks() + (us * lp_rate) / 1000000ULL;

    RTC(ALARM_LO) = (uint32_t)at;
    RTC(ALARM_HI) = (uint32_t)(at >> 32) & 0xFFFFUL;
    RTC(INT_CLR) = INT_ALARM;
    RTC(ALARM_HI) |= ALARM_ON;
}

/*---------------------------------------------------------------------------*/
/* CLOCKS                                                                    */
/*---------------------------------------------------------------------------*/

/** @brief Move the core to the crystal and power the PLL down. */
static void pll_off(void) {
    TIKU_REG32(ESP32C3_SYSCLK_CONF) &=
        ~(ESP32C3_SYSCLK_SEL_MSK | ESP32C3_SYSCLK_DIV_MSK);
    rtc_field(OPTIONS0, PLL_FORCE_ON, PLL_FORCE_OFF);
}

/** @brief Write one register of the PLL. */
static void pll_reg(uint8_t reg, uint8_t v) {
    ESP32C3_ROM_ANA_WRITE(ANA_PLL, 0U, reg, 7U, 0U, v);
}

/** @brief Power the PLL up at 480 MHz from the 40 MHz crystal and have it
 *         calibrate itself. */
static void pll_on(void) {
    rtc_field(OPTIONS0, PLL_FORCE_OFF, 0UL);
    TIKU_REG32(ESP32C3_CPU_PER_CONF) |= ESP32C3_PLL_FREQ_480;
    TIKU_REG32(ESP32C3_ANA_PLL_CAL) =
        (TIKU_REG32(ESP32C3_ANA_PLL_CAL) & ~ESP32C3_ANA_PLL_CAL_STOP) |
        ESP32C3_ANA_PLL_CAL_RUN;
    pll_reg(4U, 0x6BU);                 /* the 480 MHz range */
    pll_reg(2U, 0x50U);                 /* charge pump 5, no reference divider */
    pll_reg(3U, 8U);                    /* the feedback divider */
    ESP32C3_ROM_ANA_WRITE(ANA_PLL, 0U, 5U, 2U, 0U, 0U);
    ESP32C3_ROM_ANA_WRITE(ANA_PLL, 0U, 5U, 6U, 4U, 0U);
    pll_reg(6U, (1U << 6) | (2U << 4) | 3U);    /* loop currents */
    ESP32C3_ROM_ANA_WRITE(ANA_PLL, 0U, 9U, 1U, 0U, 2U);
    tiku_cpu_esp32c3_delay_us(100U);
}

/** @brief Move SYSTIMER on by @p counts: it stood still while asleep. */
static void systimer_advance(uint64_t counts) {
    uint64_t v = tiku_cpu_esp32c3_systimer() + counts;

    TIKU_REG32(ESP32C3_SYSTIMER_LOAD_HI) = (uint32_t)(v >> 32) & 0xFFFFFUL;
    TIKU_REG32(ESP32C3_SYSTIMER_LOAD_LO) = (uint32_t)v;
    TIKU_REG32(ESP32C3_SYSTIMER_LOAD) = 1UL;
}

/*---------------------------------------------------------------------------*/
/* THE SLEEP ITSELF                                                          */
/*---------------------------------------------------------------------------*/

/** @brief Hand the domains, which reset leaves forced on, to the state
 *         machine, and power the radios down. */
static void domains_init(void) {
    if (domains_ready) {
        return;
    }
    domains_ready = 1U;
    rtc_field(TIMER5, 0xFFUL << 8, 2UL << 8);
    /* One slow-clock cycle for each domain's power-up and its wait. */
    rtc_field(TIMER3, 0xFFFFFFFFUL, (1UL << 25) | (1UL << 16) | (1UL << 9) | 1UL);
    rtc_field(TIMER4, 0xFFFFFFFFUL, (1UL << 25) | (1UL << 16) | (1UL << 9) | 1UL);
    rtc_field(TIMER6, 0xFFFF0000UL, (1UL << 25) | (1UL << 16));

    rtc_field(CLK_CONF, 1UL << 26, 0UL);
    rtc_field(ANA_CONF, (1UL << 26) | (1UL << 24) | (1UL << 18), 1UL << 23);
    rtc_field(OPTIONS0, XTAL_FORCE_ON | PLL_FORCE_ON, 0UL);
    rtc_field(REGULATOR, REGULATOR_ON | BOOST_FORCE_ON, BOOST_FORCE_OFF);
    TIKU_REG32(ESP32C3_MEM_PD_MASK) &= ~1UL;
    TIKU_REG32(ESP32C3_MEM_POWER_UP) = 0UL;
    rtc_field(DIG_POWER, DOMAINS_FORCE_ON | MEMORY_KEPT, RADIOS_FORCE_OFF);
    rtc_field(DIG_ISOLATE, DOMAINS_NO_ISOLATE | PADS_FORCE, RADIOS_ISOLATED);
    RTC(INT_ENA) = 0UL;
    RTC(INT_CLR) = 0xFFFFFFFFUL;
    ESP32C3_ROM_ANA_WRITE(ANA_BIAS, 0U, 0U, 2U, 2U, 1U);
}

/** @brief What is powered, and at what voltage, in the sleep to come. */
static void sleep_config(int deep) {
    /* Waits after the wake, in slow-clock cycles: PLL, crystal, RC_FAST. */
    rtc_field(TIMER1, 0xFFFFFFC0UL,
              deep ? (20UL << 24) | (100UL << 14) | (20UL << 6)
                   : (1UL << 24) | ((lp_rate / 4000UL) << 14) | (4UL << 6));
    rtc_field(DIG_POWER, DOMAINS_OFF_IN_SLEEP | DIG_OFF_IN_SLEEP,
              (1UL << 30) | (1UL << 27) | MEMORY_KEPT |
              (deep ? DIG_OFF_IN_SLEEP : 0UL));
    /* Bias: the monitor at rest, the deep fields for the sleep: how far the
     * supply's reference is lowered, bias and current sources off. */
    rtc_field(BIAS_CONF, (0xFUL << 22) | (0xFUL << 18) | (1UL << 17) |
              (1UL << 16) | (1UL << 15) | (1UL << 14) | (1UL << 8) | 0xFFUL,
              deep ? (15UL << 18) | (1UL << 16) | (1UL << 14)
                   : (5UL << 18) | (1UL << 16) | (1UL << 14) | (1UL << 8) |
                     254UL);
    /* The regulators asleep: 0.7 V for the RTC block in deep sleep, 0.6 V for
     * it and the digital block in light sleep. */
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_REGULATOR, 0U, ANA_RTC_SLEEP_LEVEL, 4U,
                          0U, deep ? 25U : 5U);
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_REGULATOR, 0U, ANA_DIG_SLEEP_LEVEL, 4U,
                          0U, deep ? 0U : 5U);
    if (deep) {
        ESP32C3_ROM_ANA_WRITE(ANA_BIAS, 0U, 0U, 2U, 2U, 0U);
        rtc_field(ANA_CONF, (1UL << 31) | (1UL << 30) | (1UL << 28) |
                            (1UL << 27), 0UL);
    }
    rtc_field(REGULATOR, 0UL, REGULATOR_ON);
    rtc_field(CLK_CONF, RCFAST_FORCE_ON | XTAL_UNGATED, 0UL);
    /* The flash's supply follows the state machine, on in light sleep. */
    rtc_field(SDIO_CONF, SDIO_FORCE | SDIO_OFF_IN_SLEEP,
              deep ? SDIO_OFF_IN_SLEEP : 0UL);
}

/** @brief Have the RTC watchdog, running through the sleep, reset the chip
 *         @p us from now; 0 stops it. */
static void safety_net(uint64_t us) {
    uint64_t hold = (us * lp_rate) / 2000000ULL;    /* it doubles the hold */

    TIKU_REG32(ESP32C3_RWDT_WPROTECT) = ESP32C3_WDT_WKEY;
    TIKU_REG32(ESP32C3_RWDT_CONFIG0) = 0UL;
    if (us != 0ULL) {
        TIKU_REG32(ESP32C3_RWDT_CONFIG1) =
            (hold > 0xFFFFFFFFULL) ? 0xFFFFFFFFUL : (uint32_t)hold;
        TIKU_REG32(ESP32C3_RWDT_FEED) = ESP32C3_RWDT_FEED_NOW;
        TIKU_REG32(ESP32C3_RWDT_CONFIG0) =
            ESP32C3_RWDT_EN | RWDT_STG0_FULL_RESET | ESP32C3_RWDT_RESET_LONG;
    }
    TIKU_REG32(ESP32C3_RWDT_WPROTECT) = 0UL;
}

/** @brief Enter the sleep set up, woken by @p wakes, refused by @p refuse. */
static void sleep_enter(uint32_t wakes, uint32_t refuse) {
    rtc_field(WAKEUP_STATE, 0x1FFFFUL << 15, wakes << 15);
    RTC(REJECT_CONF) = REJECT_ON | (refuse << 12);
    RTC(INT_CLR) = INT_WAKE | INT_REJECT;
    rtc_field(STATE0, 0UL, REJECT_CLR);
    rtc_field(STATE0, 0UL, SLEEP_EN);
}

uint32_t tiku_esp32c3_light_sleep(uint64_t us, unsigned flags) {
    uint32_t s, cause = 0UL, pin = 0UL, pad, wakes = TIKU_ESP32C3_WAKE_TIMER;
    unsigned int mhz;
    tiku_esp32c3_clock_t tree;
    uint64_t lp0;

    us = (us < SLEEP_MIN_US) ? SLEEP_MIN_US : us;
    tiku_cpu_esp32c3_console_drain();
    lp_measure();
    tiku_cpu_esp32c3_clock_probe(&tree);
    mhz = (unsigned int)(tree.cpu_hz / 1000000UL);
    s = tiku_esp32c3_mie_off();
    domains_init();
    sleep_config(0);
    if ((flags & TIKU_ESP32C3_NAP_PIN) != 0U) {
        pin = TIKU_REG32(ESP32C3_GPIO_PIN(9U));
        TIKU_REG32(ESP32C3_GPIO_PIN(9U)) =
            (pin & ~ESP32C3_GPIO_PIN_TYPE_MSK) | ESP32C3_GPIO_PIN_LOW_LEVEL |
            ESP32C3_GPIO_PIN_WAKEUP;
        wakes |= TIKU_ESP32C3_WAKE_GPIO;
    }
    /* Off the bus: the host would find a device that does not answer. */
    pad = TIKU_REG32(ESP32C3_USB_CONF0);
    TIKU_REG32(ESP32C3_USB_CONF0) = pad & ~ESP32C3_USB_PAD_ON;

    safety_net(us + 2000000ULL);
    pll_off();
    lp_alarm(us);
    lp0 = tiku_esp32c3_lp_ticks();
    sleep_enter(wakes, TIKU_ESP32C3_WAKE_GPIO);
    while ((RTC(INT_RAW) & (INT_WAKE | INT_REJECT)) == 0UL) {
    }
    if ((RTC(INT_RAW) & INT_REJECT) == 0UL) {
        cause = RTC(WAKE_CAUSE) & 0x1FFFFUL;
    }
    RTC(INT_CLR) = INT_WAKE | INT_REJECT;

    systimer_advance(((tiku_esp32c3_lp_ticks() - lp0) *
                      ESP32C3_SYSTIMER_HZ) / lp_rate);
    RTC(ALARM_HI) &= ~ALARM_ON;
    safety_net(0ULL);
    pll_on();
    (void)tiku_cpu_freq_esp32c3_set(mhz);
    if ((flags & TIKU_ESP32C3_NAP_PIN) != 0U) {
        TIKU_REG32(ESP32C3_GPIO_PIN(9U)) = pin;
    }
    TIKU_REG32(ESP32C3_USB_CONF0) = pad;
    tiku_esp32c3_mie_restore(s);
    return cause;
}

void tiku_esp32c3_deep_sleep(uint64_t us) {
    us = (us < SLEEP_MIN_US) ? SLEEP_MIN_US : us;
    tiku_cpu_esp32c3_console_drain();
    lp_measure();
    (void)tiku_esp32c3_mie_off();
    domains_init();
    sleep_config(1);
    safety_net(us + 2000000ULL);
    pll_off();
    lp_alarm(us);
    sleep_enter(TIKU_ESP32C3_WAKE_TIMER, 0UL);
    /* The core stops in this loop, unless the sleep was refused. */
    while ((RTC(INT_RAW) & INT_REJECT) == 0UL) {
    }
    tiku_cpu_esp32c3_restart(0);
}

/*---------------------------------------------------------------------------*/
/* THE WAKE                                                                  */
/*---------------------------------------------------------------------------*/

void tiku_esp32c3_sleep_boot(void) {
    boot_lp = tiku_esp32c3_lp_ticks();
    wake_cause = (tiku_cpu_esp32c3_reset_code() == ESP32C3_RESET_DEEPSLEEP)
                     ? (RTC(WAKE_CAUSE) & 0x1FFFFUL) : 0UL;
}

uint32_t tiku_esp32c3_wake_cause(void) {
    return wake_cause;
}

uint64_t tiku_esp32c3_boot_lp_ticks(void) {
    return boot_lp;
}
