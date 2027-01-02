/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_knob_hal.h - what a port supplies for a board's rotary knob.
 *
 * The knob has two turn contacts, A and B, and a push button.  The port
 * reads the three pins and raises an interrupt on each of their edges;
 * interfaces/knob counts the turns.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_KNOB_HAL_H_
#define TIKU_KNOB_HAL_H_

#include <stdint.h>

#define TIKU_KNOB_B     0x01U   /**< Contact B reads high */
#define TIKU_KNOB_A     0x02U   /**< Contact A reads high */
#define TIKU_KNOB_DOWN  0x04U   /**< The button is held down */

/**
 * @brief Make the knob's three pins inputs with the pulls the board needs.
 * @return 0, or -1 when the board has no such pin.
 */
int tiku_knob_arch_init(void);

/** @brief The three pins now, as TIKU_KNOB_A, TIKU_KNOB_B and TIKU_KNOB_DOWN. */
uint8_t tiku_knob_arch_read(void);

/**
 * @brief Raise an interrupt on both edges of the three pins.
 * The interrupt calls tiku_knob_edge() with what tiku_knob_arch_read()
 * returns after the edge; it posts no TIKU_EVENT_GPIO for these pins.
 * @return 0, or -1 when a pin has no interrupt.
 */
int tiku_knob_arch_arm(void);

#endif /* TIKU_KNOB_HAL_H_ */
