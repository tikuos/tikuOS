/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_knob.c - clicks of a rotary knob from the edges of its two contacts.
 *
 * Each level change is a quarter step one way or the other.  A click counts
 * when the contacts rest again with half of TIKU_BOARD_KNOB_CLICK_EDGES
 * steps made one way; a bounce steps forth and back and counts nothing.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_knob.h"
#include "tiku.h"
#include <hal/tiku_knob_hal.h>

#define KNOB_TURN   (TIKU_KNOB_A | TIKU_KNOB_B)

static volatile int32_t knob_position;
static volatile uint8_t knob_pins;      /* as tiku_knob_edge() last saw them */
static int8_t knob_quarters;            /* quarter steps since the last rest */
static tiku_knob_changed_fn knob_changed;

/* Quarter step by (levels before << 2 | levels now), A in bit 1: +1 along
 * 11, 01, 00, 10, 11, where A falls first; -1 the other way; 0 when no
 * contact or both contacts changed. */
static const int8_t knob_step[16] = {
    0, -1, 1, 0,   1, 0, 0, -1,   -1, 0, 0, 1,   0, 1, -1, 0
};

/** @brief Whether the knob rests at @p turn, the levels of A and B. */
static uint8_t knob_rests(uint8_t turn)
{
#if TIKU_BOARD_KNOB_CLICK_EDGES == 2
    return (uint8_t)(turn == KNOB_TURN || turn == 0U);
#else
    return (uint8_t)(turn == KNOB_TURN);
#endif
}

int tiku_knob_init(tiku_knob_changed_fn changed)
{
    if (tiku_knob_arch_init() != 0) {
        return -1;
    }
    knob_changed = changed;
    knob_position = 0;
    knob_quarters = 0;
    knob_pins = tiku_knob_arch_read();
    return tiku_knob_arch_arm();
}

int32_t tiku_knob_position(void)
{
    return knob_position;
}

uint8_t tiku_knob_pressed(void)
{
    return (uint8_t)((knob_pins & TIKU_KNOB_DOWN) != 0U);
}

int8_t tiku_knob_edge(uint8_t pins)
{
    uint8_t before = knob_pins;
    uint8_t turn = (uint8_t)(pins & KNOB_TURN);
    int8_t click = 0;

    knob_pins = pins;
    knob_quarters = (int8_t)(knob_quarters +
        knob_step[((before & KNOB_TURN) << 2) | turn]);
    if (knob_rests(turn)) {
        if (knob_quarters >= TIKU_BOARD_KNOB_CLICK_EDGES / 2) {
            click = 1;
        } else if (knob_quarters <= -(TIKU_BOARD_KNOB_CLICK_EDGES / 2)) {
            click = -1;
        }
        knob_quarters = 0;
        knob_position += click;
    }
    if (knob_changed != NULL &&
        (click != 0 || ((before ^ pins) & TIKU_KNOB_DOWN) != 0U)) {
        knob_changed();
    }
    return click;
}
