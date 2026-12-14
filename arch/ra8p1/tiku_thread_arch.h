/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread_arch.h - RA8P1 per-worker newlib reentrancy state.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_RA8P1_THREAD_ARCH_H_
#define TIKU_RA8P1_THREAD_ARCH_H_

#include <stdint.h>

/** @brief Clear the C-library state of a worker slot before reuse or exit. */
void tiku_ra8p1_reent_init(uint8_t slot);

#endif /* TIKU_RA8P1_THREAD_ARCH_H_ */
