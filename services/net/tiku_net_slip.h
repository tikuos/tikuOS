/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_slip.h - managed SLIP transport over the console 0x40 channel.
 *
 * Registers "slip" with tiku_net_mgr; RX uses services/console 0x40/0xF0
 * and TX uses an optional queued transmitter or tiku_kits_net_slip_send().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NET_SLIP_H_
#define TIKU_NET_SLIP_H_

#include "tiku_net_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Optional asynchronous/queued SLIP frame transmitter hook.
 *
 * Must reserve space for the complete encoded frame before returning 0, or
 * return a negative error without writing partial bytes.
 */
typedef int (*tiku_net_slip_tx_fn)(const uint8_t *pkt, uint16_t len);

/** @brief Install a queued frame transmitter (NULL restores direct SLIP TX). */
void tiku_net_slip_set_tx(tiku_net_slip_tx_fn tx_fn);

/** @brief Set the reported serial baud rate for /sys/net/slip/baud. */
void tiku_net_slip_set_baud(uint32_t baud);

/**
 * @brief Register the managed "slip" transport with tiku_net_mgr.
 *
 * Uses TIKU_KITS_NET_IP_ADDR (or 172.16.7.2) with /24 netmask as initial
 * static config.
 *
 * @return Slot index on success, or negative TIKU_VFS_* error.
 */
int tiku_net_slip_register(void);

/** @brief Reset SLIP runtime state and counters (for host tests). */
void tiku_net_slip_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_NET_SLIP_H_ */
