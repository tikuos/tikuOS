/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_wifi_arch.c - P4X Wi-Fi station driver over ESP-Hosted SDIO.
 *
 * Speaks ESP-Hosted Serial RPC (protocomm-pserial TLV + Protobuf3) and
 * station Ethernet II frames over tiku_hosted_sdio_arch.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hosted_wifi_arch.h"
#include "tiku_hosted_sdio_arch.h"
#include <interfaces/wireless/tiku_wireless.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/timers/tiku_timer.h>
#include <kernel/process/tiku_process.h>
#include <string.h>

/* ESP-Hosted RpcType values (esp_hosted_rpc.proto). */
enum {
    RPC_TYPE_REQ   = 1,
    RPC_TYPE_RESP  = 2,
    RPC_TYPE_EVENT = 3
};

/* ESP-Hosted RpcId values (esp_hosted_rpc.proto). */
enum {
    RPC_REQ_GET_MAC            = 257,
    RPC_REQ_SET_MODE           = 260,
    RPC_REQ_WIFI_INIT          = 278,
    RPC_REQ_WIFI_DEINIT        = 279,
    RPC_REQ_WIFI_START         = 280,
    RPC_REQ_WIFI_STOP          = 281,
    RPC_REQ_WIFI_CONNECT       = 282,
    RPC_REQ_WIFI_DISCONNECT    = 283,
    RPC_REQ_WIFI_SET_CONFIG    = 284,
    RPC_REQ_WIFI_SCAN_START    = 286,
    RPC_REQ_WIFI_SCAN_AP_NUM   = 288,
    RPC_REQ_WIFI_SCAN_AP_RECS  = 289,
    RPC_REQ_WIFI_SET_STORAGE   = 313,
    RPC_REQ_WIFI_STA_GET_RSSI  = 341,

    RPC_RESP_GET_MAC           = 513,
    RPC_RESP_SET_MODE          = 516,
    RPC_RESP_WIFI_INIT         = 534,
    RPC_RESP_WIFI_DEINIT       = 535,
    RPC_RESP_WIFI_START        = 536,
    RPC_RESP_WIFI_STOP         = 537,
    RPC_RESP_WIFI_CONNECT      = 538,
    RPC_RESP_WIFI_DISCONNECT   = 539,
    RPC_RESP_WIFI_SET_CONFIG   = 540,
    RPC_RESP_WIFI_SCAN_START   = 542,
    RPC_RESP_WIFI_SCAN_AP_NUM  = 544,
    RPC_RESP_WIFI_SCAN_AP_RECS = 545,
    RPC_RESP_WIFI_SET_STORAGE  = 569,
    RPC_RESP_WIFI_STA_GET_RSSI = 597,

    RPC_EVT_ESP_INIT           = 769,
    RPC_EVT_HEARTBEAT          = 770,
    RPC_EVT_NO_ARGS            = 773,
    RPC_EVT_STA_SCAN_DONE      = 774,
    RPC_EVT_STA_CONNECTED      = 775,
    RPC_EVT_STA_DISCONNECTED   = 776
};

/* Protocomm-pserial TLV tags (eh_host_mcu_vserial.c). */
enum {
    TLV_T_EPNAME = 0x01,
    TLV_T_DATA   = 0x02
};

/* ESP-IDF wifi_auth_mode_t values carried on wire. */
enum {
    ESP_AUTH_OPEN          = 0,
    ESP_AUTH_WEP           = 1,
    ESP_AUTH_WPA_PSK       = 2,
    ESP_AUTH_WPA2_PSK      = 3,
    ESP_AUTH_WPA_WPA2_PSK  = 4,
    ESP_AUTH_WPA2_ENT      = 5,
    ESP_AUTH_WPA3_PSK      = 6,
    ESP_AUTH_WPA2_WPA3_PSK = 7
};

enum {
    WIFI_PHASE_OFF = 0,
    WIFI_PHASE_SDIO_WAIT,
    WIFI_PHASE_INIT,
    WIFI_PHASE_SET_STORAGE,
    WIFI_PHASE_SET_MODE,
    WIFI_PHASE_GET_MAC,
    WIFI_PHASE_START,
    WIFI_PHASE_READY
};

enum {
    RPC_STEP_NONE = 0,
    RPC_STEP_BOOT_INIT,
    RPC_STEP_BOOT_STORAGE,
    RPC_STEP_BOOT_MODE,
    RPC_STEP_BOOT_MAC,
    RPC_STEP_BOOT_START,
    RPC_STEP_SCAN_START,
    RPC_STEP_SCAN_NUM,
    RPC_STEP_SCAN_RECS,
    RPC_STEP_JOIN_CONFIG,
    RPC_STEP_JOIN_CONNECT,
    RPC_STEP_DISCONNECT
};

#ifndef TIKU_P4_HOSTED_RPC_TIMEOUT_TICKS
#define TIKU_P4_HOSTED_RPC_TIMEOUT_TICKS ((tiku_clock_time_t)(2u * TIKU_CLOCK_SECOND))
#endif
#define TIKU_P4_HOSTED_RPC_RETRIES 2u
#define WIFI_INIT_MAGIC 0x1F2F3F4Fu

typedef struct {
    uint8_t  phase;
    uint8_t  up;
    uint8_t  scan_in_progress;
    uint8_t  disconnect_pending;
    uint8_t  link_state;
    uint8_t  mac[6];
    uint8_t  joined_ssid_len;
    uint8_t  joined_ssid[TIKU_WIRELESS_SSID_MAX];
    uint8_t  joined_bssid[6];
    uint32_t link_status_raw;
    int16_t  rssi_dbm;
    tiku_clock_time_t scan_start_ticks;
    uint32_t last_scan_ticks;
    tiku_clock_time_t join_start_ticks;
    uint32_t last_join_ticks;
    uint32_t bus_gen;

    /* Pending user requests. */
    uint8_t  req_scan;
    uint8_t  req_join;
    uint8_t  req_disconnect;
    uint8_t  scan_fetch_step;
    uint16_t scan_fetch_count;
    char     join_ssid[TIKU_WIRELESS_SSID_MAX + 1u];
    char     join_psk[TIKU_WIRELESS_PSK_MAX + 1u];
    uint8_t  join_auth;

    /* Single correlated in-flight RPC transaction. */
    uint8_t  rpc_step;
    uint8_t  rpc_retries;
    uint32_t rpc_uid;
    uint16_t rpc_req_id;
    uint16_t rpc_expect_resp;
    tiku_clock_time_t rpc_deadline;
    uint8_t  rpc_body[256];
    uint16_t rpc_body_len;

    /* Deduplicated scan cache. */
    tiku_wireless_ap_t scan_aps[TIKU_WIRELESS_MAX_SCAN_RESULTS];
    uint16_t scan_aps_found;

    /* Ethernet II RX callback. */
    tiku_wireless_rx_t rx_cb;
    void    *rx_ctx;

    /* Scratch buffers (placed in PSRAM .surface_zero on P4X). */
    uint8_t  rpc_rx_buf[TIKU_P4_HOSTED_RPC_MAX];
    uint8_t  rpc_tx_buf[384];
    uint8_t  eth_rx_buf[1524];

    tiku_p4_hosted_wifi_stats_t stats;
} hosted_wifi_t;

static hosted_wifi_t wifi;

/** @brief Zero @p len bytes through a volatile pointer, so the compiler keeps
 *         the writes. */
static void wipe_bytes(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0u;
    }
}

/** @brief The TIKU_WIRELESS_SCAN_AUTH_* class of an ESP-IDF wifi_auth_mode_t:
 *         WPA counts as WPA2, WPA2/WPA3 as WPA3, WEP and enterprise as
 *         unknown. */
static uint8_t map_esp_auth_to_scan(int32_t esp_auth)
{
    switch (esp_auth) {
    case ESP_AUTH_OPEN:
        return TIKU_WIRELESS_SCAN_AUTH_OPEN;
    case ESP_AUTH_WPA_PSK:
    case ESP_AUTH_WPA2_PSK:
    case ESP_AUTH_WPA_WPA2_PSK:
        return TIKU_WIRELESS_SCAN_AUTH_WPA2;
    case ESP_AUTH_WPA3_PSK:
    case ESP_AUTH_WPA2_WPA3_PSK:
        return TIKU_WIRELESS_SCAN_AUTH_WPA3;
    default:
        return TIKU_WIRELESS_SCAN_AUTH_UNKNOWN;
    }
}

/*---------------------------------------------------------------------------*/
/* MINIMAL ZERO-HEAP PROTOBUF3 CODEC                                         */
/*---------------------------------------------------------------------------*/

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    int      err;
} pb_enc_t;

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
} pb_dec_t;

/** @brief Append @p v as a protobuf varint; sets e->err when the buffer is
 *         full. */
static void pb_put_varint(pb_enc_t *e, uint64_t v)
{
    do {
        if (e->len >= e->cap) {
            e->err = 1;
            return;
        }
        uint8_t b = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v) {
            b |= 0x80u;
        }
        e->buf[e->len++] = b;
    } while (v);
}

/** @brief Append the tag of @p field with a wire type: 0 varint, 2
 *         length-delimited. */
static void pb_put_tag(pb_enc_t *e, uint32_t field, uint8_t wire_type)
{
    pb_put_varint(e, ((uint64_t)field << 3) | (wire_type & 7u));
}

/** @brief Append a varint field, left out when @p v is 0, the proto3 default. */
static void pb_put_u32(pb_enc_t *e, uint32_t field, uint32_t v)
{
    if (v == 0u) {
        return;
    }
    pb_put_tag(e, field, 0u);
    pb_put_varint(e, v);
}

/** @brief Append a varint field, a zero @p v included. */
static void pb_put_u32_force(pb_enc_t *e, uint32_t field, uint32_t v)
{
    pb_put_tag(e, field, 0u);
    pb_put_varint(e, v);
}

/** @brief Append a length-delimited field: a string, bytes or an encoded
 *         message. */
static void pb_put_bytes(pb_enc_t *e, uint32_t field,
                         const uint8_t *data, size_t len)
{
    pb_put_tag(e, field, 2u);
    pb_put_varint(e, len);
    if (len > e->cap - e->len) {
        e->err = 1;
        return;
    }
    if (len > 0u) {
        memcpy(e->buf + e->len, data, len);
        e->len += len;
    }
}

/** @brief Read a varint at the cursor.
 *  @return 0, or -1 when it is cut short or longer than ten bytes */
static int pb_get_varint(pb_dec_t *d, uint64_t *out)
{
    uint64_t val = 0;
    unsigned shift = 0;

    while (d->pos < d->len && shift < 64u) {
        uint8_t b = d->buf[d->pos++];
        val |= (uint64_t)(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0u) {
            *out = val;
            return 0;
        }
        shift += 7u;
    }
    return -1;
}

/** @brief Point @p out at a length-delimited field's bytes inside the message
 *         and move past them.
 *  @return 0, or -1 when they run past the end */
static int pb_get_bytes(pb_dec_t *d, const uint8_t **out, size_t *out_len)
{
    uint64_t n = 0;

    if (pb_get_varint(d, &n) != 0 || n > d->len - d->pos) {
        return -1;
    }
    *out = d->buf + d->pos;
    *out_len = (size_t)n;
    d->pos += (size_t)n;
    return 0;
}

/** @brief Move past the value of a field of @p wire_type.
 *  @return 0, or -1 at a short message or another wire type than 0, 1, 2 and
 *          5 */
static int pb_skip_field(pb_dec_t *d, uint8_t wire_type)
{
    uint64_t tmp = 0;
    const uint8_t *p = NULL;
    size_t n = 0;

    switch (wire_type) {
    case 0u:
        return pb_get_varint(d, &tmp);
    case 1u:
        if (d->len - d->pos < 8u) return -1;
        d->pos += 8u;
        return 0;
    case 2u:
        return pb_get_bytes(d, &p, &n);
    case 5u:
        if (d->len - d->pos < 4u) return -1;
        d->pos += 4u;
        return 0;
    default:
        return -1;
    }
}

/*---------------------------------------------------------------------------*/
/* SERIAL RPC FRAMING & CORRELATION                                          */
/*---------------------------------------------------------------------------*/

/** @brief Frame an RPC request (type, id, uid, body) for the C6's request
 *         endpoint and send it on the serial interface.
 *  @return TIKU_P4_HOSTED_OK, -1 when it does not fit, or the link's error */
static int send_rpc_envelope(uint16_t req_id, uint32_t uid,
                             const uint8_t *body, uint16_t body_len)
{
    uint8_t pb_buf[320];
    pb_enc_t e = { .buf = pb_buf, .cap = sizeof pb_buf, .len = 0, .err = 0 };
    tiku_p4_hosted_info_t info;
    const char *ep = "RPCRsp";
    uint16_t ep_len;
    size_t pos = 0;

    pb_put_u32_force(&e, 1u, RPC_TYPE_REQ);
    pb_put_u32_force(&e, 2u, req_id);
    pb_put_u32_force(&e, 3u, uid);
    pb_put_bytes(&e, req_id, body, body_len);
    if (e.err) {
        return -1;
    }

    tiku_p4_hosted_sdio_info(&info);
    if (info.valid && info.ep_req[0] != '\0') {
        ep = info.ep_req;
    }
    ep_len = (uint16_t)strlen(ep);

    if (1u + 2u + ep_len + 1u + 2u + e.len > sizeof wifi.rpc_tx_buf) {
        return -1;
    }
    wifi.rpc_tx_buf[pos++] = TLV_T_EPNAME;
    wifi.rpc_tx_buf[pos++] = (uint8_t)(ep_len & 0xffu);
    wifi.rpc_tx_buf[pos++] = (uint8_t)(ep_len >> 8);
    memcpy(wifi.rpc_tx_buf + pos, ep, ep_len);
    pos += ep_len;

    wifi.rpc_tx_buf[pos++] = TLV_T_DATA;
    wifi.rpc_tx_buf[pos++] = (uint8_t)(e.len & 0xffu);
    wifi.rpc_tx_buf[pos++] = (uint8_t)(e.len >> 8);
    memcpy(wifi.rpc_tx_buf + pos, pb_buf, e.len);
    pos += e.len;

    int rc = tiku_p4_hosted_sdio_send(TIKU_P4_HOSTED_IF_SERIAL, 0u, 0u,
                                      wifi.rpc_tx_buf, (uint16_t)pos);
    if (rc == TIKU_P4_HOSTED_OK) {
        wifi.stats.rpc_tx++;
    }
    return rc;
}

/** @brief Send a request and wait for @p expect_resp in state @p step. The
 *         body is kept for the retries that handle_rpc_timeout() sends.
 *  @return 0 when it was sent, else nonzero; the timeout still retries it,
 *          unless the body was too long */
static int start_rpc(uint8_t step, uint16_t req_id, uint16_t expect_resp,
                     const uint8_t *body, uint16_t body_len)
{
    if (body_len > sizeof wifi.rpc_body) {
        return -1;
    }
    wifi.rpc_uid++;
    if (wifi.rpc_uid == 0u) {
        wifi.rpc_uid = 1u;
    }
    wifi.rpc_step = step;
    wifi.rpc_req_id = req_id;
    wifi.rpc_expect_resp = expect_resp;
    wifi.rpc_retries = TIKU_P4_HOSTED_RPC_RETRIES;
    wifi.rpc_body_len = body_len;
    if (body_len > 0u) {
        memcpy(wifi.rpc_body, body, body_len);
    }
    wifi.rpc_deadline = tiku_clock_time() + TIKU_P4_HOSTED_RPC_TIMEOUT_TICKS;
    return send_rpc_envelope(req_id, wifi.rpc_uid, wifi.rpc_body, wifi.rpc_body_len);
}

/** @brief Point @p out at the protobuf message inside the endpoint and data
 *         TLVs, or at the whole input when it does not have that shape.
 *  @return 0 */
static int strip_serial_tlv(const uint8_t *in, uint16_t in_len,
                            const uint8_t **out, uint16_t *out_len)
{
    size_t p = 0;

    if (in_len >= 6u && in[0] == TLV_T_EPNAME) {
        uint16_t ep_len = (uint16_t)(in[1] | ((uint16_t)in[2] << 8));
        p = 3u + ep_len;
        if (p + 3u <= in_len && in[p] == TLV_T_DATA) {
            uint16_t data_len = (uint16_t)(in[p + 1u] | ((uint16_t)in[p + 2u] << 8));
            p += 3u;
            if (p + data_len <= in_len) {
                *out = in + p;
                *out_len = data_len;
                return 0;
            }
        }
    }
    *out = in;
    *out_len = in_len;
    return 0;
}

/*---------------------------------------------------------------------------*/
/* REQUEST BUILDERS                                                          */
/*---------------------------------------------------------------------------*/

/** @brief Send WifiInit with the driver configuration below; the fields left
 *         out are 0.
 *  @return as start_rpc() */
static int send_wifi_init_req(void)
{
    uint8_t cfg_buf[128], req_buf[144];
    pb_enc_t cfg = { .buf = cfg_buf, .cap = sizeof cfg_buf };
    pb_enc_t req = { .buf = req_buf, .cap = sizeof req_buf };

    pb_put_u32(&cfg, 1u, 10u);  /* static_rx_buf_num */
    pb_put_u32(&cfg, 2u, 32u);  /* dynamic_rx_buf_num */
    pb_put_u32(&cfg, 3u, 1u);   /* tx_buf_type = dynamic */
    pb_put_u32(&cfg, 5u, 32u);  /* dynamic_tx_buf_num */
    pb_put_u32(&cfg, 8u, 1u);   /* ampdu_rx_enable */
    pb_put_u32(&cfg, 9u, 1u);   /* ampdu_tx_enable */
    pb_put_u32(&cfg, 13u, 6u);  /* rx_ba_win */
    pb_put_u32(&cfg, 15u, 752u);/* beacon_max_len */
    pb_put_u32(&cfg, 16u, 32u); /* mgmt_sbuf_num */
    pb_put_u32(&cfg, 20u, WIFI_INIT_MAGIC);
    pb_put_bytes(&req, 1u, cfg.buf, cfg.len);
    if (cfg.err || req.err) {
        return -1;
    }
    return start_rpc(RPC_STEP_BOOT_INIT, RPC_REQ_WIFI_INIT, RPC_RESP_WIFI_INIT,
                     req.buf, (uint16_t)req.len);
}

/** @brief Start an RPC whose body is one varint field.
 *  @return as start_rpc() */
static int send_single_u32_req(uint8_t step, uint16_t req_id,
                               uint16_t resp_id, uint32_t field, uint32_t val)
{
    uint8_t buf[16];
    pb_enc_t e = { .buf = buf, .cap = sizeof buf };
    pb_put_u32_force(&e, field, val);
    if (e.err) {
        return -1;
    }
    return start_rpc(step, req_id, resp_id, e.buf, (uint16_t)e.len);
}

/** @brief Start an RPC without a body.
 *  @return as start_rpc() */
static int send_empty_req(uint8_t step, uint16_t req_id, uint16_t resp_id)
{
    return start_rpc(step, req_id, resp_id, NULL, 0u);
}

/** @brief Send the network to join as the station configuration, with the
 *         lowest security to accept and protected management frames.
 *  @return as start_rpc() */
static int send_sta_config_req(void)
{
    uint8_t thr_buf[16], pmf_buf[16], sta_buf[160], cfg_buf[180], req_buf[200];
    pb_enc_t thr = { .buf = thr_buf, .cap = sizeof thr_buf };
    pb_enc_t pmf = { .buf = pmf_buf, .cap = sizeof pmf_buf };
    pb_enc_t sta = { .buf = sta_buf, .cap = sizeof sta_buf };
    pb_enc_t cfg = { .buf = cfg_buf, .cap = sizeof cfg_buf };
    pb_enc_t req = { .buf = req_buf, .cap = sizeof req_buf };
    uint32_t esp_auth = ESP_AUTH_WPA2_PSK;

    if (wifi.join_auth == TIKU_WIRELESS_AUTH_OPEN) {
        esp_auth = ESP_AUTH_OPEN;
    } else if (wifi.join_auth == TIKU_WIRELESS_AUTH_WPA3_SAE) {
        esp_auth = ESP_AUTH_WPA3_PSK;
    }

    pb_put_bytes(&sta, 1u, (const uint8_t *)wifi.join_ssid, strlen(wifi.join_ssid));
    if (wifi.join_psk[0] != '\0') {
        pb_put_bytes(&sta, 2u, (const uint8_t *)wifi.join_psk, strlen(wifi.join_psk));
    }
    pb_put_u32_force(&thr, 2u, esp_auth);
    pb_put_bytes(&sta, 9u, thr.buf, thr.len);
    pb_put_u32_force(&pmf, 1u, 1u);
    if (wifi.join_auth == TIKU_WIRELESS_AUTH_WPA3_SAE) {
        pb_put_u32_force(&pmf, 2u, 1u);
        pb_put_u32_force(&sta, 12u, 2u); /* WPA3_SAE_PWE_BOTH */
    }
    pb_put_bytes(&sta, 10u, pmf.buf, pmf.len);

    pb_put_bytes(&cfg, 2u, sta.buf, sta.len); /* wifi_config.sta = 2 */
    pb_put_u32_force(&req, 1u, 0u);           /* WIFI_IF_STA = 0 */
    pb_put_bytes(&req, 2u, cfg.buf, cfg.len);
    if (thr.err || pmf.err || sta.err || cfg.err || req.err) {
        return -1;
    }
    return start_rpc(RPC_STEP_JOIN_CONFIG, RPC_REQ_WIFI_SET_CONFIG,
                     RPC_RESP_WIFI_SET_CONFIG, req.buf, (uint16_t)req.len);
}

/*---------------------------------------------------------------------------*/
/* RESPONSE & EVENT DECODERS                                                 */
/*---------------------------------------------------------------------------*/

/** @brief The result code in @p field of a response, an esp_err_t.
 *  @return the code, 0 when the field is absent, or -1 for a malformed
 *          message */
static int decode_resp_code(const uint8_t *buf, size_t len, uint32_t field)
{
    pb_dec_t d = { .buf = buf, .len = len, .pos = 0 };
    int32_t resp = 0;

    while (d.pos < d.len) {
        uint64_t tag = 0, val = 0;
        if (pb_get_varint(&d, &tag) != 0) {
            return -1;
        }
        uint32_t f = (uint32_t)(tag >> 3);
        uint8_t wt = (uint8_t)(tag & 7u);
        if (f == field && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return -1;
            resp = (int32_t)val;
        } else if (pb_skip_field(&d, wt) != 0) {
            return -1;
        }
    }
    return resp;
}

/** @brief Add one access point to the scan results and announce it, or keep
 *         the stronger of two records with the same BSSID; a malformed or
 *         surplus one is dropped. */
static void decode_ap_record(const uint8_t *buf, size_t len)
{
    pb_dec_t d = { .buf = buf, .len = len, .pos = 0 };
    tiku_wireless_ap_t ap;
    memset(&ap, 0, sizeof ap);
    ap.auth = TIKU_WIRELESS_SCAN_AUTH_OPEN;

    while (d.pos < d.len) {
        uint64_t tag = 0, val = 0;
        const uint8_t *bytes = NULL;
        size_t blen = 0;

        if (pb_get_varint(&d, &tag) != 0) {
            return;
        }
        uint32_t f = (uint32_t)(tag >> 3);
        uint8_t wt = (uint8_t)(tag & 7u);
        if (f == 1u && wt == 2u) {
            if (pb_get_bytes(&d, &bytes, &blen) != 0) return;
            if (blen >= 6u) memcpy(ap.bssid, bytes, 6u);
        } else if (f == 2u && wt == 2u) {
            if (pb_get_bytes(&d, &bytes, &blen) != 0) return;
            size_t slen = 0;
            while (slen < blen && slen < sizeof ap.ssid && bytes[slen] != 0u) {
                slen++;
            }
            ap.ssid_len = (uint8_t)slen;
            if (slen > 0u) memcpy(ap.ssid, bytes, slen);
        } else if (f == 3u && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return;
            ap.channel = (uint8_t)val;
        } else if (f == 5u && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return;
            ap.rssi = (int16_t)(int32_t)val;
        } else if (f == 6u && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return;
            ap.auth = map_esp_auth_to_scan((int32_t)val);
        } else if (pb_skip_field(&d, wt) != 0) {
            return;
        }
    }

    for (uint16_t i = 0; i < wifi.scan_aps_found; i++) {
        if (memcmp(wifi.scan_aps[i].bssid, ap.bssid, 6u) == 0) {
            if (ap.rssi > wifi.scan_aps[i].rssi) {
                wifi.scan_aps[i] = ap;
            }
            return;
        }
    }
    if (wifi.scan_aps_found < TIKU_WIRELESS_MAX_SCAN_RESULTS) {
        tiku_wireless_ap_t *slot = &wifi.scan_aps[wifi.scan_aps_found++];
        *slot = ap;
        (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                TIKU_WIRELESS_EVT_AP_FOUND, slot);
    }
}

/** @brief Act on the response of the RPC in progress: advance the bring-up,
 *         the scan or the join. A failed bring-up step, SetStorage apart,
 *         turns the radio off. */
static void handle_rpc_response(uint16_t resp_id, const uint8_t *payload, size_t plen)
{
    uint8_t step = wifi.rpc_step;
    wifi.rpc_step = RPC_STEP_NONE;

    if (step == RPC_STEP_BOOT_INIT && resp_id == RPC_RESP_WIFI_INIT) {
        if (decode_resp_code(payload, plen, 1u) == 0) {
            wifi.phase = WIFI_PHASE_SET_STORAGE;
        } else {
            wifi.phase = WIFI_PHASE_OFF;
            wifi.up = 0u;
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
        }
        return;
    }
    if (step == RPC_STEP_BOOT_STORAGE && resp_id == RPC_RESP_WIFI_SET_STORAGE) {
        /* Some C6 images may return unsupported for SetStorage; continue. */
        wifi.phase = WIFI_PHASE_SET_MODE;
        return;
    }
    if (step == RPC_STEP_BOOT_MODE && resp_id == RPC_RESP_SET_MODE) {
        if (decode_resp_code(payload, plen, 1u) == 0) {
            wifi.phase = WIFI_PHASE_GET_MAC;
        } else {
            wifi.phase = WIFI_PHASE_OFF;
            wifi.up = 0u;
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
        }
        return;
    }
    if (step == RPC_STEP_BOOT_MAC && resp_id == RPC_RESP_GET_MAC) {
        pb_dec_t d = { .buf = payload, .len = plen, .pos = 0 };
        int32_t resp = 0;
        while (d.pos < d.len) {
            uint64_t tag = 0, val = 0;
            const uint8_t *bytes = NULL;
            size_t blen = 0;
            if (pb_get_varint(&d, &tag) != 0) { resp = -1; break; }
            uint32_t f = (uint32_t)(tag >> 3);
            uint8_t wt = (uint8_t)(tag & 7u);
            if (f == 1u && wt == 2u) {
                if (pb_get_bytes(&d, &bytes, &blen) != 0) { resp = -1; break; }
                if (blen >= 6u) {
                    memcpy(wifi.mac, bytes, 6u);
                }
            } else if (f == 2u && wt == 0u) {
                if (pb_get_varint(&d, &val) != 0) { resp = -1; break; }
                resp = (int32_t)val;
            } else if (pb_skip_field(&d, wt) != 0) {
                resp = -1;
                break;
            }
        }
        if (resp == 0) {
            wifi.phase = WIFI_PHASE_START;
        } else {
            wifi.phase = WIFI_PHASE_OFF;
            wifi.up = 0u;
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
        }
        return;
    }
    if (step == RPC_STEP_BOOT_START && resp_id == RPC_RESP_WIFI_START) {
        if (decode_resp_code(payload, plen, 1u) == 0) {
            wifi.phase = WIFI_PHASE_READY;
            wifi.up = 1u;
        } else {
            wifi.phase = WIFI_PHASE_OFF;
            wifi.up = 0u;
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
        }
        return;
    }
    if (step == RPC_STEP_SCAN_START && resp_id == RPC_RESP_WIFI_SCAN_START) {
        if (decode_resp_code(payload, plen, 1u) != 0) {
            wifi.scan_in_progress = 0u;
            (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                    TIKU_WIRELESS_EVT_SCAN_COMPLETE,
                                    (tiku_event_data_t)(uintptr_t)0u);
        }
        return;
    }
    if (step == RPC_STEP_SCAN_NUM && resp_id == RPC_RESP_WIFI_SCAN_AP_NUM) {
        pb_dec_t d = { .buf = payload, .len = plen, .pos = 0 };
        int32_t resp = 0, num = 0;
        while (d.pos < d.len) {
            uint64_t tag = 0, val = 0;
            if (pb_get_varint(&d, &tag) != 0) { resp = -1; break; }
            uint32_t f = (uint32_t)(tag >> 3);
            uint8_t wt = (uint8_t)(tag & 7u);
            if (f == 1u && wt == 0u) {
                if (pb_get_varint(&d, &val) != 0) { resp = -1; break; }
                resp = (int32_t)val;
            } else if (f == 2u && wt == 0u) {
                if (pb_get_varint(&d, &val) != 0) { resp = -1; break; }
                num = (int32_t)val;
            } else if (pb_skip_field(&d, wt) != 0) {
                resp = -1;
                break;
            }
        }
        if (resp == 0 && num > 0) {
            if (num > (int32_t)TIKU_WIRELESS_MAX_SCAN_RESULTS) {
                num = (int32_t)TIKU_WIRELESS_MAX_SCAN_RESULTS;
            }
            wifi.scan_fetch_count = (uint16_t)num;
            wifi.scan_fetch_step = 2u;
        } else {
            wifi.scan_in_progress = 0u;
            wifi.last_scan_ticks = (uint32_t)(tiku_clock_time() - wifi.scan_start_ticks);
            (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                    TIKU_WIRELESS_EVT_SCAN_COMPLETE,
                                    (tiku_event_data_t)(uintptr_t)wifi.scan_aps_found);
        }
        return;
    }
    if (step == RPC_STEP_SCAN_RECS && resp_id == RPC_RESP_WIFI_SCAN_AP_RECS) {
        pb_dec_t d = { .buf = payload, .len = plen, .pos = 0 };
        wifi.scan_aps_found = 0u;
        while (d.pos < d.len) {
            uint64_t tag = 0;
            const uint8_t *bytes = NULL;
            size_t blen = 0;
            if (pb_get_varint(&d, &tag) != 0) break;
            uint32_t f = (uint32_t)(tag >> 3);
            uint8_t wt = (uint8_t)(tag & 7u);
            if (f == 3u && wt == 2u) {
                if (pb_get_bytes(&d, &bytes, &blen) == 0) {
                    decode_ap_record(bytes, blen);
                }
            } else if (pb_skip_field(&d, wt) != 0) {
                break;
            }
        }
        wifi.scan_in_progress = 0u;
        wifi.last_scan_ticks = (uint32_t)(tiku_clock_time() - wifi.scan_start_ticks);
        (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                TIKU_WIRELESS_EVT_SCAN_COMPLETE,
                                (tiku_event_data_t)(uintptr_t)wifi.scan_aps_found);
        return;
    }
    if (step == RPC_STEP_JOIN_CONFIG && resp_id == RPC_RESP_WIFI_SET_CONFIG) {
        if (decode_resp_code(payload, plen, 1u) == 0) {
            (void)send_empty_req(RPC_STEP_JOIN_CONNECT, RPC_REQ_WIFI_CONNECT,
                                 RPC_RESP_WIFI_CONNECT);
        } else {
            wifi.link_state = TIKU_WIRELESS_LINK_FAILED;
            wifi.last_join_ticks = (uint32_t)(tiku_clock_time() - wifi.join_start_ticks);
            (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                    TIKU_WIRELESS_EVT_LINK_DOWN,
                                    (tiku_event_data_t)(uintptr_t)1u);
        }
        return;
    }
    if (step == RPC_STEP_JOIN_CONNECT && resp_id == RPC_RESP_WIFI_CONNECT) {
        if (decode_resp_code(payload, plen, 1u) != 0) {
            wifi.link_state = TIKU_WIRELESS_LINK_FAILED;
            wifi.last_join_ticks = (uint32_t)(tiku_clock_time() - wifi.join_start_ticks);
            (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                    TIKU_WIRELESS_EVT_LINK_DOWN,
                                    (tiku_event_data_t)(uintptr_t)1u);
        }
        return;
    }
    if (step == RPC_STEP_DISCONNECT && resp_id == RPC_RESP_WIFI_DISCONNECT) {
        wifi.disconnect_pending = 0u;
        if (wifi.link_state != TIKU_WIRELESS_LINK_IDLE) {
            wifi.link_state = TIKU_WIRELESS_LINK_IDLE;
            wifi.joined_ssid_len = 0u;
            memset(wifi.joined_bssid, 0, sizeof wifi.joined_bssid);
            wifi.rssi_dbm = 0;
            (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                    TIKU_WIRELESS_EVT_LINK_DOWN,
                                    (tiku_event_data_t)(uintptr_t)0u);
        }
    }
}

/** @brief The station joined: record the SSID and BSSID from the event, give
 *         the vault the credentials and announce the link. */
static void handle_sta_connected_event(const uint8_t *buf, size_t len)
{
    pb_dec_t outer = { .buf = buf, .len = len, .pos = 0 };
    const uint8_t *inner_buf = NULL;
    size_t inner_len = 0;

    while (outer.pos < outer.len) {
        uint64_t tag = 0;
        if (pb_get_varint(&outer, &tag) != 0) return;
        uint32_t f = (uint32_t)(tag >> 3);
        uint8_t wt = (uint8_t)(tag & 7u);
        if (f == 2u && wt == 2u) {
            if (pb_get_bytes(&outer, &inner_buf, &inner_len) != 0) return;
        } else if (pb_skip_field(&outer, wt) != 0) {
            return;
        }
    }
    if (inner_buf != NULL) {
        pb_dec_t d = { .buf = inner_buf, .len = inner_len, .pos = 0 };
        uint32_t explicit_len = 0;
        while (d.pos < d.len) {
            uint64_t tag = 0, val = 0;
            const uint8_t *bytes = NULL;
            size_t blen = 0;
            if (pb_get_varint(&d, &tag) != 0) break;
            uint32_t f = (uint32_t)(tag >> 3);
            uint8_t wt = (uint8_t)(tag & 7u);
            if (f == 1u && wt == 2u) {
                if (pb_get_bytes(&d, &bytes, &blen) == 0) {
                    size_t n = blen > sizeof wifi.joined_ssid ? sizeof wifi.joined_ssid : blen;
                    memcpy(wifi.joined_ssid, bytes, n);
                    wifi.joined_ssid_len = (uint8_t)n;
                }
            } else if (f == 2u && wt == 0u) {
                if (pb_get_varint(&d, &val) == 0) explicit_len = (uint32_t)val;
            } else if (f == 3u && wt == 2u) {
                if (pb_get_bytes(&d, &bytes, &blen) == 0 && blen >= 6u) {
                    memcpy(wifi.joined_bssid, bytes, 6u);
                }
            } else if (pb_skip_field(&d, wt) != 0) {
                break;
            }
        }
        if (explicit_len > 0u && explicit_len <= wifi.joined_ssid_len) {
            wifi.joined_ssid_len = (uint8_t)explicit_len;
        }
    }
    wifi.link_state = TIKU_WIRELESS_LINK_JOINED;
    wifi.link_status_raw = 0u;
    wifi.last_join_ticks = (uint32_t)(tiku_clock_time() - wifi.join_start_ticks);
    tiku_p4_hosted_wifi_vault_remember(wifi.join_ssid, wifi.join_psk,
                                       (tiku_wireless_auth_t)wifi.join_auth);
    (void)tiku_process_post(TIKU_PROCESS_BROADCAST, TIKU_WIRELESS_EVT_LINK_UP, NULL);
}

/** @brief The station left: record the reason and announce it. The link is
 *         idle after a requested disconnect, for which reason 0 is announced,
 *         and failed otherwise. */
static void handle_sta_disconnected_event(const uint8_t *buf, size_t len)
{
    pb_dec_t outer = { .buf = buf, .len = len, .pos = 0 };
    const uint8_t *inner_buf = NULL;
    size_t inner_len = 0;
    uint32_t reason = 0;

    while (outer.pos < outer.len) {
        uint64_t tag = 0;
        if (pb_get_varint(&outer, &tag) != 0) return;
        uint32_t f = (uint32_t)(tag >> 3);
        uint8_t wt = (uint8_t)(tag & 7u);
        if (f == 2u && wt == 2u) {
            if (pb_get_bytes(&outer, &inner_buf, &inner_len) != 0) return;
        } else if (pb_skip_field(&outer, wt) != 0) {
            return;
        }
    }
    if (inner_buf != NULL) {
        pb_dec_t d = { .buf = inner_buf, .len = inner_len, .pos = 0 };
        while (d.pos < d.len) {
            uint64_t tag = 0, val = 0;
            if (pb_get_varint(&d, &tag) != 0) break;
            uint32_t f = (uint32_t)(tag >> 3);
            uint8_t wt = (uint8_t)(tag & 7u);
            if (f == 4u && wt == 0u) {
                if (pb_get_varint(&d, &val) == 0) reason = (uint32_t)val;
            } else if (pb_skip_field(&d, wt) != 0) {
                break;
            }
        }
    }
    wifi.link_status_raw = reason;
    wifi.joined_ssid_len = 0u;
    memset(wifi.joined_bssid, 0, sizeof wifi.joined_bssid);
    wifi.rssi_dbm = 0;
    if (wifi.disconnect_pending) {
        wifi.disconnect_pending = 0u;
        wifi.link_state = TIKU_WIRELESS_LINK_IDLE;
        reason = 0u;
    } else {
        wifi.link_state = TIKU_WIRELESS_LINK_FAILED;
        wifi.last_join_ticks = (uint32_t)(tiku_clock_time() - wifi.join_start_ticks);
    }
    (void)tiku_process_post(TIKU_PROCESS_BROADCAST, TIKU_WIRELESS_EVT_LINK_DOWN,
                            (tiku_event_data_t)(uintptr_t)reason);
}

/** @brief Decode one RPC message: act on an event, and on a response only
 *         when its id and uid are those of the RPC in progress. */
static void handle_rpc_message(const uint8_t *raw, uint16_t raw_len)
{
    const uint8_t *pb = NULL;
    uint16_t pb_len = 0;
    uint32_t msg_type = 0, msg_id = 0, uid = 0;
    const uint8_t *sub = NULL;
    size_t sub_len = 0;

    (void)strip_serial_tlv(raw, raw_len, &pb, &pb_len);
    pb_dec_t d = { .buf = pb, .len = pb_len, .pos = 0 };

    while (d.pos < d.len) {
        uint64_t tag = 0, val = 0;
        if (pb_get_varint(&d, &tag) != 0) {
            return;
        }
        uint32_t f = (uint32_t)(tag >> 3);
        uint8_t wt = (uint8_t)(tag & 7u);
        if (f == 1u && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return;
            msg_type = (uint32_t)val;
        } else if (f == 2u && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return;
            msg_id = (uint32_t)val;
        } else if (f == 3u && wt == 0u) {
            if (pb_get_varint(&d, &val) != 0) return;
            uid = (uint32_t)val;
        } else if (f >= 256u && wt == 2u) {
            if (pb_get_bytes(&d, &sub, &sub_len) != 0) return;
        } else if (pb_skip_field(&d, wt) != 0) {
            return;
        }
    }

    if (msg_type == RPC_TYPE_EVENT) {
        wifi.stats.events++;
        if (msg_id == RPC_EVT_STA_SCAN_DONE) {
            if (wifi.scan_in_progress) {
                wifi.scan_fetch_step = 1u;
            }
        } else if (msg_id == RPC_EVT_STA_CONNECTED) {
            handle_sta_connected_event(sub, sub_len);
        } else if (msg_id == RPC_EVT_STA_DISCONNECTED) {
            handle_sta_disconnected_event(sub, sub_len);
        }
        return;
    }

    if (msg_type == RPC_TYPE_RESP) {
        wifi.stats.rpc_rx++;
        if (wifi.rpc_step == RPC_STEP_NONE ||
            uid != wifi.rpc_uid ||
            msg_id != (uint32_t)wifi.rpc_expect_resp) {
            wifi.stats.stale_rpc_replies++;
            return;
        }
        handle_rpc_response((uint16_t)msg_id, sub, sub_len);
    }
}

/** @brief The hosted link failed or was reset: turn the radio off, wipe the
 *         passphrase, and announce the loss of a link that was up or being
 *         made. */
static void drop_link_on_bus_reset(void)
{
    uint8_t was_joined = (wifi.link_state == TIKU_WIRELESS_LINK_JOINED ||
                          wifi.link_state == TIKU_WIRELESS_LINK_CONNECTING);
    wifi.phase = WIFI_PHASE_OFF;
    wifi.up = 0u;
    wifi.scan_in_progress = 0u;
    wifi.disconnect_pending = 0u;
    wifi.req_scan = 0u;
    wifi.req_join = 0u;
    wifi.req_disconnect = 0u;
    wifi.scan_fetch_step = 0u;
    wifi.rpc_step = RPC_STEP_NONE;
    wifi.link_state = TIKU_WIRELESS_LINK_IDLE;
    wifi.joined_ssid_len = 0u;
    memset(wifi.joined_bssid, 0, sizeof wifi.joined_bssid);
    wifi.rssi_dbm = 0;
    wipe_bytes(wifi.join_psk, sizeof wifi.join_psk);
    if (was_joined) {
        (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                TIKU_WIRELESS_EVT_LINK_DOWN,
                                (tiku_event_data_t)(uintptr_t)0u);
    }
}

/** @brief Past the deadline of the RPC in progress, send it again with a new
 *         uid; without retries left, fail the operation it belongs to. */
static void handle_rpc_timeout(void)
{
    if (wifi.rpc_step == RPC_STEP_NONE) {
        return;
    }
    if (TIKU_CLOCK_LT(tiku_clock_time(), wifi.rpc_deadline)) {
        return;
    }
    wifi.stats.rpc_timeouts++;
    if (wifi.rpc_retries > 0u) {
        wifi.rpc_retries--;
        wifi.rpc_uid++;
        if (wifi.rpc_uid == 0u) {
            wifi.rpc_uid = 1u;
        }
        wifi.rpc_deadline = tiku_clock_time() + TIKU_P4_HOSTED_RPC_TIMEOUT_TICKS;
        (void)send_rpc_envelope(wifi.rpc_req_id, wifi.rpc_uid,
                                wifi.rpc_body, wifi.rpc_body_len);
        return;
    }
    uint8_t failed = wifi.rpc_step;
    wifi.rpc_step = RPC_STEP_NONE;
    if (failed >= RPC_STEP_BOOT_INIT && failed <= RPC_STEP_BOOT_START) {
        wifi.phase = WIFI_PHASE_OFF;
        wifi.up = 0u;
        tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
    } else if (failed == RPC_STEP_SCAN_START || failed == RPC_STEP_SCAN_NUM ||
               failed == RPC_STEP_SCAN_RECS) {
        wifi.scan_in_progress = 0u;
        wifi.scan_fetch_step = 0u;
        (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                TIKU_WIRELESS_EVT_SCAN_COMPLETE,
                                (tiku_event_data_t)(uintptr_t)0u);
    } else if (failed == RPC_STEP_JOIN_CONFIG || failed == RPC_STEP_JOIN_CONNECT) {
        wifi.link_state = TIKU_WIRELESS_LINK_FAILED;
        (void)tiku_process_post(TIKU_PROCESS_BROADCAST,
                                TIKU_WIRELESS_EVT_LINK_DOWN,
                                (tiku_event_data_t)(uintptr_t)1u);
    } else if (failed == RPC_STEP_DISCONNECT) {
        wifi.disconnect_pending = 0u;
    }
}

/** @brief Move the radio on by at most one RPC: bring the link up, then the
 *         firmware, then take one pending request, in the order scan results,
 *         disconnect, join, scan. */
static void advance_wifi_fsm(void)
{
    if (wifi.phase == WIFI_PHASE_OFF) {
        return;
    }
    if (wifi.bus_gen != tiku_p4_hosted_sdio_generation()) {
        drop_link_on_bus_reset();
        return;
    }
    if (wifi.phase == WIFI_PHASE_SDIO_WAIT) {
        int rc = tiku_p4_hosted_sdio_prepare();
        if (rc < 0) {
            drop_link_on_bus_reset();
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
            return;
        }
        if (rc == 0) {
            return;
        }
        tiku_p4_hosted_info_t info;
        tiku_p4_hosted_sdio_info(&info);
        if (!info.valid || !info.has_wlan) {
            drop_link_on_bus_reset();
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
            return;
        }
        wifi.phase = WIFI_PHASE_INIT;
    }

    handle_rpc_timeout();
    if (wifi.phase == WIFI_PHASE_OFF || wifi.rpc_step != RPC_STEP_NONE) {
        return;
    }

    if (wifi.phase == WIFI_PHASE_INIT) {
        (void)send_wifi_init_req();
        return;
    }
    if (wifi.phase == WIFI_PHASE_SET_STORAGE) {
        (void)send_single_u32_req(RPC_STEP_BOOT_STORAGE, RPC_REQ_WIFI_SET_STORAGE,
                                  RPC_RESP_WIFI_SET_STORAGE, 1u, 1u);
        return;
    }
    if (wifi.phase == WIFI_PHASE_SET_MODE) {
        (void)send_single_u32_req(RPC_STEP_BOOT_MODE, RPC_REQ_SET_MODE,
                                  RPC_RESP_SET_MODE, 1u, 1u);
        return;
    }
    if (wifi.phase == WIFI_PHASE_GET_MAC) {
        (void)send_single_u32_req(RPC_STEP_BOOT_MAC, RPC_REQ_GET_MAC,
                                  RPC_RESP_GET_MAC, 1u, 0u);
        return;
    }
    if (wifi.phase == WIFI_PHASE_START) {
        (void)send_empty_req(RPC_STEP_BOOT_START, RPC_REQ_WIFI_START,
                             RPC_RESP_WIFI_START);
        return;
    }

    /* Operational READY state: issue next queued control request. */
    if (wifi.scan_fetch_step == 1u) {
        wifi.scan_fetch_step = 0u;
        (void)send_empty_req(RPC_STEP_SCAN_NUM, RPC_REQ_WIFI_SCAN_AP_NUM,
                             RPC_RESP_WIFI_SCAN_AP_NUM);
    } else if (wifi.scan_fetch_step == 2u) {
        uint16_t n = wifi.scan_fetch_count;
        wifi.scan_fetch_step = 0u;
        (void)send_single_u32_req(RPC_STEP_SCAN_RECS, RPC_REQ_WIFI_SCAN_AP_RECS,
                                  RPC_RESP_WIFI_SCAN_AP_RECS, 1u, n);
    } else if (wifi.req_disconnect) {
        wifi.req_disconnect = 0u;
        (void)send_empty_req(RPC_STEP_DISCONNECT, RPC_REQ_WIFI_DISCONNECT,
                             RPC_RESP_WIFI_DISCONNECT);
    } else if (wifi.req_join) {
        wifi.req_join = 0u;
        (void)send_sta_config_req();
    } else if (wifi.req_scan) {
        wifi.req_scan = 0u;
        (void)send_empty_req(RPC_STEP_SCAN_START, RPC_REQ_WIFI_SCAN_START,
                             RPC_RESP_WIFI_SCAN_START);
    }
}

int tiku_p4_hosted_wifi_poll(void)
{
    int delivered = 0;

    if (wifi.phase == WIFI_PHASE_OFF) {
        return 0;
    }
    if (wifi.bus_gen != tiku_p4_hosted_sdio_generation()) {
        drop_link_on_bus_reset();
        return 0;
    }
    if (tiku_p4_hosted_sdio_ready()) {
        if (tiku_p4_hosted_sdio_poll() < 0) {
            drop_link_on_bus_reset();
            return 0;
        }
        int n;
        while ((n = tiku_p4_hosted_sdio_recv_rpc(wifi.rpc_rx_buf,
                                                 sizeof wifi.rpc_rx_buf)) > 0) {
            handle_rpc_message(wifi.rpc_rx_buf, (uint16_t)n);
        }
        while ((n = tiku_p4_hosted_sdio_recv_sta(wifi.eth_rx_buf,
                                                 sizeof wifi.eth_rx_buf)) > 0) {
            wifi.stats.eth_rx++;
            if (wifi.rx_cb != NULL) {
                wifi.rx_cb(wifi.eth_rx_buf, (uint16_t)n, wifi.rx_ctx);
            }
            delivered++;
        }
    }
    advance_wifi_fsm();
    return delivered;
}

#ifndef TIKU_P4_HOSTED_WIFI_HOST_NO_PROCESS
static struct tiku_timer wifi_poll_timer;
TIKU_PROCESS(p4x_hosted_wifi_proc, "Hosted Wi-Fi");

TIKU_PROCESS_THREAD(p4x_hosted_wifi_proc, ev, data)
{
    TIKU_PROCESS_BEGIN();
    for (;;) {
        (void)tiku_p4_hosted_wifi_poll();
        tiku_timer_set_event(&wifi_poll_timer, wifi.phase == WIFI_PHASE_OFF ? 8u : 1u);
        TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_TIMER && data == &wifi_poll_timer);
    }
    TIKU_PROCESS_END();
}

/** @brief Register the process that polls the radio and start it if it is not
 *         running. */
static void ensure_wifi_process(void)
{
    (void)tiku_process_register("Hosted Wi-Fi", &p4x_hosted_wifi_proc);
    if (!p4x_hosted_wifi_proc.is_running) {
        tiku_process_start(&p4x_hosted_wifi_proc, NULL);
    }
}
#else
/** @brief The host test polls the radio itself. */
static void ensure_wifi_process(void) { }
#endif

/*---------------------------------------------------------------------------*/
/* INTERFACES/WIRELESS CONTRACT                                              */
/*---------------------------------------------------------------------------*/

int tiku_wireless_power(uint8_t on)
{
    if (!on) {
        if (wifi.phase != WIFI_PHASE_OFF) {
            if (tiku_p4_hosted_sdio_ready() && wifi.up) {
                if (wifi.link_state == TIKU_WIRELESS_LINK_JOINED ||
                    wifi.link_state == TIKU_WIRELESS_LINK_CONNECTING) {
                    (void)send_rpc_envelope(RPC_REQ_WIFI_DISCONNECT,
                                            ++wifi.rpc_uid, NULL, 0u);
                }
                (void)send_rpc_envelope(RPC_REQ_WIFI_STOP,
                                        ++wifi.rpc_uid, NULL, 0u);
            }
            tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_WIFI);
        }
        wifi.phase = WIFI_PHASE_OFF;
        wifi.up = 0u;
        wifi.scan_in_progress = 0u;
        wifi.disconnect_pending = 0u;
        wifi.req_scan = wifi.req_join = wifi.req_disconnect = 0u;
        wifi.scan_fetch_step = 0u;
        wifi.rpc_step = RPC_STEP_NONE;
        wifi.link_state = TIKU_WIRELESS_LINK_IDLE;
        wifi.joined_ssid_len = 0u;
        memset(wifi.joined_bssid, 0, sizeof wifi.joined_bssid);
        wifi.rssi_dbm = 0;
        wipe_bytes(wifi.join_psk, sizeof wifi.join_psk);
        return TIKU_DRV_OK;
    }

    if (wifi.phase != WIFI_PHASE_OFF) {
        return TIKU_DRV_OK;
    }
    if (tiku_p4_hosted_sdio_acquire(TIKU_P4_HOSTED_CLIENT_WIFI) != 0) {
        return TIKU_DRV_ERR_IO;
    }
    wifi.bus_gen = tiku_p4_hosted_sdio_generation();
    wifi.phase = WIFI_PHASE_SDIO_WAIT;
    wifi.up = 0u;
    wifi.link_state = TIKU_WIRELESS_LINK_IDLE;
    ensure_wifi_process();
    advance_wifi_fsm();
    return TIKU_DRV_OK;
}

int tiku_wireless_status(tiku_wireless_status_t *out)
{
    if (!out) {
        return TIKU_DRV_ERR_INVALID;
    }
    memset(out, 0, sizeof *out);
    out->up                 = wifi.up || (wifi.phase != WIFI_PHASE_OFF);
    out->scan_in_progress   = wifi.scan_in_progress;
    out->disconnect_pending = wifi.disconnect_pending;
    out->scan_aps_found     = wifi.scan_aps_found;
    memcpy(out->mac, wifi.mac, 6u);
    out->last_scan_ticks    = wifi.last_scan_ticks;
    out->link_state         = wifi.link_state;
    out->joined_ssid_len    = wifi.joined_ssid_len;
    if (wifi.joined_ssid_len > 0u) {
        memcpy(out->joined_ssid, wifi.joined_ssid, wifi.joined_ssid_len);
    }
    memcpy(out->joined_bssid, wifi.joined_bssid, 6u);
    out->link_status_raw    = wifi.link_status_raw;
    out->rssi_dbm           = wifi.rssi_dbm;
    out->last_join_ticks    = wifi.last_join_ticks;
    return TIKU_DRV_OK;
}

int tiku_wireless_scan_start(void)
{
    if (wifi.phase == WIFI_PHASE_OFF) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (wifi.scan_in_progress || wifi.req_scan) {
        return TIKU_DRV_ERR_TIMEOUT;
    }
    wifi.scan_in_progress = 1u;
    wifi.scan_aps_found = 0u;
    wifi.scan_start_ticks = tiku_clock_time();
    wifi.req_scan = 1u;
    advance_wifi_fsm();
    return TIKU_DRV_OK;
}

uint8_t tiku_wireless_scan_results(tiku_wireless_ap_t *out, uint8_t max_results)
{
    if (!out || max_results == 0u) {
        return 0u;
    }
    uint8_t n = (wifi.scan_aps_found > max_results)
                ? max_results : (uint8_t)wifi.scan_aps_found;
    if (n > 0u) {
        memcpy(out, wifi.scan_aps, (size_t)n * sizeof(tiku_wireless_ap_t));
    }
    return n;
}

int tiku_wireless_connect_auth(const char *ssid, const char *psk,
                               tiku_wireless_auth_t auth)
{
    size_t slen, plen;

    if (wifi.phase == WIFI_PHASE_OFF || !ssid) {
        return TIKU_DRV_ERR_INVALID;
    }
    slen = strlen(ssid);
    plen = psk ? strlen(psk) : 0u;
    if (slen == 0u || slen > TIKU_WIRELESS_SSID_MAX || plen > TIKU_WIRELESS_PSK_MAX) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (auth == TIKU_WIRELESS_AUTH_OPEN) {
        if (plen != 0u) return TIKU_DRV_ERR_INVALID;
    } else if (auth == TIKU_WIRELESS_AUTH_WPA2_PSK) {
        if (plen < 8u) return TIKU_DRV_ERR_INVALID;
    } else if (auth == TIKU_WIRELESS_AUTH_WPA3_SAE) {
        if (plen < 1u) return TIKU_DRV_ERR_INVALID;
    } else {
        return TIKU_DRV_ERR_INVALID;
    }

    wipe_bytes(wifi.join_ssid, sizeof wifi.join_ssid);
    wipe_bytes(wifi.join_psk, sizeof wifi.join_psk);
    memcpy(wifi.join_ssid, ssid, slen);
    if (plen > 0u) {
        memcpy(wifi.join_psk, psk, plen);
    }
    wifi.join_auth = (uint8_t)auth;
    wifi.link_state = TIKU_WIRELESS_LINK_CONNECTING;
    wifi.join_start_ticks = tiku_clock_time();
    wifi.req_join = 1u;
    advance_wifi_fsm();
    return TIKU_DRV_OK;
}

int tiku_wireless_connect(const char *ssid, const char *psk)
{
    tiku_wireless_auth_t auth = (psk == NULL || psk[0] == '\0')
                                ? TIKU_WIRELESS_AUTH_OPEN
                                : TIKU_WIRELESS_AUTH_WPA2_PSK;
    return tiku_wireless_connect_auth(ssid, psk ? psk : "", auth);
}

int tiku_wireless_disconnect(void)
{
    if (wifi.phase == WIFI_PHASE_OFF) {
        return TIKU_DRV_ERR_INVALID;
    }
    wifi.disconnect_pending = 1u;
    wifi.req_join = 0u;
    wifi.req_disconnect = 1u;
    advance_wifi_fsm();
    return TIKU_DRV_OK;
}

int tiku_wireless_forget(void)
{
    if (wifi.phase != WIFI_PHASE_OFF &&
        (wifi.link_state == TIKU_WIRELESS_LINK_JOINED ||
         wifi.link_state == TIKU_WIRELESS_LINK_CONNECTING)) {
        (void)tiku_wireless_disconnect();
    }
    wipe_bytes(wifi.join_ssid, sizeof wifi.join_ssid);
    wipe_bytes(wifi.join_psk, sizeof wifi.join_psk);
    return tiku_p4_hosted_wifi_vault_forget();
}

int tiku_wireless_tx_eth(const uint8_t *frame, uint16_t len)
{
    int rc;

    if (!frame || len < 14u || len > 1514u ||
        !wifi.up || wifi.link_state != TIKU_WIRELESS_LINK_JOINED) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (wifi.bus_gen != tiku_p4_hosted_sdio_generation()) {
        drop_link_on_bus_reset();
        return TIKU_DRV_ERR_IO;
    }
    rc = tiku_p4_hosted_sdio_send(TIKU_P4_HOSTED_IF_STA, 0u, 0u, frame, len);
    if (rc == TIKU_P4_HOSTED_OK) {
        wifi.stats.eth_tx++;
        return TIKU_DRV_OK;
    }
    if (rc == TIKU_P4_HOSTED_ERR_BUSY) {
        return TIKU_DRV_ERR_TIMEOUT;
    }
    if (rc == TIKU_P4_HOSTED_ERR_ARG) {
        return TIKU_DRV_ERR_INVALID;
    }
    drop_link_on_bus_reset();
    return TIKU_DRV_ERR_IO;
}

int tiku_wireless_set_rx(tiku_wireless_rx_t cb, void *ctx)
{
    wifi.rx_cb = cb;
    wifi.rx_ctx = ctx;
    return TIKU_DRV_OK;
}

int tiku_wireless_rx_poll(void)
{
    return tiku_p4_hosted_wifi_poll();
}

void tiku_p4_hosted_wifi_stats(tiku_p4_hosted_wifi_stats_t *out)
{
    if (out) {
        *out = wifi.stats;
    }
}

void tiku_p4_hosted_wifi_reset(void)
{
    wipe_bytes(&wifi, sizeof wifi);
}
