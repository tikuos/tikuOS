/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_arch.c - ESP32-C3 random words from the RNG.
 *
 * The data register is a generator that changes on every read.  Noise enters
 * it from RC_FAST and from the SAR ADC on its internal reference, which runs
 * while words are read; with the radio's PHY on, from its receiver instead.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_trng_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_esp32c3_regs.h"

/* Microseconds before the first read, for the ADC to power up and convert,
 * and between two reads: the ADC adds 2 bits each RC_FAST cycle, a word in
 * one microsecond. */
#define TRNG_START_US   100U
#define TRNG_GAP_US     4U

static uint8_t trng_ready;
static volatile uint8_t trng_radio;     /* the PHY feeds the generator */

/** @brief Start the SAR ADC converting on its internal reference. */
static void noise_on(void) {
    TIKU_REG32(ESP32C3_RTC_SENSOR_CTRL) |= ESP32C3_RTC_SAR_POWER;
    TIKU_REG32(ESP32C3_RTC_ANA_CONF) |= ESP32C3_RTC_SAR_BUS_ON;
    TIKU_REG32(ESP32C3_PERIP_RST_EN0) |= ESP32C3_PERIP_SARADC;
    TIKU_REG32(ESP32C3_PERIP_RST_EN0) &= ~ESP32C3_PERIP_SARADC;
    TIKU_REG32(ESP32C3_PERIP_CLK_EN0) |= ESP32C3_PERIP_SARADC;

    TIKU_REG32(ESP32C3_ADC_CLKM_CONF) =
        ESP32C3_ADC_CLKM_APB | ESP32C3_ADC_CLKM_EN | 15UL;      /* APB / 16 */
    TIKU_REG32(ESP32C3_ADC_FSM_WAIT) = (100UL << 16) | (8UL << 8) | 5UL;

    TIKU_REG32(ESP32C3_ANA_BUS_OFF) &= ~ESP32C3_ANA_BUS_SAR_OFF;
    TIKU_REG32(ESP32C3_ANA_BUS_ON) |= ESP32C3_ANA_BUS_SAR_ON;
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_SARADC, 0U, ESP32C3_ANA_SARADC_INPUT,
                          6U, 0U, ESP32C3_ANA_SARADC_INTERNAL);

    /* One table entry: unit 2, channel 1, which the line above wired to the
     * internal reference, at 12 dB. */
    TIKU_REG32(ESP32C3_ADC_PATT_TAB1) = ESP32C3_ADC_PATT_NOISE;
    TIKU_REG32(ESP32C3_ADC_DMA_CONF) |= ESP32C3_ADC_OUT_ON;
    TIKU_REG32(ESP32C3_ADC_CTRL) =
        ESP32C3_ADC_POWER_ON | ESP32C3_ADC_CLK_ON | (1UL << 7);
    TIKU_REG32(ESP32C3_ADC_CTRL2) = ESP32C3_ADC_TIMER_ON | (100UL << 12);
}

/** @brief Stop the ADC and take its power away. */
static void noise_off(void) {
    TIKU_REG32(ESP32C3_ADC_CTRL2) &= ~ESP32C3_ADC_TIMER_ON;
    ESP32C3_ROM_ANA_WRITE(ESP32C3_ANA_SARADC, 0U, ESP32C3_ANA_SARADC_INPUT,
                          6U, 0U, 0U);
    TIKU_REG32(ESP32C3_ANA_BUS_ON) &= ~ESP32C3_ANA_BUS_SAR_ON;
    TIKU_REG32(ESP32C3_ANA_BUS_OFF) |= ESP32C3_ANA_BUS_SAR_OFF;
    TIKU_REG32(ESP32C3_PERIP_CLK_EN0) &= ~ESP32C3_PERIP_SARADC;
    TIKU_REG32(ESP32C3_RTC_SENSOR_CTRL) &= ~ESP32C3_RTC_SAR_POWER;
}

void tiku_trng_arch_init(void) {
    uint32_t conf = TIKU_REG32(ESP32C3_RTC_CLK_CONF);

    TIKU_REG32(ESP32C3_RTC_CLK_CONF) =
        (conf & ~ESP32C3_RTC_RCFAST_OFF) | ESP32C3_RTC_RCFAST_TO_DIG;
    trng_ready = 1U;
}

void tiku_trng_arch_radio(int on) {
    trng_radio = (uint8_t)(on != 0);
}

int tiku_trng_arch_read_bytes(uint8_t *buf, size_t len) {
    int adc;

    if (buf == NULL) {
        return TIKU_TRNG_ERR_INVALID;
    }
    if (!trng_ready) {
        tiku_trng_arch_init();
    }
    adc = !trng_radio;
    if (adc) {
        noise_on();
        tiku_cpu_esp32c3_delay_us(TRNG_START_US);
    }
    while (len > 0U) {
        uint32_t word;

        tiku_cpu_esp32c3_delay_us(TRNG_GAP_US);
        word = TIKU_REG32(ESP32C3_RNG_DATA);
        /* Spend all four bytes before reading another word. */
        for (unsigned i = 0U; i < 4U && len > 0U; i++) {
            *buf++ = (uint8_t)(word & 0xFFU);
            word >>= 8;
            len--;
        }
    }
    if (adc) {
        noise_off();
    }
    return TIKU_TRNG_OK;
}

int tiku_trng_arch_read_u32(uint32_t *out) {
    return tiku_trng_arch_read_bytes((uint8_t *)out, sizeof *out);
}
