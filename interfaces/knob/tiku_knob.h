/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_knob.h - a board's rotary knob: clicks turned and its push button.
 *
 * The port's pin interrupt hands each edge to tiku_knob_edge(), which counts
 * whole clicks from the two turn contacts.  A board header with a knob
 * defines TIKU_BOARD_KNOB as 1.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_KNOB_H_
#define TIKU_KNOB_H_

#include <stdint.h>
#include "tiku.h"

#ifndef TIKU_BOARD_KNOB_CLICK_EDGES
/** @brief Level changes between two clicks: 4, or 2 on a knob that also
 *         rests with both contacts closed.  A board header sets it. */
#define TIKU_BOARD_KNOB_CLICK_EDGES 4
#endif

/** @brief Called from the pin interrupt after a click or a button change. */
typedef void (*tiku_knob_changed_fn)(void);

/**
 * @brief Set the position to 0, read the pins and arm their interrupts.
 * @param changed  Called in the interrupt after each click and each change
 *                 of the button; NULL for no call.
 * @return 0, or -1 when the port cannot read or arm a pin.
 */
int tiku_knob_init(tiku_knob_changed_fn changed);

/**
 * @brief Clicks turned since tiku_knob_init(): up by one for each click
 *        where contact A changes before contact B, down by one for each
 *        click the other way.
 */
int32_t tiku_knob_position(void);

/** @brief 1 while the button is held down, 0 otherwise. */
uint8_t tiku_knob_pressed(void);

/**
 * @brief Take the pins' levels after an edge.  Safe in an interrupt.
 * @param pins  TIKU_KNOB_A, TIKU_KNOB_B and TIKU_KNOB_DOWN as read now.
 * @return 1 or -1 when this edge completed a click, 0 otherwise.
 */
int8_t tiku_knob_edge(uint8_t pins);

#endif /* TIKU_KNOB_H_ */
