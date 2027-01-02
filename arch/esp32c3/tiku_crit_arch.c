/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crit_arch.c - ESP32-C3 critical sections over the interrupt lines.
 *
 * Snapshots the enabled lines, disables all but the ones the caller asks to
 * preserve, and restores the snapshot on exit.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <hal/tiku_crit_hal.h>
#include <kernel/timers/tiku_crit.h>
#include <stdint.h>

#include "tiku_irq_arch.h"

/** @brief The lines enabled when the window opened. */
static uint32_t crit_saved;

void tiku_crit_arch_mask_irqs(uint8_t preserve_mask) {
    uint32_t keep = 0UL;

    /* Each flag keeps one line: the tick, the htimer or pin edges; every
     * other enabled line is disabled.  The console is polled and has no line,
     * so TIKU_CRIT_PRESERVE_UART keeps none. */
    if (preserve_mask & TIKU_CRIT_PRESERVE_TICK) {
        keep |= 1UL << TIKU_ESP32C3_LINE_TICK;
    }
    if (preserve_mask & TIKU_CRIT_PRESERVE_HTIMER) {
        keep |= 1UL << TIKU_ESP32C3_LINE_HTIMER;
    }
    if (preserve_mask & TIKU_CRIT_PRESERVE_GPIO) {
        keep |= 1UL << TIKU_ESP32C3_LINE_GPIO;
    }
    crit_saved = tiku_esp32c3_irq_enabled();
    tiku_esp32c3_irq_set_enabled(crit_saved & keep);
}

void tiku_crit_arch_unmask_irqs(void) {
    tiku_esp32c3_irq_set_enabled(crit_saved);
}
