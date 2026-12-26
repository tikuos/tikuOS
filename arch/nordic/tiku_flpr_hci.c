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
#define ST_NO_MEMORY            0x07u
#define ST_UNKNOWN_CONN         0x02u
#define ST_DISALLOWED           0x0Cu
#define ST_UNSUPPORTED          0x11u
#define ST_INVALID_PARAMS       0x12u
#define ST_UNSPECIFIED          0x1Fu
#define ST_NOT_ESTABLISHED      0x3Eu
#define ST_UNKNOWN_ADV_SET      0x42u
#define ST_TOO_LONG             0x45u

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
/* Advertising as the host set it, and what runs on the FLPR.  Set 0 is
 * the legacy commands' advertiser too, and the one set that makes a link:
 * its legacy ADV_IND and its connectable extended advertising are the
 * FLPR's job in a link slot, on while s_adv_on.  A set that is neither
 * runs on the FLPR beside the job, while its run is set. */
#define SET_LEGACY              0u      /* ADV_IND and SCAN_RSP on 1M      */
#define SET_NONCONN             1u      /* extended, not connectable       */
#define SET_CONN                2u      /* extended, connectable           */
#define SET_SCAN                3u      /* extended, scannable             */
#define SET_NONE                0xFFu   /* a kind the FLPR does not send   */
#define SET_DATA_MAX            251u    /* AdvData or response, octets     */
#define SET_CONN_MAX            245u    /* ... in one AUX_ADV_IND          */
#define SET_RSP_ONE             247u    /* ... in one AUX_SCAN_RSP         */
#define SET_SYNC_INFO           18u     /* a SyncInfo's octets             */
/* A set's data in the FLPR's pool: SET_FRONT octets for the headers of the
 * PDUs that carry it, then the data.  at is SET_NOWHERE with nothing held;
 * open is set between a first fragment and the last. */
#define SET_FRONT               32u
#define SET_NOWHERE             0xFFFFu
struct set_data {
    uint16_t at;
    uint8_t  len;
    uint8_t  open;
};
static struct {
    uint8_t  kind;                      /* a SET_ kind                     */
    uint8_t  pri, sec, sid;             /* PHYs: 0 1M, 1 2M, 2 Coded       */
    uint8_t  own_type;                  /* own address: 1 random           */
    uint8_t  run;                       /* the FLPR advertises it          */
    uint8_t  addr[6];                   /* the address the host gave it    */
    uint16_t did;                       /* a new one for each AdvData      */
    uint32_t gap_us;
    uint8_t  per_on;                    /* its periodic train is enabled   */
    uint16_t per_interval;              /* ... every 1.25 ms units; 0 none */
    uint32_t per_aa, per_crcinit;       /* ... its access address and CRC  */
                                        /* init, drawn when it is enabled  */
    struct set_data data[3];            /* AdvData, scan response, and the */
                                        /* periodic train's data           */
} s_set[TIKU_FLPR_SETS];
/* The periodic sync the host asked for: 0 none, 1 looked for, 2 held; the
 * train's SID, address type and address for its events; and whether a
 * report of it waits for a chained PDU. */
static uint8_t  s_sync, s_sync_sid, s_sync_atype, s_sync_addr[6];
static uint8_t  s_sync_pend;
static uint16_t s_pool_end;             /* the pool's first free octet     */
static uint8_t  s_adv_on;               /* the host has set 0's job on     */
/* The extended commands are in use: set 0 advertises from the address the
 * host gave the set. */
static uint8_t  s_adv_ext;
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
/* ... on these PHYs, bit 0 1M and bit 2 Coded, with TIKU_FLPR_SCAN_ACTIVE
 * and TIKU_FLPR_SCAN_RANDOM as the host set them. */
static uint8_t  s_scan_mode = 0x01u;
static uint8_t  s_scan_dedup;           /* each advertiser once a round   */
/* The scan reports that wait for the host, oldest first: each a length,
 * the info word and an advertising PDU's payload as the mailbox gave it at
 * the FLPR's doorbell.  The doorbell appends where a whole PDU still fits
 * and starts over once the queue is empty; s_rep_off is how much of the
 * oldest one's data has gone to the host. */
#define REPQ_BYTES              560u
#define REPQ_HEAD               5u
static uint8_t  s_repq[REPQ_BYTES];
static volatile uint16_t s_repq_at, s_repq_end;
static uint8_t  s_rep_off;
#define s_rep_have              (s_repq_at != s_repq_end)
/* A report was let go of unqueued: bit 0 a scan's, bit 1 the periodic
 * train's.  The next chained PDU of that kind is queued as one with a PDU
 * of its chain lost. */
static uint8_t  s_rep_gap;
/* A chained report under way: the first 29 octets of the event its last
 * piece went in, while the advertiser's next PDU is awaited, and until
 * when. */
#define SCAN_CHAIN_WAIT         (TIKU_CLOCK_SECOND / 2u)
static uint8_t  s_pend[29];
static uint8_t  s_pend_on;
static tiku_clock_time_t s_pend_until;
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
static uint32_t init_access_address(void);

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

/** @brief Let go of the oldest report. */
static void
rep_pop(void)
{
    s_rep_off = 0u;
    s_repq_at = (uint16_t)(s_repq_at + REPQ_HEAD + s_repq[s_repq_at]);
}

/** @brief Every report and the chained scan report under way let go of;
 *         a periodic report under way then has a PDU lost.  The caller has
 *         interrupts masked or the scanner is off. */
static void
rep_clear(void)
{
    s_repq_at = 0u;
    s_repq_end = 0u;
    s_rep_off = 0u;
    s_pend_on = 0u;
    s_rep_gap = (uint8_t)(s_sync_pend ? 2u : 0u);
}

/**
 * @brief The event that ends the chained report under way short, in
 *        @p out: its first 29 octets with the data status "truncated" and
 *        no data.
 * @return The event's length, or 0
 */
static int
pend_cut(uint8_t *out, uint16_t out_max)
{
    s_pend_on = 0u;
    if (out_max < 29u) {
        return 0;
    }
    memcpy(out, s_pend, 29u);
    out[2] = 26u;
    out[5] = (uint8_t)((out[5] & 0x9Fu) | 0x40u);
    out[28] = 0u;
    return 29;
}

/**
 * @brief The oldest report as an HCI event in @p out: LE Advertising
 *        Report for a legacy scan, else LE Extended Advertising Report,
 *        229 octets of data an event.
 *
 * A PDU with an AuxPtr leaves its report open for the AUX_CHAIN_IND that
 * continues it; a report that begins meanwhile first ends that one as
 * truncated.  One the host is not to have, or has had, makes no event.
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
    static const uint8_t ext_kind[7] = { 0x13u, 0x15u, 0x10u, 0xFFu, 0x1Au,
                                         0xFFu, 0x12u };
    const uint8_t *rep = &s_repq[s_repq_at + REPQ_HEAD];
    const uint8_t *adva = rep, *data = &rep[6];
    const uint8_t *target = (const uint8_t *)0;
    uint8_t  rep_len = s_repq[s_repq_at];
    uint32_t info, key = 2166136261ul;
    uint8_t  hdr, type, pri, sec;
    uint8_t  sid = 0xFFu, txp = 0x7Fu, evt, more = 0u, last = 1u;
    uint16_t dlen, n, per = 0u;
    uint8_t  i;

    memcpy(&info, &s_repq[s_repq_at + 1u], 4u);
    hdr = (uint8_t)info;
    type = (uint8_t)(hdr & 0x0Fu);
    pri = (uint8_t)(((info >> 8) & 3u) + 1u);
    sec = (uint8_t)((info >> 10) & 3u);
    sec = (uint8_t)((sec == 3u) ? 0u : sec + 1u);
    if ((info & TIKU_FLPR_REP_SYNC) != 0u) {
        /* A PDU of the periodic train in sync, as LE Periodic Advertising
         * Report: sync handle 0, no TX power, the RSSI, no CTE, the data
         * status and up to 229 octets of the data behind its extended
         * header.  One that begins while a chained report is open, or
         * with a PDU of its chain lost, first ends that one as truncated. */
        uint8_t hl = (uint8_t)((rep_len != 0u) ? (rep[0] & 0x3Fu) : 0u);
        uint8_t chain = (uint8_t)((info & TIKU_FLPR_REP_CHAIN) != 0u);
        uint8_t cut = (uint8_t)(s_sync_pend && s_rep_off == 0u &&
            (!chain || (info & TIKU_FLPR_REP_GAP) != 0u));

        if (s_sync != 2u || out_max < 11u || rep_len == 0u ||
            hl >= rep_len || (chain && !s_sync_pend)) {
            s_sync_pend = 0u;
            rep_pop();
            return 0;
        }
        more = (uint8_t)(hl >= 1u && (rep[1] & 0x10u) != 0u);
        dlen = (uint16_t)(rep_len - 1u - hl);
        n = (uint16_t)(cut ? 0u : (uint16_t)(dlen - s_rep_off));
        if (n > 229u) {
            n = 229u;
            last = 0u;
        }
        if (out_max < (uint16_t)(11u + n)) {
            s_sync_pend = 0u;
            rep_pop();
            return 0;
        }
        out[0] = HCI_EVT;
        out[1] = EVT_LE_META;
        out[2] = (uint8_t)(8u + n);
        out[3] = 0x0Fu;
        out[4] = 0u;
        out[5] = 0u;
        out[6] = 0x7Fu;
        out[7] = (uint8_t)(0u - ((info >> 16) & 0x7Fu));
        out[8] = 0xFFu;
        out[9] = (uint8_t)(cut ? 2u : (!last || more) ? 1u : 0u);
        out[10] = (uint8_t)n;
        memcpy(&out[11], &rep[1u + hl + s_rep_off], n);
        if (cut) {
            s_sync_pend = 0u;
            if (chain) {
                rep_pop();                  /* what is left of it goes too */
            }
        } else if (!last) {
            s_rep_off = (uint8_t)(s_rep_off + n);
        } else {
            s_sync_pend = more;
            rep_pop();
        }
        return (int)(11u + n);
    }
    if ((info & TIKU_FLPR_REP_CHAIN) != 0u) {
        /* AUX_CHAIN_IND: the extended header's length, then the flags with
         * an AuxPtr's when another follows; its data continues the report
         * under way. */
        uint8_t hl = (uint8_t)((rep_len != 0u) ? (rep[0] & 0x3Fu) : 0u);

        if (!s_pend_on) {
            goto drop;
        }
        if ((info & TIKU_FLPR_REP_GAP) != 0u || rep_len == 0u ||
            hl >= rep_len) {
            rep_pop();
            return pend_cut(out, out_max);
        }
        more = (uint8_t)(hl >= 1u && (rep[1] & 0x10u) != 0u);
        data = &rep[1u + hl];
        dlen = (uint16_t)(rep_len - 1u - hl);
        if (out_max < 29u) {
            goto drop;
        }
        memcpy(out, s_pend, 29u);
        goto pieces;
    }
    if (s_pend_on && s_rep_off == 0u) {
        return pend_cut(out, out_max);      /* its chain did not come */
    }
    if (type == 0x07u) {
        /* Extended header: its length and the AdvMode, the flags, then
         * AdvA, TargetA, CTEInfo, ADI, AuxPtr, SyncInfo and TxPower as
         * flagged; the AdvData follows the header. */
        uint8_t hl = (uint8_t)(rep[0] & 0x3Fu), fl = rep[1], at = 2u;

        if (!s_scan_ext || rep_len < 8u || hl < 7u || hl >= rep_len ||
            (fl & 0x01u) == 0u) {
            goto drop;                      /* no AdvA: not reported */
        }
        adva = &rep[2];
        at = 8u;
        evt = (uint8_t)(rep[0] >> 6);       /* connectable 1, scannable 2 */
        if (evt > 2u) {
            goto drop;
        }
        if ((info & TIKU_FLPR_REP_RSP) != 0u) {
            evt = 0x0Au;                    /* a scannable set's response */
        }
        if (fl & 0x02u) {
            if (hl < 13u) {
                goto drop;
            }
            evt |= 0x04u;                   /* directed, to TargetA */
            target = &rep[at];
            at = (uint8_t)(at + 6u);
        }
        if (fl & 0x04u) { at = (uint8_t)(at + 1u); }
        if (fl & 0x08u) {
            if ((uint8_t)(at + 2u) > (uint8_t)(1u + hl)) {
                goto drop;
            }
            sid = (uint8_t)(rep[at + 1u] >> 4);
            key = (key ^ rep[at]) * 16777619ul;
            key = (key ^ rep[at + 1u]) * 16777619ul;
            at = (uint8_t)(at + 2u);
        }
        if (fl & 0x10u) { more = 1u; at = (uint8_t)(at + 3u); }
        if (fl & 0x20u) {
            /* SyncInfo: the train's interval is its third octet on. */
            if ((uint8_t)(at + 18u) <= (uint8_t)(1u + hl)) {
                per = (uint16_t)(rep[at + 2u] | ((uint16_t)rep[at + 3u] << 8));
            }
            at = (uint8_t)(at + 18u);
        }
        if ((fl & 0x40u) && at <= hl) { txp = rep[at]; }
        if ((info & TIKU_FLPR_REP_SID_OK) != 0u) {
            sid = (uint8_t)((info >> 24) & 0x0Fu);
        }
        data = &rep[1u + hl];
        dlen = (uint16_t)(rep_len - 1u - hl);
        key ^= 0x80u;
    } else {
        if (type > 6u || kind[type] == 0xFFu || rep_len < 6u ||
            (type == 0x01u && rep_len < 12u)) {
            goto drop;
        }
        dlen = (uint16_t)((type == 0x01u) ? 0u : rep_len - 6u);
        evt = ext_kind[type];
        if (type == 0x04u && (info & TIKU_FLPR_REP_CONN) != 0u) {
            evt = 0x1Bu;                    /* an ADV_IND's response */
        }
        if (type == 0x01u) {
            target = &rep[6];               /* ADV_DIRECT_IND's TargetA */
        }
    }
    for (i = 0u; i < 6u; i++) {
        key = (key ^ adva[i]) * 16777619ul;
    }
    key = (key ^ type ^ ((info & TIKU_FLPR_REP_RSP) ? 0x20u : 0u)) *
          16777619ul;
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
        out[14u + dlen] = (uint8_t)(0u - ((info >> 16) & 0x7Fu));
        rep_pop();
        return (int)(15u + dlen);
    }
    if (out_max < 29u) {
        goto drop;
    }
    memset(out, 0, 29u);
    out[0] = HCI_EVT;
    out[1] = EVT_LE_META;
    out[3] = LE_EXT_ADV_REPORT;
    out[4] = 1u;
    out[5] = evt;
    out[7] = (uint8_t)((hdr >> 6) & 1u);
    memcpy(&out[8], adva, 6u);
    out[14] = pri;
    out[15] = sec;
    out[16] = sid;
    out[17] = txp;
    out[19] = (uint8_t)per;
    out[20] = (uint8_t)(per >> 8);
    if (target != (const uint8_t *)0) {
        out[21] = (uint8_t)((hdr >> 7) & 1u);   /* RxAdd: its type */
        memcpy(&out[22], target, 6u);
    }
pieces:
    /* What is left of the data, 229 octets an event: more to come while
     * some is left or the advertiser chained another PDU behind it. */
    n = (uint16_t)(dlen - s_rep_off);
    if (n > 229u) {
        n = 229u;
        last = 0u;
    }
    if (out_max < (uint16_t)(29u + n)) {
        goto drop;
    }
    out[2] = (uint8_t)(26u + n);
    out[5] = (uint8_t)((out[5] & 0x9Fu) | ((!last || more) ? 0x20u : 0x00u));
    out[18] = (uint8_t)(0u - ((info >> 16) & 0x7Fu));
    out[28] = (uint8_t)n;
    memcpy(&out[29], &data[s_rep_off], n);
    if (!last) {
        s_rep_off = (uint8_t)(s_rep_off + n);
        return (int)(29u + n);
    }
    s_pend_on = more;
    if (more) {
        memcpy(s_pend, out, 29u);
        s_pend_until = (tiku_clock_time_t)(tiku_clock_time() +
                                           SCAN_CHAIN_WAIT);
    }
    rep_pop();
    return (int)(29u + n);
drop:
    s_pend_on = 0u;
    rep_pop();
    return 0;
}

/** @brief With no slot in use, no scan, no set running and no sync, give
 *         the radio back to the M33 and park the FLPR. */
static void
radio_idle(void)
{
    uint8_t i, run = 0u;

    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        run |= s_set[i].run;
    }
    if (s_claimed && !slot_any() && !s_scanning && !run && !s_sync) {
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
    uint8_t i, any;

    if (!on) {
        if (s_scanning) {
            (void)tiku_flpr_arch_scan(0u, (const uint8_t *)0);
            s_scanning = 0u;
            tiku_atomic_enter();
            rep_clear();
            tiku_atomic_exit();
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
    tiku_atomic_enter();
    rep_clear();
    tiku_atomic_exit();
    /* Requests go from the host's random address: with none set, or a
     * public one asked for, the scan is passive. */
    for (i = 0u, any = 0u; i < 6u; i++) {
        any |= s_addr[i];
    }
    if (tiku_flpr_arch_scan(
            (uint8_t)((any && (s_scan_mode & TIKU_FLPR_SCAN_RANDOM))
                          ? s_scan_mode
                          : (s_scan_mode & ~TIKU_FLPR_SCAN_ACTIVE)),
            s_addr) != 0) {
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

/** @brief The octets of @p d in the pool, or its end with none. */
static uint8_t *
set_bytes(const struct set_data *d)
{
    return tiku_flpr_arch_pool() +
           ((d->at == SET_NOWHERE) ? 0u : d->at + SET_FRONT);
}

/** @brief Let go of what @p d holds in the pool, the data behind it moved
 *         down over it; nothing that sends from the pool may run. */
static void
set_data_free(struct set_data *d)
{
    uint8_t *pool = tiku_flpr_arch_pool();
    uint16_t size = (uint16_t)(SET_FRONT + d->len), at = d->at;
    uint8_t  i, k;

    d->len = 0u;
    d->open = 0u;
    if (at == SET_NOWHERE) {
        return;
    }
    d->at = SET_NOWHERE;
    memmove(&pool[at], &pool[at + size], (size_t)(s_pool_end - at - size));
    s_pool_end = (uint16_t)(s_pool_end - size);
    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        for (k = 0u; k < 3u; k++) {
            if (s_set[i].data[k].at != SET_NOWHERE &&
                s_set[i].data[k].at > at) {
                s_set[i].data[k].at = (uint16_t)(s_set[i].data[k].at - size);
            }
        }
    }
}

/**
 * @brief Put @p len octets at @p src behind what @p d holds in the pool,
 *        which is the pool's last or nothing; nothing that sends from the
 *        pool may run.
 * @return 0; -1 when the pool or the data's SET_DATA_MAX has no room, -2
 *         when other data was put behind what @p d holds; @p d then holds
 *         nothing
 */
static int
set_data_add(struct set_data *d, const uint8_t *src, uint8_t len)
{
    uint16_t need = (uint16_t)(len + ((d->at == SET_NOWHERE) ? SET_FRONT
                                                              : 0u));

    if (d->at != SET_NOWHERE &&
        (uint16_t)(d->at + SET_FRONT + d->len) != s_pool_end) {
        set_data_free(d);
        return -2;
    }
    if ((uint16_t)(d->len + len) > SET_DATA_MAX ||
        (uint32_t)s_pool_end + need > TIKU_FLPR_POOL_BYTES) {
        set_data_free(d);
        return -1;
    }
    if (d->at == SET_NOWHERE) {
        d->at = s_pool_end;
    }
    if (len != 0u) {
        memcpy(&tiku_flpr_arch_pool()[s_pool_end + need - len], src, len);
    }
    s_pool_end = (uint16_t)(s_pool_end + need);
    d->len = (uint8_t)(d->len + len);
    return 0;
}

/** @brief Microseconds on air of a PDU with @p len payload octets on
 *         @p phy: 0 1M, 1 2M, 2 Coded S8. */
static uint32_t
air_us(uint8_t phy, uint32_t len)
{
    return (phy == 2u) ? 720u + 64u * len
                       : (phy == 1u) ? 4u * (len + 11u) : 8u * (len + 10u);
}

/**
 * @brief Write, before the data of @p d in the pool, the headers of the
 *        extended PDUs that carry it: one PDU while the data fits beside
 *        @p head, else that PDU with no data and an AuxPtr to an
 *        AUX_CHAIN_IND with all of it.
 *
 * @param head  The first PDU's extended header after its length octet:
 *              the flags and the fields they name
 * @param hn    Octets at @p head
 * @param mode  The first PDU's AdvMode: 0, 1 connectable, 2 scannable
 * @param one   Data octets the first PDU carries at most
 * @param adi   The ADI a chained PDU repeats, or 0x10000 for none
 * @param set   The set, for its address type, PHY and channel
 * @return Where the first PDU starts in the pool
 */
static uint16_t
set_pdus(const struct set_data *d, const uint8_t *head, uint8_t hn,
         uint8_t mode, uint8_t one, uint32_t adi, uint8_t set)
{
    uint8_t *data = set_bytes(d), *b;
    uint8_t  s0 = (uint8_t)(0x07u | (s_set[set].own_type ? 0x40u : 0x00u));
    uint8_t  sec = s_set[set].sec;
    uint8_t  cn = (uint8_t)((adi <= 0xFFFFu) ? 4u : 1u), an = 0u;
    uint32_t off;

    if (d->len > one) {
        /* The chained PDU: its ADI when the first has one, then the data;
         * the first PDU gains an AuxPtr and carries none. */
        b = data - cn - 3u;
        b[0] = 0x07u;
        b[1] = (uint8_t)(cn + d->len);
        b[3] = (uint8_t)(cn - 1u);
        b[2] = b[3];
        if (cn == 4u) {
            b[4] = 0x08u;
            b[5] = (uint8_t)adi;
            b[6] = (uint8_t)(adi >> 8);
        }
        data = b;
        an = 3u;
    }
    b = data - an - hn - 4u;
    b[0] = s0;
    b[1] = (uint8_t)(1u + hn + an + ((an != 0u) ? 0u : d->len));
    b[3] = (uint8_t)((hn + an) | (uint8_t)(mode << 6));
    b[2] = b[3];
    if (hn != 0u) {
        memcpy(&b[4], head, hn);
    }
    if (an != 0u) {
        /* AuxPtr: another data channel, 30 us units from this PDU's start
         * to past its end and T_MAFS, on the same PHY. */
        off = (air_us(sec, b[1]) + 300u + 59u) / 30u;
        b[4] |= 0x10u;
        b[4u + hn] = (uint8_t)((s_set[set].sid * 7u + 11u + set) % 37u);
        b[5u + hn] = (uint8_t)off;
        b[6u + hn] = (uint8_t)((off >> 8) | (uint8_t)(sec << 5));
    }
    return (uint16_t)(b - tiku_flpr_arch_pool());
}

/**
 * @brief Write set @p i's AUX_ADV_IND into the pool, before its AdvData:
 *        extended header with the AdvMode, AdvA and ADI, and for a set
 *        with a periodic train the SyncInfo @p sync.
 * @param adi   Where its ADI goes
 * @param sync  SET_SYNC_INFO octets, or NULL
 * @return Where the PDU starts in the pool, or SET_NOWHERE when the pool
 *         has no room for it
 */
static uint16_t
set_adv_pdu(uint8_t i, uint16_t *adi, const uint8_t *sync)
{
    struct set_data *d = &s_set[i].data[0];
    uint8_t head[9u + SET_SYNC_INFO], hn = 9u;

    if (d->at == SET_NOWHERE && set_data_add(d, (const uint8_t *)0, 0u) != 0) {
        return SET_NOWHERE;
    }
    *adi = (uint16_t)((s_set[i].did & 0x0FFFu) |
                      ((uint16_t)s_set[i].sid << 12));
    head[0] = 0x09u;
    memcpy(&head[1], s_set[i].addr, 6u);
    head[7] = (uint8_t)*adi;
    head[8] = (uint8_t)(*adi >> 8);
    if (sync != (const uint8_t *)0) {
        head[0] = 0x29u;
        memcpy(&head[9], sync, SET_SYNC_INFO);
        hn = (uint8_t)(9u + SET_SYNC_INFO);
    }
    return set_pdus(d, head, hn,
                    (uint8_t)((s_set[i].kind == SET_SCAN) ? 2u :
                              (s_set[i].kind == SET_CONN) ? 1u : 0u),
                    (uint8_t)(SET_CONN_MAX + 9u - hn), *adi, i);
}

/** @brief A data channel drawn for a set's AUX_ADV_IND. */
static uint8_t
set_channel(void)
{
    uint8_t ch = 0u;

    tiku_trng_arch_init();
    (void)tiku_trng_arch_read_bytes(&ch, 1);
    return (uint8_t)(ch % 37u);
}

/**
 * @brief Hand set @p i to the FLPR, to run beside the job: extended
 *        advertising that is not connectable, or scannable with its
 *        response.  A set that runs is handed over again, its PDUs written
 *        anew, under the pool's hold.
 * @return ST_OK, or the HCI status saying why it was not handed over
 */
static uint8_t
set_start(uint8_t i)
{
    tiku_flpr_set_t in;
    uint8_t head[7], was = s_set[i].run;

    if (s_set[i].data[0].open || s_set[i].data[1].open ||
        (s_set[i].per_on && s_set[i].data[2].open) ||
        (s_set[i].kind == SET_SCAN &&
         (s_set[i].data[0].len != 0u || s_set[i].data[1].len == 0u))) {
        return ST_DISALLOWED;                 /* data missing, or half set */
    }
    memset(&in, 0, sizeof in);
    if (s_set[i].per_on && s_set[i].kind == SET_NONCONN) {
        /* The periodic train: its AUX_SYNC_IND, an extended header of no
         * fields before the data; and the SyncInfo that leads to it, with
         * the offset and the event counter left to the FLPR: the
         * interval, every data channel with this clock's accuracy, the
         * access address and the CRC init. */
        struct set_data *d = &s_set[i].data[2];
        uint8_t sync[SET_SYNC_INFO];

        if (s_set[i].data[0].len > SET_CONN_MAX - SET_SYNC_INFO) {
            return ST_TOO_LONG;               /* no room beside a SyncInfo */
        }
        if (d->at == SET_NOWHERE &&
            set_data_add(d, (const uint8_t *)0, 0u) != 0) {
            return ST_NO_MEMORY;
        }
        in.per_at = set_pdus(d, (const uint8_t *)0, 0u, 0u, 254u, 0x10000ul,
                             i);
        tiku_flpr_arch_pool()[in.per_at] = 0x07u;
        in.per_interval = s_set[i].per_interval;
        in.per_aa = s_set[i].per_aa;
        in.per_crcinit = s_set[i].per_crcinit;
        memset(sync, 0xFF, sizeof sync);
        sync[0] = 0u;
        sync[1] = 0u;
        sync[2] = (uint8_t)in.per_interval;
        sync[3] = (uint8_t)(in.per_interval >> 8);
        sync[8] = (uint8_t)(0x1Fu | (INIT_SCA << 5));
        memcpy(&sync[9], &in.per_aa, 4u);
        memcpy(&sync[13], &in.per_crcinit, 3u);
        in.adv_at = set_adv_pdu(i, &in.adi, sync);
    } else {
        in.adv_at = set_adv_pdu(i, &in.adi, (const uint8_t *)0);
    }
    if (in.adv_at == SET_NOWHERE) {
        return ST_NO_MEMORY;
    }
    if (s_set[i].kind == SET_SCAN) {
        /* AUX_SCAN_RSP: extended header with AdvA, then the data. */
        head[0] = 0x01u;
        memcpy(&head[1], s_set[i].addr, 6u);
        in.rsp_at = set_pdus(&s_set[i].data[1], head, 7u, 0u, SET_RSP_ONE,
                             0x10000ul, i);
    }
    if (radio_claim() != 0) {
        return ST_DISALLOWED;                 /* the radio is someone's */
    }
    in.kind = s_set[i].kind;
    in.pri_phy = s_set[i].pri;
    in.sec_phy = s_set[i].sec;
    in.aux_ch = set_channel();
    in.gap_us = s_set[i].gap_us;
    memcpy(in.addr, s_set[i].addr, 6u);
    s_set[i].run = 1u;
    if (tiku_flpr_arch_set(i, &in) != 0) {
        s_set[i].run = was;
        radio_idle();
        return ST_UNSPECIFIED;
    }
    return ST_OK;
}

/** @brief Start set @p i on the FLPR, unless it runs.
 *  @return ST_OK, or the HCI status saying why it did not start */
static uint8_t
set_run(uint8_t i)
{
    return s_set[i].run ? ST_OK : set_start(i);
}

/** @brief Stop set @p i on the FLPR; with nothing else left, give the
 *         radio back. */
static void
set_stop(uint8_t i)
{
    tiku_flpr_set_t off;

    if (s_set[i].run) {
        memset(&off, 0, sizeof off);
        (void)tiku_flpr_arch_set(i, &off);
        s_set[i].run = 0u;
        radio_idle();
    }
}

/** @brief 1 when set @p i holds data in the pool behind offset @p from. */
static uint8_t
set_behind(uint8_t i, uint16_t from)
{
    uint8_t k;

    for (k = 0u; k < 3u; k++) {
        if (s_set[i].data[k].at != SET_NOWHERE && s_set[i].data[k].at > from) {
            return 1u;
        }
    }
    return 0u;
}

/**
 * @brief Keep the FLPR from sending the part of the pool that is about to
 *        change: the data of set @p set, and the data behind offset
 *        @p from, which moves.  The sets that run are held, their periodic
 *        trains keeping their time; set 0's connectable extended
 *        advertising, while it is still a job, is stopped.
 * @param set   The set whose data changes, or TIKU_FLPR_SETS for none
 * @param from  The offset data moves behind; SET_NOWHERE when none moves
 * @return The sets to hand over again, a bit each, for sets_resume()
 */
static uint8_t
sets_pause(uint8_t set, uint16_t from)
{
    uint8_t i, was = 0u;

    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        if (s_set[i].run && (i == set || set_behind(i, from))) {
            was |= (uint8_t)(1u << i);
        }
    }
    if (was != 0u && tiku_flpr_arch_pool_hold(1u) != 0) {
        /* No hold: they stop, and start again. */
        for (i = 0u; i < TIKU_FLPR_SETS; i++) {
            if ((was & (1u << i)) != 0u) {
                set_stop(i);
            }
        }
    }
    if (s_set[0].kind == SET_CONN && slot_job(1u) != 0xFFu &&
        (set == 0u || set_behind(0u, from))) {
        slot_use(slot_job(1u));
        if (tiku_flpr_arch_conn_state() != 1u) {
            radio_release();                  /* link_follow() restarts it */
        }
    }
    return was;
}

/**
 * @brief Hand the sets sets_pause() held to the FLPR again, with their
 *        PDUs as the pool now has them, and end the hold.
 * @return ST_OK, or the status of a set its data no longer lets run, which
 *         is then off
 */
static uint8_t
sets_resume(uint8_t was)
{
    uint8_t i, st = ST_OK, one;

    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        if ((was & (1u << i)) != 0u) {
            one = set_start(i);
            if (one != ST_OK) {
                set_stop(i);
                st = one;
            }
        }
    }
    if (was != 0u) {
        (void)tiku_flpr_arch_pool_hold(0u);
    }
    return st;
}

/** @brief The octets of AdvData (@p rsp 0) or scan response set @p i sends
 *         at most, as it is set up. */
static uint8_t
set_room(uint8_t i, uint8_t rsp)
{
    switch (s_set[i].kind) {
    case SET_LEGACY:
        return 31u;
    case SET_CONN:
        return SET_CONN_MAX;
    case SET_SCAN:
        return (uint8_t)(rsp ? SET_DATA_MAX : 0u);
    default:
        return (uint8_t)(s_set[i].per_on ? SET_CONN_MAX - SET_SYNC_INFO
                                         : SET_DATA_MAX);
    }
}

/**
 * @brief Hand the FLPR set 0's connectable advertising for a free slot: an
 *        ADV_IND and its SCAN_RSP, or extended PDUs, from the address the
 *        host set (TxAdd 1).  It waits while the initiator's job runs.
 * @return ST_OK, or the HCI status saying why it did not start
 */
static uint8_t
adv_start(void)
{
    uint8_t adv[48], rsp[48], advlen, rsplen, i = slot_free();
    const uint8_t *own = s_adv_ext ? s_set[0].addr : s_addr;
    uint16_t at, adi;

    if (slot_job(1u) != 0xFFu || slot_job(0u) != 0xFFu) {
        return ST_OK;                         /* running, or after the job */
    }
    if (i == 0xFFu || radio_claim() != 0) {
        return ST_DISALLOWED;                 /* no slot, or no radio */
    }
    slot_use(i);
    if (s_set[0].kind == SET_CONN) {
        at = set_adv_pdu(0u, &adi, (const uint8_t *)0);
        s_advertising = 1u;
        if (at == SET_NOWHERE ||
            tiku_flpr_arch_conn_start_ext(at, own, s_set[0].pri,
                                          s_set[0].sec, set_channel(),
                                          adi) != 0) {
            radio_release();
            return ST_UNSPECIFIED;
        }
        return ST_OK;
    }
    advlen = tiku_radio_arch_adv_build(adv, own, set_bytes(&s_set[0].data[0]),
                                       s_set[0].data[0].len);
    adv[0] = (uint8_t)(s_set[0].own_type ? 0x40u : 0x00u); /* ADV_IND, TxAdd */
    rsplen = tiku_radio_arch_scanrsp_build(rsp, own,
                                           set_bytes(&s_set[0].data[1]),
                                           s_set[0].data[1].len);
    rsp[0] = (uint8_t)(s_set[0].own_type ? 0x44u : 0x04u);  /* SCAN_RSP */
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
    if (!s_set[0].own_type && (p[12] & 1u) == 0u) {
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
            /* A scan report, behind those that wait where a whole PDU's
             * fits; the queue starts over once it is empty. */
            uint16_t end = s_repq_end;
            uint32_t info = tiku_flpr_arch_conn_rx_info();

            if (s_repq_at == end) {
                s_repq_at = 0u;
                s_repq_end = 0u;
                end = 0u;
            }
            uint8_t  kind = (uint8_t)((info & TIKU_FLPR_REP_SYNC) ? 2u : 1u);

            if (!(s_scanning || (s_sync && kind == 2u)) ||
                end + REPQ_HEAD + 255u > REPQ_BYTES) {
                s_rep_gap |= kind;
                tiku_flpr_arch_conn_rx_drop();
                continue;
            }
            if ((info & TIKU_FLPR_REP_CHAIN) != 0u && (s_rep_gap & kind)) {
                info |= TIKU_FLPR_REP_GAP;
            }
            s_rep_gap &= (uint8_t)~kind;
            n = tiku_flpr_arch_conn_recv(&s_repq[end + REPQ_HEAD], 255u,
                                         &llid);
            if (n > 0) {
                s_repq[end] = (uint8_t)n;
                memcpy(&s_repq[end + 1u], &info, 4u);
                s_repq_end = (uint16_t)(end + REPQ_HEAD + (uint16_t)n);
            }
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
            s_adv_on = 0u;                    /* a connection ends set 0 */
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
    case 0x2044u:                             /* LE Periodic Adv. Create Sync */
    case 0x205Eu:                             /* LE Generate DHKey v2 */
        return 1u;
    default:
        return 0u;
    }
}

/** @brief 1 while the host has set @p i on. */
static uint8_t
set_on(uint8_t i)
{
    return (uint8_t)(s_set[i].run || (i == 0u && s_adv_on));
}

/** @brief Set @p i as one never set: no kind the FLPR sends, and no data
 *         held. */
static void
set_blank(uint8_t i)
{
    memset(&s_set[i], 0, sizeof s_set[i]);
    s_set[i].kind = SET_NONE;
    s_set[i].data[0].at = SET_NOWHERE;
    s_set[i].data[1].at = SET_NOWHERE;
    s_set[i].data[2].at = SET_NOWHERE;
}

/** @brief Set @p i, which is off, removed with its data. */
static void
set_clear(uint8_t i)
{
    set_data_free(&s_set[i].data[0]);
    set_data_free(&s_set[i].data[1]);
    set_data_free(&s_set[i].data[2]);
    set_blank(i);
}

/** @brief End the periodic sync, looked for or held, on the FLPR; with
 *         nothing else left, give the radio back. */
static void
sync_stop(void)
{
    tiku_flpr_sync_t off;

    if (s_sync) {
        memset(&off, 0, sizeof off);
        (void)tiku_flpr_arch_sync(&off);
        s_sync = 0u;
        s_sync_pend = 0u;
        radio_idle();
    }
}

/**
 * @brief LE Periodic Advertising Sync Established, with @p status, for the
 *        train asked for: sync handle 0, its SID and address, and the PHY,
 *        interval and clock accuracy the FLPR found.
 */
static void
sync_event(uint8_t status)
{
    uint8_t  e[19], phy = 0u, sca = 0u;
    uint16_t interval = 0u;

    (void)tiku_flpr_arch_sync_state(&phy, &interval, &sca);
    memset(e, 0, sizeof e);
    e[0] = HCI_EVT;
    e[1] = EVT_LE_META;
    e[2] = 16u;
    e[3] = 0x0Eu;
    e[4] = status;
    e[7] = s_sync_sid;
    e[8] = s_sync_atype;
    memcpy(&e[9], s_sync_addr, 6u);
    if (status == ST_OK) {
        e[15] = (uint8_t)(phy + 1u);
        e[16] = (uint8_t)interval;
        e[17] = (uint8_t)(interval >> 8);
        e[18] = sca;
    }
    rxq_push(e, 19u);
}

/** @brief Follow the periodic sync: its first AUX_SYNC_IND in, it is
 *         established; lost before that, it is not; lost after, LE
 *         Periodic Advertising Sync Lost.  Lost, the sync ends. */
static void
sync_follow(void)
{
    uint8_t st = tiku_flpr_arch_sync_state((uint8_t *)0, (uint16_t *)0,
                                           (uint8_t *)0);

    if (s_sync == 1u && st == TIKU_FLPR_SYNC_ON) {
        s_sync = 2u;
        sync_event(ST_OK);
    } else if (s_sync == 1u && st == TIKU_FLPR_SYNC_LOST) {
        /* Found by its SyncInfo, and no AUX_SYNC_IND came. */
        sync_stop();
        sync_event(ST_NOT_ESTABLISHED);
    } else if (s_sync == 2u && st == TIKU_FLPR_SYNC_LOST) {
        uint8_t e[6] = { HCI_EVT, EVT_LE_META, 3u, 0x10u, 0u, 0u };

        rxq_push(e, 6u);
        sync_stop();
    }
}

/** @brief Every set off and as never set, the pool empty, and no sync. */
static void
sets_reset(void)
{
    uint8_t i;

    s_adv_on = 0u;
    s_adv_ext = 0u;
    sync_stop();
    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        set_stop(i);
        set_blank(i);
    }
    s_set[0].kind = SET_LEGACY;
    s_pool_end = 0u;
}

/** @brief LE Set Advertising Enable for set @p i: start or stop the
 *         FLPR's job, or the set beside it. */
static uint8_t
adv_enable(uint8_t i, uint8_t on)
{
    if (!on) {
        if (i != 0u || !s_adv_on) {
            set_stop(i);
            return ST_OK;
        }
        s_adv_on = 0u;
        if (slot_job(1u) != 0xFFu) {
            slot_use(slot_job(1u));
            radio_release();
        }
        return ST_OK;
    }
    if (s_set[i].kind == SET_NONE || !s_set[i].own_type) {
        return ST_UNSUPPORTED;                /* random address only */
    }
    if (s_set[i].kind == SET_NONCONN || s_set[i].kind == SET_SCAN) {
        return set_run(i);
    }
    if (s_set[0].data[0].open ||
        s_set[0].data[0].len > ((s_set[0].kind == SET_CONN) ? SET_CONN_MAX
                                                            : 31u) ||
        s_set[0].data[1].len > 31u) {
        return ST_TOO_LONG;                   /* more than its PDU holds */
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
        txq_clear();
        slots_drop();
        sets_reset();
        (void)scan_enable(0u);
        cmd_done(op, ST_OK);
        return;
    case 0x200Bu:                             /* LE Set Scan Parameters */
        /* Type, interval, window, own address type, filter. */
        if (s_scanning) {
            cmd_done(op, ST_DISALLOWED);
        } else if (n < 7u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else {
            /* A legacy scan is on 1M. */
            s_scan_mode = (uint8_t)(0x01u |
                (p[0] ? TIKU_FLPR_SCAN_ACTIVE : 0u) |
                ((p[5] & 1u) ? TIKU_FLPR_SCAN_RANDOM : 0u));
            cmd_done(op, ST_OK);
        }
        return;
    case 0x200Cu:                             /* LE Set Scan Enable */
        if (n >= 2u && p[0] && !s_scanning) {
            s_scan_ext = 0u;
            s_scan_mode = (uint8_t)((s_scan_mode & ~0x05u) | 0x01u);
            s_scan_dedup = p[1];
        }
        cmd_done(op, (n >= 1u) ? scan_enable(p[0]) : ST_INVALID_PARAMS);
        return;
    case 0x2041u:                             /* LE Set Ext Scan Parameters */
        /* Own address type, filter, the PHYs to scan on (1M, Coded or
         * both) and five octets a PHY, the first its scan type: active
         * when either PHY's is.  The scan listens whenever nothing else is
         * due. */
        if (n < 8u || (p[2] == 0x05u && n < 13u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[2] != 0x01u && p[2] != 0x04u && p[2] != 0x05u) {
            cmd_done(op, ST_UNSUPPORTED);
        } else if (s_scanning) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            s_scan_mode = (uint8_t)(p[2] |
                ((p[3] || (p[2] == 0x05u && p[8]))
                     ? TIKU_FLPR_SCAN_ACTIVE : 0u) |
                ((p[0] & 1u) ? TIKU_FLPR_SCAN_RANDOM : 0u));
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
        } else if (set_on(0u) || s_set[0].per_on) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            /* The least interval asked for, 0.625 ms units; the FLPR
             * adds the 0..10 ms delay to each event. */
            tiku_flpr_arch_adv_gap_us =
                (uint32_t)(p[0] | ((uint32_t)p[1] << 8)) * 625u;
            s_set[0].kind = (uint8_t)((p[4] == 0x00u) ? SET_LEGACY
                                                      : SET_NONE);
            s_set[0].own_type = (uint8_t)(p[5] & 1u);
            s_adv_ext = 0u;
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2036u:                             /* LE Set Ext Adv Parameters */
        /* Handle, properties (2), interval min and max (3 each), channel
         * map, own and peer address types, peer address, filter, TX power,
         * primary PHY, skip, secondary PHY, SID, scan request notify. */
        if (n < 25u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (set_on(p[0]) || s_set[p[0]].per_on) {
            cmd_done(op, ST_DISALLOWED);      /* on, or its train enabled */
        } else {
            uint16_t props = (uint16_t)(p[1] | ((uint16_t)p[2] << 8));
            uint8_t  i = p[0];

            s_set[i].gap_us = ((uint32_t)p[3] | ((uint32_t)p[4] << 8) |
                               ((uint32_t)p[5] << 16)) * 625u;
            /* The FLPR sends extended PDUs that are not connectable or are
             * scannable, their primary on 1M or Coded; set 0 also an
             * ADV_IND on 1M or connectable extended PDUs.  Any other set is
             * refused when the host enables it. */
            s_set[i].kind = SET_NONE;
            if (props == 0x0013u && p[20] == 0x01u && i == 0u) {
                s_set[i].kind = SET_LEGACY;
            } else if (props <= 0x0002u && (props != 0x0001u || i == 0u) &&
                       (p[20] == 1u || p[20] == 3u) &&
                       p[22] >= 1u && p[22] <= 3u && p[23] <= 0x0Fu) {
                s_set[i].kind = (uint8_t)(1u + props);
                s_set[i].pri = (uint8_t)(p[20] - 1u);
                s_set[i].sec = (uint8_t)(p[22] - 1u);
                s_set[i].sid = p[23];
            }
            s_set[i].own_type = (uint8_t)(p[10] & 1u);
            if (s_set[i].kind != SET_SCAN && s_set[i].kind != SET_LEGACY &&
                s_set[i].data[1].at != SET_NOWHERE) {
                /* A set that takes no scan request keeps no response. */
                uint8_t was = sets_pause(TIKU_FLPR_SETS,
                                         s_set[i].data[1].at);

                set_data_free(&s_set[i].data[1]);
                (void)sets_resume(was);
            }
            if (i == 0u) {
                tiku_flpr_arch_adv_gap_us = s_set[0].gap_us;
                s_adv_ext = 1u;
            }
            r[0] = ST_OK;
            r[1] = (uint8_t)tiku_radio_arch_txpower();
            cmd_complete(op, r, 2u);
        }
        return;
    case 0x2035u:                             /* LE Set Adv Set Random Addr */
        if (n < 7u || ((p[6] & 0xC0u) != 0xC0u && (p[6] & 0xC0u) != 0x40u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (set_on(p[0])) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            memcpy(s_set[p[0]].addr, &p[1], 6u);
            cmd_done(op, ST_OK);
        }
        return;
    case 0x2037u:                             /* LE Set Ext Advertising Data */
    case 0x2038u:                             /* LE Set Ext Scan Response */
        /* Handle, operation, fragment preference, length, data.  The
         * operation: 3 the whole data; 1 its first fragment, 0 one more, 2
         * the last, for a set that is off and with no other data set in
         * between; 4 the AdvData as it is, under a new DID.  A set that
         * runs is started again with what it now has. */
        if (n < 4u || p[1] > 4u || (uint16_t)n < (uint16_t)(4u + p[3]) ||
            (p[1] == 4u && (op == 0x2038u || p[3] != 0u))) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else {
            uint8_t i = p[0], was, st = ST_OK;
            struct set_data *d = &s_set[i].data[op == 0x2038u];
            int rc = 0;

            if (p[1] < 3u && set_on(i)) {
                cmd_done(op, ST_DISALLOWED);  /* fragments, while it is on */
                return;
            }
            if ((p[1] == 0u || p[1] == 2u) && !d->open) {
                cmd_done(op, ST_DISALLOWED);  /* no first fragment */
                return;
            }
            if (s_set[i].kind == SET_SCAN && op == 0x2037u && p[3] != 0u) {
                cmd_done(op, ST_INVALID_PARAMS);  /* its data is its response */
                return;
            }
            if (set_on(i) && p[1] == 3u) {
                /* A set that is on takes what it can send, and a scannable
                 * one keeps a response. */
                if (p[3] > set_room(i, (uint8_t)(op == 0x2038u))) {
                    cmd_done(op, ST_TOO_LONG);
                    return;
                }
                if (s_set[i].kind == SET_SCAN && op == 0x2038u && p[3] == 0u) {
                    cmd_done(op, ST_DISALLOWED);
                    return;
                }
            }
            was = sets_pause(i, d->at);
            if (p[1] != 4u) {
                if (p[1] == 1u || p[1] == 3u) {
                    set_data_free(d);
                }
                if (p[3] != 0u) {
                    rc = set_data_add(d, &p[4], p[3]);
                }
                if (rc == 0) {
                    d->open = (uint8_t)(p[1] < 2u);
                }
            }
            if (op == 0x2037u) {
                s_set[i].did++;
            }
            st = sets_resume(was);
            cmd_done(op, (rc == -2) ? ST_DISALLOWED :
                         (rc != 0) ? ST_NO_MEMORY : st);
        }
        return;
    case 0x2039u:                             /* LE Set Ext Adv Enable */
        /* Enable, the number of sets, then handle, duration (2) and
         * events a set; no set named stops them all. */
        if (n < 2u || p[1] > TIKU_FLPR_SETS ||
            n < (uint8_t)(2u + 4u * p[1]) || (p[0] && p[1] == 0u)) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else {
            uint8_t k, st = ST_OK;

            for (k = 0u; k < p[1] && st == ST_OK; k++) {
                const uint8_t *q = &p[2u + 4u * k];

                if (q[0] >= TIKU_FLPR_SETS) {
                    st = ST_UNKNOWN_ADV_SET;
                } else if (p[0] && (q[1] | q[2] | q[3]) != 0u) {
                    st = ST_UNSUPPORTED;      /* it runs until stopped */
                }
            }
            for (k = 0u; k < p[1] && st == ST_OK; k++) {
                st = adv_enable(p[2u + 4u * k], p[0]);
            }
            for (k = 0u; p[1] == 0u && k < TIKU_FLPR_SETS; k++) {
                (void)adv_enable(k, 0u);
            }
            cmd_done(op, st);
        }
        return;
    case 0x203Au:                             /* LE Read Max Adv Data Length */
        r[0] = ST_OK;
        r[1] = SET_DATA_MAX;
        r[2] = 0u;
        cmd_complete(op, r, 3u);
        return;
    case 0x203Bu:                             /* LE Read Number of Adv Sets */
        r[0] = ST_OK;
        r[1] = TIKU_FLPR_SETS;
        cmd_complete(op, r, 2u);
        return;
    case 0x203Cu:                             /* LE Remove Advertising Set */
    case 0x203Du:                             /* LE Clear Advertising Sets */
        /* A set leaves with its data; none does while one is on. */
        if (op == 0x203Cu && n < 1u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (op == 0x203Cu && p[0] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else {
            uint8_t k, was, busy = 0u;

            for (k = 0u; k < TIKU_FLPR_SETS; k++) {
                if (op == 0x203Du || k == p[0]) {
                    busy |= set_on(k);
                }
            }
            if (busy) {
                cmd_done(op, ST_DISALLOWED);
                return;
            }
            was = sets_pause(TIKU_FLPR_SETS, 0u);
            for (k = 0u; k < TIKU_FLPR_SETS; k++) {
                if (op == 0x203Du || k == p[0]) {
                    set_clear(k);
                }
            }
            (void)sets_resume(was);
            cmd_done(op, ST_OK);
        }
        return;
    case 0x203Eu:                             /* LE Set Periodic Adv Params */
        /* Handle, interval min and max (1.25 ms units), properties: the
         * train of a set that is not connectable or scannable, at the
         * least interval asked for. */
        if (n < 7u || (uint16_t)(p[1] | ((uint16_t)p[2] << 8)) < 6u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if (s_set[p[0]].kind != SET_NONCONN) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (s_set[p[0]].per_on) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            s_set[p[0]].per_interval = (uint16_t)(p[1] |
                                                  ((uint16_t)p[2] << 8));
            cmd_done(op, ST_OK);
        }
        return;
    case 0x203Fu:                             /* LE Set Periodic Adv Data */
        /* Handle, operation, length, data: whole (3), or in fragments
         * (1, 0, 2) while the train is off. */
        if (n < 3u || p[1] > 3u || (uint16_t)n < (uint16_t)(3u + p[2])) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[0] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else {
            struct set_data *d = &s_set[p[0]].data[2];
            uint8_t was, st;
            int rc = 0;

            if ((p[1] < 3u && s_set[p[0]].per_on) ||
                ((p[1] == 0u || p[1] == 2u) && !d->open)) {
                cmd_done(op, ST_DISALLOWED);
                return;
            }
            was = sets_pause(p[0], d->at);
            if (p[1] == 1u || p[1] == 3u) {
                set_data_free(d);
            }
            if (p[2] != 0u) {
                rc = set_data_add(d, &p[3], p[2]);
            }
            if (rc == 0) {
                d->open = (uint8_t)(p[1] < 2u);
            }
            st = sets_resume(was);
            cmd_done(op, (rc == -2) ? ST_DISALLOWED :
                         (rc != 0) ? ST_NO_MEMORY : st);
        }
        return;
    case 0x2040u:                             /* LE Set Periodic Adv Enable */
        /* Enable, handle: the train runs while its set advertises, and
         * goes on, the same train, when the set is started again with
         * something else still on the radio. */
        if (n < 2u) {
            cmd_done(op, ST_INVALID_PARAMS);
        } else if (p[1] >= TIKU_FLPR_SETS) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else if ((p[0] & 1u) && (s_set[p[1]].kind != SET_NONCONN ||
                                   s_set[p[1]].per_interval == 0u ||
                                   s_set[p[1]].data[2].open)) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            uint8_t i = p[1], st = ST_OK, b[3];

            if (s_set[i].per_on != (p[0] & 1u)) {
                s_set[i].per_on = (uint8_t)(p[0] & 1u);
                if (s_set[i].per_on) {
                    /* A train is its access address and CRC init: drawn
                     * here, they stay while it is enabled. */
                    tiku_trng_arch_init();
                    s_set[i].per_aa = init_access_address();
                    (void)tiku_trng_arch_read_bytes(b, 3);
                    s_set[i].per_crcinit = (uint32_t)b[0] |
                        ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16);
                }
                if (s_set[i].run) {
                    st = sets_resume(sets_pause(i, SET_NOWHERE));
                    if (st != ST_OK) {
                        /* The set goes on as it was. */
                        s_set[i].per_on = (uint8_t)!s_set[i].per_on;
                        (void)set_run(i);
                    }
                }
            }
            cmd_done(op, st);
        }
        return;
    case 0x2044u:                             /* LE Periodic Adv. Create Sync */
        /* Options, SID, address type, address, skip, timeout (10 ms
         * units), CTE type: one train, named by its address and SID. */
        if (n < 14u || p[1] > 0x0Fu ||
            (uint16_t)(p[11] | ((uint16_t)p[12] << 8)) < 10u) {
            cmd_status(op, ST_INVALID_PARAMS);
        } else if ((p[0] & 1u) != 0u) {
            cmd_status(op, ST_UNSUPPORTED);   /* no advertiser list */
        } else if (s_sync) {
            cmd_status(op, ST_DISALLOWED);
        } else {
            tiku_flpr_sync_t req;

            memset(&req, 0, sizeof req);
            req.seek = 1u;
            req.sid = p[1];
            req.addr_type = (uint8_t)(p[2] & 1u);
            memcpy(req.addr, &p[3], 6u);
            req.timeout = (uint16_t)(p[11] | ((uint16_t)p[12] << 8));
            if (radio_claim() != 0 || tiku_flpr_arch_sync(&req) != 0) {
                radio_idle();
                cmd_status(op, ST_DISALLOWED);
                return;
            }
            s_sync = 1u;
            s_sync_sid = req.sid;
            s_sync_atype = req.addr_type;
            memcpy(s_sync_addr, req.addr, 6u);
            cmd_status(op, ST_OK);
        }
        return;
    case 0x2045u:                             /* LE ... Create Sync Cancel */
        if (s_sync != 1u) {
            cmd_done(op, ST_DISALLOWED);
        } else {
            sync_stop();
            cmd_done(op, ST_OK);
            sync_event(0x44u);                /* cancelled by the host */
        }
        return;
    case 0x2046u:                             /* LE ... Terminate Sync */
        if (n < 2u || s_sync != 2u || (p[0] | p[1]) != 0u) {
            cmd_done(op, ST_UNKNOWN_ADV_SET);
        } else {
            sync_stop();
            cmd_done(op, ST_OK);
        }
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
        } else {
            struct set_data *d = &s_set[0].data[op == 0x2009u];
            uint8_t was = sets_pause(TIKU_FLPR_SETS, d->at);
            int rc;

            set_data_free(d);
            rc = (p[0] != 0u) ? set_data_add(d, &p[1], p[0]) : 0;
            (void)sets_resume(was);
            cmd_done(op, (rc == 0) ? ST_OK : ST_NO_MEMORY);
        }
        return;
    case 0x200Au:                             /* LE Set Advertising Enable */
        cmd_done(op, (n >= 1u) ? adv_enable(0u, p[0]) : ST_INVALID_PARAMS);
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
        r[2] = 0x39u;                         /* 2M, Coded, extended and */
                                              /* periodic advertising */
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
    sync_follow();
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
    if (s_scanning || s_sync) {
        if (TIKU_CLOCK_LT(s_scan_roll, tiku_clock_time())) {
            s_seen_n = 0u;                    /* a new round */
            s_scan_roll = (tiku_clock_time_t)(tiku_clock_time() + SCAN_ROLL);
        }
        /* The reports that wait, oldest first. */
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
        if (s_pend_on && TIKU_CLOCK_LT(s_pend_until, tiku_clock_time())) {
            n = pend_cut(out, out_max);       /* its chain did not come */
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

/** @brief tiku_bt_transport_t is_ready: 1 while the FLPR controller is
 *         powered. */
static int
hci_ready(void)
{
    return s_up;
}

/** @brief tiku_bt_transport_t version: the name of the controller's core. */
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
            txq_clear();
            slots_drop();
            sets_reset();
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
    sets_reset();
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
