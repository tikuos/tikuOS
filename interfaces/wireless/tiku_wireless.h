/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_wireless.h - board-independent wireless-interface API.
 *
 * The kernel declares the API and types here and one driver supplies them;
 * consumers call tiku_wireless_*.  A build has one radio, so no call takes a
 * radio handle.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_WIRELESS_H_
#define TIKU_WIRELESS_H_

#include <stdint.h>
#include "kernel/drivers/tiku_drv.h"
#include "kernel/process/tiku_process.h"

#ifdef __cplusplus
extern "C" {
#endif

/*---------------------------------------------------------------------------*/
/* CONSTANTS                                                                 */
/*---------------------------------------------------------------------------*/

/** Maximum scan results the interface caches between scans. */
#ifndef TIKU_WIRELESS_MAX_SCAN_RESULTS
#define TIKU_WIRELESS_MAX_SCAN_RESULTS 16U
#endif

/*---------------------------------------------------------------------------*/
/* TYPES                                                                     */
/*---------------------------------------------------------------------------*/

/** Scan-reported authentication flavor in tiku_wireless_ap_t.auth. */
#define TIKU_WIRELESS_SCAN_AUTH_UNKNOWN 0U
#define TIKU_WIRELESS_SCAN_AUTH_OPEN    1U
#define TIKU_WIRELESS_SCAN_AUTH_WPA2    2U
#define TIKU_WIRELESS_SCAN_AUTH_WPA3    3U

/** One discovered access point (deduplicated by BSSID). */
typedef struct {
    uint8_t  bssid[6];        /**< 802.11 BSSID */
    uint8_t  ssid_len;        /**< 0..32 */
    uint8_t  ssid[32];        /**< not null-terminated */
    int16_t  rssi;            /**< dBm, signed */
    uint8_t  channel;         /**< 1..13 (2.4 GHz) */
    uint8_t  auth;            /**< TIKU_WIRELESS_SCAN_AUTH_* */
} tiku_wireless_ap_t;

/** Link state. */
typedef enum {
    TIKU_WIRELESS_LINK_IDLE       = 0,
    TIKU_WIRELESS_LINK_CONNECTING = 1,
    TIKU_WIRELESS_LINK_JOINED     = 2,
    TIKU_WIRELESS_LINK_FAILED     = 3,
} tiku_wireless_link_t;

/** Snapshot of the wireless interface's state. */
typedef struct {
    uint8_t  up;              /**< 1 after the radio is reachable */
    uint8_t  scan_in_progress;
    uint8_t  disconnect_pending; /**< 1 while an accepted disconnect has
                                  *   not yet run */
    uint16_t scan_aps_found;  /**< deduplicated count from last scan */
    uint8_t  mac[6];          /**< MAC address of the local radio */
    uint32_t last_scan_ticks; /**< duration of last completed scan
                               *   in TIKU_CLOCK_SECOND-aligned ticks */
    uint32_t irq_count;       /**< total GPIO IRQ deliveries on the
                               *   chip's wake line */

    /* Station-mode join state. */
    uint8_t  link_state;      /**< tiku_wireless_link_t */
    uint8_t  joined_ssid_len;
    uint8_t  joined_ssid[32]; /**< not null-terminated; see joined_ssid_len */
    uint8_t  joined_bssid[6];
    uint32_t link_status_raw; /**< last raw status code from the chip's
                               *   link event (debugging) */
    int16_t  rssi_dbm;        /**< RSSI of the joined AP in dBm, polled
                               *   while the link is up; 0 = not yet
                               *   polled or link down */
    uint32_t last_join_ticks; /**< duration of the last completed join
                               *   attempt, in TIKU_CLOCK_SECOND-aligned
                               *   ticks, as last_scan_ticks */
} tiku_wireless_status_t;

/*---------------------------------------------------------------------------*/
/* EVENTS                                                                    */
/*---------------------------------------------------------------------------*/

/* SCAN_START, JOIN_START and DISCONNECT are requests the driver posts to its
 * own runner process, with no data; the others are broadcast to subscribers. */
#define TIKU_WIRELESS_EVT_SCAN_START     (TIKU_EVENT_USER + 0U) /**< request */
/** @brief Scan done; data is the number of access points found. */
#define TIKU_WIRELESS_EVT_SCAN_COMPLETE  (TIKU_EVENT_USER + 1U)
/** @brief One access point; data is a tiku_wireless_ap_t *, valid until the
 *         next scan starts. */
#define TIKU_WIRELESS_EVT_AP_FOUND       (TIKU_EVENT_USER + 2U)
/** @brief Joined the network; no data. */
#define TIKU_WIRELESS_EVT_LINK_UP        (TIKU_EVENT_USER + 3U)
/** @brief Link lost or join failed; data is the raw reason, 0 after a leave. */
#define TIKU_WIRELESS_EVT_LINK_DOWN      (TIKU_EVENT_USER + 4U)
#define TIKU_WIRELESS_EVT_JOIN_START     (TIKU_EVENT_USER + 5U) /**< request */
#define TIKU_WIRELESS_EVT_DISCONNECT     (TIKU_EVENT_USER + 6U) /**< request */

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/
/*
 * Every backend defines every call, and a radio refuses what it cannot do
 * with the code the call's @return names: tiku_wireless_power(0) on a radio
 * that stays on, a WPA3-SAE join on a radio without SAE, and
 * tiku_wireless_saved_profile() on a radio that keeps no profile.
 */

/**
 * @brief Trigger an active scan (non-blocking).
 *
 * Subscribers get an AP_FOUND event per unique access point and one
 * SCAN_COMPLETE when it ends.
 *
 * @return TIKU_DRV_OK on enqueue; TIKU_DRV_ERR_INVALID if the radio is not
 *         up; TIKU_DRV_ERR_TIMEOUT while the radio is busy with an earlier
 *         request or its queue is full
 */
int tiku_wireless_scan_start(void);

/**
 * @brief Copy the last scan's deduplicated results.
 *
 * @param out         Caller-supplied array, at least @p max_results
 *                    entries.
 * @param max_results Capacity of @p out.
 * @return Number of entries written (0 if no scan completed).
 */
uint8_t tiku_wireless_scan_results(tiku_wireless_ap_t *out,
                                   uint8_t max_results);

/**
 * @brief Snapshot interface state. Synchronous, no side effects.
 * @return TIKU_DRV_OK, or TIKU_DRV_ERR_INVALID for a NULL @p out
 */
int tiku_wireless_status(tiku_wireless_status_t *out);

/**
 * @brief Power the radio up or down.  Up does whatever bring-up the radio
 *        needs (RF calibration, on the ESP32-C61); down gives its memory
 *        back.  @return TIKU_DRV_OK; a radio that is always on refuses down
 */
int tiku_wireless_power(uint8_t on);

/**
 * @brief A received Ethernet II frame (destination, source, ethertype, the
 *        payload), lent for the call only, delivered in the kernel thread.
 */
typedef void (*tiku_wireless_rx_t)(const uint8_t *frame, uint16_t len,
                                   void *ctx);

/**
 * @brief Send one Ethernet II frame on the network joined; the radio adds
 *        the 802.11 framing.  @return TIKU_DRV_OK; TIKU_DRV_ERR_INVALID for
 *        a bad frame or no link; TIKU_DRV_ERR_TIMEOUT when it cannot take it
 */
int tiku_wireless_tx_eth(const uint8_t *frame, uint16_t len);

/**
 * @brief Hand each received frame to @p cb (NULL: drop them), in the kernel
 *        thread.  One receiver; a second call replaces the first.
 *        @return TIKU_DRV_OK, or TIKU_DRV_ERR_NOT_PRESENT
 */
int tiku_wireless_set_rx(tiku_wireless_rx_t cb, void *ctx);

/**
 * @brief For a caller that waits on the network without returning to the
 *        scheduler (BASIC's HTTPGET$): let the radio run, then hand the
 *        receiver what has arrived before returning.  Kernel thread only.
 *        @return Frames delivered
 */
int tiku_wireless_rx_poll(void);

/** Auth flavors for tiku_wireless_connect_auth. */
typedef enum {
    TIKU_WIRELESS_AUTH_WPA2_PSK = 0,   /**< default -- IEEE 802.11i RSN */
    TIKU_WIRELESS_AUTH_WPA3_SAE = 1,   /**< simultaneous authentication */
    TIKU_WIRELESS_AUTH_OPEN     = 2,   /**< open network, no passphrase */
} tiku_wireless_auth_t;

/** Longest SSID (802.11) a join accepts. */
#define TIKU_WIRELESS_SSID_MAX 32U

/** Longest passphrase (the WPA2-PSK limit) a join accepts; every backend
 *  refuses a longer one, a WPA3-SAE password included. */
#define TIKU_WIRELESS_PSK_MAX 63U

/** The profile a radio keeps across boots, described without its key. */
typedef struct {
    uint8_t valid;                 /**< 1 if a profile is stored           */
    uint8_t auth;                  /**< its tiku_wireless_auth_t           */
    char    ssid[TIKU_WIRELESS_SSID_MAX + 1U]; /**< NUL-terminated         */
    uint8_t access_point;          /**< 1 for an AP profile, 0 for a station. */
    uint8_t channel;               /**< Saved AP channel; zero for a station. */
    uint8_t dual;                  /**< 1 when simultaneous mode is saved. */
    int     last_store_result;     /**< TIKU_DRV_OK, or the last failed
                                    *   save or forget this boot          */
} tiku_wireless_saved_profile_t;

/**
 * @brief Describe the stored profile without reading its passphrase.
 *
 * @param out  Receives the description
 * @return TIKU_DRV_OK; TIKU_DRV_ERR_INVALID if @p out is NULL;
 *         TIKU_DRV_ERR_NOT_PRESENT on a radio that keeps no profile
 */
int tiku_wireless_saved_profile(tiku_wireless_saved_profile_t *out);

/**
 * @brief Join a WPA2-PSK network.  Non-blocking: the radio joins in the
 *        background and the link moves to JOINED or FAILED, which the
 *        caller observes via tiku_wireless_status().
 *
 * Asked while joined, the radio leaves the current network for this one.
 *
 * @param ssid  Network SSID (1..32 chars, null-terminated)
 * @param psk   WPA2 passphrase (8..63 chars, null-terminated); empty joins
 *              an open network, on a radio that can (the ESP32-C61's)
 * @return TIKU_DRV_OK on enqueue; TIKU_DRV_ERR_INVALID on bad args
 *         or radio-not-up; TIKU_DRV_ERR_TIMEOUT while the radio is busy
 *         with an earlier request or its queue is full.
 */
int tiku_wireless_connect(const char *ssid, const char *psk);

/**
 * @brief Join an open, WPA2-PSK or WPA3-SAE network. Same semantics as
 *        tiku_wireless_connect with explicit auth flavor.
 *
 * @param ssid Network SSID (1..32 chars, null-terminated)
 * @param psk  Passphrase (open: empty; WPA2-PSK: 8..63 chars; WPA3-SAE: 1..63 chars)
 * @param auth TIKU_WIRELESS_AUTH_OPEN, _WPA2_PSK or _WPA3_SAE
 * @return As tiku_wireless_connect(); TIKU_DRV_ERR_INVALID for unsupported
 *         auth on a radio without it
 */
int tiku_wireless_connect_auth(const char *ssid, const char *psk,
                               tiku_wireless_auth_t auth);

/**
 * @brief Tear down the current association. Non-blocking.  A stored
 *        profile is kept, so the next boot rejoins; tiku_wireless_forget()
 *        also wipes the saved SSID and PSK.
 *
 * @return TIKU_DRV_OK on enqueue; TIKU_DRV_ERR_INVALID if the radio is not
 *         up; TIKU_DRV_ERR_TIMEOUT while the radio is busy with an earlier
 *         request or its queue is full
 */
int tiku_wireless_disconnect(void);

/**
 * @brief Forget the persistent WPA credentials cached after the last join.
 *
 * Tears down any current association, clears the stored SSID and PSK, and stops
 * cold-boot rejoin on the next reboot.  Idempotent; a device with no stored
 * profile is not an error.
 *
 * @return TIKU_DRV_OK; a radio that keeps a profile returns
 *         TIKU_DRV_ERR_TIMEOUT while busy or its queue is full, leaving the
 *         profile stored, and TIKU_DRV_ERR_IO if the erase fails.  The erase
 *         is logical: the record reads as empty, its cells are not scrubbed.
 */
int tiku_wireless_forget(void);

#ifndef TIKU_WIRELESS_OBSERVE_ENABLE
#define TIKU_WIRELESS_OBSERVE_ENABLE 0
#endif
#if TIKU_WIRELESS_OBSERVE_ENABLE
/** @brief Cached connection flags without addresses, keys or signal queries. */
typedef struct {
    uint8_t up, scan_in_progress, disconnect_pending, link_state;
} tiku_wireless_observation_t;
/**
 * @brief Copy cached flags from a provider implementing the observation feature.
 * @return TIKU_DRV_OK, INVALID for NULL, or TIMEOUT outside the kernel owner.
 * @note Requires serialized kernel-owner execution. No vendor calls, waits,
 * allocation or radio I/O occur. A non-NULL output is zeroed on refusal.
 */
int tiku_wireless_observe(tiku_wireless_observation_t *out);
#endif

#ifdef __cplusplus
}
#endif

#endif /* TIKU_WIRELESS_H_ */
