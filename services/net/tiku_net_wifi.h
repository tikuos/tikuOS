/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_wifi.h - managed Wi-Fi transport adapter for services/net.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NET_WIFI_H_
#define TIKU_NET_WIFI_H_

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the "wifi" transport with the network manager.
 *
 * Leaves the radio powered off until activated or unlocked.
 *
 * @return Manager slot index on success, or negative TIKU_VFS_* error.
 */
int tiku_net_wifi_register(void);

/** @brief Reset adapter-local state (for host tests). */
void tiku_net_wifi_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_NET_WIFI_H_ */
