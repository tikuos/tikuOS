/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_bt.h - driver-agnostic Bluetooth Low Energy API.
 *
 * The stack in tikukits/net/bluetooth/ implements HCI, L2CAP, ATT, GATT, GAP
 * and SMP over the transport a controller driver registers through
 * tiku_bt_transport.h.  This header is the application API.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_BT_H_
#define TIKU_BT_H_

#include <stdint.h>
#include "kernel/drivers/tiku_drv.h"

/** @brief Advertising set budget; set zero is the connectable GAP advertiser. */
#ifndef TIKU_BT_ADV_SET_MAX
#if defined(PLATFORM_ESP32P4) || defined(PLATFORM_ESP32C6)
#define TIKU_BT_ADV_SET_MAX 4
#elif (TIKU_DRV_BLE_FLPR_ENABLE + 0)
#define TIKU_BT_ADV_SET_MAX 2           /* the nRF54L FLPR's sets */
#else
#define TIKU_BT_ADV_SET_MAX 1
#endif
#endif
#if TIKU_BT_ADV_SET_MAX < 1 || TIKU_BT_ADV_SET_MAX > 4
#error "TIKU_BT_ADV_SET_MAX must be between 1 and 4"
#endif

/** @brief Extended GAP commands and reports: the P4/C6 radio profile and
 *         the nRF54L FLPR's controller. */
#ifndef TIKU_BT_EXTENDED
#if defined(PLATFORM_ESP32P4) || defined(PLATFORM_ESP32C6) || \
    (TIKU_DRV_BLE_FLPR_ENABLE + 0)
#define TIKU_BT_EXTENDED 1
#else
#define TIKU_BT_EXTENDED 0
#endif
#endif

/** @brief Periodic advertising and the sync to a periodic train, with the
 *         extended commands. */
#ifndef TIKU_BT_PERIODIC
#define TIKU_BT_PERIODIC (TIKU_BT_EXTENDED + 0)
#endif

#if (TIKU_BT_EXTENDED + 0)
/** @brief Maximum extended advertising payload supported by this host. */
#define TIKU_BT_EXT_ADV_MAX 251U
/** @brief Scan or initiation PHY masks; combine 1M and Coded for scanning. */
#define TIKU_BT_SCAN_1M     0x01U
#define TIKU_BT_SCAN_CODED  0x04U

/** @brief Return the usable advertising set count, or a negative driver status. */
int tiku_bt_advertising_sets(void);
/**
 * @brief Start a nonconnectable set 1..N-1, with up to 251 bytes of AD data.
 * @param set        Handle below the host and controller advertising set limits
 * @param primary    1 for 1M or 3 for Coded
 * @param secondary  1 for 1M, 2 for 2M or 3 for Coded
 * @param interval_ms Advertising interval, clamped to the controller range
 * @param ad         AD records; NULL requires a zero length
 * @param ad_len     Length of the AD records
 * @return Driver status. Invalid requests and failed stops preserve running state;
 *         later setup failures leave this set disabled.
 * Each set uses its own static random address, or a rotating RPA with privacy.
 */
int tiku_bt_advertise_set(uint8_t set, uint8_t primary, uint8_t secondary,
    uint16_t interval_ms, const uint8_t *ad, uint8_t ad_len);
/**
 * @brief Start a scannable set 1..N-1: it carries no AD data of its own and
 *        answers an active scanner with up to 251 bytes of scan response.
 * @param rsp      The response's AD records
 * @param rsp_len  Their length, 1 to TIKU_BT_EXT_ADV_MAX
 * @return Driver status, as tiku_bt_advertise_set()
 */
int tiku_bt_advertise_set_scannable(uint8_t set, uint8_t primary, uint8_t secondary,
    uint16_t interval_ms, const uint8_t *rsp, uint8_t rsp_len);
#if (TIKU_BT_PERIODIC + 0)
/** @brief Bytes kept of a periodic train's last report. */
#define TIKU_BT_PERIODIC_KEEP 32U

/** @brief The periodic sync as tiku_bt_periodic_sync_info() reads it. */
typedef struct {
    uint8_t  state;             /**< 0 none, 1 looked for, 2 held */
    uint8_t  sid;               /**< the train's advertising SID */
    uint8_t  phy;               /**< 1 for 1M, 2 for 2M, 3 for Coded */
    int8_t   rssi_dbm;          /**< of the last report */
    uint16_t interval;          /**< the train's interval, 1.25 ms units */
    uint16_t len;               /**< bytes in the last report */
    uint32_t reports;           /**< whole reports since the sync was made */
    uint8_t  data[TIKU_BT_PERIODIC_KEEP]; /**< the last report's first bytes */
} tiku_bt_periodic_sync_t;

/**
 * @brief Start a periodic train on set 1..N-1: the set advertises @p ad,
 *        not connectable, and sends @p data every @p interval_ms.
 * @param ad      AD records of the set's own advertising; NULL with length 0
 * @param data    The train's data, up to TIKU_BT_EXT_ADV_MAX bytes
 * @return Driver status; a failed step leaves the set off
 */
int tiku_bt_periodic_advertise(uint8_t set, uint8_t primary, uint8_t secondary,
    uint16_t interval_ms, const uint8_t *ad, uint8_t ad_len,
    const uint8_t *data, uint8_t len);
/**
 * @brief Give set @p set's running train new data, up to 248 bytes; the
 *        train goes on, and receivers in sync see the new data.
 * @return Driver status; TIKU_DRV_ERR_INVALID with no train on the set
 */
int tiku_bt_periodic_data(uint8_t set, const uint8_t *data, uint8_t len);
/** @brief Stop set @p set's periodic train and the set. */
int tiku_bt_periodic_stop(uint8_t set);
/**
 * @brief Ask for the sync to the train of advertiser @p addr and @p sid; a
 *        scan on the train's primary PHY has to run for it to be found.
 * @param addr        The advertiser, MSB first as a scan entry gives it
 * @param timeout_ms  Without a packet for this long the sync is lost
 * @return Driver status; TIKU_BT_ERR_BUSY while a sync exists
 */
int tiku_bt_periodic_sync(uint8_t addr_type, const uint8_t addr[6], uint8_t sid,
    uint16_t timeout_ms);
/** @brief End the sync, looked for or held. */
int tiku_bt_periodic_sync_stop(void);
/** @brief Copy the sync's state and last report to @p out. */
void tiku_bt_periodic_sync_info(tiku_bt_periodic_sync_t *out);
#endif

/** @brief Stop one set; handle zero selects the GAP advertiser. */
int tiku_bt_advertise_set_stop(uint8_t set);
/** @brief Return whether the selected set is active; unknown handles return zero. */
int tiku_bt_advertise_set_active(uint8_t set);

/**
 * @brief Start connectable extended advertising with a name and optional UUID.
 * @param name       Nonempty local name, capped at TIKU_BT_ADV_NAME_MAX
 * @param uuid128    Optional service UUID, 16 bytes little-endian
 * @param primary    1 for 1M or 3 for Coded
 * @param secondary  1 for 1M, 2 for 2M or 3 for Coded
 * @return Driver status; unsupported PHYs are rejected before changing state.
 * @note Uses advertising set 0. Coded advertising uses the controller's coding.
 */
int tiku_bt_advertise_extended(const char *name, const uint8_t *uuid128,
                                uint8_t primary, uint8_t secondary);

/**
 * @brief Start extended advertising with caller-supplied AD records.
 * @param connectable  1 for connectable, 0 for nonconnectable; both nonscannable
 * @param primary      1 for 1M or 3 for Coded
 * @param secondary    1 for 1M, 2 for 2M or 3 for Coded
 * @param interval_ms  Advertising interval, clamped to 20..10240 ms
 * @param ad           AD bytes, copied to the controller before return
 * @param ad_len       Length, at most TIKU_BT_EXT_ADV_MAX
 * @return Driver status; raw advertising does not restart after disconnect.
 * @note Connectable data must also fit one controller advertising PDU.
 */
int tiku_bt_advertise_extended_raw(uint8_t connectable, uint8_t primary,
                                    uint8_t secondary, uint16_t interval_ms,
                                    const uint8_t *ad, uint8_t ad_len);

/**
 * @brief Scan on a nonempty combination of TIKU_BT_SCAN_1M and CODED.
 * @param phys         PHY mask
 * @param active       1 requests scan responses; 0 listens passively
 * @param interval_ms  Per-PHY interval, clamped to 3..10240 ms
 * @param window_ms    Per-PHY window, clamped to 3..interval_ms
 * @return Driver status; unsupported PHYs leave the existing scan unchanged.
 * @note Reassembles two simultaneous reports of at most 251 bytes. Truncated
 *       or oversized data is discarded. Exhaustion stops the scan.
 */
int tiku_bt_scan_extended(uint8_t phys, uint8_t active,
                           uint16_t interval_ms, uint16_t window_ms);

/**
 * @brief Initiate a connection using 1M or Coded discovery.
 * @param peer_addr       Six-byte address in MSB-first display order
 * @param peer_addr_type  0 public or 1 random
 * @param phy             1 for 1M or 3 for Coded
 * @return Driver status; refuses another initiation or an occupied profile.
 */
int tiku_bt_connect_phy(const uint8_t peer_addr[6], uint8_t peer_addr_type,
                          uint8_t phy);
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/

/**
 * @brief Bring the protocol stack online over the registered transport.
 *
 * Resets the stack state, registers the built-in demo service, starts the BT
 * runner and runs HCI_Reset, the event masks, Read_Local_Version and
 * Read_BD_ADDR; a failed identity query is not fatal.
 *
 * @return TIKU_DRV_OK, or an error when the stack's scratch arena cannot be
 *         set up.
 * @note The transport driver calls it from its own init, after its chip
 *       bring-up and tiku_bt_register_transport().
 */
int tiku_bt_init(void);

/**
 * @brief Send one HCI command or ACL packet through the transport.
 *
 * The buffer must start with an HCI packet-type byte.
 *
 * @param packet  HCI packet bytes including the 1-byte type prefix
 * @param len     Total length including the type byte
 * @return TIKU_DRV_ERR_NOT_PRESENT without a transport, else the
 *         transport's send() result.
 * @note The caller serialises calls: the runner does, and ad-hoc callers must
 *       not race it.
 */
int tiku_bt_send(const uint8_t *packet, uint16_t len);

/**
 * @brief Try to receive one HCI packet.
 *
 * Non-blocking: forwards to the transport's recv(), which copies a pending
 * packet (including the 1-byte type prefix) into @p out.
 *
 * @param out      Destination buffer
 * @param out_max  Capacity of @p out in bytes
 * @return Length of the packet copied, 0 when nothing is pending or no
 *         transport is registered, or a negative error from the transport.
 */
int tiku_bt_recv(uint8_t *out, uint16_t out_max);

/**
 * @brief Return 1 once a transport is registered and ready and
 *        tiku_bt_init() has run, so HCI traffic can flow; 0 otherwise.
 */
int tiku_bt_is_ready(void);

/**
 * @brief Switch the radio under the stack on (it comes up with the stack over
 *        it) or off (its links, advertising and scans end first).
 * @return TIKU_DRV_OK; TIKU_DRV_ERR_NOT_PRESENT for a radio with no switch
 *         (the CYW43439 is up from boot); or the driver's error
 */
int tiku_bt_power(uint8_t on);

/**
 * @brief Information returned by HCI Read_Local_Version_Information.
 *
 * Cached by tiku_bt_init() and read with tiku_bt_local_version().  The fields
 * follow the Core Spec command of the same name: HCI and LMP versions, the
 * vendor revisions, and the SIG manufacturer id.
 */
typedef struct {
    uint8_t  hci_version;
    uint16_t hci_revision;
    uint8_t  lmp_version;
    uint16_t manufacturer;
    uint16_t lmp_subversion;
} tiku_bt_version_t;

/**
 * @brief Read back the controller's BD_ADDR (= Bluetooth MAC).
 *
 * Cached during bring-up via HCI_Read_BD_ADDR. The 6 bytes are written
 * in big-endian order (MSB at index 0), the usual print order, e.g.
 * 28:CD:C1:00:11:22.
 *
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_NOT_PRESENT until bring-up
 *         has cached a BD_ADDR.
 */
int tiku_bt_addr(uint8_t out[6]);

/**
 * @brief The type of tiku_bt_addr()'s address: 0 the controller's public
 *        BD_ADDR, 1 a random static address the host set, for a controller
 *        that has no public one.
 */
uint8_t tiku_bt_addr_type(void);

/**
 * @brief Read back the controller's HCI/LMP version info cached at bring-up.
 *
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_NOT_PRESENT until bring-up
 *         has cached a BD_ADDR.
 */
int tiku_bt_local_version(tiku_bt_version_t *out);

/**
 * @brief Return the controller firmware version the transport reports
 *        (the CYW43 BTFW header string, the ESP32-C61 library build id).
 *
 * @return NUL-terminated string owned by the transport, or "" when the
 *         transport reports none.
 */
const char *tiku_bt_fw_version(void);

/*---------------------------------------------------------------------------*/
/* GAP ADVERTISING                                                           */
/*---------------------------------------------------------------------------*/

/**
 * @brief Longest local name tiku_bt_advertise_start() sends: 31 bytes of AD
 *        data less the 3-byte Flags record and the name record's 2 bytes.
 */
#define TIKU_BT_ADV_NAME_MAX     26U

/**
 * @brief Start advertising (ADV_IND, 100-150 ms) with the given local name.
 *
 * Disables advertising, then sets the parameters, the data (Flags plus
 * Complete Local Name) and the enable, each awaiting a successful Command
 * Complete; a failure stops the sequence with advertising off.
 *
 * @param name  UTF-8 local name; NULL or empty is rejected, and a name longer
 *              than TIKU_BT_ADV_NAME_MAX bytes is cut to that length.
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_INVALID for a bad name or a
 *         refused command, TIKU_DRV_ERR_NOT_PRESENT if BT isn't up, or a
 *         transport rc.
 */
int tiku_bt_advertise_start(const char *name);

/**
 * @brief Stop advertising.
 *
 * Disables advertising. Extended-capable profiles check controller status;
 * the legacy command path ignores a non-zero controller status.
 *
 * @return TIKU_DRV_OK, TIKU_DRV_ERR_NOT_PRESENT if BT isn't up, or a
 *         transport rc.
 */
int tiku_bt_advertise_stop(void);

/**
 * @brief Advertise as tiku_bt_advertise_start() does, with @p uuid128 in the
 *        scan response (a Complete List of 128-bit Service UUIDs), so a
 *        central filtering by that service finds the device.
 *
 * @param uuid128  The service's UUID, 16 bytes little-endian; NULL leaves the
 *                 scan response empty
 * @return As tiku_bt_advertise_start().
 */
int tiku_bt_advertise_service(const char *name, const uint8_t *uuid128);

/**
 * @brief Broadcast @p name as a non-connectable beacon (ADV_NONCONN_IND,
 *        100-150 ms): no central can connect while it runs.
 * @return As tiku_bt_advertise_start().
 */
int tiku_bt_advertise_beacon(const char *name);

/**
 * @brief Advertise @p ad as it is (31 bytes of AD structures at most) as
 *        @p adv_type (0x00 ADV_IND ... 0x03 ADV_NONCONN_IND) every
 *        @p interval_ms; no name record is added and none re-advertises it
 *        after a link drops.
 * @return As tiku_bt_advertise_start().
 */
int tiku_bt_advertise_raw(uint8_t adv_type, uint16_t interval_ms,
                          const uint8_t *ad, uint8_t ad_len);

/**
 * @brief Read advertising TX power in dBm, cached after extended setup.
 * @return TIKU_DRV_OK, NOT_PRESENT before bring-up or extended setup,
 *         or a transport/controller error on the legacy query.
 */
int tiku_bt_adv_tx_power(int8_t *dbm);

/** Return 1 if advertising is currently enabled, 0 otherwise. */
int tiku_bt_is_advertising(void);

/*---------------------------------------------------------------------------*/
/* GAP SCANNING                                                              */
/*---------------------------------------------------------------------------*/

/** @brief Scan-cache entries; when full, a louder new device replaces the
 *         weakest. */
#define TIKU_BT_SCAN_MAX         16U

/**
 * @brief Called with each legacy advertising report while a scan runs: the HCI
 *        event type (0 ADV_IND, 1 ADV_DIRECT_IND, 2 ADV_SCAN_IND,
 *        3 ADV_NONCONN_IND, 4 SCAN_RSP), the address and its type, the AD
 *        data and the RSSI.  @p addr is in on-air (little-endian) order.
 */
typedef void (*tiku_bt_adv_hook_t)(uint8_t evt_type, uint8_t addr_type,
                                   const uint8_t addr[6], const uint8_t *ad,
                                   uint8_t ad_len, int8_t rssi);

/** @brief Install the advertising-report hook (NULL removes it). */
void tiku_bt_set_adv_hook(tiku_bt_adv_hook_t fn);

/** Max bytes of local name kept per scan entry (not NUL-terminated). */
#define TIKU_BT_SCAN_NAME_MAX    24U

/**
 * @brief One entry in the scan-results cache.
 *
 * Populated from LE Advertising Report subevents, keeping enough to display the
 * device and dropping the rest of the AD payload to bound SRAM.  @p addr is
 * MSB-first display order and @p name is not NUL-terminated -- use @p name_len.
 */
typedef struct {
    uint8_t  addr[6];
    uint8_t  addr_type;
    uint8_t  evt_type;
    int8_t   rssi_dbm;
    uint8_t hid; /**< HID service UUID or appearance advertised */
    uint8_t  name_len;
    char     name[TIKU_BT_SCAN_NAME_MAX];
#if (TIKU_BT_EXTENDED + 0)
    uint8_t  primary_phy;
    uint8_t  secondary_phy;
    uint8_t  sid;               /**< 0..15, or 255 without an advertising SID */
    uint8_t  extended;          /**< 1 for extended advertising PDUs */
#endif
} tiku_bt_scan_entry_t;

/**
 * @brief Start an LE scan; clears any cached results from a prior scan.
 *
 * Uses 1M scanning with duplicate filtering. Extended-capable profiles use
 * extended HCI commands and also receive extended advertisements on 1M.
 *
 * @param active        1 = active scan (sends SCAN_REQ to scannable
 *                      advertisers and collects SCAN_RSP), 0 = passive
 * @param interval_ms   Scan repeat interval in ms (rounded to chip
 *                      0.625 ms units), clamped to 3..10240 ms.
 * @param window_ms     Scan-on window per interval in ms, clamped to
 *                      3..interval_ms.
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_NOT_PRESENT if BT isn't up,
 *         TIKU_DRV_ERR_INVALID if the controller refuses, or a transport rc.
 */
int tiku_bt_scan_start(uint8_t active, uint16_t interval_ms,
                             uint16_t window_ms);

/**
 * @brief Stop the LE scan (LE_Set_Scan_Enable(0)).
 *
 * Extended-capable profiles check controller status before clearing the
 * active state. The legacy command path does not check status.
 *
 * @return TIKU_DRV_OK, TIKU_DRV_ERR_NOT_PRESENT if BT isn't up, or a
 *         transport rc.
 */
int tiku_bt_scan_stop(void);

/** Return 1 if a scan is currently running, 0 otherwise. */
int tiku_bt_is_scanning(void);

/** Drop all cached scan results without stopping the scan. */
void tiku_bt_scan_clear(void);

/** Number of entries currently in the scan-results cache. */
uint8_t tiku_bt_scan_count(void);

/**
 * @brief Cache only devices whose advertised name starts with @p prefix,
 *        from the next report on; NULL or "" caches every device.
 *
 * The filter stays until it is changed: `bt scan [prefix]` sets it at
 * each scan. The legacy advertising-report hook bypasses this filter.
 */
void tiku_bt_scan_filter(const char *prefix);

/**
 * @brief Copy the cached scan results into @p out.
 *
 * Extended profiles key entries by address, type and SID; others by address.
 * Sightings update RSSI and name. When full, a louder device replaces
 * the weakest entry.
 *
 * @param out  Destination array, sized for @p max entries
 * @param max  Capacity of @p out; slots beyond the cached count are left
 *             untouched
 * @return Number of entries written (<= count())
 */
uint8_t tiku_bt_scan_results(tiku_bt_scan_entry_t *out,
                                   uint8_t max);

/**
 * @brief Copy cached scan result @p index (0 .. count() - 1) into @p out.
 * @return 1 when there is one, 0 otherwise
 */
int tiku_bt_scan_entry(uint8_t index, tiku_bt_scan_entry_t *out);

/**
 * @brief Drain pending HCI events and ACL packets from the transport.
 *
 * Handles at most 8 packets per call and returns at once while nothing is on
 * air (no scan, advertising or link).  The runner calls it every tick while
 * one of those is active, so events do not pile up in the controller.
 */
void tiku_bt_poll(void);

/*---------------------------------------------------------------------------*/
/* CONNECTION MANAGEMENT                                                     */
/*---------------------------------------------------------------------------*/

/** @brief Maximum simultaneous LE connections in this host profile. */
#ifndef TIKU_BT_CONN_MAX
#if defined(PLATFORM_ESP32C6) || (TIKU_DRV_BLE_IPC_ENABLE + 0)
#define TIKU_BT_CONN_MAX 4U
#elif (TIKU_DRV_BLE_FLPR_ENABLE + 0)
#define TIKU_BT_CONN_MAX 2U             /* the nRF54L FLPR's link slots */
#else
#define TIKU_BT_CONN_MAX 1U
#endif
#endif
#if TIKU_BT_CONN_MAX < 1 || TIKU_BT_CONN_MAX > 4
#error TIKU_BT_CONN_MAX must be between 1 and 4
#endif

/* The switches below are on except on the RP2350, whose Pico 2 W BT image
 * has no room left under its code cap. */

/** @brief A central's LE Create Connection sent again (twice at most) when
 *         its link ends before the first packet (status 0x3E). */
#ifndef TIKU_BT_CONNECT_RETRY
#if defined(PLATFORM_RP2350)
#define TIKU_BT_CONNECT_RETRY 0
#else
#define TIKU_BT_CONNECT_RETRY 1
#endif
#endif

/** @brief Each new link asks for 251-byte link-layer packets and a 1M link
 *         asks for 2M where supported; a central asks for a
 *         247-byte ATT MTU; tiku_bt_set_phy() and tiku_bt_set_data_length()
 *         change a link's later. */
#ifndef TIKU_BT_LINK_UPDATE
#if defined(PLATFORM_RP2350)
#define TIKU_BT_LINK_UPDATE 0
#else
#define TIKU_BT_LINK_UPDATE 1
#endif
#endif

/** @brief Pairing by passkey entry and numeric comparison, by the IO
 *         capability tiku_bt_set_io_capability() gives this end. */
#ifndef TIKU_BT_PASSKEY
#if defined(PLATFORM_RP2350)
#define TIKU_BT_PASSKEY 0
#else
#define TIKU_BT_PASSKEY 1
#endif
#endif

/** @brief A durable identity resolving key: resolvable private addresses
 *         on air (tiku_bt_set_privacy()), and bonded peers recognised
 *         through the keys they distribute. */
#ifndef TIKU_BT_PRIVACY
#if defined(PLATFORM_RP2350)
#define TIKU_BT_PRIVACY 0
#else
#define TIKU_BT_PRIVACY 1
#endif
#endif

/**
 * @brief One active LE connection, from LE Connection Complete until
 *        Disconnection Complete.
 *
 * Addresses are MSB-first display order, matching the scan entry.
 */
typedef struct {
    uint16_t handle;             /**< the controller's id in each ACL packet */
    uint8_t  peer_addr[6];       /**< the address the peer uses on air       */
    uint8_t  peer_addr_type;
    uint8_t  role;               /**< 0 central, 1 peripheral                */
    uint16_t conn_interval_units;
    uint16_t conn_latency;
    uint16_t supv_timeout_units;
    uint16_t att_mtu;            /**< 23 until an MTU exchange raises it     */
    uint16_t tx_octets;          /**< link-layer payload per packet sent     */
    uint16_t rx_octets;          /**< ... and received (0 without
                                      TIKU_BT_LINK_UPDATE)                   */
    uint8_t  tx_phy;             /**< 1 1M, 2 2M, 3 Coded (0 without it)    */
    uint8_t  rx_phy;
} tiku_bt_connection_t;

/** Number of currently active LE connections (0..TIKU_BT_CONN_MAX). */
uint8_t tiku_bt_connection_count(void);

/**
 * @brief Copy active connections into @p out.
 *
 * @param out  Destination array sized for @p max entries
 * @param max  Capacity of @p out
 * @return Number of entries written (<= connection_count())
 */
uint8_t tiku_bt_connections(tiku_bt_connection_t *out,
                                  uint8_t max);

/**
 * @brief Tear down an LE link.
 *
 * Sends HCI_Disconnect with "remote user terminated" and returns without
 * waiting; the Disconnection Complete arrives later and is what clears the
 * connection-table entry, not this call.
 *
 * @param handle  Connection handle returned via tiku_bt_connections.
 *                Pass 0xFFFF to disconnect the first active link
 *                (convenience for single-connection demos).
 * @return TIKU_DRV_OK once the command is sent, TIKU_DRV_ERR_NOT_PRESENT if
 *         BT isn't up or no link is active, TIKU_DRV_ERR_INVALID for an
 *         unknown handle, or a transport rc.
 */
int tiku_bt_disconnect(uint16_t handle);

/**
 * @brief Pair on a link with LE Secure Connections and bond.
 *
 * The central pairs, its new key replacing a stored bond; the peripheral asks
 * it to.  Encryption follows (tiku_bt_security() reaches 3); the bond is
 * durable.  Just Works unless the IO capabilities allow more (TIKU_BT_PASSKEY).
 *
 * @param handle  The link's connection handle, or 0xFFFF for the first
 * @return TIKU_DRV_OK once started, TIKU_DRV_ERR_NOT_PRESENT if BT isn't up
 *         or no link is active, TIKU_DRV_ERR_INVALID for an unknown handle
 *         or a pairing that could not start
 */
int tiku_bt_pair(uint16_t handle);

/** @brief PHY values for discovery and connected links. */
#define TIKU_BT_PHY_1M           1U
#define TIKU_BT_PHY_2M           2U
#define TIKU_BT_PHY_CODED        3U

#if (TIKU_BT_LINK_UPDATE + 0)
/** @brief Local transmitter coding preferences for tiku_bt_set_coded_phy(). */
#define TIKU_BT_CODED_ANY        0U
#define TIKU_BT_CODED_S2         1U
#define TIKU_BT_CODED_S8         2U

/**
 * @brief Ask the controller to move a link to @p phy both ways; the LE PHY
 *        Update Complete event updates tiku_bt_connections().
 * @param handle  The link's connection handle, or 0xFFFF for the first
 * @return TIKU_DRV_OK once the controller takes the request,
 *         TIKU_DRV_ERR_NOT_PRESENT if BT isn't up, no link is active or the
 *         controller lacks the requested PHY, TIKU_DRV_ERR_INVALID for an unknown
 *         handle, another @p phy or a refused request
 * @note Coded requests use no coding preference. Completion reports Coded,
 * not the S=2/S=8 coding selected by the controller.
 */
int tiku_bt_set_phy(uint16_t handle, uint8_t phy);

/**
 * @brief Request Coded PHY both ways with a local transmit coding preference.
 * @param handle The connection handle, or 0xFFFF for the first connection
 * @param coding TIKU_BT_CODED_ANY, TIKU_BT_CODED_S2 or TIKU_BT_CODED_S8
 * @return As tiku_bt_set_phy(); INVALID also for an unknown coding value
 * @note The controller may override the preference. The peer chooses its
 * own transmit coding; PHY completion events do not report either coding.
 */
int tiku_bt_set_coded_phy(uint16_t handle, uint8_t coding);

/**
 * @brief Ask the controller to send @p octets (27..251) of link-layer
 *        payload per packet on a link; the LE Data Length Change event
 *        updates tiku_bt_connections().
 * @return As tiku_bt_set_phy(); TIKU_DRV_ERR_NOT_PRESENT also for a
 *         controller without the data length extension
 */
int tiku_bt_set_data_length(uint16_t handle, uint16_t octets);

/**
 * @brief Ask for a link's connection interval to become @p units of
 *        1.25 ms (6..3200, 7.5 ms to 4 s), its latency kept and its
 *        supervision timeout raised where the interval needs it; the LE
 *        Connection Update Complete event updates tiku_bt_connections().
 * @return As tiku_bt_set_phy()
 */
int tiku_bt_set_interval(uint16_t handle, uint16_t units);

/**
 * @brief Send @p bytes of notifications of the built-in uptime
 *        characteristic, each as long as one link-layer packet carries, to
 *        the client subscribed to it, as fast as the link takes them.
 * @param ms  Receives the time the sends took, in milliseconds
 * @return TIKU_DRV_OK, TIKU_DRV_ERR_NOT_PRESENT with no link or no
 *         subscriber, or TIKU_DRV_ERR_IO when the link stops taking packets
 */
int tiku_bt_bench(uint32_t bytes, uint32_t *ms);
#endif

#if (TIKU_BT_PASSKEY + 0)
/* IO capabilities (Core Spec Vol 3 Part H 2.3.2); this end starts with
 * TIKU_BT_IO_NONE, which pairs by Just Works. */
#define TIKU_BT_IO_DISPLAY_ONLY      0U
#define TIKU_BT_IO_DISPLAY_YESNO     1U
#define TIKU_BT_IO_KEYBOARD_ONLY     2U
#define TIKU_BT_IO_NONE              3U
#define TIKU_BT_IO_KEYBOARD_DISPLAY  4U

/**
 * @brief Set the IO capability this end pairs with.  Any but
 *        TIKU_BT_IO_NONE also asks for MITM protection.
 * @return TIKU_DRV_OK, or TIKU_DRV_ERR_INVALID for a value above 4
 */
int tiku_bt_set_io_capability(uint8_t io);

/** @brief The IO capability this end pairs with. */
uint8_t tiku_bt_io_capability(void);

/* What a pairing waits on this end's user for (tiku_bt_auth_pending()). */
#define TIKU_BT_AUTH_NONE        0U  /**< nothing                          */
#define TIKU_BT_AUTH_DISPLAY     1U  /**< show the passkey; the peer's user
                                          types it                         */
#define TIKU_BT_AUTH_ENTER       2U  /**< type the passkey the peer shows:
                                          tiku_bt_auth_passkey()           */
#define TIKU_BT_AUTH_CONFIRM     3U  /**< both ends show the number: answer
                                          with tiku_bt_auth_confirm()       */

/**
 * @brief What the pairing under way waits on this end's user for.
 * @param number  Receives the passkey to show or the number to compare
 *                (0..999999); may be NULL
 * @return A TIKU_BT_AUTH_* value
 */
uint8_t tiku_bt_auth_pending(uint32_t *number);

/**
 * @brief Give the passkey the peer shows (TIKU_BT_AUTH_ENTER).
 * @return TIKU_DRV_OK, or TIKU_DRV_ERR_INVALID when no passkey is asked for
 *         or @p passkey is above 999999
 */
int tiku_bt_auth_passkey(uint32_t passkey);

/**
 * @brief Answer the numeric comparison: 1 when both ends show the same
 *        number.  0 also refuses a passkey entry or display under way.
 * @return TIKU_DRV_OK, or TIKU_DRV_ERR_INVALID when nothing is asked
 */
int tiku_bt_auth_confirm(uint8_t yes);
#endif

#if (TIKU_BT_PRIVACY + 0)
/**
 * @brief Advertise, scan and connect from a resolvable private address made
 *        from this end's IRK, a new one every @p seconds (10..3600; 0 keeps
 *        the last, 900 at first), or (@p on 0) from the identity address.
 *        Kept across reboots.  A running advert starts again at once.
 * @return TIKU_DRV_OK; TIKU_DRV_ERR_NOT_PRESENT if BT isn't up, no IRK
 *         could be made, or the controller refuses a private address;
 *         TIKU_DRV_ERR_INVALID for @p seconds out of range
 */
int tiku_bt_set_privacy(uint8_t on, uint16_t seconds);

/**
 * @brief Whether private addresses are on.
 * @param seconds  Receives the time between private addresses; may be NULL
 * @param addr     Receives the private address on air (MSB-first), zeros
 *                 when none is; may be NULL
 * @return 1 on, 0 off
 */
int tiku_bt_privacy(uint16_t *seconds, uint8_t addr[6]);
#endif

/*---------------------------------------------------------------------------*/
/* GATT SERVER AND NOTIFICATIONS                                             */
/*---------------------------------------------------------------------------*/

/* Characteristic property bits (Core Spec Vol 3 Part G 3.3.1.1). */
#define TIKU_BT_PROP_READ        0x02U  /**< value can be read            */
#define TIKU_BT_PROP_WRITE_NORSP 0x04U  /**< write without response       */
#define TIKU_BT_PROP_WRITE       0x08U  /**< write with response          */
#define TIKU_BT_PROP_NOTIFY      0x10U  /**< notifications, gets a CCCD   */
#define TIKU_BT_PROP_INDICATE    0x20U  /**< indications, gets a CCCD     */

/* Registry sizing; both are static, so growing them costs only SRAM. */
#define TIKU_BT_SVC_MAX          4U   /**< services, the demo one included */
#define TIKU_BT_CHAR_MAX         8U   /**< services + characteristics in all */

/**
 * @brief Read callback for a characteristic value
 *
 * Invoked when a client issues ATT Read Request for the char's
 * value handle. Implementer fills @p out with the current value and
 * sets *out_len. Returning a value larger than out_max gets clamped.
 *
 * @param user      The @p user pointer from the char definition
 * @param out       Destination for the value bytes
 * @param out_max   Capacity of @p out (ATT_MTU_DEFAULT - 1)
 * @param out_len   Set to the number of bytes written
 * @return 0 on success; non-zero surfaces as ATT Error Response.
 */
typedef int (*tiku_bt_char_read_t)(void *user, uint8_t *out,
                                         uint16_t out_max,
                                         uint16_t *out_len);

/**
 * @brief Write callback for a characteristic value
 *
 * Invoked when a client issues ATT Write Request for the char's
 * value handle (or any write without response).
 *
 * @param user  The @p user pointer from the char definition
 * @param data  Incoming bytes (lifetime: until callback returns)
 * @param len   Length of @p data in bytes
 * @return 0 on success; non-zero surfaces as ATT Error Response to a Write
 *         Request (a write without response is never answered).
 */
typedef int (*tiku_bt_char_write_t)(void *user, const uint8_t *data,
                                          uint16_t len);

/**
 * @brief One characteristic in a GATT service.
 *
 * A static value or an on_read callback (which wins) supplies the value;
 * NOTIFY and INDICATE add a CCCD after it.  A 128-bit UUID (uuid128, 16 bytes
 * little-endian) replaces the 16-bit one when set.
 */
typedef struct {
    uint16_t                    uuid;
    uint8_t                     properties;
    const uint8_t              *static_value;
    uint16_t                    static_value_len;
    tiku_bt_char_read_t   on_read;
    tiku_bt_char_write_t  on_write;
    void                       *user;
    const uint8_t              *uuid128;
} tiku_bt_char_t;

/**
 * @brief One GATT service (Primary Service Declaration + N chars)
 *
 * A 128-bit UUID (uuid128, 16 bytes little-endian) replaces the 16-bit one
 * when set.
 *
 * @note The @p chars array must outlive the registration; the registering
 *       module defines it `static const` at file scope.
 */
typedef struct {
    uint16_t                    uuid;
    const tiku_bt_char_t *chars;
    uint8_t                     char_count;
    const uint8_t              *uuid128;
} tiku_bt_service_t;

/** @brief Service Changed in both roles: the server's characteristic and
 *         indication, the client's confirmation.  Off on the RP2350, whose
 *         Pico 2 W BT image has no room for it. */
#ifndef TIKU_BT_SERVICE_CHANGED
#if defined(PLATFORM_RP2350)
#define TIKU_BT_SERVICE_CHANGED 0
#else
#define TIKU_BT_SERVICE_CHANGED 1
#endif
#endif

/**
 * @brief Register a GATT service.
 *
 * Its attributes go after those already registered.  A peer that enabled
 * Service Changed hears of it now, or, bonded and away, when it next encrypts
 * the link (TIKU_BT_SERVICE_CHANGED, off on the RP2350).
 *
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_INVALID if @p svc is NULL,
 *         has more than TIKU_BT_CHAR_MAX characteristics, or the registry
 *         is full (cap = TIKU_BT_SVC_MAX).
 */
int tiku_bt_register_service(const tiku_bt_service_t *svc);

/*---------------------------------------------------------------------------*/
/* GATT CLIENT                                                               */
/*---------------------------------------------------------------------------*/

/**
 * @brief Initiate an LE central-role connection to a peer.
 *
 * Sends LE Create Connection (30-50 ms interval, 5 s supervision timeout).
 * The Connection Complete event fires asynchronously, after which
 * tiku_bt_connections() shows the new entry with role 0.
 *
 * @param peer_addr       BD_ADDR in MSB-first order (display order)
 * @param peer_addr_type  0 = public, 1 = random
 * @return TIKU_DRV_OK once the command is sent, TIKU_DRV_ERR_NOT_PRESENT if
 *         BT isn't up, or a transport rc.
 */
int tiku_bt_connect_to(const uint8_t peer_addr[6],
                             uint8_t peer_addr_type);

/** @brief Receive a client response or notification during the Bluetooth poll. */
typedef void (*tiku_bt_client_receiver_t)(uint16_t connection, const uint8_t *pdu, uint16_t length);
void tiku_bt_client_receiver(tiku_bt_client_receiver_t receiver);
/** @brief Send an ATT client PDU within the negotiated MTU. */
int tiku_bt_client_request(uint16_t connection, const uint8_t *pdu, uint16_t length);
/** @brief Return one for an encrypted connection. */
int tiku_bt_link_encrypted(uint16_t connection);
/** @brief Encrypt a central link using its bond, or initiate pairing. */
int tiku_bt_secure_link(uint16_t connection);
/** @brief Cancel an outstanding LE Create Connection command. */
int tiku_bt_cancel_connect(void);
/** @brief Return the bond slot matching an on-air address, including a resolvable private address.
 */
int tiku_bt_peer_bond(uint8_t type, const uint8_t address[6]);

/**
 * @brief Send ATT Read Request on a connection.
 *
 * The response (Read Response or Error Response) arrives asynchronously and
 * is only logged, via TIKU_BT_PRINTF.
 *
 * @param conn_handle  Connection handle from tiku_bt_connections
 * @param attr_handle  Attribute handle on the peer to read
 * @return TIKU_DRV_OK if the request was queued for send,
 *         TIKU_DRV_ERR_INVALID for an unknown connection handle.
 */
int tiku_bt_client_read(uint16_t conn_handle, uint16_t attr_handle);

/**
 * @brief Send ATT Write Request on a connection.
 *
 * @param conn_handle  Connection handle
 * @param attr_handle  Attribute handle on the peer to write
 * @param value        Bytes to write
 * @param len          Length of @p value (must fit in the default MTU - 3)
 * @return TIKU_DRV_OK if the request was queued for send,
 *         TIKU_DRV_ERR_INVALID for an unknown connection or a bad value.
 */
int tiku_bt_client_write(uint16_t conn_handle, uint16_t attr_handle,
                               const uint8_t *value, uint16_t len);

/**
 * @brief Send ATT Read By Group Type Request (primary service discovery).
 *
 * One request covering handles 0x0001..0xFFFF for primary service
 * declarations.  The response is only logged.
 *
 * @param conn_handle  Connection handle
 * @return TIKU_DRV_OK once sent, TIKU_DRV_ERR_NOT_PRESENT if BT isn't up,
 *         TIKU_DRV_ERR_INVALID for an unknown connection, or a transport rc.
 */
int tiku_bt_client_discover_services(uint16_t conn_handle);

/**
 * @brief Subscribe to a characteristic via CCCD write.
 *
 * Writes 0x0001 (notifications enable) to the given CCCD attribute handle
 * through tiku_bt_client_write().  The CCCD handle is typically the value
 * handle + 1 when the char's properties include NOTIFY.
 *
 * @return As tiku_bt_client_write().
 */
int tiku_bt_client_subscribe(uint16_t conn_handle,
                                   uint16_t cccd_handle);

/**
 * @brief Push a Handle Value Notification for a characteristic.
 *
 * Finds the characteristic by UUID and, when its CCCD has notifications
 * enabled, sends the notification on every connection.  A silent no-op when
 * nobody is subscribed or the characteristic has no CCCD.
 *
 * @param char_uuid  16-bit UUID of the characteristic
 * @param value      Bytes to put in the notification PDU
 * @param len        Length of @p value, at most the link's ATT MTU - 3
 * @return As tiku_bt_notify_char().
 */
int tiku_bt_notify(uint16_t char_uuid, const uint8_t *value,
                         uint16_t len);

/** @brief A notification the controller has no buffer for now; retry once
 *         tiku_bt_poll() has taken its completed packets. */
#define TIKU_BT_ERR_BUSY         (-6)

/**
 * @brief Push a Handle Value Notification for characteristic @p c (as
 *        registered, so one with a 128-bit UUID too).
 *
 * @return TIKU_DRV_OK on send (or with nobody subscribed),
 *         TIKU_BT_ERR_BUSY while the controller's ACL buffers are full,
 *         TIKU_DRV_ERR_INVALID if BT isn't up, for a NULL value, a
 *         characteristic not registered or a value longer than the link's
 *         ATT MTU - 3.
 */
int tiku_bt_notify_char(const tiku_bt_char_t *c, const uint8_t *value,
                        uint16_t len);

/** @brief 1 when a client has notifications on for @p c, else 0. */
int tiku_bt_subscribed(const tiku_bt_char_t *c);

/**
 * @brief The smallest active-link notification limit: ATT MTU less 3,
 *        within one link-layer payload. Return 0 with no active link.
 */
uint16_t tiku_bt_notify_max(void);

/**
 * @brief Where the first link's security stands: 0 none (or no link),
 *        1 pairing, 2 key agreed, 3 encrypted.
 */
int tiku_bt_security(void);

/*---------------------------------------------------------------------------*/
/* SMP BONDING STORE                                                         */
/*---------------------------------------------------------------------------*/

/** @brief Stored bond slots, each a fixed 48-byte record in durable memory.
 *         A peer keeps its slot when it pairs again; a new peer takes an
 *         empty slot, or once every slot is full, the slots in turn. */
#ifndef TIKU_BT_BOND_MAX
#define TIKU_BT_BOND_MAX         4U
#endif

/**
 * @brief Magic at the head of each bond record ("BND2" read most-significant
 *        byte first), telling a populated slot from uninitialised NVM and
 *        from the 32-byte records of earlier builds.
 */
#define TIKU_BT_BOND_MAGIC       0x424E4432UL

/** @brief Bond flag: @p irk holds the peer's identity resolving key and
 *         @p peer_addr its identity address. */
#define TIKU_BT_BOND_F_IRK       (1UL << 9)

/** @brief A subscribed HID input report accepts keyboard keys. */
#define TIKU_BT_BOND_F_KEYBOARD  (1UL << 10)

/**
 * @brief One stored LE bond: its LTK, and the identity address (MSB-first)
 *        and IRK the peer distributed, else the address it paired from.
 *
 * `flags` holds the AuthReq in bits 7:0 (MITM after a passkey or numeric
 * comparison), Service Changed on in bit 8, IRK and keyboard flags, and a digest
 * of the attribute layout the peer last saw in bits 31:16.
 */
typedef struct {
    uint32_t magic;
    uint8_t  peer_addr_type;
    uint8_t  peer_addr[6];
    uint8_t  _pad;
    uint8_t  ltk[16];
    uint32_t flags;
    uint8_t  irk[16];
} tiku_bt_bond_record_t;

/**
 * @brief Save a bond record to the persistent store.
 *
 * Writes the record into its durable slot.  The SMP state machine calls this
 * when pairing completes, so the link can re-encrypt on reconnect without
 * pairing again.
 *
 * @param slot  Bond index in [0, TIKU_BT_BOND_MAX)
 * @param rec   Record to store; magic is set automatically
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_INVALID for a bad slot or a
 *         NULL @p rec.
 */
int tiku_bt_bond_save(uint8_t slot,
                            const tiku_bt_bond_record_t *rec);

/**
 * @brief Load a bond record from the persistent store
 *
 * An empty slot gives TIKU_DRV_OK and a zeroed @p out whose magic is 0; a
 * stored record has magic TIKU_BT_BOND_MAGIC.
 *
 * @param slot  Bond index in [0, TIKU_BT_BOND_MAX)
 * @param out   Destination record (must not be NULL)
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_INVALID for a bad slot or a
 *         NULL @p out.
 */
int tiku_bt_bond_load(uint8_t slot, tiku_bt_bond_record_t *out);

/**
 * @brief Clear a stored bond
 *
 * Zeros the on-NVM slot so the next tiku_bt_bond_load returns an
 * empty record. The bt shell command uses it to forget a pairing.
 *
 * @param slot  Bond index in [0, TIKU_BT_BOND_MAX)
 * @return TIKU_DRV_OK on success, TIKU_DRV_ERR_INVALID for a bad slot.
 */
int tiku_bt_bond_clear(uint8_t slot);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_BT_H_ */
