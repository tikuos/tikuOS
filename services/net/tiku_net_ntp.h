/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_ntp.h - shared asynchronous SNTP service.
 *
 * Runs one SNTP sync at a time across shell commands, /sys/net/ntp writes,
 * and post-DHCP hooks.  Tracks server configuration, state, last successful
 * UTC update, and last error independently of link status.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NET_NTP_H_
#define TIKU_NET_NTP_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum server string length (hostname or dotted IPv4), excluding NUL. */
#define TIKU_NET_NTP_SERVER_MAX 63u

/** Managed SNTP service states. */
typedef enum {
    TIKU_NET_NTP_IDLE = 0,
    TIKU_NET_NTP_RESOLVING,
    TIKU_NET_NTP_QUERYING,
    TIKU_NET_NTP_SYNCED,
    TIKU_NET_NTP_ERROR
} tiku_net_ntp_state_t;

/** Snapshot of SNTP service state. */
typedef struct {
    tiku_net_ntp_state_t state;
    char     server[TIKU_NET_NTP_SERVER_MAX + 1u];
    uint32_t last_sync_utc;
    char     last_error[48];
} tiku_net_ntp_status_t;

/** @brief Reset SNTP service state to defaults (preserving no active socket). */
void tiku_net_ntp_init(void);

/**
 * @brief Set the configured NTP server (dotted IPv4 or hostname).
 * @return 0 on success, negative TIKU_VFS_* error on invalid input or busy.
 */
int tiku_net_ntp_set_server(const char *server, size_t len);

/**
 * @brief Start an asynchronous SNTP sync bound to @p link_gen.
 *
 * Rejects with TIKU_VFS_EBUSY if a sync is already in flight, or
 * TIKU_VFS_ENOTSUP if no IPv4 link is active.
 */
int tiku_net_ntp_sync(uint32_t link_gen);

/**
 * @brief Abort any in-flight SNTP/DNS exchange and unbind its UDP socket.
 *
 * Preserves last_sync_utc from any earlier successful sync.
 */
void tiku_net_ntp_abort(void);

/**
 * @brief Advance an in-flight SNTP sync; call periodically from the manager.
 *
 * If @p current_link_gen differs from the generation active when the sync
 * started, the in-flight operation is aborted and discarded.
 *
 * @return 1 if state changed (caller should bump snapshot generation), 0 else.
 */
int tiku_net_ntp_poll(uint32_t current_link_gen);

/** @brief Copy a passive snapshot of SNTP state. */
void tiku_net_ntp_status(tiku_net_ntp_status_t *out);

/** @brief Return the human-readable state name for @p state. */
const char *tiku_net_ntp_state_name(tiku_net_ntp_state_t state);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_NET_NTP_H_ */
