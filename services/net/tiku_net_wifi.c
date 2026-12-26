/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_wifi.c - managed Wi-Fi transport adapter over tiku_wireless.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_net_wifi.h"
#include "tiku_net_mgr.h"
#include <kernel/vfs/tiku_vfs.h>
#include <interfaces/wireless/tiku_wireless.h>
#if (defined(TIKU_WIRELESS_AP_ENABLE) && TIKU_WIRELESS_AP_ENABLE) || \
    (defined(TIKU_ESP_PROFILE_ENABLE) && TIKU_ESP_PROFILE_ENABLE) || \
    (defined(TIKU_P4X_WIFI_VAULT_ENABLE) && TIKU_P4X_WIFI_VAULT_ENABLE)
#include <interfaces/wireless/tiku_wireless_ap.h>
#endif
#include <tikukits/net/tiku_kits_net.h>
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>
#include <tikukits/net/wifi/tiku_kits_net_wifi.h>
#if defined(TIKU_WIRELESS_AP_ENABLE) && TIKU_WIRELESS_AP_ENABLE
#include <tikukits/net/ipv4/tiku_kits_net_dhcps.h>
#endif
#include <stdio.h>
#include <string.h>

#if (defined(TIKU_ESP_PROFILE_ENABLE) && TIKU_ESP_PROFILE_ENABLE) || \
    (defined(TIKU_P4X_WIFI_VAULT_ENABLE) && TIKU_P4X_WIFI_VAULT_ENABLE)
#define NET_WIFI_HAS_VAULT 1
#else
#define NET_WIFI_HAS_VAULT 0
#endif

#if defined(TIKU_WIRELESS_AP_ENABLE) && TIKU_WIRELESS_AP_ENABLE
#define NET_WIFI_HAS_AP 1
#else
#define NET_WIFI_HAS_AP 0
#endif

#if (defined(TIKU_ESP_SAE_ENABLE) && TIKU_ESP_SAE_ENABLE) || \
    (defined(TIKU_DRV_WIFI_HOSTED_ENABLE) && TIKU_DRV_WIFI_HOSTED_ENABLE)
#define NET_WIFI_HAS_SAE 1
#else
#define NET_WIFI_HAS_SAE 0
#endif

#if NET_WIFI_HAS_AP
static uint8_t ap_dhcps_running;
#endif
#if NET_WIFI_HAS_VAULT
static uint8_t vault_busy;
static uint8_t vault_last_failed;
#endif

/*---------------------------------------------------------------------------*/
/* STATUS                                                                    */
/*---------------------------------------------------------------------------*/

/** @brief The TIKU_VFS_* status for a TIKU_DRV_* one: _TIMEOUT, a busy driver,
 *         is _EBUSY, and _NOT_PRESENT is _ENOTSUP. */
static int
wifi_map_rc(int rc)
{
    if (rc == TIKU_DRV_OK) {
        return TIKU_VFS_OK;
    }
    if (rc == TIKU_DRV_ERR_INVALID) {
        return TIKU_VFS_EINVAL;
    }
    if (rc == TIKU_DRV_ERR_TIMEOUT) {
        return TIKU_VFS_EBUSY;
    }
    if (rc == TIKU_DRV_ERR_NOT_PRESENT) {
        return TIKU_VFS_ENOTSUP;
    }
    return TIKU_VFS_EIO;
}

/** @brief 1 when the radio is up; 0 also when the driver gives no status. */
static int
wifi_is_up(void *ctx)
{
    tiku_wireless_status_t st;

    (void)ctx;
    if (tiku_wireless_status(&st) != TIKU_DRV_OK) {
        return 0;
    }
    return st.up ? 1 : 0;
}

/** @brief 1 while the soft AP runs; 0 in a build without one. */
static int
wifi_is_ap(void *ctx)
{
    (void)ctx;
#if NET_WIFI_HAS_AP
    {
        tiku_wireless_ap_status_t ap;
        if (tiku_wireless_ap_status(&ap) == TIKU_DRV_OK && ap.active) {
            return 1;
        }
    }
#endif
    return 0;
}

/*---------------------------------------------------------------------------*/
/* SOFT-AP SERVICE                                                           */
/*---------------------------------------------------------------------------*/

/** @brief Serve DHCP to the soft AP's clients: the first poll resets the link
 *         adapter and starts the server, tried again until it starts. */
static void
wifi_ap_poll(void *ctx)
{
    (void)ctx;
#if NET_WIFI_HAS_AP
    if (!ap_dhcps_running) {
        tiku_kits_net_wifi_reset();
        (void)tiku_kits_net_wifi_init();
        if (tiku_kits_net_dhcps_start() == 0) {
            ap_dhcps_running = 1u;
        }
    }
    if (ap_dhcps_running) {
        tiku_kits_net_dhcps_poll();
    }
#endif
}

/** @brief Stop the DHCP server; the soft AP itself is not touched. */
static void
wifi_ap_stop_service(void *ctx)
{
    (void)ctx;
#if NET_WIFI_HAS_AP
    if (ap_dhcps_running) {
        tiku_kits_net_dhcps_stop();
        ap_dhcps_running = 0u;
    }
#endif
}

/*---------------------------------------------------------------------------*/
/* TRANSPORT OPERATIONS                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Power the radio and set up its link adapter; the radio is off again
 *         when the adapter fails. */
static int
wifi_start(void *ctx, uint32_t link_gen)
{
    int rc;

    (void)ctx;
    (void)link_gen;

    rc = tiku_wireless_power(1u);
    if (rc != TIKU_DRV_OK) {
        return wifi_map_rc(rc);
    }
    tiku_kits_net_wifi_reset();
    if (tiku_kits_net_wifi_init() != TIKU_KITS_NET_OK) {
        (void)tiku_wireless_power(0u);
        return TIKU_VFS_EIO;
    }
    return TIKU_VFS_OK;
}

/** @brief Stop the soft AP and power the radio off, complete on return. */
static int
wifi_stop(void *ctx)
{
    int rc;

    wifi_ap_stop_service(ctx);
    tiku_kits_net_wifi_reset();
#if NET_WIFI_HAS_AP
    if (wifi_is_ap(ctx)) {
        (void)tiku_wireless_ap_stop();
    }
#endif
    rc = tiku_wireless_power(0u);
    return wifi_map_rc(rc);
}

/** @brief 1 while joined to a network as a station, and 0 while the AP runs. */
static int
wifi_link_ready(void *ctx)
{
    tiku_wireless_status_t st;

    if (wifi_is_ap(ctx)) {
        return 0;
    }
    if (tiku_wireless_status(&st) != TIKU_DRV_OK) {
        return 0;
    }
    return (st.up && st.link_state == TIKU_WIRELESS_LINK_JOINED) ? 1 : 0;
}

/** @brief Copy the radio's MAC address, or TIKU_VFS_EIO without a status. */
static int
wifi_get_hwaddr(void *ctx, uint8_t mac[6])
{
    tiku_wireless_status_t st;

    (void)ctx;
    if (mac == NULL || tiku_wireless_status(&st) != TIKU_DRV_OK) {
        return TIKU_VFS_EIO;
    }
    memcpy(mac, st.mac, 6u);
    return TIKU_VFS_OK;
}

/** @brief Stop the DHCP server and clear the link adapter's packets, ARP
 *         entries and address; it is set up again if the radio is up. */
static void
wifi_reset_adapter(void *ctx)
{
    wifi_ap_stop_service(ctx);
    tiku_kits_net_wifi_reset();
    if (wifi_is_up(ctx)) {
        (void)tiku_kits_net_wifi_init();
    }
}

/*---------------------------------------------------------------------------*/
/* SCAN AND JOIN                                                             */
/*---------------------------------------------------------------------------*/

/** @brief Ask the driver for a scan, which runs after the return. */
static int
wifi_scan(void *ctx)
{
    (void)ctx;
    return wifi_map_rc(tiku_wireless_scan_start());
}

/** @brief 1 while a scan runs. */
static int
wifi_scan_busy(void *ctx)
{
    tiku_wireless_status_t st;

    (void)ctx;
    if (tiku_wireless_status(&st) != TIKU_DRV_OK) {
        return 0;
    }
    return st.scan_in_progress ? 1 : 0;
}

/**
 * @brief Ask the driver to join @p ssid; the join runs after the return.
 *
 * An open network takes no password, WPA2-PSK 8..63 characters and WPA3-SAE
 * 1..63; a build without SAE refuses the last with TIKU_VFS_ENOTSUP.
 *
 * @param auth  TIKU_WIRELESS_AUTH_OPEN, _WPA2_PSK or _WPA3_SAE
 */
static int
wifi_connect(void *ctx, const char *ssid, const char *password, uint8_t auth)
{
    size_t slen;
    size_t plen;

    (void)ctx;
    if (ssid == NULL) {
        return TIKU_VFS_EINVAL;
    }
    slen = strlen(ssid);
    plen = (password != NULL) ? strlen(password) : 0u;
    if (slen == 0u || slen > TIKU_WIRELESS_SSID_MAX ||
        plen > TIKU_WIRELESS_PSK_MAX) {
        return TIKU_VFS_EINVAL;
    }

    if (auth == TIKU_WIRELESS_AUTH_OPEN) {
        if (plen != 0u) {
            return TIKU_VFS_EINVAL;
        }
        /* Keep empty-PSK open translation local to the wireless adapter. */
        return wifi_map_rc(tiku_wireless_connect(ssid, ""));
    }
    if (auth == TIKU_WIRELESS_AUTH_WPA2_PSK) {
        if (plen < 8u) {
            return TIKU_VFS_EINVAL;
        }
        return wifi_map_rc(tiku_wireless_connect_auth(
            ssid, password, TIKU_WIRELESS_AUTH_WPA2_PSK));
    }
    if (auth == TIKU_WIRELESS_AUTH_WPA3_SAE) {
#if NET_WIFI_HAS_SAE
        if (plen < 1u) {
            return TIKU_VFS_EINVAL;
        }
        return wifi_map_rc(tiku_wireless_connect_auth(
            ssid, password, TIKU_WIRELESS_AUTH_WPA3_SAE));
#else
        return TIKU_VFS_ENOTSUP;
#endif
    }
    return TIKU_VFS_EINVAL;
}

/** @brief Ask the driver to leave the network; a stored profile is kept. */
static int
wifi_disconnect(void *ctx)
{
    (void)ctx;
    return wifi_map_rc(tiku_wireless_disconnect());
}

/** @brief Leave the network and erase the profile the driver stores. */
static int
wifi_forget(void *ctx)
{
    int rc;

    wifi_ap_stop_service(ctx);
    tiku_kits_net_wifi_reset();
    rc = wifi_map_rc(tiku_wireless_forget());
#if NET_WIFI_HAS_VAULT
    if (rc == TIKU_VFS_OK) {
        vault_last_failed = 0u;
    }
#endif
    return rc;
}

/** @brief The link's TIKU_WIRELESS_LINK_* state, _IDLE when the driver gives no
 *         status. */
static int
wifi_link_state(void *ctx)
{
    tiku_wireless_status_t st;

    (void)ctx;
    if (tiku_wireless_status(&st) != TIKU_DRV_OK) {
        return TIKU_WIRELESS_LINK_IDLE;
    }
    return (int)st.link_state;
}

/*---------------------------------------------------------------------------*/
/* STORED PROFILE                                                            */
/*---------------------------------------------------------------------------*/

/** @brief One line on where profiles are kept, and until when. */
static int
wifi_profile_lifetime(void *ctx, char *buf, size_t max)
{
    (void)ctx;
#if NET_WIFI_HAS_VAULT
    return snprintf(buf, max, "profiles=ram; saved=explicit-vault; "
                    "passwords=write-only\n");
#else
    return snprintf(buf, max, "profiles=ram; saved=session-only; "
                    "passwords=write-only\n");
#endif
}

#if NET_WIFI_HAS_VAULT
/**
 * @brief The encrypted profile's state.
 *
 * A stored profile is LOCKED until its SSID is known, then UNLOCKED.  Without
 * one the vault is ABSENT, or FAILED after a save or an erase that failed.
 */
static tiku_net_vault_state_t
wifi_vault_state(void *ctx)
{
    tiku_wireless_saved_profile_t sp;
    int rc;

    (void)ctx;
    if (vault_busy) {
        return TIKU_NET_VAULT_BUSY;
    }
    rc = tiku_wireless_saved_profile(&sp);
    if (rc == TIKU_DRV_ERR_TIMEOUT) {
        return TIKU_NET_VAULT_BUSY;
    }
    if (rc != TIKU_DRV_OK) {
        return TIKU_NET_VAULT_FAILED;
    }
    if (sp.valid) {
        return (sp.ssid[0] != '\0') ? TIKU_NET_VAULT_UNLOCKED
                                    : TIKU_NET_VAULT_LOCKED;
    }
    return (vault_last_failed || sp.last_store_result != TIKU_DRV_OK)
           ? TIKU_NET_VAULT_FAILED
           : TIKU_NET_VAULT_ABSENT;
}

/** @brief Encrypt and store the profile under @p passphrase, 12..128 bytes and
 *         a NUL. */
static int
wifi_vault_save(void *ctx, const char *passphrase, size_t len)
{
    int rc;

    (void)ctx;
    if (passphrase == NULL || len < 12u || len > 128u) {
        return TIKU_VFS_EINVAL;
    }
    vault_busy = 1u;
    rc = tiku_wireless_save_encrypted(passphrase);
    vault_busy = 0u;
    vault_last_failed = (rc != TIKU_DRV_OK) ? 1u : 0u;
    return wifi_map_rc(rc);
}

/** @brief Decrypt the stored profile with @p passphrase, 12..128 bytes and a
 *         NUL, then set up the link adapter; the radio is off if that fails. */
static int
wifi_vault_unlock(void *ctx, const char *passphrase, size_t len)
{
    int rc;

    (void)ctx;
    if (passphrase == NULL || len < 12u || len > 128u) {
        return TIKU_VFS_EINVAL;
    }
    vault_busy = 1u;
    rc = tiku_wireless_unlock_profile(passphrase);
    vault_busy = 0u;
    if (rc != TIKU_DRV_OK) {
        return wifi_map_rc(rc);
    }
    tiku_kits_net_wifi_reset();
    if (tiku_kits_net_wifi_init() != TIKU_KITS_NET_OK) {
        (void)tiku_wireless_power(0u);
        return TIKU_VFS_EIO;
    }
    vault_last_failed = 0u;
    return TIKU_VFS_OK;
}
#endif

void
tiku_net_wifi_reset(void)
{
#if NET_WIFI_HAS_AP
    if (ap_dhcps_running) {
        tiku_kits_net_dhcps_stop();
        ap_dhcps_running = 0u;
    }
#endif
#if NET_WIFI_HAS_VAULT
    vault_busy = 0u;
    vault_last_failed = 0u;
#endif
}

int
tiku_net_wifi_register(void)
{
    tiku_net_transport_t desc;
    uint32_t caps = TIKU_NET_CAP_STATIC | TIKU_NET_CAP_DHCP |
                    TIKU_NET_CAP_DHCP_RENEW | TIKU_NET_CAP_WIFI_SCAN |
                    TIKU_NET_CAP_WIFI_OPEN | TIKU_NET_CAP_WIFI_WPA2;

#if NET_WIFI_HAS_SAE
    caps |= TIKU_NET_CAP_WIFI_WPA3;
#endif
#if NET_WIFI_HAS_VAULT
    caps |= TIKU_NET_CAP_WIFI_VAULT;
#endif
#if NET_WIFI_HAS_AP
    caps |= TIKU_NET_CAP_WIFI_AP;
#endif

    memset(&desc, 0, sizeof desc);
    desc.id = "wifi";
    desc.kind = TIKU_NET_KIND_WIFI;
    desc.caps = caps;
    desc.default_cfg.mode = TIKU_NET_MODE_DHCP;
    desc.start = wifi_start;
    desc.stop = wifi_stop;
    desc.link_ready = wifi_link_ready;
    desc.get_hwaddr = wifi_get_hwaddr;
    desc.reset_adapter = wifi_reset_adapter;
    desc.wifi_scan = wifi_scan;
    desc.wifi_scan_busy = wifi_scan_busy;
    desc.wifi_connect = wifi_connect;
    desc.wifi_disconnect = wifi_disconnect;
    desc.wifi_forget = wifi_forget;
    desc.wifi_link_state = wifi_link_state;
    desc.wifi_is_up = wifi_is_up;
    desc.wifi_is_ap = wifi_is_ap;
    desc.wifi_ap_poll = wifi_ap_poll;
    desc.wifi_ap_stop_service = wifi_ap_stop_service;
    desc.wifi_profile_lifetime = wifi_profile_lifetime;
#if NET_WIFI_HAS_VAULT
    desc.wifi_vault_state = wifi_vault_state;
    desc.wifi_vault_save = wifi_vault_save;
    desc.wifi_vault_unlock = wifi_vault_unlock;
#endif

    return tiku_net_mgr_register(&desc);
}
