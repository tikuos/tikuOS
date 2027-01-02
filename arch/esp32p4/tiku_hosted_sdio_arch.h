/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_sdio_arch.h - shared ESP-Hosted SDIO slot 1 owner on P4X.
 *
 * Owns slot 1 reset, enumeration, RX frame assembly, TX credit tracking,
 * TLV capability decoding and per-interface demultiplexing for BLE HCI
 * and Wi-Fi station clients.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_P4_HOSTED_SDIO_ARCH_H_
#define TIKU_P4_HOSTED_SDIO_ARCH_H_

#include <stddef.h>
#include <stdint.h>
#include <kernel/ipc/tiku_ipc.h>

/** Logical clients sharing the P4X ESP-Hosted SDIO bus. */
#define TIKU_P4_HOSTED_CLIENT_BLE   (1u << 0)
#define TIKU_P4_HOSTED_CLIENT_WIFI  (1u << 1)

/** Logical interface identifiers (mapped to canonical or legacy wire values). */
typedef enum {
    TIKU_P4_HOSTED_IF_STA    = 1,
    TIKU_P4_HOSTED_IF_AP     = 2,
    TIKU_P4_HOSTED_IF_SERIAL = 3,
    TIKU_P4_HOSTED_IF_HCI    = 4,
    TIKU_P4_HOSTED_IF_PRIV   = 5
} tiku_p4_hosted_if_t;

/** V1 header size, payload ceiling (full Ethernet II frame) and raw TLV cap. */
#define TIKU_P4_HOSTED_HDR_LEN      12u
#define TIKU_P4_HOSTED_MAX_PAYLOAD  1524u
#define TIKU_P4_HOSTED_MAX_FRAME    (TIKU_P4_HOSTED_HDR_LEN + TIKU_P4_HOSTED_MAX_PAYLOAD)
#define TIKU_P4_HOSTED_RAW_INIT_MAX 96u
#define TIKU_P4_HOSTED_EP_NAME_MAX  24u
#define TIKU_P4_HOSTED_RPC_MAX      2048u

/** Station frames queued for Wi-Fi, up to 255.  A Bluetooth call that waits
 *  for its reply reads them without emptying the queue, so a build has room
 *  here for a TCP receive window of full segments. */
#ifndef TIKU_P4_HOSTED_STA_QUEUE
#define TIKU_P4_HOSTED_STA_QUEUE    8u
#endif

/** V1 header flag bit indicating another Serial RPC fragment follows. */
#define TIKU_P4_HOSTED_FLAG_MORE_FRAGMENT (1u << 0)

/** Send return codes. */
#define TIKU_P4_HOSTED_OK       0
#define TIKU_P4_HOSTED_ERR_BUSY (-2)
#define TIKU_P4_HOSTED_ERR_IO   (-1)
#define TIKU_P4_HOSTED_ERR_ARG  (-3)

/** TLV presence bitmask in tiku_p4_hosted_info_t.present. */
#define TIKU_P4_HOSTED_TLV_CAP          (1u << 0)  /**< 0x11 */
#define TIKU_P4_HOSTED_TLV_CHIP_ID      (1u << 1)  /**< 0x12 */
#define TIKU_P4_HOSTED_TLV_RAW_TP       (1u << 2)  /**< 0x13 */
#define TIKU_P4_HOSTED_TLV_RX_Q         (1u << 3)  /**< 0x14 */
#define TIKU_P4_HOSTED_TLV_TX_Q         (1u << 4)  /**< 0x15 */
#define TIKU_P4_HOSTED_TLV_EXT_CAP      (1u << 5)  /**< 0x16 */
#define TIKU_P4_HOSTED_TLV_FW_VER       (1u << 6)  /**< 0x17 */
#define TIKU_P4_HOSTED_TLV_SDIO_MODE    (1u << 7)  /**< 0x18 */
#define TIKU_P4_HOSTED_TLV_FEAT_CAPS    (1u << 8)  /**< 0x19 */
#define TIKU_P4_HOSTED_TLV_RPC_VER      (1u << 9)  /**< 0x1A */
#define TIKU_P4_HOSTED_TLV_BUF_CFG      (1u << 10) /**< 0x1B */
#define TIKU_P4_HOSTED_TLV_XFER_SIZE    (1u << 11) /**< 0x1C */
#define TIKU_P4_HOSTED_TLV_HDR_VER      (1u << 12) /**< 0x20 */
#define TIKU_P4_HOSTED_TLV_HDR_VER_ACK  (1u << 13) /**< 0x21 */
#define TIKU_P4_HOSTED_TLV_PROP_RPC_VER (1u << 14) /**< 0x22 inner */
#define TIKU_P4_HOSTED_TLV_RPC_VER_ACK  (1u << 15) /**< 0x23 */
#define TIKU_P4_HOSTED_TLV_EP_REQ       (1u << 16) /**< 0x24 */
#define TIKU_P4_HOSTED_TLV_EP_EVT       (1u << 17) /**< 0x25 */
#define TIKU_P4_HOSTED_TLV_EP_ACK       (1u << 18) /**< 0x26 */

/** Decoded SDIO buffer configuration from TLV 0x1B (5 bytes). */
typedef struct {
    uint8_t transport;
    uint8_t e2h_mode;
    uint8_t e2h_bufsz_512b;
    uint8_t h2e_mode;
    uint8_t h2e_bufsz_512b;
} tiku_p4_hosted_sdio_buf_cfg_t;

/** Decoded init handshake from the onboard C6 co-processor. */
typedef struct {
    uint8_t  valid;
    uint8_t  legacy_wire;          /**< 0 = canonical (5/4/3/2/1), 1 = legacy (4/3/2/1/0) */
    uint8_t  has_wlan;             /**< 1 when WLAN over SDIO bit 0 is set */
    uint8_t  has_hci;              /**< 1 when BT over SDIO + BLE-only bits 2..3 are set */
    uint8_t  checksum_enabled;     /**< 1 when basic cap bit 7 is set */
    uint8_t  hdr_version_known;    /**< 1 when 0x20 is 1 or 2 */
    uint8_t  rpc_version_known;    /**< 1 when 0x1A / inner 0x22 is 1, 2 or 3 */
    uint8_t  basic_cap;            /**< 0x11 */
    uint8_t  chip_id;              /**< 0x12 (13 = ESP32-C6) */
    uint8_t  raw_tp;               /**< 0x13 */
    uint8_t  rx_q_size;            /**< 0x14 */
    uint8_t  tx_q_size;            /**< 0x15 */
    uint8_t  sdio_mode;            /**< 0x18 */
    uint8_t  rpc_version;          /**< 0x1A */
    uint8_t  hdr_version;          /**< 0x20 */
    uint8_t  hdr_version_ack;      /**< 0x21 */
    uint8_t  proposed_rpc_version; /**< 0x22 inner TLV */
    uint8_t  rpc_version_ack;      /**< 0x23 */
    uint8_t  ep_ack;               /**< 0x26 */
    uint8_t  feat_caps_words;      /**< 0..8 decoded words from 0x19 */
    uint32_t present;              /**< TIKU_P4_HOSTED_TLV_* mask */
    uint32_t ext_cap;              /**< 0x16 */
    uint32_t fw_version;           /**< 0x17 */
    uint32_t transfer_size;        /**< 0x1C */
    uint32_t feat_caps[8];         /**< 0x19 */
    tiku_p4_hosted_sdio_buf_cfg_t buf_cfg; /**< 0x1B */
    char     ep_req[TIKU_P4_HOSTED_EP_NAME_MAX]; /**< 0x24 or default "RPCRsp" */
    char     ep_evt[TIKU_P4_HOSTED_EP_NAME_MAX]; /**< 0x25 or default "RPCEvt" */
    uint8_t  raw_event[TIKU_P4_HOSTED_RAW_INIT_MAX];
    uint16_t raw_event_len;
} tiku_p4_hosted_info_t;

/** Bus counters for diagnostics and host verification. */
typedef struct {
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t tx_credit_waits;
    uint32_t hci_drops;
    uint32_t rpc_drops;
    uint32_t sta_drops;
    uint32_t bad_frames;
    uint32_t resets;
} tiku_p4_hosted_stats_t;

/** Low-level bus callbacks (defaults to hardware SDMMC + systimer). */
typedef struct {
    tiku_ipc_err_t (*sdmmc_open)(void);
    tiku_ipc_err_t (*sdmmc_close)(void);
    tiku_ipc_err_t (*sdmmc_byte)(uint8_t write, uint8_t function,
                                 uint32_t address, uint8_t *value);
    tiku_ipc_err_t (*sdmmc_select)(uint8_t *step, uint32_t *rca);
    tiku_ipc_err_t (*sdmmc_start)(uint8_t write, uint8_t function,
                                  uint32_t address, uint8_t increment,
                                  void *buffer, uint16_t length,
                                  uint16_t capacity);
    tiku_ipc_err_t (*sdmmc_poll)(void);
    uint8_t        (*sdmmc_abort)(void);
    void           (*peer_enable)(uint8_t enabled);
    uint32_t       (*systimer_ticks)(void);
    int            (*systimer_read)(uint64_t *out);
} tiku_p4_hosted_bus_ops_t;

/**
 * @brief Decode an ESP-Hosted init event payload and its TLV fields.
 *
 * Accepts canonical (wire if_type 5) or legacy (wire if_type 4) private
 * init frames carrying outer event byte 0x22. Missing TLVs remain clear in
 * out->present; unknown header or RPC versions clear *_known.
 *
 * @return 0 on a valid C6 init event with HCI or WLAN support, -1 otherwise.
 */
int tiku_p4_hosted_sdio_decode_init(uint8_t wire_if_type,
                                    const uint8_t *payload,
                                    uint16_t len,
                                    tiku_p4_hosted_info_t *out);

/** @brief Claim a logical client on the shared SDIO bus; starts bus on first client. */
int tiku_p4_hosted_sdio_acquire(uint8_t client);

/** @brief Release one logical client; closes physical SDIO when no clients remain. */
void tiku_p4_hosted_sdio_release(uint8_t client);

/** @brief Advance physical SDIO bring-up: 1 online, 0 waiting, -1 failed/down. */
int tiku_p4_hosted_sdio_prepare(void);

/** @brief Return 1 when the physical SDIO bus is online. */
int tiku_p4_hosted_sdio_ready(void);

/** @brief Monotonic counter incremented on every physical bus reset or fault. */
uint32_t tiku_p4_hosted_sdio_generation(void);

/** @brief Active logical client bitmask. */
uint8_t tiku_p4_hosted_sdio_clients(void);

/** @brief Force physical reset/close, invalidating all active logical clients. */
void tiku_p4_hosted_sdio_reset(void);

/** @brief Copy decoded C6 init handshake info into @p out. */
void tiku_p4_hosted_sdio_info(tiku_p4_hosted_info_t *out);

/** @brief Copy bus counters into @p out. */
void tiku_p4_hosted_sdio_stats(tiku_p4_hosted_stats_t *out);

/**
 * @brief Transmit one frame across one or more 512-byte SDIO FIFO transfers.
 *
 * For TIKU_P4_HOSTED_IF_HCI, payload[0] is encoded in header byte 11 and
 * payload[1..len-1] is sent as the payload body.
 *
 * @return TIKU_P4_HOSTED_OK, _ERR_BUSY (no TX credits), _ERR_ARG, or _ERR_IO.
 */
int tiku_p4_hosted_sdio_send(tiku_p4_hosted_if_t logical_if,
                             uint8_t flags,
                             uint8_t pkt_type,
                             const uint8_t *payload,
                             uint16_t len);

/**
 * @brief Drain pending SDIO RX batches into the per-interface demux queues.
 *
 * Takes no frame while the station queue is full; those that wait, of every
 * interface, stay in the C6 until tiku_p4_hosted_sdio_recv_sta() is called.
 *
 * @return Number of frames queued (>= 0), or -1 on transport fault.
 */
int tiku_p4_hosted_sdio_poll(void);

/**
 * @brief Read on until an HCI frame waits.
 *
 * A full station queue ends the first poll that meets it.  When the next one
 * finds it untouched, the caller is waiting in place: that poll reads on, and
 * the Ethernet frames that do not fit are dropped and counted.
 *
 * @return Number of frames read (>= 0), or -1 on transport fault.
 */
int tiku_p4_hosted_sdio_poll_hci(void);

/** @brief Dequeue one H4 BLE HCI frame; returns byte count, 0 if empty, -1 on error. */
int tiku_p4_hosted_sdio_recv_hci(uint8_t *out, uint16_t capacity);

/** @brief Dequeue one reassembled Serial RPC payload; returns byte count, 0 if empty, -1 on error. */
int tiku_p4_hosted_sdio_recv_rpc(uint8_t *out, uint16_t capacity);

/** @brief Dequeue one Station Ethernet II frame; returns byte count, 0 if empty, -1 on error. */
int tiku_p4_hosted_sdio_recv_sta(uint8_t *out, uint16_t capacity);

/** @brief Override low-level SDIO bus operations (NULL restores hardware defaults). */
void tiku_p4_hosted_sdio_set_bus_ops(const tiku_p4_hosted_bus_ops_t *ops);

#endif /* TIKU_P4_HOSTED_SDIO_ARCH_H_ */
