/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_rsip_wait.h - Bound the status waits in the RSIP-E50D primitives.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_RA8P1_RSIP_WAIT_H_
#define TIKU_RA8P1_RSIP_WAIT_H_

#include <stdint.h>

/** @brief Wait for the requested bit or abort the active RSIP operation. */
void tiku_ra8p1_rsip_wait(volatile uint32_t *reg, unsigned bit, unsigned value);

/* FSP r_rsip_reg.h accepts a caller-supplied WAIT_STS. */
#define WAIT_STS(reg, bit, value) tiku_ra8p1_rsip_wait(&(reg), (bit), (value))

#endif /* TIKU_RA8P1_RSIP_WAIT_H_ */
