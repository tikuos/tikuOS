/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_knob_arch.c - the ESP32-C3-LCDkit's knob: its three pins.
 *
 * The turn contacts and the push button close to ground, so each pin has
 * its pull-up on and reads low while its contact is closed.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#include <hal/tiku_knob_hal.h>
#include <interfaces/knob/tiku_knob.h>

#include "tiku.h"
#include "tiku_gpio_arch.h"
#include "tiku_esp32c3_regs.h"

#define KNOB_A      TIKU_BOARD_KNOB_A_GPIO
#define KNOB_B      TIKU_BOARD_KNOB_B_GPIO
#define KNOB_PUSH   TIKU_BOARD_BOOT_BUTTON_GPIO
#define KNOB_PINS   ((1UL << KNOB_A) | (1UL << KNOB_B) | (1UL << KNOB_PUSH))

/** @brief The pin interrupt's call after an edge of a knob pin. */
static void knob_isr(void) {
    (void)tiku_knob_edge(tiku_knob_arch_read());
}

int tiku_knob_arch_init(void) {
    static const uint8_t pins[3] = { KNOB_A, KNOB_B, KNOB_PUSH };

    for (unsigned i = 0U; i < 3U; i++) {
        uint32_t mux;

        if (tiku_gpio_arch_set_input((uint8_t)(pins[i] / 8U + 1U),
                                     (uint8_t)(pins[i] % 8U)) != 0) {
            return -1;
        }
        mux = TIKU_REG32(ESP32C3_IO_MUX_GPIO(pins[i]));
        TIKU_REG32(ESP32C3_IO_MUX_GPIO(pins[i])) =
            (mux & ~ESP32C3_IO_MUX_FUN_PD) | ESP32C3_IO_MUX_FUN_PU;
    }
    return 0;
}

uint8_t tiku_knob_arch_read(void) {
    uint32_t in = TIKU_REG32(ESP32C3_GPIO_IN);

    return (uint8_t)(((in >> KNOB_A) & 1UL ? TIKU_KNOB_A : 0U) |
                     ((in >> KNOB_B) & 1UL ? TIKU_KNOB_B : 0U) |
                     ((in >> KNOB_PUSH) & 1UL ? 0U : TIKU_KNOB_DOWN));
}

int tiku_knob_arch_arm(void) {
    return tiku_esp32c3_gpio_irq_direct(KNOB_PINS, knob_isr);
}
