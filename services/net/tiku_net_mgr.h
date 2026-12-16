/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_mgr.h - single-owner network transport manager.
 *
 * Fixed transport registry, staged/committed IPv4 settings, active link
 * switching, monotonic DHCP lease lifecycle, and Wi-Fi/SLIP/NTP control.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NET_MGR_H_
#define TIKU_NET_MGR_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum number of registered transports in one build. */
#ifndef TIKU_NET_TRANSPORTS_MAX
#define TIKU_NET_TRANSPORTS_MAX 4u
#endif

/** Maximum length of a transport identifier, excluding NUL. */
#define TIKU_NET_ID_MAX 15u

/** Maximum length of last_error text, excluding NUL. */
#define TIKU_NET_ERROR_MAX 63u

/** Transport link kinds. */
typedef enum {
    TIKU_NET_KIND_NONE = 0,
    TIKU_NET_KIND_SLIP,
    TIKU_NET_KIND_WIFI,
    TIKU_NET_KIND_ETHERNET
} tiku_net_kind_t;

/** IPv4 addressing modes per transport. */
typedef enum {
    TIKU_NET_MODE_STATIC = 0,
    TIKU_NET_MODE_DHCP   = 1
} tiku_net_addr_mode_t;

/** Manager lifecycle states published at /sys/net/state. */
typedef enum {
    TIKU_NET_STATE_OFFLINE = 0,
    TIKU_NET_STATE_STARTING,
    TIKU_NET_STATE_IDLE,
    TIKU_NET_STATE_JOINING,
    TIKU_NET_STATE_ACQUIRING,
    TIKU_NET_STATE_READY,
    TIKU_NET_STATE_STOPPING,
    TIKU_NET_STATE_FAILED
} tiku_net_state_t;

/** Wi-Fi encrypted vault states published at /sys/net/wifi/vault/state. */
typedef enum {
    TIKU_NET_VAULT_ABSENT = 0,
    TIKU_NET_VAULT_LOCKED,
    TIKU_NET_VAULT_UNLOCKED,
    TIKU_NET_VAULT_BUSY,
    TIKU_NET_VAULT_FAILED
} tiku_net_vault_state_t;

/** Capability bitmask reported per transport at /sys/net/capabilities/<id>. */
#define TIKU_NET_CAP_STATIC        (1u << 0)
#define TIKU_NET_CAP_DHCP          (1u << 1)
#define TIKU_NET_CAP_WIFI_SCAN     (1u << 2)
#define TIKU_NET_CAP_WIFI_OPEN     (1u << 3)
#define TIKU_NET_CAP_WIFI_WPA2     (1u << 4)
#define TIKU_NET_CAP_WIFI_WPA3     (1u << 5)
#define TIKU_NET_CAP_WIFI_VAULT    (1u << 6)
#define TIKU_NET_CAP_WIFI_AP       (1u << 7)
#define TIKU_NET_CAP_LINK_COUNTERS (1u << 8)
#define TIKU_NET_CAP_DHCP_RENEW    (1u << 9)

/** Per-transport IPv4 configuration (staged or committed). */
typedef struct {
    tiku_net_addr_mode_t mode;
    uint8_t address[4];
    uint8_t netmask[4];
    uint8_t gateway[4];
    uint8_t dns[4];
    uint8_t dns_set;
} tiku_net_config_t;

/** Serial SLIP counters reported under /sys/net/slip. */
typedef struct {
    uint8_t  active;
    uint32_t baud;
    uint32_t tx_pkts;
    uint32_t rx_pkts;
    uint32_t rx_err;
    uint32_t tx_drops;
} tiku_net_slip_stats_t;

/**
 * @brief Transport operations supplied when registering a driver/adapter.
 *
 * start() returns 0 on accept or negative error; stop() returns 0 when stopped
 * synchronously, 1 when async stop awaits is_stopped(), or negative error.
 */
typedef struct {
    const char      *id;
    tiku_net_kind_t  kind;
    uint32_t         caps;
    tiku_net_config_t default_cfg;

    int  (*start)(void *ctx, uint32_t link_gen);
    int  (*stop)(void *ctx);
    int  (*is_stopped)(void *ctx);
    int  (*link_ready)(void *ctx);
    int  (*get_hwaddr)(void *ctx, uint8_t mac[6]);
    void (*reset_adapter)(void *ctx);

    /* Optional Wi-Fi operations (non-NULL when kind == TIKU_NET_KIND_WIFI). */
    int  (*wifi_scan)(void *ctx);
    int  (*wifi_scan_busy)(void *ctx);
    int  (*wifi_connect)(void *ctx, const char *ssid, const char *password,
                         uint8_t auth);
    int  (*wifi_disconnect)(void *ctx);
    int  (*wifi_forget)(void *ctx);
    int  (*wifi_link_state)(void *ctx);
    int  (*wifi_is_up)(void *ctx);
    int  (*wifi_is_ap)(void *ctx);
    void (*wifi_ap_poll)(void *ctx);
    void (*wifi_ap_stop_service)(void *ctx);
    int  (*wifi_profile_lifetime)(void *ctx, char *buf, size_t max);
    tiku_net_vault_state_t (*wifi_vault_state)(void *ctx);
    int  (*wifi_vault_save)(void *ctx, const char *passphrase, size_t len);
    int  (*wifi_vault_unlock)(void *ctx, const char *passphrase, size_t len);

    /* Optional SLIP counters (non-NULL when kind == TIKU_NET_KIND_SLIP). */
    void (*slip_stats)(void *ctx, tiku_net_slip_stats_t *out);

    void *ctx;
} tiku_net_transport_t;

/** Passive snapshot of manager state. */
typedef struct {
    tiku_net_state_t state;
    char     active_id[TIKU_NET_ID_MAX + 1u];
    char     target_id[TIKU_NET_ID_MAX + 1u];
    uint32_t snapshot_gen;
    uint32_t link_gen;
    uint32_t wifi_scan_gen;
    char     last_error[TIKU_NET_ERROR_MAX + 1u];
    uint8_t  transport_count;
} tiku_net_snapshot_t;

/** @brief Initialise (or reset in tests) the network manager state. */
void tiku_net_mgr_init(void);

/**
 * @brief Reserve a static VFS slot for @p id prior to driver registration.
 *
 * Idempotent for the same @p id (safe across VFS restores).  Does not publish
 * @p id in /sys/net/transports until tiku_net_mgr_register() succeeds.
 *
 * @return Slot index 0..TIKU_NET_TRANSPORTS_MAX-1, or negative TIKU_VFS_* error.
 */
int tiku_net_mgr_prepare(const char *id);

/**
 * @brief Register a transport driver with the manager and publish its ID.
 *
 * Rejects duplicate registered IDs, invalid names, NULL start/stop, or table
 * overflow.  Copies @p desc's default_cfg into both staged and committed config
 * if the slot has not already been configured.
 *
 * @return Slot index 0..TIKU_NET_TRANSPORTS_MAX-1, or negative TIKU_VFS_* error.
 */
int tiku_net_mgr_register(const tiku_net_transport_t *desc);

/** @brief Number of prepared transport slots (0..TIKU_NET_TRANSPORTS_MAX). */
unsigned tiku_net_mgr_slot_count(void);

/** @brief Number of registered (published) transports. */
unsigned tiku_net_mgr_registered_count(void);

/** @brief Return prepared slot @p index ID, or NULL if out of range. */
const char *tiku_net_mgr_slot_id(unsigned index);

/** @brief Return 1 if slot @p index has a registered transport. */
int tiku_net_mgr_slot_registered(unsigned index);

/** @brief Find slot index by ID, or -1 if absent. */
int tiku_net_mgr_find(const char *id);

/** @brief Return descriptor for registered slot @p index, or NULL. */
const tiku_net_transport_t *tiku_net_mgr_get(unsigned index);

/** @brief Find registered Wi-Fi transport slot index, or -1. */
int tiku_net_mgr_find_kind(tiku_net_kind_t kind);

/** @brief Take a passive snapshot of manager state. */
void tiku_net_mgr_snapshot(tiku_net_snapshot_t *out);

/** @brief Return the human-readable name for @p state. */
const char *tiku_net_mgr_state_name(tiku_net_state_t state);

/** @brief Copy staged config of slot @p index into @p out; 0 on success. */
int tiku_net_mgr_get_staged(unsigned index, tiku_net_config_t *out);

/** @brief Copy committed config of slot @p index into @p out; 0 on success. */
int tiku_net_mgr_get_committed(unsigned index, tiku_net_config_t *out);

/** @brief Stage addressing mode on inactive slot @p index. */
int tiku_net_mgr_stage_mode(unsigned index, tiku_net_addr_mode_t mode);

/** @brief Stage IPv4 address on inactive slot @p index. */
int tiku_net_mgr_stage_address(unsigned index, const uint8_t addr[4]);

/** @brief Stage IPv4 netmask on inactive slot @p index. */
int tiku_net_mgr_stage_netmask(unsigned index, const uint8_t mask[4]);

/** @brief Stage IPv4 gateway (0.0.0.0 clears) on inactive slot @p index. */
int tiku_net_mgr_stage_gateway(unsigned index, const uint8_t gw[4]);

/** @brief Stage DNS override (NULL clears to auto) on inactive slot @p index. */
int tiku_net_mgr_stage_dns(unsigned index, const uint8_t *dns);

/**
 * @brief Validate and commit staged settings on inactive slot @p index.
 *
 * Checks valid host address, contiguous netmask, subnet-reachable gateway on
 * Ethernet/Wi-Fi links, and DHCP capability before committing.
 */
int tiku_net_mgr_apply_config(unsigned index);

/**
 * @brief Activate transport @p id, or disable networking ("none" / NULL).
 *
 * Runs deterministic teardown of the prior link (closing link generation,
 * aborting NTP/DNS, releasing/stopping DHCP, resetting adapter/TCP, waiting
 * for stop acknowledgement) before activating the target transport.
 */
int tiku_net_mgr_activate(const char *id);

/** @brief Handle offline single-transport /sys/net/ipv4/address write. */
int tiku_net_mgr_ipv4_address_write(const uint8_t addr[4]);

/** @brief Handle /sys/net/dns/override write (NULL for "auto"). */
int tiku_net_mgr_dns_override_write(const uint8_t *addr);

/** @brief Handle /sys/net/dhcp/action ("start", "reconnect", "renew", "rebind", "release"). */
int tiku_net_mgr_dhcp_action(const char *action);

/** @brief Handle /sys/net/wifi/power ("0" or "1"). */
int tiku_net_mgr_wifi_power(uint8_t on);

/** @brief Managed Wi-Fi scan, connect, disconnect, forget, vault, lifetime. */
int tiku_net_mgr_wifi_scan(void);
int tiku_net_mgr_wifi_connect(const char *ssid, const char *password,
                              uint8_t auth);
int tiku_net_mgr_wifi_disconnect(void);
int tiku_net_mgr_wifi_forget(void);
int tiku_net_mgr_wifi_profile_lifetime(char *buf, size_t max);
tiku_net_vault_state_t tiku_net_mgr_wifi_vault_state(void);
int tiku_net_mgr_wifi_vault_save(const char *passphrase, size_t len);
int tiku_net_mgr_wifi_vault_unlock(const char *passphrase, size_t len);

/** @brief Handle /sys/net/slip/active ("0" or "1") without disabling Wi-Fi. */
int tiku_net_mgr_slip_set_active(uint8_t on);

/** @brief Copy SLIP statistics from the registered SLIP transport. */
int tiku_net_mgr_slip_stats(tiku_net_slip_stats_t *out);

/** @brief Trigger an SNTP sync through the manager (uses current link_gen). */
int tiku_net_mgr_ntp_sync(void);

/**
 * @brief Advance asynchronous stop waits, Wi-Fi join/DHCP/lease timers,
 *        scan completion detection, and SNTP polling.
 *
 * Called periodically by tiku_net_mgr_process, or directly in host tests.
 */
void tiku_net_mgr_poll(void);

/** @brief Start the cooperative network manager process (idempotent). */
void tiku_net_mgr_start_process(void);

/** @brief Prepare compiled transport slots and VFS profile before boot mount. */
void tiku_net_boot_prepare(void);

/** @brief Register built-in transports and start net and manager processes. */
void tiku_net_boot_start(void);

/** @brief Zero a secret buffer through a volatile pointer. */
void tiku_net_mgr_wipe_secret(void *ptr, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_NET_MGR_H_ */
