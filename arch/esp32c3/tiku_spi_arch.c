/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_spi_arch.c - ESP32-C3 SPI2 master, polled in 64-byte batches.
 *
 * The bus clock comes from the 80 MHz output of the PLL, so it does not
 * follow the core's rate.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <stdint.h>

#include "tiku.h"
#include "tiku_spi_arch.h"
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_esp32c3_regs.h"
#include "tiku_irq_arch.h"
#include <interfaces/gpio/tiku_gpio_owner.h>

/* One batch: the controller's data buffer. */
#define SPI_BATCH       64U

/* Polls for a configuration to reach the bus clock's domain. */
#define SPI_SYNC_SPINS  4096U

/* A batch at the slowest clock, 78 kHz, takes 6.6 ms. */
#define SPI_WAIT        (20UL * (ESP32C3_SYSTIMER_HZ / 1000UL))

/* SCK, MOSI, and MISO where the board wires one. */
static const uint8_t spi_pin[3] = {TIKU_BOARD_SPI0_SCK_PIN,
                                   TIKU_BOARD_SPI0_MOSI_PIN,
                                   TIKU_BOARD_SPI0_MISO_PIN};
static const char spi_owner[] = "spi2";
static uint8_t spi_open;

/** @brief Whether the board wires pin @p n of spi_pin[]. */
static int wired(unsigned n) {
    return spi_pin[n] < ESP32C3_GPIO_COUNT;
}

/** @brief Release the first @p n wired pins. */
static void pins_release(unsigned n) {
    while (n-- > 0U) {
        if (wired(n)) {
            (void)tiku_gpio_release(spi_pin[n] / 8U + 1U, spi_pin[n] % 8U,
                                    spi_owner);
        }
    }
}

/**
 * @brief The CLOCK register for SCK = 80 MHz / @p div.
 *
 * The controller divides by (pre + 1)(n + 1), pre 0..15 and n 1..63; this
 * takes the smallest such product at or above @p div, high for half of it.
 * A divider of 1 passes the source on.
 */
static uint32_t clock_word(uint32_t div) {
    uint32_t pre, n, best_pre = 15U, best_n = 63U, best = 1024U;

    if (div <= 1U) {
        return ESP32C3_SPI_CLK_UNDIVIDED;
    }
    for (pre = 0U; pre < 16U; pre++) {
        for (n = 1U; n < 64U; n++) {
            uint32_t d = (pre + 1U) * (n + 1U);

            if (d >= div && d < best) {
                best = d;
                best_pre = pre;
                best_n = n;
            }
        }
    }
    return best_n | (((best_n + 1U) / 2U - 1U) << 6) | (best_n << 12) |
           (best_pre << 18);
}

/** @brief Move the configuration into the bus clock's domain. */
static int spi_sync(void) {
    TIKU_REG32(ESP32C3_SPI2_CMD) = ESP32C3_SPI_UPDATE;
    for (unsigned n = 0U; n < SPI_SYNC_SPINS; n++) {
        if ((TIKU_REG32(ESP32C3_SPI2_CMD) & ESP32C3_SPI_UPDATE) == 0UL) {
            return TIKU_SPI_OK;
        }
    }
    return TIKU_SPI_ERR_TIMEOUT;
}

int tiku_esp32c3_spi_run(uint32_t bytes) {
    uint64_t t0;

    TIKU_REG32(ESP32C3_SPI2_MS_DLEN) = 8UL * bytes - 1UL;
    if (spi_sync() != TIKU_SPI_OK) {
        return TIKU_SPI_ERR_TIMEOUT;
    }
    TIKU_REG32(ESP32C3_SPI2_INT_CLR) = ESP32C3_SPI_TRANS_DONE;
    TIKU_REG32(ESP32C3_SPI2_CMD) = ESP32C3_SPI_USR;
    for (unsigned n = 0U; n < 64U; n++) {
        if (TIKU_REG32(ESP32C3_SPI2_INT_RAW) & ESP32C3_SPI_TRANS_DONE) {
            return TIKU_SPI_OK;
        }
    }
    /* A slow clock: poll against the time. */
    t0 = tiku_cpu_esp32c3_systimer();
    while ((TIKU_REG32(ESP32C3_SPI2_INT_RAW) & ESP32C3_SPI_TRANS_DONE) == 0UL) {
        if (tiku_cpu_esp32c3_systimer() - t0 > SPI_WAIT) {
            return TIKU_SPI_ERR_TIMEOUT;
        }
    }
    return TIKU_SPI_OK;
}

/**
 * @brief Exchange @p len bytes, a batch at a time.
 *
 * A NULL @p tx sends 0xFF; a NULL @p rx discards what arrives.
 */
static int spi_exchange(const uint8_t *tx, uint8_t *rx, uint16_t len) {
    if (!spi_open) {
        return TIKU_SPI_ERR_PARAM;
    }
    while (len > 0U) {
        unsigned n = (len > SPI_BATCH) ? SPI_BATCH : len;
        int rc;

        for (unsigned i = 0U; i < n; i += 4U) {
            uint32_t w = 0xFFFFFFFFUL;

            for (unsigned k = 0U; tx != NULL && k < 4U && i + k < n; k++) {
                w &= ~(0xFFUL << (8U * k));
                w |= (uint32_t)tx[i + k] << (8U * k);
            }
            TIKU_REG32(ESP32C3_SPI2_W(i / 4U)) = w;
        }
        rc = tiku_esp32c3_spi_run(n);
        if (rc != TIKU_SPI_OK) {
            return rc;
        }
        for (unsigned i = 0U; rx != NULL && i < n; i++) {
            rx[i] = (uint8_t)(TIKU_REG32(ESP32C3_SPI2_W(i / 4U)) >>
                              (8U * (i % 4U)));
        }
        tx = (tx != NULL) ? tx + n : NULL;
        rx = (rx != NULL) ? rx + n : NULL;
        len = (uint16_t)(len - n);
    }
    return TIKU_SPI_OK;
}

int tiku_spi_arch_init(const tiku_spi_config_t *config) {
    uint32_t user, s;

    if (config == NULL || config->mode > TIKU_SPI_MODE_3 ||
        config->bit_order > TIKU_SPI_LSB_FIRST || config->prescaler == 0U ||
        !wired(0U) || !wired(1U)) {
        return TIKU_SPI_ERR_PARAM;
    }
    tiku_spi_arch_close();
    for (unsigned n = 0U; n < 3U; n++) {
        if (wired(n) && tiku_gpio_claim(spi_pin[n] / 8U + 1U, spi_pin[n] % 8U,
                                        spi_owner) != 0) {
            pins_release(n);
            return TIKU_SPI_ERR_PARAM;
        }
    }
    s = tiku_esp32c3_mie_off();
    TIKU_REG32(ESP32C3_PERIP_CLK_EN0) |= ESP32C3_PERIP_SPI2;
    TIKU_REG32(ESP32C3_PERIP_RST_EN0) |= ESP32C3_PERIP_SPI2;
    TIKU_REG32(ESP32C3_PERIP_RST_EN0) &= ~ESP32C3_PERIP_SPI2;
    tiku_esp32c3_mie_restore(s);

    TIKU_REG32(ESP32C3_SPI2_CLK_GATE) = ESP32C3_SPI_CLK_PLL80;
    TIKU_REG32(ESP32C3_SPI2_SLAVE) = 0UL;
    TIKU_REG32(ESP32C3_SPI2_DMA_CONF) = 0UL;
    TIKU_REG32(ESP32C3_SPI2_INT_ENA) = 0UL;
    TIKU_REG32(ESP32C3_SPI2_USER1) = 0UL;
    TIKU_REG32(ESP32C3_SPI2_USER2) = 0UL;
    TIKU_REG32(ESP32C3_SPI2_CLOCK) = clock_word(config->prescaler);
    /* The output edge is the controller's other edge in modes 1 and 2. */
    user = ESP32C3_SPI_DOUTDIN | ESP32C3_SPI_USR_MOSI | ESP32C3_SPI_USR_MISO;
    if (config->mode == TIKU_SPI_MODE_1 || config->mode == TIKU_SPI_MODE_2) {
        user |= ESP32C3_SPI_CK_OUT_EDGE;
    }
    TIKU_REG32(ESP32C3_SPI2_USER) = user;
    TIKU_REG32(ESP32C3_SPI2_MISC) = ESP32C3_SPI_CS_ALL_OFF |
        ((config->mode >= TIKU_SPI_MODE_2) ? ESP32C3_SPI_CK_IDLE_HIGH : 0UL);
    TIKU_REG32(ESP32C3_SPI2_CTRL) =
        (TIKU_REG32(ESP32C3_SPI2_CTRL) & ~ESP32C3_SPI_LSB_ORDER) |
        ((config->bit_order == TIKU_SPI_LSB_FIRST) ? ESP32C3_SPI_LSB_ORDER
                                                   : 0UL);
    if (spi_sync() != TIKU_SPI_OK) {
        pins_release(3U);
        return TIKU_SPI_ERR_TIMEOUT;
    }

    tiku_esp32c3_gpio_init_output(spi_pin[0]);
    tiku_esp32c3_gpio_init_output(spi_pin[1]);
    TIKU_REG32(ESP32C3_GPIO_OUT_SEL(spi_pin[0])) = ESP32C3_SIG_SPI2_CLK;
    TIKU_REG32(ESP32C3_GPIO_OUT_SEL(spi_pin[1])) = ESP32C3_SIG_SPI2_D;
    if (wired(2U)) {
        (void)tiku_gpio_arch_set_input(spi_pin[2] / 8U + 1U, spi_pin[2] % 8U);
    }
    /* With no MISO the input reads ones, as an idle line does. */
    TIKU_REG32(ESP32C3_GPIO_IN_SEL(ESP32C3_SIG_SPI2_Q)) =
        ESP32C3_GPIO_IN_MATRIX |
        (wired(2U) ? (uint32_t)spi_pin[2] : ESP32C3_GPIO_IN_ONE);
    spi_open = 1U;
    return TIKU_SPI_OK;
}

void tiku_spi_arch_close(void) {
    if (!spi_open) {
        return;
    }
    for (unsigned n = 0U; n < 3U; n++) {
        if (wired(n)) {
            (void)tiku_gpio_arch_set_input(spi_pin[n] / 8U + 1U,
                                           spi_pin[n] % 8U);
            TIKU_REG32(ESP32C3_GPIO_OUT_SEL(spi_pin[n])) = ESP32C3_GPIO_SIG_OUT;
        }
    }
    TIKU_REG32(ESP32C3_PERIP_CLK_EN0) &= ~ESP32C3_PERIP_SPI2;
    pins_release(3U);
    spi_open = 0U;
}

uint8_t tiku_spi_arch_transfer(uint8_t tx_byte) {
    uint8_t rx = 0xFFU;

    (void)spi_exchange(&tx_byte, &rx, 1U);
    return rx;
}

int tiku_spi_arch_write(const uint8_t *buf, uint16_t len) {
    return (buf == NULL) ? TIKU_SPI_ERR_PARAM : spi_exchange(buf, NULL, len);
}

int tiku_spi_arch_read(uint8_t *buf, uint16_t len) {
    return (buf == NULL) ? TIKU_SPI_ERR_PARAM : spi_exchange(NULL, buf, len);
}

int tiku_spi_arch_write_read(const uint8_t *tx_buf, uint8_t *rx_buf,
                             uint16_t len) {
    return (tx_buf == NULL || rx_buf == NULL)
               ? TIKU_SPI_ERR_PARAM : spi_exchange(tx_buf, rx_buf, len);
}
