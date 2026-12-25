/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_flpr_hci.c - the FLPR as the host stack's HCI controller.
 *
 * Commands are answered on the M33; advertising, scanning and the links
 * are the FLPR's job, and ACL rides the mailbox's L2CAP fragments.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku.h"                                /* the tick for the clock */
#include <arch/nordic/tiku_flpr_arch.h>
#include <arch/nordic/tiku_radio_arch.h>
#include <arch/nordic/tiku_device_select.h>      /* NRF_RADIO_S (TIFS)    */
#include <interfaces/bluetooth/tiku_bt.h>
#include <interfaces/bluetooth/tiku_bt_transport.h>
#include <interfaces/bluetooth/tiku_ble_adv.h>   /* the radio's owner     */
#include <kernel/timers/tiku_clock.h>            /* the scan's rounds     */
#include <hal/tiku_cpu.h>                        /* the queues' atomics   */
#include <arch/nordic/tiku_trng_arch.h>          /* a link's AA, CRC init */

#include <string.h>

/* The controller has no public address (the host sets a random static
 * one, or a resolvable private one with privacy on); the FLPR holds its
 * links in either role, runs LL encryption's start with the host's LTK,
 * advertises with legacy or extended PDUs and scans both kinds.  Beacons
 * stay with the broadcast facade on the M33's radio. */

/* HCI packet types, and the events this controller raises. */
#define HCI_CMD                 0x01u
#define HCI_ACL                 0x02u
#define HCI_EVT                 0x04u
#define EVT_DISCONN_COMPLETE    0x05u
#define EVT_ENC_CHANGE          0x08u
#define EVT_KEY_REFRESH         0x30u
#define EVT_CMD_COMPLETE        0x0Eu
#define EVT_CMD_STATUS          0x0Fu
#define EVT_NUM_COMPLETED       0x13u
#define EVT_LE_META             0x3Eu
#define LE_CONN_COMPLETE        0x01u
#define LE_ADV_REPORT           0x02u
#define LE_EXT_ADV_REPORT       0x0Du
#define LE_LTK_REQUEST          0x05u

/* HCI status codes the commands answer with. */
#define ST_OK                   0x00u
#define ST_UNKNOWN_CMD          0x01u
#define ST_UNKNOWN_CONN         0x02u
#define ST_DISALLOWED           0x0Cu
#define ST_UNSUPPORTED          0x11u
#define ST_INVALID_PARAMS       0x12u
#define ST_UNSPECIFIED          0x1Fu
#define ST_NOT_ESTABLISHED      0x3Eu
#define ST_UNKNOWN_ADV_SET      0x42u

/* The CONNECT_IND this central sends: the window's size and offset, the
 * hop, this clock's accuracy band (31..50 ppm) and how long it looks. */
#define INIT_WINSIZE            3u              /* 3.75 ms */
#define INIT_WINOFFSET          1u              /* 1.25 ms */
#define INIT_HOP                7u
#define INIT_SCA                5u
#define INIT_MS                 10000u

/* A link's handle is its slot, and the host's ACL buffers hold a data
 * PDU's payload each until the mailbox takes them. */
#define HCI_HANDLE              ((uint16_t)s_cur)
#define ACL_LEN                 TIKU_FLPR_DLE_MAX_OCTETS
#define ACL_BUFS                4u
#define ACLQ_SLOTS              4u

/* What waits for the host's recv(), whole: events and received ACL. */
#define RXQ_SLOTS               8u
#define RXQ_SLOT_LEN            64u

/* The version this controller reports, as its LL_VERSION_IND does: Core
 * 5.3 (0x0C), company 0x0059, subversion 1. */
#define LL_VERSION              0x0Cu
#define LL_COMPANY              0x0059u
#define LL_SUBVERSION           0x0001u

static uint8_t  s_rxq[RXQ_SLOTS][RXQ_SLOT_LEN];
static uint8_t  s_rxq_len[RXQ_SLOTS];
static uint8_t  s_rxq_head, s_rxq_count;

static uint8_t  s_txq[ACL_BUFS][ACL_LEN];
static uint8_t  s_txq_len[ACL_BUFS];
static uint8_t  s_txq_llid[ACL_BUFS];
static uint8_t  s_txq_link[ACL_BUFS];   /* each one's link                */
static volatile uint8_t s_txq_head, s_txq_count;
/* Taken by the mailbox and not yet counted back to the host, a link. */
static volatile uint8_t s_acl_done[TIKU_FLPR_LINKS];

/* Received fragments, taken from the mailbox at the FLPR's doorbell and
 * held for recv().  The queues' indexes change in that interrupt: the
 * transport touches them with interrupts masked. */
static uint8_t  s_aclq[ACLQ_SLOTS][ACL_LEN];
static uint8_t  s_aclq_len[ACLQ_SLOTS];
static uint8_t  s_aclq_llid[ACLQ_SLOTS];
static uint8_t  s_aclq_link[ACLQ_SLOTS];
static volatile uint8_t s_aclq_head, s_aclq_count;

static uint8_t  s_up;                   /* registered, the FLPR running   */
static uint8_t  s_addr[6];              /* the host's random address, LE  */
/* Advertising as the host set it, and what runs on the FLPR. */
static uint8_t  s_adv_type;             /* LE Set Adv Params' type        */
static uint8_t  s_own_type;             /* ... and own address: 1 random  */
static uint8_t  s_adv_data[31];
static uint8_t  s_adv_len;
static uint8_t  s_rsp_data[31];
static uint8_t  s_rsp_len;
static uint8_t  s_adv_on;               /* the host has advertising on    */
/* The extended commands' advertising set 0: used once the host has set
 * its parameters, with the address it gave the set. */
static uint8_t  s_adv_ext;
static uint8_t  s_set_addr[6];
/* A set that is no legacy ADV_IND: 1 not connectable, 2 connectable, with
 * its PHYs (0 1M, 1 2M, 2 Coded) and SID, and its AUX_ADV_IND as the RADIO
 * sends it, the AdvData from EXT_DATA_AT on. */
#define EXT_DATA_AT             13u
#define EXT_DATA_MAX            245u
static uint8_t  s_ext_kind, s_ext_pri, s_ext_sec, s_ext_sid;
static uint8_t  s_ext_pdu[EXT_DATA_AT + EXT_DATA_MAX];
static uint8_t  s_ext_len;
static uint16_t s_ext_did;              /* a new one for each AdvData     */
static uint8_t  s_scan_ext;             /* the scan reports the long form */
static uint8_t  s_claimed;              /* the FLPR holds the radio       */
/* A link's slot, the same index as the FLPR's; the code works on slot
 * s_cur through the s_ names below, after slot_use(). */
static struct {
    volatile uint8_t linked;            /* LE Connection Complete sent    */
    uint8_t  initiating;                /* LE Create Connection in flight */
    uint8_t  advertising;               /* the advertiser's job is for it */
    uint32_t enc_seen;                  /* the FLPR's encryption starts   */
    uint32_t phy_seen;                  /* ... and its PHY updates        */
    uint32_t len_seen;                  /* ... its data length changes    */
    uint32_t cu_seen;                   /* ... its connection updates     */
} s_slot[TIKU_FLPR_LINKS];
static uint8_t  s_cur;
#define s_linked       (s_slot[s_cur].linked)
#define s_initiating   (s_slot[s_cur].initiating)
#define s_advertising  (s_slot[s_cur].advertising)
#define s_enc_seen     (s_slot[s_cur].enc_seen)
#define s_phy_seen     (s_slot[s_cur].phy_seen)
#define s_len_seen     (s_slot[s_cur].len_seen)
#define s_cu_seen      (s_slot[s_cur].cu_seen)
static uint8_t  s_flpr_ours;            /* power-on found the FLPR stopped */
static uint8_t  s_len_default[4] = { 27u, 0u, 0x48u, 0x01u };  /* 27, 328 us */
static uint8_t  s_scanning;             /* the FLPR scans for the host    */
static uint8_t  s_scan_phys = 0x01u;    /* on these: bit 0 1M, bit 2 Coded */
static uint8_t  s_scan_dedup;           /* each advertiser once a round   */
/* The scan report in hand: an advertising PDU's payload as the mailbox
 * gave it at the FLPR's doorbell, with its info word, and how much of a
 * long one has gone to the host. */
static uint8_t  s_rep[255];
static volatile uint8_t s_rep_have;
static uint8_t  s_rep_len, s_rep_off;
static uint32_t s_rep_info;
/* The advertisers reported this round, by a hash of address and kind; a
 * round is SCAN_ROLL long, so each is heard of again that often. */
#define SCAN_SEEN               24u
#define SCAN_ROLL               (TIKU_CLOCK_SECOND * 2u)
static uint32_t s_seen[SCAN_SEEN];
static uint8_t  s_seen_n;
static tiku_clock_time_t s_scan_roll;   /* when the round ends            */

/*---------------------------------------------------------------------------*/
/* TO THE HOST                                                               */
/*---------------------------------------------------------------------------*/

/** @brief Queue one whole packet for recv(); dropped when the queue is
 *         full, which only a host that stopped reading can cause. */
static void
rxq_push(const uint8_t *p, uint8_t len)
{
    uint8_t at;

    if (s_rxq_count >= RXQ_SLOTS || len > RXQ_SLOT_LEN) {
        return;
    }
    at = (uint8_t)((s_rxq_head + s_rxq_count) % RXQ_SLOTS);
    memcpy(s_rxq[at], p, len);
    s_rxq_len[at] = len;
    s_rxq_count++;
}

/** @brief Command Complete for @p op, with return parameters @p ret. */
static void
cmd_complete(uint16_t op, const uint8_t *ret, uint8_t n)
{
    uint8_t e[RXQ_SLOT_LEN];

    e[0] = HCI_EVT;
    e[1] = EVT_CMD_COMPLETE;
    e[2] = (uint8_t)(3u + n);
    e[3] = 1u;                              /* commands the host may send */
    e[4] = (uint8_t)(op & 0xFFu);
    e[5] = (uint8_t)(op >> 8);
    memcpy(&e[6], ret, n);
    rxq_push(e, (uint8_t)(6u + n));
}

/** @brief Command Complete carrying only @p status. */
static void
cmd_done(uint16_t op, uint8_t status)
{
    cmd_complete(op, &status, 1u);
}

/** @brief Command Status for @p op. */
static void
cmd_status(uint16_t op, uint8_t status)
{
    uint8_t e[7];

    e[0] = HCI_EVT;
    e[1] = EVT_CMD_STATUS;
    e[2] = 4u;
    e[3] = status;
    e[4] = 1u;
    e[5] = (uint8_t)(op & 0xFFu);
    e[6] = (uint8_t)(op >> 8);
    rxq_push(e, 7u);
}

/** @brief Number Of Completed Packets: @p n of the link's ACL sent on. */
static void
acl_completed(uint8_t link, uint8_t n)
{
    uint8_t e[8];

    e[0] = HCI_EVT;
    e[1] = EVT_NUM_COMPLETED;
    e[2] = 5u;
    e[3] = 1u;                              /* one handle */
    e[4] = link;
    e[5] = 0u;
    e[6] = n;
    e[7] = 0u;
    rxq_push(e, 8u);
}

/** @brief LE Connection Complete for the link the FLPR now holds: the
 *         peer is the central's InitA or the peripheral's AdvA by role. */
static void
link_up_event(void)
{
    tiku_flpr_conn_params_t cp;
    uint8_t e[22], inita[6], adva[6], types, i;
    uint8_t central = (uint8_t)(tiku_flpr_arch_conn_role() != 0u);

    types = tiku_flpr_arch_conn_addrs(inita, adva);
    tiku_flpr_arch_conn_params(&cp);
    e[0] = HCI_EVT;
    e[1] = EVT_LE_META;
    e[2] = 19u;
    e[3] = LE_CONN_COMPLETE;
    e[4] = ST_OK;
    e[5] = (uint8_t)(HCI_HANDLE & 0xFFu);
    e[6] = (uint8_t)(HCI_HANDLE >> 8);
    e[7] = central ? 0x00u : 0x01u;         /* role */
    e[8] = central ? (uint8_t)((types >> 1) & 1u) : (uint8_t)(types & 1u);
    for (i = 0u; i < 6u; i++) {
        e[9u + i] = central ? adva[i] : inita[i];
    }
    e[15] = (uint8_t)(cp.interval & 0xFFu);
    e[16] = (uint8_t)(cp.interval >> 8);
    e[17] = (uint8_t)(cp.latency & 0xFFu);
    e[18] = (uint8_t)(cp.latency >> 8);
    e[19] = (uint8_t)(cp.timeout & 0xFFu);
    e[20] = (uint8_t)(cp.timeout >> 8);
    e[21] = cp.sca;
    rxq_push(e, 22u);
}

/** @brief LE Connection Complete with @p status and no link: the peer was
 *         not found, or the host cancelled. */
static void
link_failed_event(uint8_t status)
{
    uint8_t e[22];

    memset(e, 0, sizeof e);
    e[0] = HCI_EVT;
    e[1] = EVT_LE_META;
    e[2] = 19u;
    e[3] = LE_CONN_COMPLETE;
    e[4] = status;
    rxq_push(e, 22u);
}

/** @brief LE PHY Update Complete with @p status and the link's PHY both
 *         ways (1 1M, 2 2M, 3 Coded). */
static void
phy_event(uint8_t status)
{
    uint8_t e[9];
    uint8_t phy = (uint8_t)(tiku_flpr_arch_conn_phy((uint32_t *)0) + 1u);

    e[0] = HCI_EVT;
    e[1] = EVT_LE_META;
    e[2] = 6u;
    e[3] = 0x0Cu;                           /* LE PHY Update Complete */
    e[4] = status;
    e[5] = (uint8_t)(HCI_HANDLE & 0xFFu);
    e[6] = (uint8_t)(HCI_HANDLE >> 8);
    e[7] = phy;
    e[8] = phy;
    rxq_push(e, 9u);
}

/** @brief LE Connection Update Complete with @p status and the link's
 *         interval, latency and supervision timeout. */
static void
cu_event(uint8_t status)
{
    tiku_flpr_conn_params_t cp;
    uint8_t e[13];

    tiku_flpr_arch_conn_params(&cp);
    e[0] = HCI_EVT;
    e[1] = EVT_LE_META;
    e[2] = 10u;
    e[3] = 0x03u;                           /* LE Connection Update Complete */
    e[4] = status;
    e[5] = (uint8_t)(HCI_HANDLE & 0xFFu);
    e[6] = (uint8_t)(HCI_HANDLE >> 8);
    e[7] = (uint8_t)cp.interval;  e[8] = (uint8_t)(cp.interval >> 8);
    e[9] = (uint8_t)cp.latency;   e[10] = (uint8_t)(cp.latency >> 8);
    e[11] = (uint8_t)cp.timeout;  e[12] = (uint8_t)(cp.timeout >> 8);
    rxq_push(e, 13u);
}

/** @brief LE Data Length Change with @p tx and @p rx octets a PDU and
 *         their times on the 1M PHY. */
static void
len_event(uint32_t tx, uint32_t rx)
{
    uint8_t  e[14];
    uint32_t txt = (tx + 14u) * 8u, rxt = (rx + 14u) * 8u;

    e[0] = HCI_EVT;
    e[1] = EVT_LE_META;
    e[2] = 11u;
    e[3] = 0x07u;                           /* LE Data Length Change */
    e[4] = (uint8_t)(HCI_HANDLE & 0xFFu);
    e[5] = (uint8_t)(HCI_HANDLE >> 8);
    e[6] = (uint8_t)tx;   e[7] = (uint8_t)(tx >> 8);
    e[8] = (uint8_t)txt;  e[9] = (uint8_t)(txt >> 8);
    e[10] = (uint8_t)rx;  e[11] = (uint8_t)(rx >> 8);
    e[12] = (uint8_t)rxt; e[13] = (uint8_t)(rxt >> 8);
    rxq_push(e, 14u);
}

/** @brief The PHYs (HCI mask) LE Set PHY or LE Set Default PHY asks for
 *         both ways: @p all bit 0 and bit 1 leave TX and RX free. */
static uint32_t
phy_mask(uint8_t all, uint8_t tx, uint8_t rx)
{
    uint32_t t = ((all & 1u) != 0u) ? 0x07u : tx;
    uint32_t r = ((all & 2u) != 0u) ? 0x07u : rx;

    return t & r & 0x07u;
}

/** @brief Disconnection Complete, with the FLPR's reason. */
static void
link_down_event(uint8_t reason)
{
    uint8_t e[7];

    e[0] = HCI_EVT;
    e[1] = EVT_DISCONN_COMPLETE;
    e[2] = 4u;
    e[3] = ST_OK;
    e[4] = (uint8_t)(HCI_HANDLE & 0xFFu);
    e[5] = (uint8_t)(HCI_HANDLE >> 8);
    e[6] = (reason != 0u) ? reason : 0x08u;
    rxq_push(e, 7u);
}

static void flpr_idle(void);
static uint8_t slot_any(void);
static int radio_claim(void);

/** @brief Whether advertiser @p key was reported this round; one that
 *         was not is noted, as far as the round has room. */
static uint8_t
scan_seen(uint32_t key)
{
    uint8_t i;

    if (!s_scan_dedup) {
        return 0u;
    }
    for (i = 0u; i < s_seen_n; i++) {
        if (s_seen[i] == key) {
            return 1u;
        }
    }
    if (s_seen_n >= SCAN_SEEN) {
        return 1u;                          /* the next round's */
    }
    s_seen[s_seen_n++] = key;
    return 0u;
}

/**
 * @brief The report in hand as an HCI event in @p out: LE Advertising
 *        Report for a legacy scan, else LE Extended Advertising Report,
 *        229 octets of data an event.
 *
 * A report the host is not to have, or has had this round, makes none and
 * is let go of; so is one once its last octets are out.
 *
 * @return The event's length, or 0
 */
static int
scan_event(uint8_t *out, uint16_t out_max)
{
    /* Legacy PDU types as HCI event types, short form and long: ADV_IND,
     * ADV_DIRECT_IND, ADV_NONCONN_IND, -, SCAN_RSP, -, ADV_SCAN_IND. */
    static const uint8_t kind[7] = { 0x00u, 0x01u, 0x03u, 0xFFu, 0x04u,
                                     0xFFu, 0x02u };
    static const uint8_t ext_kind[7] = { 0x13u, 0x15u, 0x10u, 0xFFu, 0x1Bu,
                                         0xFFu, 0x12u };
    const uint8_t *adva = s_rep, *data = &s_rep[6];
    const uint8_t *target = (const uint8_t *)0;
    uint8_t  hdr = (uint8_t)s_rep_info, type = (uint8_t)(hdr & 0x0Fu);
    uint8_t  pri = (uint8_t)(((s_rep_info >> 8) & 3u) + 1u);
    uint8_t  sec = (uint8_t)((s_rep_info >> 10) & 3u);
    uint8_t  sid = 0xFFu, txp = 0x7Fu, evt, more = 0u;
    uint16_t dlen, n;
    uint32_t key = 2166136261ul;
    uint8_t  i;

    sec = (uint8_t)((sec == 3u) ? 0u : sec + 1u);
    if (type == 0x07u) {
        /* Extended header: its length and the AdvMode, the flags, then
         * AdvA, TargetA, CTEInfo, ADI, AuxPtr, SyncInfo and TxPower as
         * flagged; the AdvData follows the header. */
        uint8_t hl = (uint8_t)(s_rep[0] & 0x3Fu), fl = s_rep[1], at = 2u;

        if (!s_scan_ext || s_rep_len < 8u || hl < 7u || hl >= s_rep_len ||
            (fl & 0x01u) == 0u) {
            goto drop;                      /* no AdvA: not reported */
        }
        adva = &s_rep[2];
        at = 8u;
        evt = (uint8_t)(s_rep[0] >> 6);     /* connectable 1, scannable 2 */
        if (evt > 2u) {
            goto drop;
        }
        if (fl & 0x02u) {
            if (hl < 13u) {
                goto drop;
            }
            evt |= 0x04u;                   /* directed, to TargetA */
            target = &s_rep[at];
            at = (uint8_t)(at + 6u);
        }
        if (fl & 0x04u) { at = (uint8_t)(at + 1u); }
        if (fl & 0x08u) {
            if ((uint8_t)(at + 2u) > (uint8_t)(1u + hl)) {
                goto drop;
            }
            sid = (uint8_t)(s_rep[at + 1u] >> 4);
            key = (key ^ s_rep[at]) * 16777619ul;
            key = (key ^ s_rep[at + 1u]) * 16777619ul;
            at = (uint8_t)(at + 2u);
        }
        if (fl & 0x10u) { more = 0x40u; at = (uint8_t)(at + 3u); }
        if (fl & 0x20u) { at = (uint8_t)(at + 18u); }
        if ((fl & 0x40u) && at <= hl) { txp = s_rep[at]; }
        data = &s_rep[1u + hl];
        dlen = (uint16_t)(s_rep_len - 1u - hl);
        key ^= 0x80u;
    } else {
        if (type > 6u || kind[type] == 0xFFu || s_rep_len < 6u ||
            (type == 0x01u && s_rep_len < 12u)) {
            goto drop;
        }
        dlen = (uint16_t)((type == 0x01u) ? 0u : s_rep_len - 6u);
        evt = ext_kind[type];
        if (type == 0x01u) {
            target = &s_rep[6];             /* ADV_DIRECT_IND's TargetA */
        }
    }
    for (i = 0u; i < 6u; i++) {
        key = (key ^ adva[i]) * 16777619ul;
    }
    key = (key ^ type) * 16777619ul;
    if (s_rep_off == 0u && scan_seen(key)) {
        goto drop;
    }
    if (!s_scan_ext) {
        if (dlen > 31u || out_max < (uint16_t)(15u + dlen)) {
            goto drop;
        }
        out[0] = HCI_EVT;
        out[1] = EVT_LE_META;
        out[2] = (uint8_t)(12u + dlen);
        out[3] = LE_ADV_REPORT;
        out[4] = 1u;
        out[5] = kind[type];
        out[6] = (uint8_t)((hdr >> 6) & 1u);
        memcpy(&out[7], adva, 6u);
        out[13] = (uint8_t)dlen;
        memcpy(&out[14], data, dlen);
        out[14u + dlen] = (uint8_t)(0u - ((s_rep_info >> 16) & 0x7Fu));
        s_rep_off = 0u;
        s_rep_have = 0u;
        return (int)(15u + dlen);
    }
    /* What is left of the data, 229 octets an event: more to come, or the
     * last, cut short when the advertiser chained more behind it. */
    n = (uint16_t)(dlen - s_rep_off);
    if (n > 229u) {
        n = 229u;
        evt |= 0x20u;
    } else {
        evt |= more;
    }
    if (out_max < (uint16_t)(29u + n)) {
        goto drop;
    }
    memset(out, 0, 29u);
    out[0] = HCI_EVT;
    out[1] = EVT_LE_META;
    out[2] = (uint8_t)(26u + n);
    out[3] = LE_EXT_ADV_REPORT;
    out[4] = 1u;
    out[5] = evt;
    out[7] = (uint8_t)((hdr >> 6) & 1u);
    memcpy(&out[8], adva, 6u);
    out[14] = pri;
    out[15] = sec;
    out[16] = sid;
    out[17] = txp;
    out[18] = (uint8_t)(0u - ((s_rep_info >> 16) & 0x7Fu));
    if (target != (const uint8_t *)0) {
        out[21] = (uint8_t)((hdr >> 7) & 1u);   /* RxAdd: its type */
        memcpy(&out[22], target, 6u);
    }
    out[28] = (uint8_t)n;
    memcpy(&out[29], &data[s_rep_off], n);
    s_rep_off = (uint8_t)(s_rep_off + n);
    if ((evt & 0x20u) == 0u) {
        s_rep_off = 0u;
        s_rep_have = 0u;
    }
    return (int)(29u + n);
drop:
    s_rep_off = 0u;
    s_rep_have = 0u;
    return 0;
}

/** @brief With no slot in use and no scan, give the radio back to the M33
 *         and park the FLPR. */
static void
radio_idle(void)
{
    if (s_claimed && !slot_any() && !s_scanning) {
        tiku_radio_arch_constlat_hold(0);
        tiku_ble_adv_conn_release();
        s_claimed = 0u;
        flpr_idle();
    }
}

/** @brief LE Set Scan Enable: the FLPR's scanner on the PHYs set, until
 *         the host stops it. */
static uint8_t
scan_enable(uint8_t on)
{
    if (!on) {
        if (s_scanning) {
            (void)tiku_flpr_arch_scan(0u);
            s_scanning = 0u;
            s_rep_have = 0u;
            s_rep_off = 0u;
            radio_idle();
        }
        return ST_OK;
    }
    if (s_scanning) {
        return ST_OK;
    }
    if (radio_claim() != 0) {
        return ST_DISALLOWED;               /* the radio is someone's */
    }
    s_scanning = 1u;
    s_seen_n = 0u;
    s_scan_roll = (tiku_clock_time_t)(tiku_clock_time() + SCAN_ROLL);
    if (tiku_flpr_arch_scan(s_scan_phys) != 0) {
        s_scanning = 0u;
        radio_idle();
        return ST_UNSPECIFIED;
    }
    return ST_OK;
}

/**
 * @brief Follow the link's encryption start: the central's LL_ENC_REQ is
 *        an LTK request to the host, and both ways encrypting Encryption
 *        Change, or Key Refresh Complete for each start after the first.
 */
static void
enc_follow(void)
{
    uint8_t  e[16], rand[8], i;
    uint16_t ediv;

    if (!s_linked) {
        return;
    }
    (void)tiku_flpr_arch_link_select(s_cur);
    (void)tiku_flpr_arch_enc_central_service();  /* the central's key */
    if ((i = (uint8_t)tiku_flpr_arch_enc_fail()) != 0u) {
        e[0] = HCI_EVT;                     /* the peripheral refused */
        e[1] = EVT_ENC_CHANGE;
        e[2] = 4u;
        e[3] = i;
        e[4] = (uint8_t)(HCI_HANDLE & 0xFFu);
        e[5] = (uint8_t)(HCI_HANDLE >> 8);
        e[6] = 0x00u;
        rxq_push(e, 7u);
    }
    if (tiku_flpr_arch_enc_request(rand, &ediv)) {
        e[0] = HCI_EVT;
        e[1] = EVT_LE_META;
        e[2] = 13u;
        e[3] = LE_LTK_REQUEST;
        e[4] = (uint8_t)(HCI_HANDLE & 0xFFu);
        e[5] = (uint8_t)(HCI_HANDLE >> 8);
        for (i = 0u; i < 8u; i++) {
            e[6u + i] = rand[i];
        }
        e[14] = (uint8_t)(ediv & 0xFFu);
        e[15] = (uint8_t)(ediv >> 8);
        rxq_push(e, 16u);
    }
    if (tiku_flpr_arch_enc_on() > s_enc_seen) {
        e[0] = HCI_EVT;
        e[1] = (s_enc_seen == 0u) ? EVT_ENC_CHANGE : EVT_KEY_REFRESH;
        e[3] = ST_OK;
        e[4] = (uint8_t)(HCI_HANDLE & 0xFFu);
        e[5] = (uint8_t)(HCI_HANDLE >> 8);
        e[6] = 0x01u;                           /* AES-CCM on */
        e[2] = (s_enc_seen == 0u) ? 4u : 3u;
        rxq_push(e, (uint8_t)(3u + e[2]));
        s_enc_seen = tiku_flpr_arch_enc_on();
    }
}

/*---------------------------------------------------------------------------*/
/* THE FLPR'S JOB                                                            */
/*---------------------------------------------------------------------------*/

/** @brief Park the FLPR while the controller has no job for it, when the
 *         controller was the one to start it: parked, its core is stopped. */
static void
flpr_idle(void)
{
    if (s_flpr_ours) {
        tiku_flpr_arch_stop();
    }
}

/** @brief Work on slot @p i, here and in the FLPR's driver. */
static void
slot_use(uint8_t i)
{
    s_cur = i;
    (void)tiku_flpr_arch_link_select(i);
}

/** @brief A slot with no link and no job, or 0xFF. */
static uint8_t
slot_free(void)
{
    uint8_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (!s_slot[i].linked && !s_slot[i].initiating &&
            !s_slot[i].advertising) {
            return i;
        }
    }
    return 0xFFu;
}

/** @brief 1 while a slot holds a link or a job. */
static uint8_t
slot_any(void)
{
    uint8_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (s_slot[i].linked || s_slot[i].initiating ||
            s_slot[i].advertising) {
            return 1u;
        }
    }
    return 0u;
}

/** @brief The slot the advertiser's job (@p adv 1) or the initiator's is
 *         for, or 0xFF. */
static uint8_t
slot_job(uint8_t adv)
{
    uint8_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (adv ? s_slot[i].advertising : s_slot[i].initiating) {
            return i;
        }
    }
    return 0xFFu;
}

/**
 * @brief Take the radio for the FLPR's first job: the arbiter's claim, the
 *        static link config, the clocks held, the FLPR out of its park.
 * @return 0, or -1 when the M33's beacon or its own scan has the radio.
 */
static int
radio_claim(void)
{
    if (!s_claimed) {
        if (tiku_ble_adv_conn_claim() != 0) {
            return -1;
        }
        s_claimed = 1u;
        tiku_radio_arch_init();               /* static link config */
        NRF_RADIO_S->TIFS = 150u;
        tiku_radio_arch_constlat_hold(1);
        (void)tiku_flpr_arch_start();         /* out of its park */
    }
    return 0;
}

/** @brief End the current slot's job or link in the FLPR and free the
 *         slot; with no slot left, give the radio back to the M33 and park
 *         the FLPR. */
static void
radio_release(void)
{
    if (s_claimed) {
        (void)tiku_flpr_arch_link_select(s_cur);
        tiku_flpr_arch_conn_stop();           /* RADIO secure after the last */
        s_linked = 0u;
        s_initiating = 0u;
        s_advertising = 0u;
        radio_idle();
    }
}

/** @brief End every slot's job or link, with no report to the host. */
static void
slots_drop(void)
{
    uint8_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (s_slot[i].linked || s_slot[i].initiating ||
            s_slot[i].advertising) {
            slot_use(i);
            radio_release();
        }
    }
    slot_use(0u);
}

/**
 * @brief Hand the FLPR the host's connectable advertising for a free slot:
 *        an ADV_IND and its SCAN_RSP from the random address the host set
 *        (TxAdd 1).  It waits while the initiator's job runs.
 * @return ST_OK, or the HCI status saying why it did not start
 */
static uint8_t
adv_start(void)
{
    uint8_t adv[48], rsp[48], advlen, rsplen, i = slot_free();
    const uint8_t *own = s_adv_ext ? s_set_addr : s_addr;

    if (slot_job(1u) != 0xFFu || slot_job(0u) != 0xFFu) {
        return ST_OK;                         /* running, or after the job */
    }
    if (i == 0xFFu || radio_claim() != 0) {
        return ST_DISALLOWED;                 /* no slot, or no radio */
    }
    slot_use(i);
    if (s_adv_ext && s_ext_kind != 0u) {
        /* AUX_ADV_IND, TxAdd random: extended header 9 with the AdvMode,
         * AdvA and ADI, then the AdvData; on a data channel drawn now. */
        uint8_t ch = 0u;

        tiku_trng_arch_init();
        (void)tiku_trng_arch_read_bytes(&ch, 1);
        s_ext_pdu[0] = 0x47u;
        s_ext_pdu[1] = (uint8_t)(10u + s_ext_len);
        s_ext_pdu[3] = (uint8_t)(9u | ((s_ext_kind == 2u) ? 0x40u : 0x00u));
        s_ext_pdu[2] = s_ext_pdu[3];
        s_ext_pdu[4] = 0x09u;
        memcpy(&s_ext_pdu[5], own, 6u);
        s_ext_pdu[11] = (uint8_t)s_ext_did;
        s_ext_pdu[12] = (uint8_t)(((s_ext_did >> 8) & 0x0Fu) |
                                  (uint8_t)(s_ext_sid << 4));
        s_advertising = 1u;
        if (tiku_flpr_arch_conn_start_ext(
                s_ext_pdu, (uint32_t)EXT_DATA_AT + s_ext_len, own,
                (uint8_t)(s_ext_kind == 2u), s_ext_pri, s_ext_sec,
                (uint8_t)(ch % 37u),
                (uint16_t)(s_ext_pdu[11] |
                           ((uint16_t)s_ext_pdu[12] << 8))) != 0) {
            radio_release();
            return ST_UNSPECIFIED;
        }
        return ST_OK;
    }
    advlen = tiku_radio_arch_adv_build(adv, own, s_adv_data, s_adv_len);
    adv[0] = (uint8_t)(s_own_type ? 0x40u : 0x00u);   /* ADV_IND, TxAdd */
    rsplen = tiku_radio_arch_scanrsp_build(rsp, own, s_rsp_data, s_rsp_len);
    rsp[0] = (uint8_t)(s_own_type ? 0x44u : 0x04u);   /* SCAN_RSP */
    s_advertising = 1u;
    if (tiku_flpr_arch_conn_start(adv, advlen, rsp, rsplen, own) != 0) {
        radio_release();
        return ST_UNSPECIFIED;
    }
    return ST_OK;
}

/**
 * @brief An access address by the Core's rules (Vol 6 Part B 2.1.2): not
 *        the advertising one, no four equal octets, no run over six bits,
 *        at most 24 transitions, at least two in the top six bits.
 */
static uint32_t
init_access_address(void)
{
    uint8_t tries;

    for (tries = 0u; tries < 24u; tries++) {
        uint8_t  b[4], i, run = 1u, maxrun = 1u, trans = 0u, top = 0u;
        uint32_t aa;

        (void)tiku_trng_arch_read_bytes(b, 4);
        aa = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
             ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        if (aa == 0x8E89BED6ul ||
            (b[0] == b[1] && b[1] == b[2] && b[2] == b[3])) {
            continue;
        }
        for (i = 1u; i < 32u; i++) {
            if (((aa >> i) & 1u) == ((aa >> (i - 1u)) & 1u)) {
                run++;
                if (run > maxrun) {
                    maxrun = run;
                }
            } else {
                run = 1u;
                trans++;
                if (i >= 27u) {
                    top++;
                }
            }
        }
        if (maxrun <= 6u && trans <= 24u && top >= 2u) {
            return aa;
        }
    }
    return 0x71764129ul;                      /* a legal one, failing that */
}

/**
 * @brief LE Create Connection: hand the FLPR the peer and the CONNECT_IND
 *        to send it, from the host's random address.
 * @return ST_OK, or the HCI status saying why it did not start
 */
static uint8_t
init_start(const uint8_t *p, uint8_t phys)
{
    tiku_flpr_init_t in;
    uint8_t b[3], i = slot_free(), adv = slot_job(1u);

    if (i == 0xFFu || slot_job(0u) != 0xFFu) {
        return ST_DISALLOWED;                 /* no slot, or one under way */
    }
    if (!s_own_type && (p[12] & 1u) == 0u) {
        return ST_UNSUPPORTED;                /* random address only */
    }
    if (adv != 0xFFu) {
        /* The FLPR runs one job at a time: the advertising waits.  A
         * scan goes on; its listening gives way to the initiator's. */
        slot_use(adv);
        tiku_flpr_arch_conn_stop();
        s_advertising = 0u;
    }
    if (radio_claim() != 0) {
        return ST_DISALLOWED;
    }
    slot_use(i);
    memset(&in, 0, sizeof in);
    memcpy(in.peer, &p[6], 6u);
    in.peer_type = (uint8_t)(p[5] & 1u);
    in.own_type = 1u;
    memcpy(in.own, s_addr, 6u);
    tiku_trng_arch_init();
    in.aa = init_access_address();
    (void)tiku_trng_arch_read_bytes(b, 3);
    in.crcinit = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                 ((uint32_t)b[2] << 16);
    in.winsize = INIT_WINSIZE;
    in.winoffset = INIT_WINOFFSET;
    in.interval = (uint16_t)(p[13] | ((uint16_t)p[14] << 8));
    in.latency = (uint16_t)(p[17] | ((uint16_t)p[18] << 8));
    in.timeout = (uint16_t)(p[19] | ((uint16_t)p[20] << 8));
    memset(in.chm, 0xFF, 4u);
    in.chm[4] = 0x1Fu;
    in.hop = INIT_HOP;
    in.sca = INIT_SCA;
    in.ms = INIT_MS;
    in.phys = phys;
    s_initiating = 1u;
    if (tiku_flpr_arch_conn_init(&in) != 0) {
        radio_release();
        return ST_UNSPECIFIED;
    }
    return ST_OK;
}

/** @brief Both ACL queues emptied; the caller has interrupts masked or is
 *         the doorbell's handler. */
static void
aclq_reset(void)
{
    s_txq_head = 0u;
    s_txq_count = 0u;
    s_aclq_head = 0u;
    s_aclq_count = 0u;
}

/** @brief The ACL of every link dropped, both ways. */
static void
txq_clear(void)
{
    tiku_atomic_enter();
    aclq_reset();
    tiku_atomic_exit();
}

/**
 * @brief Move ACL between the queues and the mailbox: received fragments
 *        out while the queue has room, the host's in while the mailbox
 *        takes them.  The FLPR's doorbell calls it from its handler; the
 *        transport calls it with interrupts masked.
 *
 * A fragment of a link not yet reported up waits in the mailbox; one the
 * host queued for a link that has gone is dropped.
 */
static void
mailbox_serve(void)
{
    while (s_aclq_count < ACLQ_SLOTS && tiku_flpr_arch_conn_rx_ready()) {
        uint8_t at = (uint8_t)((s_aclq_head + s_aclq_count) % ACLQ_SLOTS);
        uint8_t link = tiku_flpr_arch_conn_rx_link(), llid = 2u;
        int n;

        if (link == 0xFFu) {
            /* A scan report: the one in hand is the host's first. */
            if (!s_scanning || s_rep_have) {
                tiku_flpr_arch_conn_rx_drop();
                continue;
            }
            s_rep_info = tiku_flpr_arch_conn_rx_info();
            n = tiku_flpr_arch_conn_recv(s_rep, sizeof s_rep, &llid);
            s_rep_len = (uint8_t)((n > 0) ? n : 0);
            s_rep_off = 0u;
            s_rep_have = (uint8_t)(n > 0);
            continue;
        }
        if (link >= TIKU_FLPR_LINKS || !s_slot[link].linked) {
            break;
        }
        n = tiku_flpr_arch_conn_recv(s_aclq[at], ACL_LEN, &llid);
        if (n <= 0) {
            break;
        }
        s_aclq_len[at] = (uint8_t)n;
        s_aclq_llid[at] = llid;
        s_aclq_link[at] = link;
        s_aclq_count++;
    }
    while (s_txq_count > 0u) {
        uint8_t link = s_txq_link[s_txq_head], was;
        int rc = -1;

        if (s_slot[link].linked) {
            was = tiku_flpr_arch_link_select(link);
            rc = tiku_flpr_arch_conn_send(s_txq[s_txq_head],
                                          s_txq_len[s_txq_head],
                                          s_txq_llid[s_txq_head]);
            (void)tiku_flpr_arch_link_select(was);
            if (rc == -2) {
                break;                        /* the slot is still full */
            }
        }
        s_txq_head = (uint8_t)((s_txq_head + 1u) % ACL_BUFS);
        s_txq_count--;
        if (rc >= 0) {
            s_acl_done[link]++;
        }
    }
}

/** @brief Drop the fragment waiting in the mailbox when it is for the
 *         current slot, whose link has ended. */
static void
mailbox_drop(void)
{
    uint8_t scrap[ACL_LEN], llid;

    tiku_atomic_enter();
    if (tiku_flpr_arch_conn_rx_ready() &&
        tiku_flpr_arch_conn_rx_link() == s_cur) {
        (void)tiku_flpr_arch_conn_recv(scrap, sizeof scrap, &llid);
    }
    tiku_atomic_exit();
}

/**
 * @brief Follow the FLPR's job in the current slot: a link made is LE
 *        Connection Complete, its end Disconnection Complete, a connect
 *        that found no peer its failure.
 */
static void
slot_follow(void)
{
    uint32_t st = tiku_flpr_arch_conn_state();
    uint8_t  ended = 0u;

    if (st == 1u && !s_linked) {
        s_enc_seen = 0u;
        s_phy_seen = tiku_flpr_arch_phy_done((uint32_t *)0);
        s_len_seen = tiku_flpr_arch_len_done((uint32_t *)0, (uint32_t *)0);
        s_cu_seen = tiku_flpr_arch_cu_done((uint32_t *)0);
        if (s_initiating) {
            s_initiating = 0u;
        } else {
            s_advertising = 0u;
            s_adv_on = 0u;                    /* a connection ends ADV_IND */
            ended = s_adv_ext;
        }
        s_linked = 1u;
        link_up_event();
        if (ended) {
            /* LE Advertising Set Terminated: set 0, by this connection. */
            uint8_t e[9] = { HCI_EVT, EVT_LE_META, 6u, 0x12u, ST_OK, 0u,
                             (uint8_t)(HCI_HANDLE & 0xFFu),
                             (uint8_t)(HCI_HANDLE >> 8), 0u };
            rxq_push(e, 9u);
        }
    } else if (st == 1u && s_linked) {
        uint32_t status;
        uint32_t seq = tiku_flpr_arch_phy_done(&status);
        uint32_t tx, rx;
        if (seq != s_phy_seen) {
            s_phy_seen = seq;
            phy_event((uint8_t)status);
        }
        seq = tiku_flpr_arch_len_done(&tx, &rx);
        if (seq != s_len_seen) {
            s_len_seen = seq;
            len_event(tx, rx);
        }
        seq = tiku_flpr_arch_cu_done(&status);
        if (seq != s_cu_seen) {
            s_cu_seen = seq;
            cu_event((uint8_t)status);
        }
    } else if (st == 2u || st == 3u) {
        mailbox_drop();
        if (s_linked) {
            s_linked = 0u;
            link_down_event(tiku_flpr_arch_conn_reason());
        } else if (s_initiating) {
            s_initiating = 0u;                /* the peer was not heard */
            link_failed_event(ST_NOT_ESTABLISHED);
        }
        radio_release();
    }
}

/**
 * @brief Follow every slot's job, and start the host's advertising again
 *        where it gave up or waited for the initiator.
 */
static void
link_follow(void)
{
    uint8_t i;

    for (i = 0u; s_claimed && i < TIKU_FLPR_LINKS; i++) {
        if (s_slot[i].linked || s_slot[i].initiating ||
            s_slot[i].advertising) {
            slot_use(i);
            slot_follow();
        }
    }
    if (s_adv_on) {
        (void)adv_start();
    }
}

/** @brief Serve the mailbox, and count back to the host each of its
 *         fragments the mailbox has taken since the last call. */
static void
acl_drain(void)
{
    uint8_t done[TIKU_FLPR_LINKS], i;

    tiku_atomic_enter();
    mailbox_serve();
    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        done[i] = s_acl_done[i];
        s_acl_done[i] = 0u;
    }
    tiku_atomic_exit();
    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (done[i] != 0u) {
            acl_completed(i, done[i]);
        }
    }
}

/*---------------------------------------------------------------------------*/
/* FROM THE HOST                                                             */
/*---------------------------------------------------------------------------*/

/** @brief Whether @p op completes with Command Status, not Complete. */
static uint8_t
cmd_uses_status(uint16_t op)
{
    switch (op) {
    case 0x0406u:                             /* Disconnect */
    case 0x041Du:                             /* Read Remote Version */
    case 0x200Du:                             /* LE Create Connection */
    case 0x2043u:                             /* LE Extended Create Conn. */
    case 0x2013u:                             /* LE Connection Update */
    case 0x2016u:                             /* LE Read Remote Features */
    case 0x2019u:                             /* LE Enable Encryption */
    case 0x2025u:                             /* LE Read Local P-256 Key */
    case 0x2026u:                             /* LE Generate DHKey */
    case 0x2032u:                             /* LE Set PHY */
    case 0x205Eu:                             /* LE Generate DHKey v2 */
        return 1u;
    default:
        return 0u;
    }
}

/** @brief LE Set Advertising Enable: start or stop the FLPR's job. */
static uint8_t
adv_enable(uint8_t on)
{
    if (!on) {
        s_adv_on = 0u;
        if (slot_job(1u) != 0xFFu) {
            slot_use(slot_job(1u));
            radio_release();
        }
        return ST_OK;
    }
    if (s_adv_type != 0x00u || !s_own_type) {
        return ST_UNSUPPORTED;                /* ADV_IND, random address */
    }
    if (slot_free() == 0xFFu) {
        return ST_DISALLOWED;                 /* every slot holds a link */
    }
    s_adv_on = 1u;
    if (adv_start() != ST_OK) {
        s_adv_on = 0u;
        return ST_DISALLOWED;
    }
    return ST_OK;
}

/** @brief Answer one HCI command: @p p is its parameters, @p n their
 *         length. */
static void
command(uint16_t op, const uint8_t *p, uint8_t n)
{
    uint8_t r[12];

    /* A command that names a link works on its slot; for a handle that is
     * no slot the case below finds its own handle check failing. */
    if (n >= 2u && (op == 0x0406u || op == 0x2013u || op == 0x2019u ||
                    op == 0x201Au || op == 0x201Bu || op == 0x2022u ||
                    op == 0x2030u || op == 0x2032u)) {
        uint16_t h = (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8));

        slot_use((h < TIKU_FLPR_LINKS) ? (uint8_t)h : s_cur);
    }
    switch (op) {
    case 0x0C03u:                             /* Reset */
        s_adv_on = 0u;
        s_adv_ext = 0u;
        s_ext_kind = 0u;
        s_ext_len = 0u;
        txq_clear();
        slots_drop();
        (void)scan_enable(0u);
        cmd_done(op, ST_OK);
        return;
    case 0x200Bu:                             /* LE Set Scan Parameters */
        if (s_scanning) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            s_scan_phys = 0x01u;              /* a legacy scan is on 1M */
            cmd_done(op, ST_OK);
        }
        return;
    case 0x200Cu:                             /* LE Set Scan Enable */
        if (n >= 2u && p[0] && !s_scanning) {
            s_scan_ext = 0u;
            s_scan_phys = 0x01u;
            s_scan_dedup = p[1];
        }
        cmd_done(op, (n >= 1u) ? scan_enable(p[0]) : ST_INVALID_PARAMS);
        return;
    case 0x2041u:                             /* LE Set Ext Scan Parameters */
        /* Own address type, filter, the PHYs to scan on (1M, Coded or
         * both) and five octets a PHY; the scan is passive and listens
         * whenever nothing else is due. */
        if (n < 8u || (p[2] == 0x05u && n < 13u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[2] != 0x01u && p[2] != 0x04u && p[2] != 0x05u) {
            cmd_done(op, ST_UNSUPPORTED);
        } else if (s_scanning) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            s_scan_phys = p[2];
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2042u:                             /* LE Set Ext Scan Enable */
        if (n < 6u) {
            cmd_done(op, ST_INVALID_PARAMS);
            return;
        }
        if (p[0] && !s_scanning) {
            s_scan_ext = 1u;
            s_scan_dedup = p[1];
        }
        cmd_done(op, scan_enable(p[0]));
        return;
    case 0x0C01u:                             /* Set Event Mask */
    case 0x2001u:                             /* LE Set Event Mask */
        cmd_done(op, ST_OK);
        return;
    case 0x1001u:                             /* Read Local Version */
        r[0] = ST_OK;
        r[1] = LL_VERSION;
        r[2] = (uint8_t)(LL_SUBVERSION & 0xFFu);
        r[3] = (uint8_t)(LL_SUBVERSION >> 8);
        r[4] = LL_VERSION;
        r[5] = (uint8_t)(LL_COMPANY & 0xFFu);
        r[6] = (uint8_t)(LL_COMPANY >> 8);
        r[7] = (uint8_t)(LL_SUBVERSION & 0xFFu);
        r[8] = (uint8_t)(LL_SUBVERSION >> 8);
        cmd_complete(op, r, 9u);
        return;
    case 0x1009u:                             /* Read BD_ADDR */
        memset(r, 0, 7u);                     /* none: the host sets a */
        cmd_complete(op, r, 7u);              /* random static address */
        return;
    case 0x2005u:                             /* LE Set Random Address */
        /* A static address (top bits 11) or a resolvable private one (01),
         * which the host makes and renews itself. */
        if (n < 6u || ((p[5] & 0xC0u) != 0xC0u && (p[5] & 0xC0u) != 0x40u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (s_adv_on) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            memcpy(s_addr, p, 6u);
            cmd_done(op, ST_OK);
        }
        return;
    case 0x1005u:                             /* Read Buffer Size */
        r[0] = ST_OK;
        r[1] = ACL_LEN;
        r[2] = 0u;
        r[3] = 0u;                            /* no SCO */
        r[4] = ACL_BUFS;
        r[5] = 0u;
        r[6] = 0u;
        r[7] = 0u;
        cmd_complete(op, r, 8u);
        return;
    case 0x2002u:                             /* LE Read Buffer Size */
        r[0] = ST_OK;
        r[1] = ACL_LEN;
        r[2] = 0u;
        r[3] = ACL_BUFS;
        cmd_complete(op, r, 4u);
        return;
    case 0x2006u:                             /* LE Set Adv Parameters */
        if (n < 15u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (s_adv_on) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            /* The least interval asked for, 0.625 ms units; the FLPR
             * adds the 0..10 ms delay to each event. */
            tiku_flpr_arch_adv_gap_us =
                (uint32_t)(p[0] | ((uint32_t)p[1] << 8)) * 625u;
            s_adv_type = p[4];
            s_own_type = (uint8_t)(p[5] & 1u);
            s_adv_ext = 0u;
            s_ext_kind = 0u;
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2036u:                             /* LE Set Ext Adv Parameters */
        /* Handle, properties (2), interval min and max (3 each), channel
         * map, own and peer address types, peer address, filter, TX power,
         * primary PHY, skip, secondary PHY, SID, scan request notify. */
        if (n < 25u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] != 0u) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (s_adv_on) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            uint16_t props = (uint16_t)(p[1] | ((uint16_t)p[2] << 8));

            tiku_flpr_arch_adv_gap_us =
                ((uint32_t)p[3] | ((uint32_t)p[4] << 8) |
                 ((uint32_t)p[5] << 16)) * 625u;
            /* The FLPR sends an ADV_IND on 1M, or extended PDUs that are
             * not scannable, their primary on 1M or Coded; any other set
             * is refused when the host enables it. */
            s_adv_type = 0xFFu;
            s_ext_kind = 0u;
            if (props == 0x0013u && p[20] == 0x01u) {
                s_adv_type = 0x00u;
            } else if (props <= 0x0001u && (p[20] == 1u || p[20] == 3u) &&
                       p[22] >= 1u && p[22] <= 3u && p[23] <= 0x0Fu) {
                s_adv_type = 0x00u;
                s_ext_kind = (uint8_t)(1u + props);
                s_ext_pri = (uint8_t)(p[20] - 1u);
                s_ext_sec = (uint8_t)(p[22] - 1u);
                s_ext_sid = p[23];
            }
            s_own_type = (uint8_t)(p[10] & 1u);
            s_adv_ext = 1u;
            r[0] = ST_OK;
            r[1] = (uint8_t)tiku_radio_arch_txpower();
            cmd_complete(op, r, 2u);
        }
        return;
    case 0x2035u:                             /* LE Set Adv Set Random Addr */
        if (n < 7u || ((p[6] & 0xC0u) != 0xC0u && (p[6] & 0xC0u) != 0x40u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] != 0u) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (s_adv_on) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            memcpy(s_set_addr, &p[1], 6u);
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2037u:                             /* LE Set Ext Advertising Data */
    case 0x2038u:                             /* LE Set Ext Scan Response */
        /* Handle, operation, fragment preference, length, data: whole in
         * one command (operation 3), as much as a legacy PDU carries, or
         * as one AUX_ADV_IND does for a set that sends those. */
        if (n < 4u || p[1] != 0x03u || (uint16_t)n < (uint16_t)(4u + p[3]) ||
            p[3] > ((op == 0x2037u && s_ext_kind != 0u) ? EXT_DATA_MAX
                                                         : 31u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] != 0u) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (op == 0x2037u && s_ext_kind != 0u) {
            memcpy(&s_ext_pdu[EXT_DATA_AT], &p[4], p[3]);
            s_ext_len = p[3];
            s_ext_did++;
            cmd_done(op, ST_OK);
        } else if (op == 0x2037u) {
            memcpy(s_adv_data, &p[4], p[3]);
            s_adv_len = p[3];
            cmd_done(op, ST_OK);
        } else {
            memcpy(s_rsp_data, &p[4], p[3]);
            s_rsp_len = p[3];
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2039u:                             /* LE Set Ext Adv Enable */
        /* Enable, the number of sets, then handle, duration (2) and
         * events a set; no set named stops them all. */
        if (n < 2u || p[1] > 1u || n < (uint8_t)(2u + 4u * p[1]) ||
            (p[0] && p[1] == 0u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[1] == 1u && p[2] != 0u) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (p[0] && (p[3] | p[4] | p[5]) != 0u) {
            cmd_done(op, ST_UNSUPPORTED);     /* it runs until stopped */
        } else {
            cmd_done(op, adv_enable(p[0]));
        }
        return;
    case 0x203Bu:                             /* LE Read Number of Adv Sets */
        r[0] = ST_OK;
        r[1] = 1u;
        cmd_complete(op, r, 2u);
        return;
    case 0x2007u:                             /* LE Read Adv TX Power */
        r[0] = ST_OK;
        r[1] = (uint8_t)tiku_radio_arch_txpower();
        cmd_complete(op, r, 2u);
        return;
    case 0x2008u:                             /* LE Set Advertising Data */
    case 0x2009u:                             /* LE Set Scan Response Data */
        if (n < 1u || p[0] > 31u || n < (uint8_t)(1u + p[0])) {
            cmd_done(op, ST_INVALID_PARAMS);
            return;
        }
        if (op == 0x2008u) {
            memcpy(s_adv_data, &p[1], p[0]);
            s_adv_len = p[0];
        } else {
            memcpy(s_rsp_data, &p[1], p[0]);
            s_rsp_len = p[0];
        }
        cmd_done(op, ST_OK);
        return;
    case 0x200Au:                             /* LE Set Advertising Enable */
        cmd_done(op, (n >= 1u) ? adv_enable(p[0]) : ST_INVALID_PARAMS);
        return;
    case 0x200Du:                             /* LE Create Connection */
        if (n < 25u) {
            cmd_status(op, ST_INVALID_PARAMS);
            return;
        }
        cmd_status(op, init_start(p, 0x01u));
        return;
    case 0x2043u:                             /* LE Extended Create Conn. */
        /* Filter, own and peer address types, peer address, the PHY to
         * look on, then its scan interval and window and the link's
         * parameters, as LE Create Connection gives them. */
        if (n < 26u) {
            cmd_status(op, ST_INVALID_PARAMS);
        } else if (p[9] != 0x01u && p[9] != 0x04u) {
            cmd_status(op, ST_UNSUPPORTED);   /* 1M, or Coded */
        } else {
            uint8_t q[25];

            memset(q, 0, sizeof q);
            q[5] = p[2];
            memcpy(&q[6], &p[3], 6u);
            q[12] = p[1];
            memcpy(&q[13], &p[14], 8u);       /* interval to timeout */
            cmd_status(op, init_start(q, p[9]));
        }
        return;
    case 0x200Eu:                             /* LE Create Connection Cancel */
        if (slot_job(0u) == 0xFFu) {
            cmd_done(op, ST_DISALLOWED);
            return;
        }
        slot_use(slot_job(0u));
        radio_release();
        cmd_done(op, ST_OK);
        link_failed_event(ST_UNKNOWN_CONN);
        return;
    case 0x2019u:                             /* LE Enable Encryption */
        if (n < 28u || !s_linked ||
            (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8)) !=
                HCI_HANDLE) {
            cmd_status(op, s_linked ? ST_INVALID_PARAMS : ST_UNKNOWN_CONN);
            return;
        }
        if (tiku_flpr_arch_enc_start(&p[2],
                                     (uint16_t)(p[10] | ((uint16_t)p[11] << 8)),
                                     &p[12]) != 0) {
            cmd_status(op, ST_DISALLOWED);    /* the peripheral's side */
            return;
        }
        cmd_status(op, ST_OK);
        return;
    case 0x201Au:                             /* LE LTK Request Reply */
    case 0x201Bu:                             /* ... Negative Reply */
        if (n < 2u || !s_linked || (op == 0x201Au && n < 18u)) {
            cmd_done(op, s_linked ? ST_INVALID_PARAMS : ST_UNKNOWN_CONN);
            return;
        }
        tiku_flpr_arch_enc_key((op == 0x201Au) ? &p[2] : (const uint8_t *)0);
        r[0] = ST_OK;
        r[1] = p[0];
        r[2] = p[1];
        cmd_complete(op, r, 3u);
        return;
    case 0x2003u:                             /* LE Read Local Features */
        memset(r, 0, 9u);
        r[1] = 0x21u;                         /* LE Encryption, data length */
        r[2] = 0x19u;                         /* 2M, Coded, ext. advertising */
        cmd_complete(op, r, 9u);
        return;
    case 0x2013u:                             /* LE Connection Update */
        /* Handle, interval min and max (1.25 ms), latency, supervision
         * timeout (10 ms), CE lengths: the least interval asked for. */
        if (n < 14u) {
            cmd_status(op, ST_INVALID_PARAMS);
        } else if (!s_linked ||
                   (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8)) !=
                       HCI_HANDLE) {
            cmd_status(op, ST_UNKNOWN_CONN);
        } else {
            uint16_t lo = (uint16_t)(p[2] | ((uint16_t)p[3] << 8));
            uint16_t hi = (uint16_t)(p[4] | ((uint16_t)p[5] << 8));
            uint16_t lat = (uint16_t)(p[6] | ((uint16_t)p[7] << 8));
            uint16_t to = (uint16_t)(p[8] | ((uint16_t)p[9] << 8));
            if (lo < 6u || hi > 3200u || lo > hi || to < 10u || to > 3200u) {
                cmd_status(op, ST_INVALID_PARAMS);
            } else {
                cmd_status(op, ST_OK);
                tiku_flpr_arch_cu_request(lo, lat, to);
            }
        }
        return;
    case 0x2022u:                             /* LE Set Data Length */
        memset(r, 0, 3u);
        if (n < 6u) {
            r[0] = ST_INVALID_PARAMS;
        } else if (!s_linked ||
                   (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8)) !=
                       HCI_HANDLE) {
            r[0] = ST_UNKNOWN_CONN;
        } else {
            uint32_t octets = (uint32_t)(p[2] | ((uint32_t)p[3] << 8));
            if (octets < 27u || octets > TIKU_FLPR_DLE_MAX_OCTETS) {
                r[0] = ST_INVALID_PARAMS;
            } else {
                tiku_flpr_arch_len_request(octets);
            }
            r[1] = p[0];
            r[2] = (uint8_t)(p[1] & 0x0Fu);
        }
        cmd_complete(op, r, 3u);
        return;
    case 0x2023u:                             /* LE Read Suggested Default */
        r[0] = ST_OK;                         /* Data Length */
        memcpy(&r[1], s_len_default, 4u);
        cmd_complete(op, r, 5u);
        return;
    case 0x2024u:                             /* LE Write Suggested Default */
        /* Kept for reading back; a link offers the most the controller
         * takes until the host asks for less on it. */
        if (n < 4u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else {
            memcpy(s_len_default, p, 4u);
            cmd_done(op, ST_OK);
        }
        return;
    case 0x202Fu:                             /* LE Read Maximum Data Length */
        r[0] = ST_OK;
        r[1] = (uint8_t)TIKU_FLPR_DLE_MAX_OCTETS;
        r[2] = 0u;
        r[3] = (uint8_t)TIKU_FLPR_DLE_MAX_TIME_CODED;
        r[4] = (uint8_t)(TIKU_FLPR_DLE_MAX_TIME_CODED >> 8);
        memcpy(&r[5], &r[1], 4u);
        cmd_complete(op, r, 9u);
        return;
    case 0x2030u:                             /* LE Read PHY */
        memset(r, 0, 5u);
        if (n < 2u || !s_linked ||
            (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8)) !=
                HCI_HANDLE) {
            r[0] = ST_UNKNOWN_CONN;
        } else {
            r[1] = p[0];
            r[2] = (uint8_t)(p[1] & 0x0Fu);
            r[3] = (uint8_t)(tiku_flpr_arch_conn_phy((uint32_t *)0) + 1u);
            r[4] = r[3];
        }
        cmd_complete(op, r, 5u);
        return;
    case 0x2031u:                             /* LE Set Default PHY */
        if (n < 3u || phy_mask(p[0], p[1], p[2]) == 0u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else {
            tiku_flpr_arch_phy_allow(phy_mask(p[0], p[1], p[2]));
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2032u:                             /* LE Set PHY */
        if (n < 7u || phy_mask(p[2], p[3], p[4]) == 0u) {
            cmd_status(op, ST_INVALID_PARAMS);
        } else if (!s_linked ||
                   (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8)) !=
                       HCI_HANDLE) {
            cmd_status(op, ST_UNKNOWN_CONN);
        } else {
            cmd_status(op, ST_OK);
            tiku_flpr_arch_phy_request(phy_mask(p[2], p[3], p[4]));
        }
        return;
    case 0x0406u:                             /* Disconnect */
        if (n < 3u || !s_linked ||
            (uint16_t)(p[0] | ((uint16_t)(p[1] & 0x0Fu) << 8)) !=
                HCI_HANDLE) {
            cmd_status(op, ST_UNKNOWN_CONN);
            return;
        }
        cmd_status(op, ST_OK);
        tiku_flpr_arch_conn_terminate(p[2]);  /* its end is reported */
        return;
    default:
        if (cmd_uses_status(op)) {
            cmd_status(op, ST_UNKNOWN_CMD);
        } else {
            cmd_done(op, ST_UNKNOWN_CMD);
        }
        return;
    }
}

/** @brief Queue one host ACL packet for the mailbox.  @return 0, or -1 for
 *         a packet the buffers offered cannot hold. */
static int
acl_from_host(const uint8_t *pkt, uint16_t len)
{
    uint16_t hdr = (uint16_t)(pkt[1] | ((uint16_t)pkt[2] << 8));
    uint16_t dlen = (uint16_t)(pkt[3] | ((uint16_t)pkt[4] << 8));
    uint8_t  pb = (uint8_t)((hdr >> 12) & 0x03u);
    uint16_t h = (uint16_t)(hdr & 0x0FFFu);
    uint8_t  at;

    if (h >= TIKU_FLPR_LINKS || !s_slot[h].linked || dlen > ACL_LEN ||
        (uint16_t)(5u + dlen) > len || s_txq_count >= ACL_BUFS) {
        return -1;
    }
    tiku_atomic_enter();
    at = (uint8_t)((s_txq_head + s_txq_count) % ACL_BUFS);
    memcpy(s_txq[at], &pkt[5], dlen);
    s_txq_link[at] = (uint8_t)h;
    s_txq_len[at] = (uint8_t)dlen;
    s_txq_llid[at] = (pb == 0x01u) ? 1u : 2u;   /* continuation : start */
    s_txq_count++;
    tiku_atomic_exit();
    acl_drain();
    return 0;
}

/*---------------------------------------------------------------------------*/
/* THE TRANSPORT                                                             */
/*---------------------------------------------------------------------------*/

/** @brief tiku_bt_transport_t send: a command answered here, or ACL. */
static int
hci_send(const uint8_t *pkt, uint16_t len)
{
    if (!s_up) {
        return TIKU_DRV_ERR_NOT_PRESENT;
    }
    if (pkt == (const uint8_t *)0 || len < 4u) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (pkt[0] == HCI_CMD && len >= (uint16_t)(4u + pkt[3])) {
        command((uint16_t)(pkt[1] | ((uint16_t)pkt[2] << 8)), &pkt[4],
                pkt[3]);
        return TIKU_DRV_OK;
    }
    if (pkt[0] == HCI_ACL && len >= 5u) {
        return (acl_from_host(pkt, len) == 0) ? TIKU_DRV_OK
                                              : TIKU_DRV_ERR_INVALID;
    }
    return TIKU_DRV_ERR_INVALID;
}

/**
 * @brief tiku_bt_transport_t recv: a queued event first, else the next
 *        received fragment in the queue, as ACL.
 */
static int
hci_recv(uint8_t *out, uint16_t out_max)
{
    uint8_t llid, link;
    int     n;

    if (out == (uint8_t *)0 || out_max < 5u) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (!s_up) {
        return 0;
    }
    link_follow();
    for (link = 0u; link < TIKU_FLPR_LINKS; link++) {
        if (s_slot[link].linked) {
            slot_use(link);
            enc_follow();
        }
    }
    acl_drain();
    if (s_rxq_count > 0u) {
        uint8_t len = s_rxq_len[s_rxq_head];

        if (len > out_max) {
            return TIKU_DRV_ERR_INVALID;      /* stays for a larger buffer */
        }
        memcpy(out, s_rxq[s_rxq_head], len);
        s_rxq_head = (uint8_t)((s_rxq_head + 1u) % RXQ_SLOTS);
        s_rxq_count--;
        return (int)len;
    }
    if (s_scanning) {
        if (TIKU_CLOCK_LT(s_scan_roll, tiku_clock_time())) {
            s_seen_n = 0u;                    /* a new round */
            s_scan_roll = (tiku_clock_time_t)(tiku_clock_time() + SCAN_ROLL);
        }
        /* The report in hand, and whatever waited behind it. */
        while (s_rep_have) {
            n = scan_event(out, out_max);
            if (!s_rep_have) {
                tiku_atomic_enter();
                mailbox_serve();
                tiku_atomic_exit();
            }
            if (n > 0) {
                return n;
            }
        }
    }
    if (s_aclq_count == 0u) {
        return 0;
    }
    n = (int)s_aclq_len[s_aclq_head];
    if ((uint16_t)(5 + n) > out_max) {
        return TIKU_DRV_ERR_INVALID;          /* stays for a larger buffer */
    }
    llid = s_aclq_llid[s_aclq_head];
    link = s_aclq_link[s_aclq_head];
    memcpy(&out[5], s_aclq[s_aclq_head], (size_t)n);
    tiku_atomic_enter();
    s_aclq_head = (uint8_t)((s_aclq_head + 1u) % ACLQ_SLOTS);
    s_aclq_count--;
    mailbox_serve();                          /* room for one that waited */
    tiku_atomic_exit();
    if (!s_slot[link].linked) {
        return 0;                             /* its link has gone */
    }
    out[0] = HCI_ACL;
    out[1] = link;
    out[2] = (uint8_t)((llid == 2u) ? 0x20u : 0x10u);   /* PB 10 : 01 */
    out[3] = (uint8_t)n;
    out[4] = 0u;
    return 5 + n;
}

static int
hci_ready(void)
{
    return s_up;
}

static const char *
hci_version(void)
{
    return "FLPR";
}

static const tiku_bt_transport_t flpr_hci_transport = {
    .send     = hci_send,
    .recv     = hci_recv,
    .is_ready = hci_ready,
    .wait     = (void (*)(uint16_t))0,
    .version  = hci_version,
};

int
tiku_bt_controller_power(uint8_t on)
{
    uint8_t addr[6];
    int rc;

    if (!on) {
        if (s_up) {
            tiku_bt_shutdown();
            (void)scan_enable(0u);
            s_adv_on = 0u;
            txq_clear();
            slots_drop();
            flpr_idle();
            s_flpr_ours = 0u;
            s_rxq_count = 0u;
            tiku_flpr_arch_bell_set((void (*)(void))0);
            s_up = 0u;
        }
        return TIKU_DRV_OK;
    }
    if (s_up) {
        return TIKU_DRV_OK;
    }
    s_flpr_ours = (uint8_t)(tiku_flpr_arch_running() == 0);
    if (tiku_flpr_arch_start() != 0 || !tiku_flpr_arch_running()) {
        s_flpr_ours = 0u;
        return TIKU_DRV_ERR_NOT_PRESENT;
    }
    memset(s_addr, 0, sizeof s_addr);
    s_adv_ext = 0u;
    s_ext_kind = 0u;
    s_ext_len = 0u;
    s_scan_ext = 0u;
    s_rxq_head = 0u;
    s_rxq_count = 0u;
    txq_clear();
    memset(s_slot, 0, sizeof s_slot);
    memset((void *)s_acl_done, 0, sizeof s_acl_done);
    slot_use(0u);
    tiku_flpr_arch_bell_set(mailbox_serve);
    s_up = 1u;
    (void)tiku_bt_register_transport(&flpr_hci_transport);
    rc = tiku_bt_init();
    if (rc == TIKU_DRV_OK && tiku_bt_addr(addr) != TIKU_DRV_OK) {
        rc = TIKU_DRV_ERR_TIMEOUT;
    }
    if (rc != TIKU_DRV_OK) {
        (void)tiku_bt_controller_power(0u);
    } else if (!s_claimed) {
        flpr_idle();                          /* until its first job */
    }
    return rc;
}
