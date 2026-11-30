/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_ble_arch.h - P4X Bluetooth transport lifecycle.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_P4_HOSTED_BLE_ARCH_H_
#define TIKU_P4_HOSTED_BLE_ARCH_H_
#include <interfaces/bluetooth/tiku_bt_transport.h>
/** @brief Claim the SDIO controller and start the onboard C6. */
int tiku_p4_hosted_ble_open(void);
/** @brief Advance startup. Returns one when HCI is ready, zero while waiting, negative on failure.
 */
int tiku_p4_hosted_ble_prepare(void);
/** @brief Stop transfers and relinquish the controller. */
void tiku_p4_hosted_ble_close(void);
extern const tiku_bt_transport_t tiku_p4_hosted_ble_transport;
#endif
