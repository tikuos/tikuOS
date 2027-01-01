/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_sdio_arch.c - shared ESP-Hosted SDIO slot 1 owner on P4X.
 *
 * Demultiplexes private events, Serial RPC (with fragment reassembly),
 * BLE HCI and full 1514-byte station Ethernet frames over one SDIO owner.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hosted_sdio_arch.h"
#ifndef TIKU_P4_HOSTED_SDIO_HOST_TEST
#include "tiku_sdio_select_arch.h"
#include "tiku_sdmmc_arch.h"
#include "tiku_systimer_arch.h"
#include "tiku_esp32p4_regs.h"
#endif
#include <string.h>

enum {
    HEADER         = TIKU_P4_HOSTED_HDR_LEN,
    STAGE          = 512u,
    PACKET_END     = 0x1f800u,
    COUNT_MASK     = 0xfffffu,
    CREDIT_MASK    = 0x0fffu,
    DEFAULT_BUF_SZ = 1536u,
    C6_CHIP_ID     = 13u,
    INIT_EVENT_TAG = 0x22u,
    POLL_FRAME_CAP = 16u
};

enum {
    PHASE_DOWN = 0,
    PHASE_RESET_LOW,
    PHASE_BOOT,
    PHASE_SELECT,
    PHASE_INIT,
    PHASE_ONLINE,
    PHASE_FAILED
};

/* Bounded demux queues (non-DMA; placed in PSRAM .surface_zero on P4X). */
#define HCI_Q_DEPTH 8u
#define HCI_Q_SLOT  268u
#define RPC_Q_DEPTH 4u
#define RPC_Q_SLOT  TIKU_P4_HOSTED_RPC_MAX
#define STA_Q_DEPTH 8u      /* more than a TCP window of full segments */
#define STA_Q_SLOT  1524u

typedef struct {
    uint16_t len;
    uint8_t  data[HCI_Q_SLOT];
} hci_slot_t;

typedef struct {
    uint16_t len;
    uint8_t  data[RPC_Q_SLOT];
} rpc_slot_t;

typedef struct {
    uint16_t len;
    uint8_t  data[STA_Q_SLOT];
} sta_slot_t;

typedef struct {
    hci_slot_t hci_slots[HCI_Q_DEPTH];
    uint8_t    hci_head, hci_tail, hci_count;

    rpc_slot_t rpc_slots[RPC_Q_DEPTH];
    uint8_t    rpc_head, rpc_tail, rpc_count;

    sta_slot_t sta_slots[STA_Q_DEPTH];
    uint8_t    sta_head, sta_tail, sta_count;
    uint8_t    sta_held;    /* an HCI poll left the full queue as it was */

    uint8_t    rx_frame[TIKU_P4_HOSTED_MAX_FRAME];
    uint8_t    tx_frame[TIKU_P4_HOSTED_MAX_FRAME];
    uint8_t    rpc_reasm[TIKU_P4_HOSTED_RPC_MAX];
    uint16_t   rpc_reasm_len;
    uint8_t    rpc_reasm_active;
} hosted_queues_t;

/* Non-DMA staging and demux queues; linker may place these in PSRAM. */
static hosted_queues_t queues;

/* Hardware IDMAC stages; must stay 64-byte aligned in internal HP SRAM. */
static uint8_t dma_rx[STAGE] __attribute__((aligned(64)));
static uint8_t dma_tx[STAGE] __attribute__((aligned(64)));

static struct {
    unsigned phase;
    uint8_t  clients;
    uint8_t  step;
    uint32_t rca, start, due, consumed, credits_used, batch_left;
    uint32_t generation;
    uint16_t sequence, length, filled, target, cursor, available;
    uint16_t h2e_buf_size;
    tiku_p4_hosted_info_t  info;
    tiku_p4_hosted_stats_t stats;
} bus;

#ifndef TIKU_P4_HOSTED_SDIO_HOST_TEST
/** @brief Select the card with the call's two arguments, as bus_ops wants it. */
static tiku_ipc_err_t hw_select(uint8_t *step, uint32_t *rca)
{
    return tiku_p4_sdmmc_select(step, rca);
}

static const tiku_p4_hosted_bus_ops_t hw_ops = {
    .sdmmc_open     = tiku_p4_sdmmc_open,
    .sdmmc_close    = tiku_p4_sdmmc_close,
    .sdmmc_byte     = tiku_p4_sdmmc_byte,
    .sdmmc_select   = hw_select,
    .sdmmc_start    = tiku_p4_sdmmc_start,
    .sdmmc_poll     = tiku_p4_sdmmc_poll,
    .sdmmc_abort    = tiku_p4_sdmmc_abort,
    .peer_enable    = tiku_p4_sdmmc_peer_enable,
    .systimer_ticks = tiku_p4_systimer_ticks,
    .systimer_read  = tiku_p4_systimer_read
};
static const tiku_p4_hosted_bus_ops_t *bus_ops = &hw_ops;
#else
static const tiku_p4_hosted_bus_ops_t *bus_ops = NULL;
#endif

/** @brief Read a little-endian 16-bit value at any alignment. */
static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/** @brief Read a little-endian 32-bit value at any alignment. */
static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/** @brief The 16-bit sum of @p len bytes, the frame header's checksum; the
 *         header's own checksum bytes must be 0 for it. */
static uint16_t frame_checksum(const uint8_t *buf, uint16_t len)
{
    uint16_t sum = 0;
    for (uint16_t i = 0; i < len; i++) {
        sum = (uint16_t)(sum + buf[i]);
    }
    return sum;
}

/** @brief The interface number in a frame header: @p logical_if, less one for
 *         1 to 5 when the firmware uses the @p legacy numbering. */
static uint8_t logical_to_wire(tiku_p4_hosted_if_t logical_if, uint8_t legacy)
{
    uint8_t base = (uint8_t)logical_if;
    if (legacy && base >= 1u && base <= 5u) {
        return (uint8_t)(base - 1u);
    }
    return base;
}

/** @brief The tiku_p4_hosted_if_t of the interface number in a received
 *         header, or -1 for a number neither numbering has. */
static int wire_to_logical(uint8_t wire_if, uint8_t legacy)
{
    if (legacy) {
        if (wire_if <= 4u) {
            return (int)(wire_if + 1u);
        }
        return -1;
    }
    if (wire_if >= 1u && wire_if <= 5u) {
        return (int)wire_if;
    }
    return -1;
}

/** @brief Drop the received HCI packets. */
static void clear_hci_queue(void)
{
    queues.hci_head = queues.hci_tail = queues.hci_count = 0u;
}

/** @brief Drop the received RPC messages, station frames and the RPC message
 *         being reassembled. */
static void clear_wifi_queues(void)
{
    queues.rpc_head = queues.rpc_tail = queues.rpc_count = 0u;
    queues.sta_head = queues.sta_tail = queues.sta_count = queues.sta_held = 0u;
    queues.rpc_reasm_len = 0u;
    queues.rpc_reasm_active = 0u;
}

/** @brief Drop everything received and not yet taken by a client. */
static void clear_all_queues(void)
{
    clear_hci_queue();
    clear_wifi_queues();
}

/** @brief Fail the link: abort the transfer, drop the queues and advance the
 *         generation, by which clients see it. It stays failed until every
 *         client has released it. */
static void fault_bus(void)
{
    if (bus_ops && bus_ops->sdmmc_abort) {
        (void)bus_ops->sdmmc_abort();
    }
    bus.phase = PHASE_FAILED;
    bus.generation++;
    bus.stats.resets++;
    clear_all_queues();
}

/** @brief Read a cumulative counter twice to guard against peer updates mid-read. */
static int read_counter(unsigned reg, uint32_t mask, uint32_t *out)
{
    uint32_t prev = 0;

    if (!bus_ops || !bus_ops->sdmmc_byte) {
        return -1;
    }
    for (unsigned attempt = 0; attempt < 3u; attempt++) {
        uint32_t value = 0;
        for (unsigned i = 0; i < 4u; i++) {
            uint8_t b = 0;
            if (bus_ops->sdmmc_byte(0u, 1u, reg + i, &b) != TIKU_IPC_OK) {
                return -1;
            }
            value |= (uint32_t)b << (i * 8u);
        }
        value &= mask;
        if (attempt && value == prev) {
            *out = value;
            return 1;
        }
        prev = value;
    }
    return 0;
}

/** @brief Run one <= 512-byte SDIO FIFO transfer under a bounded timer deadline. */
static int transfer_chunk(uint8_t writing, uint8_t *buffer,
                          uint16_t length, uint32_t remaining)
{
    if (!bus_ops || !bus_ops->sdmmc_start || !bus_ops->sdmmc_poll ||
        !bus_ops->sdmmc_abort || !bus_ops->systimer_read ||
        length == 0u || length > STAGE || remaining > PACKET_END) {
        return -1;
    }
    if (bus_ops->sdmmc_start(writing, 1u, PACKET_END - remaining, 1u,
                             buffer, length, STAGE) != TIKU_IPC_OK) {
        return -1;
    }
    uint64_t start = 0, now = 0;
    if (bus_ops->systimer_read(&start) == 0) {
        for (unsigned spins = 0; spins < 100000u; spins++) {
            tiku_ipc_err_t rc = bus_ops->sdmmc_poll();
            if (rc == TIKU_IPC_OK) {
                return 0;
            }
            if (rc != TIKU_IPC_AGAIN || bus_ops->systimer_read(&now) != 0 ||
                ((now - start) & 0xfffffffffffffull) > 160000u) {
                break;
            }
        }
    }
    (void)bus_ops->sdmmc_abort();
    return -1;
}

/** @brief Refill the 512-byte RX DMA stage from the peer's cumulative byte counter. */
static int refill_rx(void)
{
    if (!bus.batch_left) {
        uint32_t offered = 0;
        int rc = read_counter(0x60u, COUNT_MASK, &offered);
        if (rc <= 0) {
            return rc;
        }
        bus.batch_left = (offered - bus.consumed) & COUNT_MASK;
        if (!bus.batch_left) {
            return 0;
        }
        if (bus.batch_left > PACKET_END) {
            return -1;
        }
    }
    uint16_t n = (bus.batch_left > STAGE) ? (uint16_t)STAGE : (uint16_t)bus.batch_left;
    if (transfer_chunk(0u, dma_rx, n, bus.batch_left) != 0) {
        return -1;
    }
    bus.batch_left -= n;
    bus.consumed = (bus.consumed + n) & COUNT_MASK;
    bus.cursor = 0u;
    bus.available = n;
    return 1;
}

/** @brief Assemble one ESP-Hosted V1 frame across DMA chunks and batches. */
static int receive_frame(void)
{
    if (!bus.target) {
        bus.target = HEADER;
    }
    while (bus.filled < bus.target) {
        if (bus.cursor == bus.available) {
            int rc = refill_rx();
            if (rc <= 0) {
                return rc;
            }
        }
        unsigned n = (unsigned)(bus.target - bus.filled);
        unsigned avail = (unsigned)(bus.available - bus.cursor);
        if (n > avail) {
            n = avail;
        }
        memcpy(queues.rx_frame + bus.filled, dma_rx + bus.cursor, n);
        bus.cursor = (uint16_t)(bus.cursor + n);
        bus.filled = (uint16_t)(bus.filled + n);
        if (bus.target == HEADER && bus.filled == HEADER) {
            uint16_t plen = get_le16(queues.rx_frame + 2);
            uint16_t off  = get_le16(queues.rx_frame + 4);
            if (off < HEADER || off > sizeof queues.rx_frame ||
                plen > sizeof queues.rx_frame - off) {
                bus.filled = bus.target = 0u;
                bus.stats.bad_frames++;
                return -1;
            }
            bus.target = (uint16_t)(off + plen);
        }
    }
    bus.length = bus.filled;
    bus.filled = bus.target = 0u;
    return 1;
}

int tiku_p4_hosted_sdio_decode_init(uint8_t wire_if_type,
                                    const uint8_t *payload,
                                    uint16_t len,
                                    tiku_p4_hosted_info_t *out)
{
    tiku_p4_hosted_info_t tmp;
    uint8_t tlv_bytes;
    uint16_t pos;

    if (!payload || !out) {
        return -1;
    }
    memset(&tmp, 0, sizeof tmp);
    memcpy(tmp.ep_req, "RPCRsp", 7u);
    memcpy(tmp.ep_evt, "RPCEvt", 7u);

    if (wire_if_type == 5u) {
        tmp.legacy_wire = 0u;
    } else if (wire_if_type == 4u) {
        tmp.legacy_wire = 1u;
    } else {
        return -1;
    }

    /* Outer event byte 0x22 + 1-byte total TLV length. */
    if (len < 2u || payload[0] != INIT_EVENT_TAG) {
        return -1;
    }
    tlv_bytes = payload[1];
    if ((uint16_t)tlv_bytes > (uint16_t)(len - 2u)) {
        return -1;
    }

    tmp.raw_event_len = (len > TIKU_P4_HOSTED_RAW_INIT_MAX)
                        ? (uint16_t)TIKU_P4_HOSTED_RAW_INIT_MAX
                        : len;
    memcpy(tmp.raw_event, payload, tmp.raw_event_len);

    pos = 2u;
    while (pos < (uint16_t)(2u + tlv_bytes)) {
        uint8_t tag, vlen;
        const uint8_t *val;

        if ((uint16_t)(2u + tlv_bytes - pos) < 2u) {
            return -1;
        }
        tag = payload[pos];
        vlen = payload[pos + 1u];
        pos = (uint16_t)(pos + 2u);
        if ((uint16_t)vlen > (uint16_t)(2u + tlv_bytes - pos)) {
            return -1;
        }
        val = payload + pos;
        pos = (uint16_t)(pos + vlen);

        switch (tag) {
        case 0x11u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_CAP;
            tmp.basic_cap = val[0];
            tmp.has_wlan = (val[0] & 0x01u) ? 1u : 0u;
            tmp.has_hci = ((val[0] & 0x0cu) == 0x0cu) ? 1u : 0u;
            tmp.checksum_enabled = (val[0] & 0x80u) ? 1u : 0u;
            break;
        case 0x12u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_CHIP_ID;
            tmp.chip_id = val[0];
            break;
        case 0x13u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_RAW_TP;
            tmp.raw_tp = val[0];
            break;
        case 0x14u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_RX_Q;
            tmp.rx_q_size = val[0];
            break;
        case 0x15u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_TX_Q;
            tmp.tx_q_size = val[0];
            break;
        case 0x16u:
            if (vlen != 4u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_EXT_CAP;
            tmp.ext_cap = get_le32(val);
            break;
        case 0x17u:
            if (vlen != 4u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_FW_VER;
            tmp.fw_version = get_le32(val);
            break;
        case 0x18u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_SDIO_MODE;
            tmp.sdio_mode = val[0];
            break;
        case 0x19u:
            if (vlen == 0u || (vlen % 4u) != 0u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_FEAT_CAPS;
            tmp.feat_caps_words = (uint8_t)(vlen / 4u);
            if (tmp.feat_caps_words > 8u) {
                tmp.feat_caps_words = 8u;
            }
            for (uint8_t w = 0u; w < tmp.feat_caps_words; w++) {
                tmp.feat_caps[w] = get_le32(val + (size_t)w * 4u);
            }
            break;
        case 0x1Au:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_RPC_VER;
            tmp.rpc_version = val[0];
            tmp.rpc_version_known = (val[0] >= 1u && val[0] <= 3u) ? 1u : 0u;
            break;
        case 0x1Bu:
            if (vlen != 5u || val[0] != 0u || val[1] > 2u || val[3] > 2u ||
                val[2] == 0u || val[4] == 0u) {
                return -1;
            }
            tmp.present |= TIKU_P4_HOSTED_TLV_BUF_CFG;
            tmp.buf_cfg.transport      = val[0];
            tmp.buf_cfg.e2h_mode       = val[1];
            tmp.buf_cfg.e2h_bufsz_512b = val[2];
            tmp.buf_cfg.h2e_mode       = val[3];
            tmp.buf_cfg.h2e_bufsz_512b = val[4];
            break;
        case 0x1Cu:
            if (vlen == 2u) {
                tmp.transfer_size = get_le16(val);
            } else if (vlen == 4u) {
                tmp.transfer_size = get_le32(val);
            } else {
                return -1;
            }
            tmp.present |= TIKU_P4_HOSTED_TLV_XFER_SIZE;
            break;
        case 0x20u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_HDR_VER;
            tmp.hdr_version = val[0];
            tmp.hdr_version_known = (val[0] == 1u || val[0] == 2u) ? 1u : 0u;
            break;
        case 0x21u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_HDR_VER_ACK;
            tmp.hdr_version_ack = val[0];
            break;
        case 0x22u:
            /* Inner 0x22 is proposed RPC version, distinct from outer 0x22 event. */
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_PROP_RPC_VER;
            tmp.proposed_rpc_version = val[0];
            tmp.rpc_version_known = (val[0] >= 1u && val[0] <= 3u) ? 1u : 0u;
            break;
        case 0x23u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_RPC_VER_ACK;
            tmp.rpc_version_ack = val[0];
            break;
        case 0x24u: {
            uint8_t n = vlen;
            if (n == 0u) return -1;
            if (n >= TIKU_P4_HOSTED_EP_NAME_MAX) {
                n = TIKU_P4_HOSTED_EP_NAME_MAX - 1u;
            }
            memcpy(tmp.ep_req, val, n);
            tmp.ep_req[n] = '\0';
            tmp.present |= TIKU_P4_HOSTED_TLV_EP_REQ;
            break;
        }
        case 0x25u: {
            uint8_t n = vlen;
            if (n == 0u) return -1;
            if (n >= TIKU_P4_HOSTED_EP_NAME_MAX) {
                n = TIKU_P4_HOSTED_EP_NAME_MAX - 1u;
            }
            memcpy(tmp.ep_evt, val, n);
            tmp.ep_evt[n] = '\0';
            tmp.present |= TIKU_P4_HOSTED_TLV_EP_EVT;
            break;
        }
        case 0x26u:
            if (vlen != 1u) return -1;
            tmp.present |= TIKU_P4_HOSTED_TLV_EP_ACK;
            tmp.ep_ack = val[0];
            break;
        default:
            /* Preserve forward compatibility with unknown optional TLVs. */
            break;
        }
    }

    if (!(tmp.present & TIKU_P4_HOSTED_TLV_CHIP_ID) || tmp.chip_id != C6_CHIP_ID ||
        !(tmp.present & TIKU_P4_HOSTED_TLV_CAP) || (!tmp.has_hci && !tmp.has_wlan)) {
        return -1;
    }

    tmp.valid = 1u;
    *out = tmp;
    return 0;
}

/** @brief Queue one HCI packet for BLE. It is dropped and counted when BLE
 *         has not acquired the link, the queue is full or it does not fit a
 *         slot. */
static void enqueue_hci(const uint8_t *payload, uint16_t len)
{
    if (!(bus.clients & TIKU_P4_HOSTED_CLIENT_BLE) ||
        len == 0u || len > HCI_Q_SLOT || queues.hci_count >= HCI_Q_DEPTH) {
        bus.stats.hci_drops++;
        return;
    }
    hci_slot_t *s = &queues.hci_slots[queues.hci_head];
    memcpy(s->data, payload, len);
    s->len = len;
    queues.hci_head = (uint8_t)((queues.hci_head + 1u) % HCI_Q_DEPTH);
    queues.hci_count++;
}

/** @brief Queue one whole RPC message for Wi-Fi, dropped and counted under
 *         the conditions of enqueue_hci(). */
static void enqueue_rpc_complete(const uint8_t *payload, uint16_t len)
{
    if (!(bus.clients & TIKU_P4_HOSTED_CLIENT_WIFI) ||
        len == 0u || len > RPC_Q_SLOT || queues.rpc_count >= RPC_Q_DEPTH) {
        bus.stats.rpc_drops++;
        return;
    }
    rpc_slot_t *s = &queues.rpc_slots[queues.rpc_head];
    memcpy(s->data, payload, len);
    s->len = len;
    queues.rpc_head = (uint8_t)((queues.rpc_head + 1u) % RPC_Q_DEPTH);
    queues.rpc_count++;
}

/** @brief Queue a serial payload as an RPC message, joining fragments until
 *         one without the more flag. A fragment that overflows the buffer is
 *         dropped with those before it. */
static void handle_serial_rx(const uint8_t *payload, uint16_t len, uint8_t flags)
{
    uint8_t more = (flags & TIKU_P4_HOSTED_FLAG_MORE_FRAGMENT) ? 1u : 0u;

    if (!more && !queues.rpc_reasm_active) {
        enqueue_rpc_complete(payload, len);
        return;
    }
    if ((uint32_t)queues.rpc_reasm_len + len > sizeof queues.rpc_reasm) {
        queues.rpc_reasm_len = 0u;
        queues.rpc_reasm_active = 0u;
        bus.stats.rpc_drops++;
        return;
    }
    memcpy(queues.rpc_reasm + queues.rpc_reasm_len, payload, len);
    queues.rpc_reasm_len = (uint16_t)(queues.rpc_reasm_len + len);
    queues.rpc_reasm_active = 1u;
    if (!more) {
        uint16_t total = queues.rpc_reasm_len;
        queues.rpc_reasm_len = 0u;
        queues.rpc_reasm_active = 0u;
        enqueue_rpc_complete(queues.rpc_reasm, total);
    }
}

/** @brief Queue one Ethernet frame for Wi-Fi, dropped and counted under the
 *         conditions of enqueue_hci(). */
static void enqueue_sta(const uint8_t *payload, uint16_t len)
{
    if (!(bus.clients & TIKU_P4_HOSTED_CLIENT_WIFI) ||
        len == 0u || len > STA_Q_SLOT || queues.sta_count >= STA_Q_DEPTH) {
        bus.stats.sta_drops++;
        return;
    }
    sta_slot_t *s = &queues.sta_slots[queues.sta_head];
    memcpy(s->data, payload, len);
    s->len = len;
    queues.sta_head = (uint8_t)((queues.sta_head + 1u) % STA_Q_DEPTH);
    queues.sta_count++;
}

/** @brief Whether the frame's checksum matches; also 1 when checksums are off
 *         or the header carries 0. @p frame is changed during the call only. */
static int verify_frame_checksum(uint8_t *frame, uint16_t total_len)
{
    if (!bus.info.checksum_enabled) {
        return 1;
    }
    uint16_t rx_csum = get_le16(frame + 6);
    if (rx_csum == 0u) {
        return 1;
    }
    frame[6] = 0u;
    frame[7] = 0u;
    uint16_t calc = frame_checksum(frame, total_len);
    frame[6] = (uint8_t)(rx_csum & 0xffu);
    frame[7] = (uint8_t)(rx_csum >> 8);
    return calc == rx_csum;
}

/** @brief Check the frame in rx_frame and hand its payload to its interface's
 *         queue. An init event here means the C6 restarted, and faults the
 *         link. */
static void demux_current_frame(void)
{
    uint8_t wire_if = queues.rx_frame[0] & 0x0fu;
    uint8_t flags   = queues.rx_frame[1];
    uint16_t plen   = get_le16(queues.rx_frame + 2);
    uint16_t off    = get_le16(queues.rx_frame + 4);
    int logical;

    if (off < HEADER || (uint32_t)off + plen > bus.length) {
        bus.stats.bad_frames++;
        return;
    }
    if (!verify_frame_checksum(queues.rx_frame, (uint16_t)(off + plen))) {
        bus.stats.bad_frames++;
        return;
    }
    bus.stats.rx_frames++;
    logical = wire_to_logical(wire_if, bus.info.legacy_wire);
    if (logical < 0) {
        return;
    }
    switch ((tiku_p4_hosted_if_t)logical) {
    case TIKU_P4_HOSTED_IF_HCI:
        enqueue_hci(queues.rx_frame + off, plen);
        break;
    case TIKU_P4_HOSTED_IF_SERIAL:
        handle_serial_rx(queues.rx_frame + off, plen, flags);
        break;
    case TIKU_P4_HOSTED_IF_STA:
        enqueue_sta(queues.rx_frame + off, plen);
        break;
    case TIKU_P4_HOSTED_IF_PRIV:
        /* A spontaneous second init event indicates an unsolicited C6 reset. */
        if (plen >= 2u && queues.rx_frame[off] == INIT_EVENT_TAG) {
            fault_bus();
        }
        break;
    default:
        break;
    }
}

int tiku_p4_hosted_sdio_acquire(uint8_t client)
{
    if (!client || (client & ~(TIKU_P4_HOSTED_CLIENT_BLE |
                               TIKU_P4_HOSTED_CLIENT_WIFI))) {
        return -1;
    }
    if (!bus_ops || !bus_ops->sdmmc_open || !bus_ops->peer_enable ||
        !bus_ops->systimer_ticks) {
        return -1;
    }
    if (bus.phase == PHASE_FAILED) {
        return -1;
    }
    if (bus.phase == PHASE_DOWN) {
        tiku_ipc_err_t rc = bus_ops->sdmmc_open();
        if (rc != TIKU_IPC_OK) {
            if (rc != TIKU_IPC_BUSY && bus_ops->sdmmc_close) {
                (void)bus_ops->sdmmc_close();
            }
            return -1;
        }
        uint32_t saved_gen = bus.generation;
        tiku_p4_hosted_stats_t saved_stats = bus.stats;
        memset(&bus, 0, sizeof bus);
        bus.generation = saved_gen;
        bus.stats = saved_stats;
        bus.h2e_buf_size = DEFAULT_BUF_SZ;
        clear_all_queues();
        bus.start = bus_ops->systimer_ticks();
        bus.due = bus.start + 4u;
        bus_ops->peer_enable(0u);
        bus.phase = PHASE_RESET_LOW;
    }
    bus.clients |= client;
    return 0;
}

void tiku_p4_hosted_sdio_release(uint8_t client)
{
    bus.clients &= (uint8_t)~client;
    if (client & TIKU_P4_HOSTED_CLIENT_BLE) {
        clear_hci_queue();
    }
    if (client & TIKU_P4_HOSTED_CLIENT_WIFI) {
        clear_wifi_queues();
    }
    if (bus.clients == 0u && bus.phase != PHASE_DOWN) {
        if (bus_ops && bus_ops->sdmmc_close &&
            bus_ops->sdmmc_close() == TIKU_IPC_OK) {
            bus.phase = PHASE_DOWN;
        }
    }
}

void tiku_p4_hosted_sdio_reset(void)
{
    if (bus.phase != PHASE_DOWN && bus_ops) {
        if (bus_ops->sdmmc_abort) {
            (void)bus_ops->sdmmc_abort();
        }
        if (bus_ops->sdmmc_close) {
            (void)bus_ops->sdmmc_close();
        }
    }
    bus.phase = PHASE_DOWN;
    bus.clients = 0u;
    bus.batch_left = 0u;
    bus.filled = bus.target = bus.cursor = bus.available = 0u;
    bus.consumed = bus.credits_used = 0u;
    bus.sequence = 0u;
    memset(&bus.info, 0, sizeof bus.info);
    bus.generation++;
    bus.stats.resets++;
    clear_all_queues();
}

int tiku_p4_hosted_sdio_prepare(void)
{
    if (!bus_ops || !bus_ops->systimer_ticks) {
        return -1;
    }
    uint32_t now = bus_ops->systimer_ticks();

    if (bus.phase == PHASE_ONLINE) {
        return 1;
    }
    if (bus.phase == PHASE_FAILED || bus.phase == PHASE_DOWN) {
        return -1;
    }
    if ((uint32_t)(now - bus.start) >= 4u * 128u) {
        fault_bus();
        return -1;
    }
    if (bus.phase == PHASE_RESET_LOW || bus.phase == PHASE_BOOT) {
        if ((int32_t)(now - bus.due) < 0) {
            return 0;
        }
        if (bus.phase == PHASE_RESET_LOW) {
            bus_ops->peer_enable(1u);
            bus.due = now + 128u;
            bus.phase = PHASE_BOOT;
            return 0;
        }
        bus.step = 1u;
        bus.phase = PHASE_SELECT;
    }
    if (bus.phase == PHASE_SELECT) {
        uint8_t value;
        tiku_ipc_err_t rc;
        if ((int32_t)(now - bus.due) < 0) {
            return 0;
        }
        bus.due = now + 1u;
        rc = bus_ops->sdmmc_select(&bus.step, &bus.rca);
        if (rc == TIKU_IPC_AGAIN) {
            return 0;
        }
        if (rc != TIKU_IPC_OK) {
            fault_bus();
            return -1;
        }
        value = 3u;
        if (bus_ops->sdmmc_byte(1u, 0u, 4u, &value) != TIKU_IPC_OK) {
            fault_bus();
            return -1;
        }
        value = 1u;
        if (bus_ops->sdmmc_byte(1u, 1u, 0x8cu, &value) != TIKU_IPC_OK) {
            fault_bus();
            return -1;
        }
        bus.phase = PHASE_INIT;
    }
    {
        int rc = receive_frame();
        if (rc == 0) {
            return 0;
        }
        if (rc < 0 || bus.length < HEADER) {
            fault_bus();
            return -1;
        }
        uint8_t wire_if = queues.rx_frame[0] & 0x0fu;
        uint16_t off = get_le16(queues.rx_frame + 4);
        uint16_t plen = get_le16(queues.rx_frame + 2);
        if (off != HEADER || plen > bus.length - off ||
            tiku_p4_hosted_sdio_decode_init(wire_if, queues.rx_frame + off,
                                            plen, &bus.info) != 0) {
            fault_bus();
            return -1;
        }
        bus.h2e_buf_size = DEFAULT_BUF_SZ;
        if (bus.info.present & TIKU_P4_HOSTED_TLV_BUF_CFG) {
            uint32_t sz = (uint32_t)bus.info.buf_cfg.h2e_bufsz_512b * 512u;
            if (sz >= 512u && sz <= TIKU_P4_HOSTED_MAX_FRAME) {
                bus.h2e_buf_size = (uint16_t)sz;
            }
        }
        bus.phase = PHASE_ONLINE;
        return 1;
    }
}

int tiku_p4_hosted_sdio_ready(void)
{
    return bus.phase == PHASE_ONLINE;
}

uint32_t tiku_p4_hosted_sdio_generation(void)
{
    return bus.generation;
}

uint8_t tiku_p4_hosted_sdio_clients(void)
{
    return bus.clients;
}

void tiku_p4_hosted_sdio_info(tiku_p4_hosted_info_t *out)
{
    if (out) {
        *out = bus.info;
    }
}

void tiku_p4_hosted_sdio_stats(tiku_p4_hosted_stats_t *out)
{
    if (out) {
        *out = bus.stats;
    }
}

int tiku_p4_hosted_sdio_send(tiku_p4_hosted_if_t logical_if,
                             uint8_t flags,
                             uint8_t pkt_type,
                             const uint8_t *payload,
                             uint16_t len)
{
    uint16_t body_len;
    uint16_t total;
    uint32_t credits = 0;
    uint32_t avail_credits;
    uint32_t needed;
    uint32_t remaining;
    uint16_t offset;
    const uint8_t *body;

    if (bus.phase != PHASE_ONLINE) {
        return TIKU_P4_HOSTED_ERR_IO;
    }
    if (!payload && len > 0u) {
        return TIKU_P4_HOSTED_ERR_ARG;
    }

    if (logical_if == TIKU_P4_HOSTED_IF_HCI) {
        if (!payload || len < 2u || (uint16_t)(len - 1u) > TIKU_P4_HOSTED_MAX_PAYLOAD) {
            return TIKU_P4_HOSTED_ERR_ARG;
        }
        pkt_type = payload[0];
        body = payload + 1u;
        body_len = (uint16_t)(len - 1u);
    } else {
        if (len > TIKU_P4_HOSTED_MAX_PAYLOAD) {
            return TIKU_P4_HOSTED_ERR_ARG;
        }
        body = payload;
        body_len = len;
    }

    total = (uint16_t)(HEADER + body_len);
    needed = (uint32_t)(total + bus.h2e_buf_size - 1u) / bus.h2e_buf_size;
    if (needed == 0u) {
        needed = 1u;
    }

    if (read_counter(0x44u, 0x0fff0000u, &credits) != 1) {
        bus.stats.tx_credit_waits++;
        return TIKU_P4_HOSTED_ERR_BUSY;
    }
    avail_credits = ((credits >> 16) - bus.credits_used) & CREDIT_MASK;
    if (avail_credits < needed) {
        bus.stats.tx_credit_waits++;
        return TIKU_P4_HOSTED_ERR_BUSY;
    }

    memset(queues.tx_frame, 0, HEADER);
    queues.tx_frame[0] = logical_to_wire(logical_if, bus.info.legacy_wire);
    queues.tx_frame[1] = flags;
    queues.tx_frame[2] = (uint8_t)(body_len & 0xffu);
    queues.tx_frame[3] = (uint8_t)(body_len >> 8);
    queues.tx_frame[4] = HEADER;
    queues.tx_frame[5] = 0u;
    queues.tx_frame[8] = (uint8_t)(bus.sequence & 0xffu);
    queues.tx_frame[9] = (uint8_t)(bus.sequence >> 8);
    queues.tx_frame[11] = pkt_type;
    if (body_len > 0u) {
        memcpy(queues.tx_frame + HEADER, body, body_len);
    }
    if (bus.info.checksum_enabled) {
        uint16_t csum = frame_checksum(queues.tx_frame, total);
        queues.tx_frame[6] = (uint8_t)(csum & 0xffu);
        queues.tx_frame[7] = (uint8_t)(csum >> 8);
    }

    remaining = total;
    offset = 0u;
    while (remaining > 0u) {
        uint16_t chunk = (remaining > STAGE) ? (uint16_t)STAGE : (uint16_t)remaining;
        memcpy(dma_tx, queues.tx_frame + offset, chunk);
        if (transfer_chunk(1u, dma_tx, chunk, remaining) != 0) {
            fault_bus();
            return TIKU_P4_HOSTED_ERR_IO;
        }
        offset = (uint16_t)(offset + chunk);
        remaining -= chunk;
    }

    bus.sequence++;
    bus.credits_used = (bus.credits_used + needed) & CREDIT_MASK;
    bus.stats.tx_frames++;
    return TIKU_P4_HOSTED_OK;
}

/** @brief Read up to POLL_FRAME_CAP frames into the queues.
 *  @param for_hci  1 to stop once an HCI packet waits, and to read past a
 *                  full station queue that no one has read since the last
 *                  such poll; 0 to stop at a full one
 *  @return the frames read, or -1 after a fault */
static int poll_frames(uint8_t for_hci)
{
    int received = 0;

    if (bus.phase != PHASE_ONLINE) {
        return -1;
    }
    for (unsigned i = 0; i < POLL_FRAME_CAP; i++) {
        if (for_hci && queues.hci_count > 0u) {
            break;
        }
        if (queues.sta_count >= STA_Q_DEPTH && !(for_hci && queues.sta_held)) {
            queues.sta_held |= for_hci;
            break;
        }
        int rc = receive_frame();
        if (rc < 0) {
            fault_bus();
            return -1;
        }
        if (rc == 0) {
            break;
        }
        demux_current_frame();
        if (bus.phase != PHASE_ONLINE) {
            return -1;
        }
        received++;
    }
    return received;
}

int tiku_p4_hosted_sdio_poll(void)
{
    return poll_frames(0u);
}

int tiku_p4_hosted_sdio_poll_hci(void)
{
    return poll_frames(1u);
}

int tiku_p4_hosted_sdio_recv_hci(uint8_t *out, uint16_t capacity)
{
    if (bus.phase != PHASE_ONLINE || !out) {
        return -1;
    }
    if (queues.hci_count == 0u) {
        return 0;
    }
    hci_slot_t *s = &queues.hci_slots[queues.hci_tail];
    if (s->len > capacity) {
        return -1;
    }
    uint16_t n = s->len;
    memcpy(out, s->data, n);
    queues.hci_tail = (uint8_t)((queues.hci_tail + 1u) % HCI_Q_DEPTH);
    queues.hci_count--;
    return (int)n;
}

int tiku_p4_hosted_sdio_recv_rpc(uint8_t *out, uint16_t capacity)
{
    if (bus.phase != PHASE_ONLINE || !out) {
        return -1;
    }
    if (queues.rpc_count == 0u) {
        return 0;
    }
    rpc_slot_t *s = &queues.rpc_slots[queues.rpc_tail];
    if (s->len > capacity) {
        return -1;
    }
    uint16_t n = s->len;
    memcpy(out, s->data, n);
    queues.rpc_tail = (uint8_t)((queues.rpc_tail + 1u) % RPC_Q_DEPTH);
    queues.rpc_count--;
    return (int)n;
}

int tiku_p4_hosted_sdio_recv_sta(uint8_t *out, uint16_t capacity)
{
    if (bus.phase != PHASE_ONLINE || !out) {
        return -1;
    }
    if (queues.sta_count == 0u) {
        return 0;
    }
    sta_slot_t *s = &queues.sta_slots[queues.sta_tail];
    if (s->len > capacity) {
        return -1;
    }
    uint16_t n = s->len;
    memcpy(out, s->data, n);
    queues.sta_tail = (uint8_t)((queues.sta_tail + 1u) % STA_Q_DEPTH);
    queues.sta_count--;
    queues.sta_held = 0u;
    return (int)n;
}

void tiku_p4_hosted_sdio_set_bus_ops(const tiku_p4_hosted_bus_ops_t *ops)
{
#ifndef TIKU_P4_HOSTED_SDIO_HOST_TEST
    bus_ops = ops ? ops : &hw_ops;
#else
    bus_ops = ops;
#endif
    memset(&bus, 0, sizeof bus);
    bus.h2e_buf_size = DEFAULT_BUF_SZ;
    clear_all_queues();
}
