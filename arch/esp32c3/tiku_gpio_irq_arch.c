/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_gpio_irq_arch.c - ESP32-C3 pin edge interrupts.
 *
 * Every pin can interrupt: each picks its edge in its own PIN register and
 * all of them share one matrix source, so one line serves the whole bank.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>

#include <hal/tiku_gpio_irq_hal.h>
#include <interfaces/gpio/tiku_gpio.h>
#include <kernel/process/tiku_process.h>

#include "tiku_gpio_arch.h"
#include "tiku_irq_arch.h"
#include "tiku_esp32c3_regs.h"

static volatile uint32_t gpio_armed;
static volatile uint32_t gpio_direct;   /* armed pins that call gpio_direct_fn */
static void (*gpio_direct_fn)(void);
static uint8_t gpio_line_ready;

/** @brief Every armed pin that fired: clear, then one call for the pins of
 *         tiku_esp32c3_gpio_irq_direct() and one event for each other pin. */
static void gpio_isr(void) {
    uint32_t st = TIKU_REG32(ESP32C3_GPIO_PCPU_INT) & gpio_armed;

    /* Cleared before the call and the posts: an edge during them sets the
     * bit again and raises the interrupt again. */
    TIKU_REG32(ESP32C3_GPIO_STATUS_W1TC) = st;
    if ((st & gpio_direct) != 0UL) {
        gpio_direct_fn();
        st &= ~gpio_direct;
    }
    while (st != 0UL) {
        unsigned n = (unsigned)__builtin_ctz(st);

        st &= st - 1UL;
        tiku_process_post(TIKU_PROCESS_BROADCAST, TIKU_EVENT_GPIO,
                          (tiku_event_data_t)
                          TIKU_GPIO_IRQ_PACK(n / 8U + 1U, n % 8U));
    }
}

/** @brief Make GPIO @p n an input that interrupts on edge @p type (1 rising,
 *         2 falling, 3 both), with no edge pending as it is armed. */
static void gpio_arm(unsigned n, uint32_t type) {
    uint32_t reg, s;

    /* The edge detector watches the pad, so the pin has to be an input. */
    (void)tiku_gpio_arch_set_input((uint8_t)(n / 8U + 1U), (uint8_t)(n % 8U));
    reg = TIKU_REG32(ESP32C3_GPIO_PIN(n)) &
          ~(ESP32C3_GPIO_PIN_TYPE_MSK | ESP32C3_GPIO_PIN_ENA_MSK);
    reg |= type << ESP32C3_GPIO_PIN_TYPE_POS;
    TIKU_REG32(ESP32C3_GPIO_PIN(n)) = reg;
    /* Clear any edge latched while the pin was being configured, so arming
     * delivers no stale edge. */
    TIKU_REG32(ESP32C3_GPIO_STATUS_W1TC) = 1UL << n;

    s = tiku_esp32c3_mie_off();
    gpio_armed |= 1UL << n;
    TIKU_REG32(ESP32C3_GPIO_PIN(n)) = reg | ESP32C3_GPIO_PIN_ENA_PCPU;
    if (!gpio_line_ready) {
        tiku_esp32c3_irq_attach(TIKU_ESP32C3_LINE_GPIO, ESP32C3_SRC_GPIO,
                                 TIKU_ESP32C3_LEVEL_DEFAULT, gpio_isr);
        tiku_esp32c3_irq_enable(TIKU_ESP32C3_LINE_GPIO);
        gpio_line_ready = 1U;
    }
    tiku_esp32c3_mie_restore(s);
}

int tiku_gpio_irq_arch_enable(uint8_t port, uint8_t pin,
                              tiku_gpio_edge_t edge) {
    int n = tiku_esp32c3_gpio_num(port, pin);
    uint32_t type;

    if (n < 0) {
        return TIKU_GPIO_IRQ_ERR_INVALID;
    }
    switch (edge) {
    case TIKU_GPIO_EDGE_RISING:  type = 1UL; break;
    case TIKU_GPIO_EDGE_FALLING: type = 2UL; break;
    case TIKU_GPIO_EDGE_BOTH:    type = 3UL; break;
    default:                     return TIKU_GPIO_IRQ_ERR_INVALID;
    }
    gpio_direct &= ~(1UL << n);
    gpio_arm((unsigned)n, type);
    return TIKU_GPIO_IRQ_OK;
}

int tiku_esp32c3_gpio_irq_direct(uint32_t pins, void (*fn)(void)) {
    uint32_t s;

    if (fn == NULL || pins == 0UL) {
        return -1;
    }
    for (unsigned n = 0U; n < 32U; n++) {
        if ((pins & (1UL << n)) != 0UL &&
            (n >= ESP32C3_GPIO_COUNT ||
             tiku_esp32c3_gpio_num((uint8_t)(n / 8U + 1U),
                                   (uint8_t)(n % 8U)) < 0)) {
            return -1;
        }
    }
    s = tiku_esp32c3_mie_off();
    gpio_direct_fn = fn;
    gpio_direct = pins;
    tiku_esp32c3_mie_restore(s);
    for (unsigned n = 0U; n < ESP32C3_GPIO_COUNT; n++) {
        if ((pins & (1UL << n)) != 0UL) {
            gpio_arm(n, 3UL);
        }
    }
    return 0;
}

int tiku_gpio_irq_arch_disable(uint8_t port, uint8_t pin) {
    int n = tiku_esp32c3_gpio_num(port, pin);
    uint32_t s;

    if (n < 0) {
        return TIKU_GPIO_IRQ_ERR_INVALID;
    }
    s = tiku_esp32c3_mie_off();
    TIKU_REG32(ESP32C3_GPIO_PIN(n)) &=
        ~(ESP32C3_GPIO_PIN_TYPE_MSK | ESP32C3_GPIO_PIN_ENA_MSK);
    TIKU_REG32(ESP32C3_GPIO_STATUS_W1TC) = 1UL << n;
    gpio_armed &= ~(1UL << n);
    tiku_esp32c3_mie_restore(s);
    return TIKU_GPIO_IRQ_OK;
}
