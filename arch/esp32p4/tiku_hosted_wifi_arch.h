/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_wifi_arch.h - P4X ESP-Hosted Wi-Fi driver and encrypted vault.
 *
 * Implements interfaces/wireless/tiku_wireless.h over the shared P4X
 * ESP-Hosted SDIO owner (tiku_hosted_sdio_arch.h) and backs encrypted
 * profile persistence in the P4X durable mirror.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_P4_HOSTED_WIFI_ARCH_H_
#define TIKU_P4_HOSTED_WIFI_ARCH_H_

#include <stdint.h>
#include <interfaces/wireless/tiku_wireless.h>

/** Driver RPC and Ethernet plane counters. */
typedef struct {
    uint32_t rpc_tx;
    uint32_t rpc_rx;
    uint32_t stale_rpc_replies;
    uint32_t rpc_timeouts;
    uint32_t events;
    uint32_t eth_tx;
    uint32_t eth_rx;
} tiku_p4_hosted_wifi_stats_t;

/** @brief Advance Hosted Wi-Fi RPC, scan/join state machine and STA RX delivery. */
int tiku_p4_hosted_wifi_poll(void);

/** @brief Copy Hosted Wi-Fi driver counters into @p out. */
void tiku_p4_hosted_wifi_stats(tiku_p4_hosted_wifi_stats_t *out);

/** @brief Reset Hosted Wi-Fi driver volatile state (for host tests). */
void tiku_p4_hosted_wifi_reset(void);

/** @brief Remember active station credentials in RAM for explicit vault save. */
void tiku_p4_hosted_wifi_vault_remember(const char *ssid, const char *psk,
                                        tiku_wireless_auth_t auth);

/** @brief Wipe volatile cached credentials and clear unlocked state. */
void tiku_p4_hosted_wifi_vault_clear_cache(void);

/** @brief Erase persisted vault record and wipe volatile cache. */
int tiku_p4_hosted_wifi_vault_forget(void);

/** @brief Reset volatile vault runtime flags without altering durable storage. */
void tiku_p4_hosted_wifi_vault_reset_runtime(void);

/** @brief Return 1 when the P4X durable store is ready for vault commits. */
int tiku_p4_hosted_wifi_vault_storage_ready(void);

/** @brief Mark P4X durable storage ready/unready for vault commits. */
void tiku_p4_hosted_wifi_vault_set_storage_ready(int ready);

#endif /* TIKU_P4_HOSTED_WIFI_ARCH_H_ */
