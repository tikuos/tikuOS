/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 * tiku_touch_ready_arch.h - touch report indication on EK-RA8P1.
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_TOUCH_READY_ARCH_H_
#define TIKU_TOUCH_READY_ARCH_H_

/** @brief Enable latching of the panel's report indication on IRQ19. */
void tiku_touch_ready_arch_open(void);

/** @brief Consume one or more latched indications, returning whether any arrived. */
int tiku_touch_ready_arch_take(void);

/** @brief Detach the panel report indication. */
void tiku_touch_ready_arch_close(void);
#endif
