/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_irq_arch.c - ESP32-C3 interrupt lines over the interrupt matrix.
 *
 * Every interrupt enters at the trap entry and reaches its handler through
 * tiku_esp32c3_irq_dispatch().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <stdint.h>

#include "tiku_irq_arch.h"
#include "tiku_esp32c3_regs.h"

static tiku_esp32c3_isr_t irq_isr[ESP32C3_INT_LINES];
static volatile uint32_t  irq_on;
static volatile uint32_t  irq_spurious;
static volatile uint32_t  irq_flash;    /* lines whose handlers run in flash */

/* The switching handler and its line; there is at most one. */
static tiku_esp32c3_switch_t irq_switch;
static uint32_t irq_switch_line = ESP32C3_INT_LINES;

/* Order the controller write before what follows; a host model defines its
 * own. */
#ifndef TIKU_ESP32C3_IRQ_FENCE
#define TIKU_ESP32C3_IRQ_FENCE() __asm__ volatile ("fence" ::: "memory")
#endif

/** @brief Whether @p line is one of the core's 31. */
static int line_valid(unsigned line) {
    return line >= 1U && line < ESP32C3_INT_LINES;
}

/** @brief Write the set of enabled lines; called with MIE off. */
static void lines_write(uint32_t lines) {
    irq_on = lines;
    TIKU_REG32(ESP32C3_INT_ENABLE) = lines;
    TIKU_ESP32C3_IRQ_FENCE();
}

void tiku_esp32c3_irq_init(void) {
    (void)tiku_esp32c3_mie_off();
    lines_write(0UL);
    for (unsigned i = 0U; i < ESP32C3_INT_LINES; i++) {
        irq_isr[i] = NULL;
    }
    irq_flash = 0UL;
    irq_switch = NULL;
    irq_switch_line = ESP32C3_INT_LINES;
    /* Clear every source's map, the ROM's routes included: a source raises
     * no line until it is attached. */
    for (unsigned s = 0U; s < ESP32C3_INTMTX_SOURCES; s++) {
        TIKU_REG32(ESP32C3_INTMTX_MAP(s)) = 0UL;
    }
    TIKU_REG32(ESP32C3_INT_TYPE) = 0UL;         /* every line by level */
    TIKU_REG32(ESP32C3_INT_CLEAR) = 0UL;
    TIKU_REG32(ESP32C3_INT_THRESH) = 1UL;       /* every priority in use */
    TIKU_ESP32C3_IRQ_FENCE();
}

void tiku_esp32c3_irq_attach(unsigned line, unsigned source,
                             unsigned level, tiku_esp32c3_isr_t isr) {
    uint32_t s;

    if (!line_valid(line) || source >= ESP32C3_INTMTX_SOURCES) {
        return;
    }
    level = (level == 0U) ? 1U : (level > 15U ? 15U : level);
    tiku_esp32c3_irq_disable(line);
    s = tiku_esp32c3_mie_off();
    irq_isr[line] = isr;
    TIKU_REG32(ESP32C3_INT_PRI(line)) = level;
    TIKU_REG32(ESP32C3_INTMTX_MAP(source)) = line;
    TIKU_ESP32C3_IRQ_FENCE();
    tiku_esp32c3_mie_restore(s);
}

void tiku_esp32c3_irq_attach_switch(unsigned line, unsigned source,
                                    unsigned level, tiku_esp32c3_switch_t fn) {
    tiku_esp32c3_irq_attach(line, source, level, NULL);
    irq_switch_line = line;
    irq_switch = fn;
}

void tiku_esp32c3_irq_enable(unsigned line) {
    uint32_t s;

    if (!line_valid(line)) {
        return;
    }
    s = tiku_esp32c3_mie_off();
    lines_write(irq_on | (1UL << line));
    tiku_esp32c3_mie_restore(s);
}

void tiku_esp32c3_irq_disable(unsigned line) {
    uint32_t s;

    if (!line_valid(line)) {
        return;
    }
    s = tiku_esp32c3_mie_off();
    lines_write(irq_on & ~(1UL << line));
    tiku_esp32c3_mie_restore(s);
}

uint32_t tiku_esp32c3_irq_enabled(void) {
    return irq_on;
}

void tiku_esp32c3_irq_set_enabled(uint32_t lines) {
    uint32_t s = tiku_esp32c3_mie_off();

    lines_write(lines & ~1UL);
    tiku_esp32c3_mie_restore(s);
}

uint32_t tiku_esp32c3_irq_hold(uint32_t lines) {
    uint32_t s = tiku_esp32c3_mie_off();
    uint32_t held = irq_on & lines;

    lines_write(irq_on & ~held);
    tiku_esp32c3_mie_restore(s);
    return held;
}

void tiku_esp32c3_irq_release(uint32_t held) {
    uint32_t s = tiku_esp32c3_mie_off();

    lines_write(irq_on | (held & ~1UL));
    tiku_esp32c3_mie_restore(s);
}

void tiku_esp32c3_irq_mark_flash(unsigned line, int on) {
    uint32_t s;

    if (!line_valid(line)) {
        return;
    }
    s = tiku_esp32c3_mie_off();
    if (on) {
        irq_flash |= 1UL << line;
    } else {
        irq_flash &= ~(1UL << line);
    }
    tiku_esp32c3_mie_restore(s);
}

uint32_t tiku_esp32c3_irq_flash_lines(void) {
    return irq_flash;
}

uint32_t tiku_esp32c3_irq_spurious(void) {
    return irq_spurious;
}

/**
 * @brief Every interrupt arrives here from the trap path.
 *
 * @param line   The line from mcause, 1..31
 * @param frame  The saved context
 * @return The frame to resume: @p frame, unless the switcher picks another
 */
uint32_t *tiku_esp32c3_irq_dispatch(uint32_t line, uint32_t *frame) {
    if (line == irq_switch_line && irq_switch != NULL) {
        return irq_switch(frame);
    }
    if (line < ESP32C3_INT_LINES && irq_isr[line] != NULL) {
        irq_isr[line]();
        return frame;
    }
    /* Unclaimed: disable the line, or a level source takes the core
     * forever. */
    irq_spurious++;
    if (line_valid((unsigned)line)) {
        lines_write(irq_on & ~(1UL << line));
    }
    return frame;
}
