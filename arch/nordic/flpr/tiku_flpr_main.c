/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_flpr_main.c - FLPR coprocessor firmware.
 *
 * Runs on the VPR RISC-V core out of the SRAM carve and serves the command
 * word in the shared page: mailbox echo, pulse engine, beacon offload, RX
 * probe, a BLE connection controller, a compute load and the fault park.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arch/nordic/flpr/tiku_flpr_ipc.h>
/* Plain-C register structs: each part's own MDK map, through the router the
 * M33 uses, compiles unchanged for RISC-V.  This core is a non-secure bus
 * master, so all access is via the _NS aliases, and reaches only peripherals
 * the app core made non-secure first (SPU). */
#include <arch/nordic/tiku_nordic_mdk.h>
#include <arch/nordic/tiku_radio_kick_arch.h>

/* Outward doorbell: bus writes to EVENTS_TRIGGERED[n] are ignored; the VPR
 * raises the events through its VEVIF CSR (VPRCSR_NORDIC_EVENTS = 0x7E2,
 * bit n = event n).  Event 20 is the one with an INTEN bit toward the app
 * core, so it is the doorbell. */
#define FLPR_DOORBELL_CH   TIKU_FLPR_DOORBELL_EVENT

/** @brief Raise the doorbell event toward the app core. */
static inline void flpr_doorbell_to_app(void)
{
    /* The VEVIF EVENTS CSR (0x7E2).  A bus access to the VPR00 VEVIF
     * register space from this core bus-faults the VPR.  The app core does
     * not rely on the doorbell: it reads the mailbox sequence
     * (tiku_flpr_arch_poll(), tiku_flpr_arch_conn_recv()). */
    __asm__ volatile ("csrs 0x7E2, %0" :: "r"(1u << FLPR_DOORBELL_CH));
}

/* Pulse engine: 50%-duty waveform on the VIO pin.
 *
 * VIO CSRs give the VPR single-cycle pin access without the AHB GPIO block,
 * which a non-secure master cannot reach: DIR=0xBC1, OUT=0xBC0.
 *
 * Pacing is a busy loop: a wait on mcycle stalls on this core, even with
 * mcountinhibit cleared.  The loop is deterministic because this core
 * services no interrupts.  FLPR_PACE_DIV converts half-period cycles to loop
 * iterations, calibrated against the M33's clock (see /sys/flpr/pulse ms=). */
#define FLPR_PACE_DIV  10u

/** @brief Emit @p p->edges toggles on the VIO pin, then park it low. */
static void flpr_pulse(const tiku_flpr_pulse_t *p)
{
    uint32_t mask = 1u << TIKU_FLPR_VIO_BIT;
    uint32_t i;
    volatile uint32_t w;

    __asm__ volatile ("csrs 0xBC1, %0" :: "r"(mask));   /* DIR: output    */
    for (i = 0u; i < p->edges; i++) {
        if (i & 1u) {
            __asm__ volatile ("csrc 0xBC0, %0" :: "r"(mask));
        } else {
            __asm__ volatile ("csrs 0xBC0, %0" :: "r"(mask));
        }
        for (w = 0u; w < p->half_cycles / FLPR_PACE_DIV; w++) {
        }
    }
    __asm__ volatile ("csrc 0xBC0, %0" :: "r"(mask));   /* park low       */
}

/* Beacon offload: one 3-channel BLE advertising burst per interval, paced by
 * the busy loop, while the app core sleeps.
 *
 * The M33 programs every link-config register (MODE, PCNF, CRC, access
 * address, TXPOWER, SHORTS, the erratum-49 S1 layout) while the RADIO is
 * still secure, holds CONSTLAT for the session (erratum 20), and makes RADIO
 * and UARTE21 non-secure so this core can reach them.  Per burst this
 * firmware starts the UARTE21 clock kick, then per channel writes FREQUENCY,
 * DATAWHITE and PACKETPTR, triggers TXEN and polls DISABLED.  The PDU lives
 * in this core's .bss (the non-secure carve), which the radio's EasyDMA can
 * then read. */
static const uint8_t beacon_freq[3] = { 2u, 26u, 80u };
static const uint8_t beacon_widx[3] = { 37u, 38u, 39u };
static uint8_t beacon_pdu[48] __attribute__((aligned(4)));
static uint8_t beacon_kick[16];
static uint32_t beacon_pace_iters;      /* interval in pace iterations     */
static uint32_t beacon_on;

/**
 * @brief Start a 16-byte UARTE21 transmit, which holds the HF clock on
 *        through a burst.
 */
static void flpr_hfclk_kick(void)
{
    NRF_UARTE_Type *u = TIKU_RADIO_KICK_NS;

    if (u->ENABLE == 0u) {
        u->BAUDRATE = 0x01D60000u;             /* 115200: ~1.4 ms / 16 B   */
        u->ENABLE   = 8u;
    }
    u->EVENTS_DMA.TX.END  = 0u;
    u->DMA.TX.PTR         = (uint32_t)beacon_kick;
    u->DMA.TX.MAXCNT      = sizeof(beacon_kick);
    u->TASKS_DMA.TX.START = 1u;                /* concurrent, spans burst  */
}

/** @brief Transmit the beacon PDU once on each of channels 37, 38 and 39. */
static void flpr_beacon_burst(void)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    uint32_t c, spin;

    flpr_hfclk_kick();
    /* Set the burst's own shorts and disable the radio first: an advertise
     * session leaves a turnaround to RX armed on DISABLED, under which the
     * first channel's end opens a receiver that never closes and the other
     * two channels never transmit. */
    r->SHORTS = (1u << 0) | (1u << 19);       /* READY_START, PHYEND_DISABLE */
    r->EVENTS_DISABLED = 0u;
    r->TASKS_DISABLE = 1u;
    for (spin = 0u; spin < 8000u; spin++) {
        if (r->EVENTS_DISABLED != 0u) {
            break;
        }
    }
    for (c = 0u; c < 3u; c++) {
        r->FREQUENCY = beacon_freq[c];
        r->DATAWHITE = 0x00890000u | (0x40u | beacon_widx[c]);
        r->PACKETPTR = (uint32_t)beacon_pdu;
        r->EVENTS_DISABLED = 0u;
        r->EVENTS_READY    = 0u;
        r->TASKS_TXEN = 1u;
        for (spin = 0u; spin < 1000000u; spin++) {
            if (r->EVENTS_DISABLED != 0u) {
                break;
            }
        }
    }
}

/* RX DMA target, the RX probe's too: it must hold [S0][LEN][S1] +
 * PCNF1.MAXLEN (TIKU_FLPR_DLE_MAX_OCTETS) bytes.  The DMA writes up to MAXLEN on any
 * address match, CRC-valid or not, so a smaller buffer is overrun into the
 * next .bss object. */
static uint8_t conn_rx[TIKU_FLPR_DLE_BUF_SIZE] __attribute__((aligned(4)));

/**
 * @brief Listen on advertising channel 37 for 1500 short RX windows and
 *        report into the rx_* fields.
 *
 * Counts ADDRESS and CRCOK events, copies the head of the first CRC-valid
 * packet, and stops early when a new command arrives.
 */
static void flpr_rxprobe(tiku_flpr_shared_t *sh)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    uint32_t addr_evts = 0u, crcok_evts = 0u, attempt, spin;
    uint8_t  got_first = 0u;

    flpr_hfclk_kick();                          /* HFCLK up for RX          */
    r->FREQUENCY = 2u;                          /* ch37 = 2402 MHz          */
    r->DATAWHITE = 0x00890000u | (0x40u | 37u);
    /* Shorts: READY_START, ADDRESS_RSSISTART, RXREADY_START and
     * PHYEND_DISABLE.  Each window polls up to 40000 times. */
    for (attempt = 0u; attempt < 1500u; attempt++) {
        r->PACKETPTR = (uint32_t)conn_rx;
        r->SHORTS = (1u << 0) | (1u << 4) | (1u << 18) | (1u << 19);
        r->EVENTS_DISABLED = 0u;
        r->EVENTS_ADDRESS  = 0u;
        r->EVENTS_CRCOK    = 0u;
        r->TASKS_RXEN = 1u;
        for (spin = 0u; spin < 40000u; spin++) {
            if (r->EVENTS_DISABLED != 0u) {
                break;                          /* packet ended             */
            }
        }
        if (r->EVENTS_DISABLED == 0u) {         /* window idle: force down   */
            r->TASKS_DISABLE = 1u;
            for (spin = 0u; spin < 8000u; spin++) {
                if (r->EVENTS_DISABLED != 0u) {
                    break;
                }
            }
        }
        if (r->EVENTS_ADDRESS != 0u) {
            addr_evts++;
        }
        if (r->EVENTS_CRCOK != 0u) {
            crcok_evts++;
            if (!got_first) {
                /* A fixed 15-byte head after a short settle: at CRCOK
                 * EasyDMA can still be writing the packet, and LEN can read
                 * 0. */
                uint32_t i;
                for (i = 0u; i < 200u; i++) {
                }
                for (i = 0u; i < 15u; i++) {
                    sh->rx_first[i] = conn_rx[i];
                }
                sh->rx_first_len = 15u;
                got_first = 1u;
            }
        }
        if (sh->cmd != 0u) {                     /* honour STOP / new cmd     */
            break;
        }
    }
    sh->rx_addr_evts  = addr_evts;
    sh->rx_crcok_evts = crcok_evts;
    sh->rx_done = 1u;
}

/* Connection controller, advertise and capture: per channel, TX the
 * connectable ADV_IND (the DISABLED_RXEN short opens RX), then listen for a
 * CONNECT_IND addressed here and parse its LLData (data-channel access
 * address, CRC init, timing) into the conn_* fields.  The register sequence
 * follows the M33's advertising phase in tiku_radio_arch_connect; the M33
 * sets the packet format, advertising access address and CRC before the
 * security flip. */
static uint8_t conn_adv[48] __attribute__((aligned(4)));
/* The SCAN_RSP answering a SCAN_REQ: the ADV_IND payload under PDU type 4. */
static uint8_t conn_rsp[48] __attribute__((aligned(4)));
/* --- Link-layer helpers (the same logic as tiku_radio_arch.c) --- */

/** @brief BLE data-channel index -> RADIO FREQUENCY register value. */
static uint8_t flpr_data_freq(uint8_t k)
{
    return (k <= 10u) ? (uint8_t)(4u + 2u * k)
                      : (uint8_t)(28u + 2u * (k - 11u));
}

/**
 * @brief The data channel for unmapped channel @p un under @p chmap: itself
 *        when the map has it, else the used channel at CSA#1's index, or
 *        with @p csa2 at the index CSA#2 takes from its @p prn.
 */
static uint8_t flpr_chan_remap(uint8_t un, uint32_t prn, uint8_t csa2,
                               const uint8_t chmap[5])
{
    uint8_t n = 0u, idx, c;

    if (chmap[un >> 3] & (uint8_t)(1u << (un & 7u))) {
        return un;
    }
    for (c = 0u; c < 37u; c++) {
        if (chmap[c >> 3] & (uint8_t)(1u << (c & 7u))) {
            n++;
        }
    }
    idx = csa2 ? (uint8_t)(((uint32_t)n * prn) >> 16) : (uint8_t)(un % n);
    for (c = 0u; c < 37u; c++) {
        if (chmap[c >> 3] & (uint8_t)(1u << (c & 7u))) {
            if (idx == 0u) {
                return c;
            }
            idx--;
        }
    }
    return 0u;
}

/** @brief CSA#1 next data channel (unmapped hop + channel-map remap). */
static uint8_t flpr_csa1_next(uint8_t *last_unmapped, uint8_t hop,
                              const uint8_t chmap[5])
{
    uint8_t un = (uint8_t)((*last_unmapped + hop) % 37u);

    *last_unmapped = un;
    return flpr_chan_remap(un, 0u, 0u, chmap);
}

/**
 * @brief CSA#2's data channel for connection event @p counter of the link
 *        with access address @p aa, under @p chmap.
 */
static uint8_t flpr_csa2(uint16_t counter, uint32_t aa,
                         const uint8_t chmap[5])
{
    uint32_t id = ((aa >> 16) ^ aa) & 0xFFFFu, x = counter ^ id;
    uint8_t  i;

    for (i = 0u; i < 3u; i++) {
        /* The bits of each octet reversed, then 17 x + id mod 65536. */
        x = ((x & 0xAAAAu) >> 1) | ((x & 0x5555u) << 1);
        x = ((x & 0xCCCCu) >> 2) | ((x & 0x3333u) << 2);
        x = ((x & 0xF0F0u) >> 4) | ((x & 0x0F0Fu) << 4);
        x = (17u * x + id) & 0xFFFFu;
    }
    x ^= id;
    return flpr_chan_remap((uint8_t)(x % 37u), x, 1u, chmap);
}

/**
 * @brief Update SN/NESN from a received header.
 *
 * sn advances when the peer acks; nesn advances on every new packet, an
 * empty one included (Core Vol 6 Part B 4.5.9), or the peer resends it.
 *
 * @return Bit 1 (ACKED) and bit 0 (NEWDATA: a new packet with a payload).
 */
static uint8_t flpr_ll_ack(uint8_t *sn, uint8_t *nesn, uint8_t rx_sn,
                           uint8_t rx_nesn, uint8_t has_payload,
                           uint8_t room)
{
    uint8_t r = 0u;
    if ((rx_nesn & 1u) != *sn) {
        *sn ^= 1u;
        r |= 2u;                                /* ACKED                    */
    }
    if ((rx_sn & 1u) == *nesn && room) {        /* no room: NESN stays, so  */
                                                /* the peer sends it again  */
        *nesn ^= 1u;
        if (has_payload) {
            r |= 1u;                            /* NEWDATA                  */
        }
    }
    return r;
}

/* --- LL control and L2CAP forwarding.  The FLPR is the controller only:
 * one pending PDU (LL control or an L2CAP fragment from the host),
 * retransmitted through SN/NESN until acked.  A received L2CAP data PDU is
 * forwarded unchanged to the M33 host over f2a; the host's fragments come
 * back over a2f and are queued as data PDUs.  ATT/GATT runs on the M33
 * (tiku_bt, through the HCI shim). */
#define FLL_CW_SLOTS 3u

/* One link's state.  The code below works on the link `fll` points at,
 * through the macros after the struct: each fll_ name is that link's
 * field. */
struct fll_link {
/* The pending PDU, [hdr][len][S1][pay], in one of two buffers; the other
 * holds a data PDU staged behind a pending one, built and encrypted, that
 * becomes the pending PDU when that one is acknowledged. */
    uint8_t  fll_txbuf[2][TIKU_FLPR_DLE_BUF_SIZE]
                __attribute__((aligned(4)));
    uint8_t *fll_tx;
    uint8_t  fll_txi;                /* the pending PDU's buffer         */
    uint8_t  fll_txn_len;            /* the staged PDU's len; 0 = none   */
    uint8_t  fll_txn_llid;
    uint8_t  fll_slot_busy;          /* events in a row begun with a PDU */
                                        /* pending, 255 the most            */
    uint8_t  fll_tx_len;             /* payload len; 0 = none            */
    uint8_t  fll_tx_sent;            /* the last packet sent carried it  */
    uint8_t  fll_tx_llid;            /* 2 L2CAP / 3 control              */
    uint8_t  fll_sent_vers;          /* VERSION_IND has been queued      */
    uint8_t  fll_sn, fll_nesn;       /* link-layer sequence bits         */

/* LL_CHANNEL_MAP_UPDATE_IND (0x01) and LL_CONNECTION_UPDATE_IND (0x00) are
 * indications: the central switches at the Instant whether or not they are
 * acked, and a peripheral still on the old parameters loses the link.  The
 * controller records the Instant and applies the update at that event: the
 * channel map is swapped before the event's CSA#1 pick, and a connection
 * update drops the anchor so the wide re-acquire window locks to the new
 * interval and window offset.  An off-by-one in the event count costs one
 * extra miss. */
    uint8_t  fll_cm_pending;         /* channel-map update armed          */
    uint16_t fll_cm_instant;         /* connEventCount to apply it at     */
    uint8_t  fll_cm_map[5];
    uint8_t  fll_cu_pending;         /* connection update armed           */
    uint16_t fll_cu_instant;
    uint16_t fll_cu_interval;        /* new interval, 1.25 ms             */
    uint16_t fll_cu_timeout;         /* new supervision, 10 ms            */
    uint16_t fll_cu_winoffset;       /* its transmit window, 1.25 ms      */
    uint8_t  fll_cu_winsize;
    uint16_t fll_cu_latency;         /* new latency, events               */
/* Connection update on request: this side's update out (1 the central's
 * LL_CONNECTION_UPDATE_IND, 2 the peripheral's LL_CONNECTION_PARAM_REQ),
 * the central's indication owed for a peer's request with its values, and
 * the host's last request taken. */
    uint8_t  fll_cu_out;
    uint8_t  fll_cu_owed;
    uint16_t fll_cuo_interval, fll_cuo_latency, fll_cuo_timeout;
    uint32_t fll_cu_seen;
    uint8_t  fll_terminate;          /* LL_TERMINATE_IND: end after reply */
    uint8_t  fll_reason;             /* why the link ends, an HCI reason  */
    uint8_t  fll_term_sent;          /* the host's queued: end when acked */
/* PHY update: the new PHY (RADIO MODE, PCNF0) applies at its Instant. */
    uint8_t  fll_phy_pending;       /* LL_PHY_UPDATE_IND armed            */
    uint8_t  fll_phy_new;           /* target: 0 1M, 1 2M, 2 Coded S8     */
    uint16_t fll_phy_instant;       /* connEventCount to switch at        */
/* PHY update on request: this side's LL_PHY_REQ out, the central's
 * LL_PHY_UPDATE_IND owed for the PHYs the peer takes (HCI mask), and the
 * host's last request taken. */
    uint8_t  fll_phy_proc;          /* this side's LL_PHY_REQ is out      */
    uint8_t  fll_phy_answer;        /* LL_PHY_UPDATE_IND owed (central)   */
    uint8_t  fll_phy_peer;          /* the peer's PHYs, both ways         */
    uint8_t  fll_phy_pref;          /* the host's PHYs for this link, 0 none */
    uint32_t fll_phy_seen;          /* phy_req_seq taken                  */
/* Data length: this side's LL_LENGTH_REQ out, the host's last request
 * taken, the octets it asked to send on this link (0 none), and the octets
 * a PDU carries each way. */
    uint8_t  fll_len_out;           /* this side's LL_LENGTH_REQ is out   */
    uint32_t fll_len_seen;          /* len_req_seq taken                  */
    uint16_t fll_len_want;          /* the host's octets, 0 none          */
    uint16_t fll_len_tx, fll_len_rx;
    uint16_t fll_peer_rxt;           /* the peer's MaxRxTime, us; 0 untold */
    uint16_t fll_a2f_off;            /* octets of the a2f fragment sent on */

/** @brief Queue one PDU with @p llid unless a PDU is already pending. */
/* LL encryption, the peripheral's side.  The central's LL_ENC_REQ goes to
 * the M33, which owns the TRNG and the host's LTK: it returns SKDs and IVs
 * for the LL_ENC_RSP, then the session key or a refusal.  CCM00 encrypts a
 * PDU once, as it is queued (a resend keeps its ciphertext: the MIC leaves
 * NESN and SN out), and decrypts a new one once the reply is out. */
#define FLL_ENC_OFF     0u      /* plaintext                             */
#define FLL_ENC_SKD     1u      /* LL_ENC_REQ posted: SKDs and IVs due   */
#define FLL_ENC_KEY     2u      /* LL_ENC_RSP queued: the key is due     */
#define FLL_ENC_START   3u      /* LL_START_ENC_REQ queued: RX decrypts  */
#define FLL_ENC_RSP     4u      /* the central's LL_START_ENC_RSP heard  */
#define FLL_ENC_DONE    5u      /* the reply queued, encrypted           */
#define FLL_ENC_ON      6u      /* both ways, acknowledged               */
#define FLL_ENC_PAUSING 7u      /* LL_PAUSE_ENC_REQ heard: reply due     */
#define FLL_ENC_PAUSED  8u      /* the reply sent: plaintext both ways   */
    uint8_t  fll_enc;                /* FLL_ENC_*                        */
    uint8_t  fll_enc_refresh;        /* paused for a new key: data waits */
    uint8_t  fll_rx_enc, fll_tx_enc; /* decrypting RX, encrypting TX     */
    uint32_t fll_rx_ctr, fll_tx_ctr; /* packetCounter each way           */
    uint32_t fll_enc_seq;            /* the enc_req_seq posted           */
    uint8_t  fll_sk[16];             /* session key, MSB first           */
    uint8_t  fll_iv[8];              /* IVm || IVs, as sent              */
/* The role this link is held in: the central transmits first at each
 * anchor and keeps the clock, and encrypts central-to-peripheral (the
 * nonce's direction bit set) where the peripheral decrypts it. */
    uint8_t  fll_central;            /* 1: this side is the central      */
    uint8_t  fll_csa2;               /* 1: channels by CSA#2             */
/* The central's encryption start, on from FLL_ENC_OFF: LL_ENC_REQ sent,
 * the key due, LL_START_ENC_REQ due, LL_START_ENC_RSP sent. */
#define FLL_CENC_RSP    9u      /* LL_ENC_REQ sent: SKDs and IVs due     */
#define FLL_CENC_KEY    10u     /* SKDs posted: the key is due           */
#define FLL_CENC_START  11u     /* key in: LL_START_ENC_REQ due          */
#define FLL_CENC_REQ_IN 12u     /* both in: LL_START_ENC_RSP to send     */
#define FLL_CENC_SENT   13u     /* LL_START_ENC_RSP sent: the peer's due */
    uint8_t  fll_cenc_req;           /* START_ENC_REQ came before the key */
    /* Control PDUs that found a PDU in flight wait here in order and go
     * out before the host's next fragment.  A central does not repeat a
     * procedure: an unanswered one ends the link at its 40 s response
     * timeout. */
    uint8_t  fll_cw[FLL_CW_SLOTS][24];
    uint8_t  fll_cw_len[FLL_CW_SLOTS];
    uint8_t  fll_cw_head, fll_cw_n;
    /* The central's sleep-clock accuracy from the CONNECT_IND (SCA bits
     * 7:5 of the hop byte), the upper bound of its band in ppm. */
    uint16_t fll_sca_ppm;
    /* Between events: the hop and the channel map with CSA#1's last
     * unmapped channel, the events run and the event counter, and on the
     * TIMER10 timeline the interval, the supervision timeout, the next
     * event's nominal start with its transmit-window span, and the last
     * anchor caught.  h_lost counts the events passed over since one ran. */
    uint8_t  h_hop, h_chmap[5], h_last_un, h_established, h_lost;
    uint16_t h_cec;
    uint32_t h_event, h_ci, h_to, h_nominal, h_span, h_last;
    uint32_t h_t0;                      /* the CONNECT_IND's end            */
};

static struct fll_link fll_links[TIKU_FLPR_LINKS];
static struct fll_link *fll;
/* That link's index, and its share of the page. */
static uint8_t fll_i;
static tiku_flpr_link_t *ls;

#define fll_txbuf        (fll->fll_txbuf)
#define fll_tx           (fll->fll_tx)
#define fll_txi          (fll->fll_txi)
#define fll_txn_len      (fll->fll_txn_len)
#define fll_txn_llid     (fll->fll_txn_llid)
#define fll_slot_busy    (fll->fll_slot_busy)
#define fll_tx_len       (fll->fll_tx_len)
#define fll_tx_sent      (fll->fll_tx_sent)
#define fll_tx_llid      (fll->fll_tx_llid)
#define fll_sent_vers    (fll->fll_sent_vers)
#define fll_sn           (fll->fll_sn)
#define fll_nesn         (fll->fll_nesn)
#define fll_cm_pending   (fll->fll_cm_pending)
#define fll_cm_instant   (fll->fll_cm_instant)
#define fll_cm_map       (fll->fll_cm_map)
#define fll_cu_pending   (fll->fll_cu_pending)
#define fll_cu_instant   (fll->fll_cu_instant)
#define fll_cu_interval  (fll->fll_cu_interval)
#define fll_cu_timeout   (fll->fll_cu_timeout)
#define fll_cu_winoffset (fll->fll_cu_winoffset)
#define fll_cu_winsize   (fll->fll_cu_winsize)
#define fll_cu_latency   (fll->fll_cu_latency)
#define fll_cu_out       (fll->fll_cu_out)
#define fll_cu_owed      (fll->fll_cu_owed)
#define fll_cuo_interval (fll->fll_cuo_interval)
#define fll_cuo_latency  (fll->fll_cuo_latency)
#define fll_cuo_timeout  (fll->fll_cuo_timeout)
#define fll_cu_seen      (fll->fll_cu_seen)
#define fll_terminate    (fll->fll_terminate)
#define fll_reason       (fll->fll_reason)
#define fll_term_sent    (fll->fll_term_sent)
#define fll_phy_pending  (fll->fll_phy_pending)
#define fll_phy_new      (fll->fll_phy_new)
#define fll_phy_instant  (fll->fll_phy_instant)
#define fll_phy_proc     (fll->fll_phy_proc)
#define fll_phy_answer   (fll->fll_phy_answer)
#define fll_phy_peer     (fll->fll_phy_peer)
#define fll_phy_pref     (fll->fll_phy_pref)
#define fll_phy_seen     (fll->fll_phy_seen)
#define fll_len_out      (fll->fll_len_out)
#define fll_len_seen     (fll->fll_len_seen)
#define fll_len_want     (fll->fll_len_want)
#define fll_len_tx       (fll->fll_len_tx)
#define fll_peer_rxt     (fll->fll_peer_rxt)
#define fll_a2f_off      (fll->fll_a2f_off)
#define fll_len_rx       (fll->fll_len_rx)
#define fll_enc          (fll->fll_enc)
#define fll_enc_refresh  (fll->fll_enc_refresh)
#define fll_rx_enc       (fll->fll_rx_enc)
#define fll_tx_enc       (fll->fll_tx_enc)
#define fll_rx_ctr       (fll->fll_rx_ctr)
#define fll_tx_ctr       (fll->fll_tx_ctr)
#define fll_enc_seq      (fll->fll_enc_seq)
#define fll_sk           (fll->fll_sk)
#define fll_iv           (fll->fll_iv)
#define fll_central      (fll->fll_central)
#define fll_csa2         (fll->fll_csa2)
#define fll_cenc_req     (fll->fll_cenc_req)
#define fll_cw           (fll->fll_cw)
#define fll_cw_len       (fll->fll_cw_len)
#define fll_cw_head      (fll->fll_cw_head)
#define fll_cw_n         (fll->fll_cw_n)
#define fll_sca_ppm      (fll->fll_sca_ppm)

/* CCM00's job lists and their typed fields, one crypt at a time. */
static uint32_t ccm_in[10]  __attribute__((aligned(4)));
static uint32_t ccm_out[10] __attribute__((aligned(4)));
static uint16_t ccm_alen_i  __attribute__((aligned(4)));
static uint16_t ccm_mlen_i  __attribute__((aligned(4)));
static uint16_t ccm_alen_o  __attribute__((aligned(4)));
static uint16_t ccm_mlen_o  __attribute__((aligned(4)));
static uint8_t  ccm_aad_i   __attribute__((aligned(4)));
static uint8_t  ccm_aad_o   __attribute__((aligned(4)));
static uint8_t  ccm_buf[TIKU_FLPR_DLE_BUF_SIZE] __attribute__((aligned(4)));

/** @brief Load @p n bytes of @p src, reversed and zero-padded, into the
 *         four words of a CCM00 key or nonce register. */
static void ccm_load(volatile uint32_t *val, const uint8_t *src, uint8_t n)
{
    uint8_t img[16], i;
    for (i = 0u; i < 16u; i++) {
        img[i] = (i < n) ? src[n - 1u - i] : 0u;
    }
    for (i = 0u; i < 4u; i++) {
        val[i] = (uint32_t)img[4u * i] | ((uint32_t)img[4u * i + 1u] << 8) |
                 ((uint32_t)img[4u * i + 2u] << 16) |
                 ((uint32_t)img[4u * i + 3u] << 24);
    }
}

/**
 * @brief One CCM00 crypt of an LL payload, in place at @p p: @p len bytes
 *        to ciphertext and MIC, or @p len bytes and their MIC back to text,
 *        under the session key and the nonce of @p ctr and @p dir.
 * @return 1, or 0 for a MIC that fails or an engine that does not finish
 */
static uint8_t flpr_ccm(uint8_t decrypt, uint8_t dir, uint32_t ctr,
                        uint8_t aad, uint8_t *p, uint8_t len)
{
    NRF_CCM_Type *c = NRF_CCM00_NS;
    uint8_t  nonce[13], i, ok, olen;
    uint32_t spin;

    nonce[0] = (uint8_t)ctr;
    nonce[1] = (uint8_t)(ctr >> 8);
    nonce[2] = (uint8_t)(ctr >> 16);
    nonce[3] = (uint8_t)(ctr >> 24);
    nonce[4] = (uint8_t)(dir ? 0x80u : 0x00u);  /* 1: central to peripheral */
    for (i = 0u; i < 8u; i++) {
        nonce[5u + i] = fll_iv[i];
    }
    c->ENABLE = 2u;
    c->MODE = (decrypt ? 2u : 0u) | (3u << 16) | (1u << 24); /* BLE, 1M, M4 */
    c->ADATAMASK = 0xE3u;                       /* NESN, SN, MD masked */
    ccm_load(c->KEY.VALUE, fll_sk, 16u);
    ccm_load(c->NONCE.VALUE, nonce, 13u);
    ccm_alen_i = 1u;
    ccm_aad_i = aad;
    ccm_mlen_i = (uint16_t)(decrypt ? len + 4u : len);
    olen = (uint8_t)(decrypt ? len : len + 4u);
    ccm_in[0] = (uint32_t)&ccm_alen_i;   ccm_in[1] = 2u | (11u << 24);
    ccm_in[2] = (uint32_t)&ccm_mlen_i;   ccm_in[3] = 2u | (12u << 24);
    ccm_in[4] = (uint32_t)&ccm_aad_i;    ccm_in[5] = 1u | (13u << 24);
    ccm_in[6] = (uint32_t)p;             ccm_in[7] = ccm_mlen_i | (14u << 24);
    ccm_in[8] = 0u;                      ccm_in[9] = 0u;
    ccm_out[0] = (uint32_t)&ccm_alen_o;  ccm_out[1] = 2u | (11u << 24);
    ccm_out[2] = (uint32_t)&ccm_mlen_o;  ccm_out[3] = 2u | (12u << 24);
    ccm_out[4] = (uint32_t)&ccm_aad_o;   ccm_out[5] = 1u | (13u << 24);
    ccm_out[6] = (uint32_t)ccm_buf;      ccm_out[7] = olen | (14u << 24);
    ccm_out[8] = 0u;                     ccm_out[9] = 0u;
    c->IN.PTR = (uint32_t)ccm_in;
    c->OUT.PTR = (uint32_t)ccm_out;
    c->EVENTS_END = 0u;
    c->EVENTS_ERROR = 0u;
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    c->TASKS_START = 1u;
    for (spin = 0u; spin < 200000u; spin++) {
        if (c->EVENTS_END != 0u || c->EVENTS_ERROR != 0u) {
            break;
        }
    }
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    ok = (uint8_t)(c->EVENTS_END != 0u && c->EVENTS_ERROR == 0u &&
                   (!decrypt || (c->MACSTATUS & 1u) != 0u));
    if (c->EVENTS_END == 0u) {
        c->TASKS_STOP = 1u;
    }
    c->ENABLE = 0u;
    if (ok) {
        for (i = 0u; i < olen; i++) {
            p[i] = ccm_buf[i];
        }
    }
    return ok;
}

/** @brief Write a PDU of @p llid with the @p plen bytes at @p p into @p b,
 *         encrypted under the session's next count when the link encrypts.
 *  @return The PDU's length, or 0 when the engine failed. */
static uint8_t fll_load(uint8_t *b, uint8_t llid, const uint8_t *p,
                        uint8_t plen)
{
    uint8_t i;
    b[1] = plen;
    b[2] = p[0];                        /* S1 = payload[0] (erratum-49)     */
    for (i = 0u; i < plen; i++) {
        b[3u + i] = p[i];
    }
    if (fll_tx_enc) {                   /* the session's next count, MIC on */
        if (!flpr_ccm(0u, fll_central, fll_tx_ctr, llid, &b[3], plen)) {
            return 0u;                  /* the engine failed: nothing sent  */
        }
        plen = (uint8_t)(plen + 4u);
        b[1] = plen;
        b[2] = b[3];
        fll_tx_ctr++;
    }
    return plen;
}

/** @brief Load one PDU of @p plen bytes as the pending one; nothing happens
 *         while another is pending or for an empty one. */
static void fll_queue_raw(uint8_t llid, const uint8_t *p, uint8_t plen)
{
    if (fll_tx_len != 0u || plen == 0u) {
        return;                         /* one PDU in flight                */
    }
    fll_tx_llid = llid;
    fll_tx_len = fll_load(fll_tx, llid, p, plen);
}

/** @brief The pending PDU was acknowledged: the staged one takes its
 *         place, or none is pending. */
static void fll_landed(void)
{
    fll_tx_sent = 0u;
    fll_tx_len = fll_txn_len;
    if (fll_txn_len != 0u) {
        fll_txi ^= 1u;
        fll_tx = fll_txbuf[fll_txi];
        fll_tx_llid = fll_txn_llid;
        fll_txn_len = 0u;
    }
}

/** @brief Queue an LL control PDU: opcode @p op and @p dl bytes of data,
 *         LL_ENC_REQ's 22 the most, for a caller that found the slot free. */
static void fll_queue_ctrl(uint8_t op, const uint8_t *d, uint8_t dl)
{
    uint8_t p[24], i;
    p[0] = op;
    for (i = 0u; i < dl; i++) {
        p[1u + i] = d[i];
    }
    fll_queue_raw(3u, p, (uint8_t)(1u + dl));
}

/** @brief Answer a received control PDU: queued now when the slot is free,
 *         nothing waits and no encryption start is under way, else after
 *         the PDUs ahead of it, once the start has ended. */
static void fll_reply_ctrl(uint8_t op, const uint8_t *d, uint8_t dl)
{
    uint8_t i, s;
    /* A plaintext reply sent during the start can reach a peer that
     * already decrypts, which ends the link on a MIC failure. */
    if (fll_tx_len == 0u && fll_cw_n == 0u &&
        ((fll_enc == FLL_ENC_OFF && !fll_enc_refresh) ||
         fll_enc == FLL_ENC_ON)) {
        fll_queue_ctrl(op, d, dl);
        return;
    }
    if (fll_cw_n < FLL_CW_SLOTS) {
        s = (uint8_t)((fll_cw_head + fll_cw_n) % FLL_CW_SLOTS);
        fll_cw[s][0] = op;
        for (i = 0u; i < dl; i++) {
            fll_cw[s][1u + i] = d[i];
        }
        fll_cw_len[s] = (uint8_t)(1u + dl);
        fll_cw_n++;
    }
}

/** @brief Build the outgoing PDU (pending, else empty) with current SN/NESN.
 *  @return Its bytes with the three of the header: 258 at most, a
 *          251-octet payload with its MIC. */
static uint16_t fll_build_tx(uint8_t *out)
{
    uint16_t i, n = (uint16_t)(3u + fll_tx_len);
    if (fll_tx_len != 0u) {
        for (i = 0u; i < n; i++) {
            out[i] = fll_tx[i];
        }
        out[0] = (uint8_t)((fll_tx_llid & 0x03u) |
                           (fll_nesn << 2) | (fll_sn << 3));
        out[2] = out[3];
        return n;
    }
    out[0] = (uint8_t)(0x01u | (fll_nesn << 2) | (fll_sn << 3));
    out[1] = 0u;
    out[2] = out[0];
    return 3u;
}

/** @brief 1 while the host's data may go out: no encryption start or key
 *         change is under way. */
static uint8_t fll_host_ok(void)
{
    return (uint8_t)((fll_enc == FLL_ENC_OFF && !fll_enc_refresh) ||
                     fll_enc == FLL_ENC_ON);
}

/* Events in a row begun with a PDU pending after which the host's data
 * waits: the pending slot then empties, and a control PDU gets it at the
 * next event before the data flows again. */
#define FLL_SLOT_BUSY_MAX  8u

/** @brief 1 when the host has a fragment in a2f that fll_feed() would
 *         take now, or after the pending PDU is acknowledged. */
static uint8_t fll_host_waits(const tiku_flpr_shared_t *sh)
{
    return (uint8_t)(sh->a2f_ack != sh->a2f_seq && sh->a2f_link == fll_i &&
                     fll_host_ok() &&
                     fll_slot_busy < FLL_SLOT_BUSY_MAX && fll_cw_n == 0u &&
                     !fll_term_sent &&
                     !(fll_tx_len != 0u && fll_tx_llid == 3u));
}

/** @brief The octets of a PDU this side sends now: the link's length, and
 *         on Coded no more than last the time the peer receives for (27
 *         octets' time until it has said). */
static uint16_t fll_tx_octets(void)
{
    uint32_t us, n = fll_len_tx;

    if (ls->conn_phy == 2u) {
        us = (fll_peer_rxt < 2704u) ? 2704u : fll_peer_rxt;
        if (us > TIKU_FLPR_DLE_MAX_TIME_CODED) {
            us = TIKU_FLPR_DLE_MAX_TIME_CODED;
        }
        us = (us - 976u) / 64u;                 /* S8, with the MIC          */
        if (us < n) {
            n = us;
        }
    }
    return (uint16_t)n;
}

/**
 * @brief Take the next PDU of the host's fragment in a2f, when one waits:
 *        pending when none is, else staged behind a pending data PDU.
 *
 * A fragment longer than a PDU may be now goes out in several.  Once all
 * of it is taken the slot is freed and the M33 rung to fill it again.
 */
static void fll_feed(tiku_flpr_shared_t *sh)
{
    uint32_t n, lim = fll_tx_octets();
    const uint8_t *src;
    uint8_t  llid;

    if (!fll_host_waits(sh) || (fll_tx_len != 0u && fll_txn_len != 0u)) {
        return;
    }
    n = sh->a2f_len;
    if (fll_a2f_off > n) {
        fll_a2f_off = (uint16_t)n;
    }
    src = (const uint8_t *)(uintptr_t)sh->a2f_buf + fll_a2f_off;
    /* 2 start / 1 continuation; what follows a cut continues. */
    llid = (fll_a2f_off == 0u) ? (uint8_t)sh->a2f_llid : 1u;
    n -= fll_a2f_off;
    if (n > lim) {
        n = lim;                                /* the link's PDU payload    */
    }
    if (fll_tx_len == 0u) {
        fll_queue_raw(llid, src, (uint8_t)n);
    } else if (n != 0u) {
        fll_txn_len = fll_load(fll_txbuf[fll_txi ^ 1u], llid, src,
                               (uint8_t)n);
        fll_txn_llid = llid;
    }
    fll_a2f_off = (uint16_t)(fll_a2f_off + n);
    if (fll_a2f_off >= sh->a2f_len) {
        fll_a2f_off = 0u;
        sh->a2f_ack = sh->a2f_seq;              /* slot free for the host    */
        flpr_doorbell_to_app();
    }
}

static uint8_t conn_empty[4] __attribute__((aligned(4)));

/**
 * @brief The packet to send now, with the current SN and NESN: the pending
 *        PDU in place, or an empty one.  More Data is set when @p more and
 *        a PDU is staged or the host's next fragment waits.
 *
 * @param sent  Set to 1 when the packet carries the pending PDU.
 * @return The packet, for PACKETPTR.
 */
static uint8_t *conn_pick(const tiku_flpr_shared_t *sh, uint8_t more,
                          uint8_t *sent)
{
    uint8_t h = (uint8_t)((fll_nesn << 2) | (fll_sn << 3));

    if (more && (fll_txn_len != 0u || fll_host_waits(sh))) {
        h |= 0x10u;                             /* MD                        */
    }
    if (fll_tx_len != 0u) {
        fll_tx[0] = (uint8_t)((fll_tx_llid & 0x03u) | h);
        *sent = 1u;
        return fll_tx;
    }
    conn_empty[0] = (uint8_t)(0x01u | h);
    conn_empty[1] = 0u;
    conn_empty[2] = conn_empty[0];
    *sent = 0u;
    return conn_empty;
}

/** @brief Tell the M33 a PHY update ended, or a switch happened, with
 *         @p status 0 or an HCI error code. */
static void fll_phy_done(uint8_t status)
{
    ls->phy_status = status;
    ls->phy_done_seq = ls->phy_done_seq + 1u;
    flpr_doorbell_to_app();
}

/** @brief Tell the M33 a connection update applied, or the peer refused
 *         one, with @p status 0 or an HCI error code. */
static void fll_cu_done(uint8_t status)
{
    ls->cu_status = status;
    ls->cu_done_seq = ls->cu_done_seq + 1u;
    flpr_doorbell_to_app();
}

/** @brief The central's LL_CONNECTION_UPDATE_IND for @p interval, @p latency
 *         and @p timeout, its window at the old anchor and its instant six
 *         events after event @p cec; the switch is armed for the instant. */
static void fll_cu_indicate(uint16_t interval, uint16_t latency,
                            uint16_t timeout, uint16_t cec)
{
    uint8_t  ind[11];
    uint16_t at = (uint16_t)(cec + 6u);

    ind[0] = 1u;                                /* WinSize: 1.25 ms          */
    ind[1] = 0u; ind[2] = 0u;                   /* WinOffset                 */
    ind[3] = (uint8_t)interval; ind[4] = (uint8_t)(interval >> 8);
    ind[5] = (uint8_t)latency;  ind[6] = (uint8_t)(latency >> 8);
    ind[7] = (uint8_t)timeout;  ind[8] = (uint8_t)(timeout >> 8);
    ind[9] = (uint8_t)at;       ind[10] = (uint8_t)(at >> 8);
    fll_cu_winsize = 1u;
    fll_cu_winoffset = 0u;
    fll_cu_interval = interval;
    fll_cu_latency = latency;
    fll_cu_timeout = timeout;
    fll_cu_instant = at;
    fll_cu_pending = 1u;
    fll_queue_ctrl(0x00u, ind, 11u);            /* LL_CONNECTION_UPDATE_IND  */
}

/** @brief The PHY (0 1M, 1 2M, 2 Coded) to take from a non-empty HCI mask
 *         @p m: 2M first, then Coded, else 1M. */
static uint8_t fll_phy_pick(uint32_t m)
{
    return ((m & 0x02u) != 0u) ? 1u : ((m & 0x04u) != 0u) ? 2u : 0u;
}

/** @brief The PHYs this side takes on the link, HCI mask: those of the
 *         host's last request on it, else its default (all three for none). */
static uint32_t fll_phy_mine(void)
{
    if (fll_phy_pref != 0u) {
        return fll_phy_pref;
    }
    return (ls->phy_allow != 0u) ? (ls->phy_allow & 0x07u) : 0x07u;
}

/** @brief The octets this side may send in a PDU: the host's request on
 *         the link, else the most the controller takes. */
static uint16_t fll_len_mine(void)
{
    return (fll_len_want != 0u) ? fll_len_want
                                : (uint16_t)TIKU_FLPR_DLE_MAX_OCTETS;
}

/** @brief LL_LENGTH_REQ's or LL_LENGTH_RSP's CtrData for this side:
 *         MaxRxOctets, MaxRxTime, MaxTxOctets, MaxTxTime, little-endian,
 *         the times those octets take on the Coded PHY, the longest. */
static void fll_len_ctrdata(uint8_t d[8])
{
    uint16_t tx = fll_len_mine();
    uint16_t rxt = (uint16_t)TIKU_FLPR_DLE_MAX_TIME_CODED;
    uint16_t txt = (uint16_t)(976u + 64u * tx);

    d[0] = (uint8_t)TIKU_FLPR_DLE_MAX_OCTETS; d[1] = 0u;
    d[2] = (uint8_t)rxt; d[3] = (uint8_t)(rxt >> 8);
    d[4] = (uint8_t)tx;  d[5] = (uint8_t)(tx >> 8);
    d[6] = (uint8_t)txt; d[7] = (uint8_t)(txt >> 8);
}

/** @brief The peer's LL_LENGTH_REQ or LL_LENGTH_RSP CtrData @p c: the
 *         octets each way become the smaller of the two sides', at least 27;
 *         a change goes to the M33. */
static void fll_len_take(const uint8_t *c)
{
    uint16_t peer_rx = (uint16_t)(c[0] | ((uint16_t)c[1] << 8));
    uint16_t peer_tx = (uint16_t)(c[4] | ((uint16_t)c[5] << 8));
    uint16_t tx = fll_len_mine();

    fll_peer_rxt = (uint16_t)(c[2] | ((uint16_t)c[3] << 8));
    uint16_t rx = (uint16_t)TIKU_FLPR_DLE_MAX_OCTETS;

    if (peer_rx < tx) { tx = peer_rx; }
    if (peer_tx < rx) { rx = peer_tx; }
    if (tx < 27u) { tx = 27u; }
    if (rx < 27u) { rx = 27u; }
    if (tx != fll_len_tx || rx != fll_len_rx) {
        fll_len_tx = tx;
        fll_len_rx = rx;
        ls->len_tx = tx;
        ls->len_rx = rx;
        ls->dle_max = tx;
        ls->len_done_seq = ls->len_done_seq + 1u;
        flpr_doorbell_to_app();
    }
}

/**
 * @brief The central's side of LL control: the peripheral's requests are
 *        answered or refused, and the encryption start it drives moves on
 *        the peripheral's replies.
 */
static void fll_handle_rx_central(const uint8_t *buf, uint8_t op)
{
    uint8_t i;

    if (op == 0x04u) {                          /* LL_ENC_RSP: SKDs, IVs    */
        if (fll_enc == FLL_CENC_RSP && buf[1] >= 13u) {
            for (i = 0u; i < 8u; i++) {
                ls->enc_skds[i] = buf[4u + i];
            }
            for (i = 0u; i < 4u; i++) {
                ls->enc_ivs[i] = buf[12u + i];
            }
            fll_enc = FLL_CENC_KEY;
            ls->enc_rsp_seq = fll_enc_seq;      /* the M33 derives the key */
            flpr_doorbell_to_app();
        }
    } else if (op == 0x05u) {                   /* LL_START_ENC_REQ         */
        /* The reply goes from the event loop once the pending slot is
         * free: queued here it would be lost behind a pending PDU, and that
         * plaintext PDU would meet a peer now decrypting everything. */
        if (fll_enc == FLL_CENC_START) {
            fll_enc = FLL_CENC_REQ_IN;
        } else if (fll_enc == FLL_CENC_KEY) {
            fll_cenc_req = 1u;                  /* ahead of the key         */
        }
    } else if (op == 0x06u) {                   /* LL_START_ENC_RSP: on     */
        if (fll_enc == FLL_CENC_SENT) {
            fll_enc = FLL_ENC_ON;
            ls->enc_on = ls->enc_on + 1u;
            flpr_doorbell_to_app();
        }
    } else if (op == 0x0Du || op == 0x11u) {    /* LL_REJECT(_EXT)_IND      */
        /* The peripheral has no key.  Its refusal follows its LL_ENC_RSP,
         * so it ends a start in any state before LL_START_ENC_REQ. */
        if (fll_enc == FLL_CENC_RSP || fll_enc == FLL_CENC_KEY ||
            fll_enc == FLL_CENC_START) {
            ls->enc_fail = (op == 0x0Du) ? buf[4] : buf[5];
            fll_enc = FLL_ENC_OFF;
            fll_cenc_req = 0u;
            flpr_doorbell_to_app();
        }
    } else if (op == 0x16u || (op == 0x17u && fll_phy_proc)) {
        /* LL_PHY_REQ, or LL_PHY_RSP to this side's: the PHYs the peer takes
         * both ways.  The event loop answers with LL_PHY_UPDATE_IND. */
        if (buf[1] >= 3u) {
            fll_phy_peer = (uint8_t)(buf[4] & buf[5] & 0x07u);
            fll_phy_answer = 1u;
        }
    } else if (op == 0x0Fu) {                   /* LL_CONNECTION_PARAM_REQ  */
        /* CtrData: IntervalMin, IntervalMax, Latency, Timeout (2 each) at
         * buf[4..11]: the event loop indicates the least interval asked
         * for, at least 7.5 ms. */
        if (buf[1] >= 9u) {
            uint16_t lo = (uint16_t)(buf[4] | ((uint16_t)buf[5] << 8));
            uint16_t hi = (uint16_t)(buf[6] | ((uint16_t)buf[7] << 8));
            fll_cuo_interval = (lo < 6u) ? ((hi < 6u) ? 6u : hi) : lo;
            fll_cuo_latency = (uint16_t)(buf[8] | ((uint16_t)buf[9] << 8));
            fll_cuo_timeout = (uint16_t)(buf[10] | ((uint16_t)buf[11] << 8));
            fll_cu_owed = 1u;
        }
    } else if (op != 0x09u && op != 0x13u && op != 0x07u &&
               op != 0x15u && op != 0x17u) {
        fll_reply_ctrl(0x07u, &op, 1u);         /* LL_UNKNOWN_RSP           */
    }
}

/**
 * @brief Dispatch a new RX PDU: LL control is handled here, an L2CAP
 *        fragment goes unchanged to the M33 host over f2a.
 */
static void fll_handle_rx(const uint8_t *buf, tiku_flpr_shared_t *sh)
{
    uint8_t llid = buf[0] & 0x03u, op;
    if (buf[1] == 0u) {
        return;
    }
    if (llid == 0x02u || llid == 0x01u) {       /* L2CAP fragment -> host    */
        /* len>0 (empty PDU returned); a length byte fits the mailbox. */
        uint8_t n = buf[1], i;
        for (i = 0u; i < n; i++) {
            sh->f2a_buf[i] = buf[3u + i];       /* payload starts at buf[3]  */
        }
        sh->f2a_len = n;
        sh->f2a_link = fll_i;
        sh->f2a_llid = llid;                    /* 2 start / 1 continuation  */
        sh->f2a_seq = sh->f2a_seq + 1u;         /* hand off to the M33       */
        flpr_doorbell_to_app();
        return;
    }
    if (llid != 0x03u) {
        return;
    }
    op = buf[3];
    ls->ll_trace[ls->ll_trace_n & 15u] =
        (uint8_t)(op | (fll_rx_enc ? 0x80u : 0x00u));
    ls->ll_trace_n = ls->ll_trace_n + 1u;
    if (op == 0x0Cu) {                          /* VERSION_IND -> reply     */
        if (!fll_sent_vers) {
            static const uint8_t v[5] = { 0x0Cu, 0x59u, 0x00u, 0x01u, 0x00u };
            fll_reply_ctrl(0x0Cu, v, 5u);
            fll_sent_vers = 1u;
        }
    } else if (op == 0x02u) {                   /* LL_TERMINATE_IND         */
        fll_terminate = 1u;                     /* ack it, then end         */
        fll_reason = (buf[1] >= 2u) ? buf[4] : 0x13u;   /* its ErrorCode    */
    } else if (op == 0x12u) {                   /* LL_PING_REQ -> RSP       */
        fll_reply_ctrl(0x13u, (const uint8_t *)0, 0u);
    } else if (op == 0x08u || op == 0x0Eu) {    /* FEATURE_REQ -> RSP       */
        /* Octet 0 of FeatureSet is the AND of both sides' features; this LL
         * offers bit 0 there, LE Encryption, bit 1, the connection
         * parameters request procedure, and bit 5, data length extension.
         * A central that reads bit 0 clear does not start encryption on the
         * link.  Octet 1 offers the 2M and Coded PHYs (bits 8 and 11). */
        uint8_t feat[8] = { 0u };
        if (buf[1] >= 9u) {
            feat[0] = (uint8_t)(buf[4] & 0x23u);
        }
        feat[1] = 0x09u;
        fll_reply_ctrl(0x09u, feat, 8u);
    } else if (op == 0x14u || op == 0x15u) {    /* LL_LENGTH_REQ / _RSP      */
        /* Either side may ask; a request is answered with this side's
         * octets, and both settle the octets each way. */
        if (buf[1] >= 9u) {
            if (op == 0x14u) {
                uint8_t d[8];
                fll_len_ctrdata(d);
                fll_reply_ctrl(0x15u, d, 8u);
            } else {
                fll_len_out = 0u;
            }
            fll_len_take(&buf[4]);
        }
    } else if ((op == 0x07u && buf[1] >= 2u &&
                (buf[4] == 0x16u || buf[4] == 0x0Fu)) ||
               (op == 0x11u && buf[1] >= 3u &&
                (buf[4] == 0x16u || buf[4] == 0x0Fu))) {
        /* The peer refused this side's LL_PHY_REQ or
         * LL_CONNECTION_PARAM_REQ: LL_UNKNOWN_RSP, or LL_REJECT_EXT_IND
         * with its code. */
        uint8_t code = (op == 0x07u) ? 0x1Au : buf[5];
        if (buf[4] == 0x16u && fll_phy_proc) {
            fll_phy_proc = 0u;
            fll_phy_done(code);
        } else if (buf[4] == 0x0Fu && fll_cu_out == 2u) {
            fll_cu_out = 0u;
            fll_cu_done(code);
        }
    } else if (fll_central) {
        fll_handle_rx_central(buf, op);
    } else if (op == 0x01u) {                   /* LL_CHANNEL_MAP_UPDATE_IND*/
        /* CtrData (payload[1..]): ChM[5], Instant[2].  payload[n]=buf[3+n].
         * No control response -- an IND is applied at its Instant, not
         * answered; the LL ack (NESN) already confirms receipt. */
        if (buf[1] >= 8u) {
            uint8_t i;
            for (i = 0u; i < 5u; i++) {
                fll_cm_map[i] = buf[4u + i];
            }
            fll_cm_instant = (uint16_t)(buf[9] | ((uint16_t)buf[10] << 8));
            fll_cm_pending = 1u;
        }
    } else if (op == 0x00u) {                   /* LL_CONNECTION_UPDATE_IND */
        /* CtrData: WinSize, WinOffset[2], Interval[2], Latency[2],
         * Timeout[2], Instant[2]; the Instant opens the new transmit
         * window after the old interval's anchor. */
        if (buf[1] >= 12u) {
            fll_cu_winsize   = buf[4];
            fll_cu_winoffset = (uint16_t)(buf[5] | ((uint16_t)buf[6] << 8));
            fll_cu_interval = (uint16_t)(buf[7] | ((uint16_t)buf[8] << 8));
            fll_cu_latency  = (uint16_t)(buf[9] | ((uint16_t)buf[10] << 8));
            fll_cu_timeout  = (uint16_t)(buf[11] | ((uint16_t)buf[12] << 8));
            fll_cu_instant  = (uint16_t)(buf[13] | ((uint16_t)buf[14] << 8));
            fll_cu_pending  = 1u;
        }
    } else if (op == 0x0Fu) {                   /* LL_CONNECTION_PARAM_REQ  */
        /* The central asks: accepted as asked, and its
         * LL_CONNECTION_UPDATE_IND follows. */
        if (buf[1] >= 24u) {
            fll_reply_ctrl(0x10u, &buf[4], 23u); /* LL_CONNECTION_PARAM_RSP */
        }
    } else if (op == 0x03u) {                   /* LL_ENC_REQ               */
        /* CtrData Rand[8] EDIV[2] SKDm[8] IVm[4] at buf[4..25], posted for
         * the M33; data waits until the procedure ends. */
        if (fll_enc == FLL_ENC_OFF && buf[1] >= 23u) {
            uint8_t i;
            for (i = 0u; i < 8u; i++) {
                ls->enc_rand[i] = buf[4u + i];
                ls->enc_skdm[i] = buf[14u + i];
            }
            ls->enc_ediv = (uint16_t)(buf[12] | ((uint16_t)buf[13] << 8));
            for (i = 0u; i < 4u; i++) {
                ls->enc_ivm[i] = buf[22u + i];
            }
            fll_enc_seq = ls->enc_req_seq + 1u;
            ls->enc_req_seq = fll_enc_seq;
            fll_enc = FLL_ENC_SKD;
            flpr_doorbell_to_app();
        }
    } else if (op == 0x06u) {                   /* LL_START_ENC_RSP          */
        if (fll_enc == FLL_ENC_START) {
            fll_enc = FLL_ENC_RSP;              /* the reply goes encrypted  */
        }
    } else if (op == 0x0Au) {                   /* LL_PAUSE_ENC_REQ: a key   */
        if (fll_enc == FLL_ENC_ON) {            /* refresh, then a restart   */
            fll_enc = FLL_ENC_PAUSING;
        }
    } else if (op == 0x0Bu) {                   /* LL_PAUSE_ENC_RSP          */
        if (fll_enc == FLL_ENC_PAUSED) {
            fll_enc = FLL_ENC_OFF;              /* the LL_ENC_REQ comes next */
        }
    } else if (op == 0x16u) {                   /* LL_PHY_REQ (PHY update)  */
        /* The PHYs this side takes, both ways; the central chooses, and its
         * LL_PHY_UPDATE_IND settles this side's request as well. */
        uint8_t rsp[2];
        rsp[0] = (uint8_t)fll_phy_mine();
        rsp[1] = rsp[0];
        fll_reply_ctrl(0x17u, rsp, 2u);         /* LL_PHY_RSP              */
    } else if (op == 0x18u) {                   /* LL_PHY_UPDATE_IND        */
        /* CtrData: PHY_C_TO_P[1] PHY_P_TO_C[1] Instant[2] at buf[4..7].
         * Symmetric switch: the RX (C->P) and TX (P->C) take the same PHY;
         * apply RADIO MODE/PCNF0 at the Instant.  0=1M 1=2M 2=Coded S8. */
        if (buf[1] >= 5u && (buf[4] | buf[5]) == 0u) {
            /* No change: this side's request ends here. */
            if (fll_phy_proc) {
                fll_phy_proc = 0u;
                fll_phy_done(0u);
            }
        } else if (buf[1] >= 5u) {
            uint8_t to = (buf[4] != 0u) ? buf[4] : buf[5];
            fll_phy_new = ((to & 0x04u) != 0u) ? 2u
                        : ((to & 0x02u) != 0u) ? 1u : 0u;
            fll_phy_instant = (uint16_t)(buf[6] | ((uint16_t)buf[7] << 8));
            fll_phy_pending = 1u;
            fll_phy_proc = 0u;                  /* reported at the switch    */
        }
    } else if (op != 0x09u && op != 0x13u && op != 0x07u &&
               op != 0x15u && op != 0x17u) {
        fll_reply_ctrl(0x07u, &op, 1u);         /* LL_UNKNOWN_RSP           */
    }
}

/* Connection events for the held link, on TIMER10's time line: the
 * CONNECT_IND's PHYEND cleared the timer, so it counts 2 MHz ticks from the
 * request's end, the reference the spec times the first event from.  Each
 * event opens RX around its nominal anchor, widened by both clocks' drift
 * since the last packet caught, on the CSA#1 channel advanced once per
 * interval, caught or missed.  ADDRESS and PHYEND are captured over DPPI
 * (CC[4], CC[3]), and COMPARE[0] fires the reply's TXEN at the T_IFS the
 * scan responses use; CC[5] is a software read of now. */
static uint8_t conn_txb[TIKU_FLPR_DLE_BUF_SIZE]   __attribute__((aligned(4)));
static uint8_t conn_datrx[TIKU_FLPR_DLE_BUF_SIZE] __attribute__((aligned(4)));

/* DPPIC10 channels between the RADIO and TIMER10, for advertising's timed
 * scan response and the connection's timed replies. */
#define FLPR_DPPI_CH_PHYEND  3u
#define FLPR_DPPI_CH_ADDR    4u
#define FLPR_DPPI_CH_TXEN    5u

#define T10_PER_US         2u      /* TIMER10 ticks per microsecond         */
#define CONN_RX_EARLY_US  60u      /* RX ramp-up and polling ahead of a     */
                                   /* window                                */
#define CONN_RX_LATE_US   60u      /* RX stays open past the latest start   */
#define CONN_SCA_LOCAL    50u      /* this side's clock accuracy, in ppm    */
#define CONN_REPLY_TICKS  200u     /* PHYEND to TXEN: 150 us on air         */
#define CONN_TX_RAMP_TICKS 100u    /* TXEN to the first bit on air          */

static const uint16_t fll_sca_table[8] = {
    500u, 250u, 150u, 100u, 75u, 50u, 30u, 20u
};

/** @brief TIMER10 now, in ticks. */
static inline uint32_t t10_now(void)
{
    NRF_TIMER10_NS->TASKS_CAPTURE[5] = 1u;
    return NRF_TIMER10_NS->CC[5];
}

/*---------------------------------------------------------------------------*/
/* Sleeping between radio events                                             */
/*---------------------------------------------------------------------------*/

/* The VPR's CLIC: interrupt @p n's control word, and that word enabled at
 * the highest level and not pending.  mstatus keeps interrupts disabled, so
 * an enabled one that goes pending ends a WFI and is never taken. */
#define FLPR_CLICINT(n)   (*(volatile uint32_t *)(0xF0001000u + 4u * (n)))
#define FLPR_CLIC_ARMED   ((0xFFu << 24) | (3u << 22) | (1u << 17) | \
                           (1u << 16) | (1u << 8))
#define FLPR_CLIC_OFF     (FLPR_CLIC_ARMED & ~(1u << 8))
#define FLPR_IRQ_TIMER10  133u
#define T10_CC_WAKE       6u       /* TIMER10 compare that ends a doze      */

/* Ticks ahead of the time asked for that a doze or a nap ends: the wake
 * from WFI and the code up to the caller's own wait. */
#define FLPR_WAKE_TICKS      (150u * T10_PER_US)
/* The shortest wait worth a doze, and worth asking the app core for a nap. */
#define FLPR_DOZE_MIN_TICKS  (400u * T10_PER_US)
#define FLPR_NAP_MIN_TICKS   (4000u * T10_PER_US)

/** @brief Select sleep state SLEEP, the core's clock off in WFI
 *         (VPRNORDICSLEEPCTRL, CSR 0x7C1), and arm the wake task. */
static void flpr_sleep_init(void)
{
    __asm__ volatile ("csrw 0x7C1, %0" :: "r"(5u));
    FLPR_CLICINT(TIKU_FLPR_WAKE_TASK) = FLPR_CLIC_ARMED;
}

/** @brief One WFI, which the wake task or an armed compare of TIMER10 ends;
 *         the task is cleared after it, and the caller tests again what it
 *         waits for. */
static void flpr_wfi(void)
{
    __asm__ volatile ("wfi");
    __asm__ volatile ("csrc 0x7E0, %0" :: "r"(1u << TIKU_FLPR_WAKE_TASK));
    FLPR_CLICINT(TIKU_FLPR_WAKE_TASK) = FLPR_CLIC_ARMED;
}

/**
 * @brief Sleep until FLPR_WAKE_TICKS before TIMER10 reads @p target, or
 *        until a command is posted; TIMER10 and the HF clock run on.
 */
static void flpr_doze_until(const tiku_flpr_shared_t *sh, uint32_t target)
{
    NRF_TIMER_Type *t = NRF_TIMER10_NS;

    target -= FLPR_WAKE_TICKS;
    if ((int32_t)(target - t10_now()) < (int32_t)FLPR_DOZE_MIN_TICKS) {
        return;
    }
    t->CC[T10_CC_WAKE] = target;
    t->EVENTS_COMPARE[T10_CC_WAKE] = 0u;
    FLPR_CLICINT(FLPR_IRQ_TIMER10) = FLPR_CLIC_ARMED;
    t->INTENSET = 1u << (16u + T10_CC_WAKE);
    while ((int32_t)(t10_now() - target) < 0 && sh->cmd == 0u) {
        flpr_wfi();
        t->EVENTS_COMPARE[T10_CC_WAKE] = 0u;
        FLPR_CLICINT(FLPR_IRQ_TIMER10) = FLPR_CLIC_ARMED;
    }
    t->INTENCLR = 1u << (16u + T10_CC_WAKE);
    FLPR_CLICINT(FLPR_IRQ_TIMER10) = FLPR_CLIC_OFF;
}

/**
 * @brief Ask the app core for a nap until FLPR_WAKE_TICKS before TIMER10
 *        would read @p target (see tiku_flpr_ipc.h): TIMER10, the crystal
 *        and constant latency are off for it.
 * @return the ticks to take off every TIMER10 time kept across the nap,
 *         @p target included; 0 when there was no nap
 */
static uint32_t flpr_nap_until(tiku_flpr_shared_t *sh, uint32_t target)
{
    NRF_UARTE_Type *u = TIKU_RADIO_KICK_NS;
    uint32_t seq, base, spin;
    int32_t  slack;

    target -= FLPR_WAKE_TICKS;
    if (sh->cmd != 0u ||
        (int32_t)(target - t10_now()) < (int32_t)FLPR_NAP_MIN_TICKS) {
        return 0u;
    }
    /* The clock-request UARTE off: enabled, it draws current through the
     * nap.  The next request enables it again. */
    if (u->ENABLE != 0u) {
        u->EVENTS_TXSTOPPED  = 0u;
        u->TASKS_DMA.TX.STOP = 1u;
        for (spin = 0u; spin < 8000u && u->EVENTS_TXSTOPPED == 0u; spin++) {
        }
        u->ENABLE = 0u;
    }
    sh->nap_target = target;
    seq = sh->nap_req_seq + 1u;
    sh->nap_req_seq = seq;
    __asm__ volatile ("fence" ::: "memory");
    flpr_doorbell_to_app();
    while (sh->nap_ack_seq != seq) {
        flpr_wfi();
    }
    base = sh->nap_base;
    if (base != 0u) {
        slack = (int32_t)((target - base) - t10_now());
        if (slack < sh->nap_slack) {
            sh->nap_slack = slack;
        }
    }
    return base;
}

/** @brief The ADDRESS event's lag behind a packet's start on the current
 *         PHY, in us: the preamble and access address, and on Coded the
 *         coding indicator and TERM1 the event waits for as well.
 */
static uint32_t conn_aa_us(uint32_t phy)
{
    return (phy == 2u) ? 392u : (phy == 1u) ? 24u : 40u;
}

/** @brief TIMER10 ticks from a received packet's PHYEND to the reply's
 *         TXEN, for 150 us between the two on air.  A Coded packet's PHYEND
 *         comes 20 us later than a 1M or 2M packet's.
 */
static uint32_t conn_reply_ticks(uint32_t phy)
{
    return (phy == 2u) ? CONN_REPLY_TICKS - 40u : CONN_REPLY_TICKS;
}

/** @brief Window widening after @p dt ticks without a packet: both clocks'
 *         drift over that span plus 32 us, in ticks. */
static uint32_t conn_widen(uint32_t dt)
{
    uint32_t ms = dt / (1000u * T10_PER_US);
    return (((ms * (fll_sca_ppm + CONN_SCA_LOCAL)) / 1000u) + 1u + 32u)
           * T10_PER_US;
}

/* Polls for a data packet's end: enough for the longest, 251 octets with
 * the MIC at 1M or a Coded S8 packet, about 2.7 ms. */
#define CONN_PKT_SPINS  400000u

/** @brief Poll event register @p ev until it is nonzero, @p n times at most;
 *         1 when it was. The event stays set. */
static uint8_t conn_wait(volatile uint32_t *ev, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; i++) {
        if (*ev != 0u) {
            return 1u;
        }
    }
    return 0u;
}

/** @brief Stop the RADIO, and wait until it is off. */
static void flpr_radio_off(void)
{
    NRF_RADIO_NS->TASKS_DISABLE = 1u;
    (void)conn_wait(&NRF_RADIO_NS->EVENTS_DISABLED, 8000u);
}

static uint8_t conn_datrx2[TIKU_FLPR_DLE_BUF_SIZE] __attribute__((aligned(4)));

/** @brief Take a new packet's payload from @p b: decrypted when the link
 *         encrypts, then LL control handled here or the L2CAP fragment
 *         passed to the host.
 *  @return 0, or 1 with fll_reason set when the MIC does not match. */
static uint8_t conn_take(uint8_t *b, tiku_flpr_shared_t *sh)
{
    if (fll_rx_enc) {
        uint8_t n = b[1];
        if (n < 5u || !flpr_ccm(1u, (uint8_t)!fll_central, fll_rx_ctr, b[0],
                                &b[3], (uint8_t)(n - 4u))) {
            ls->mic_info = (uint32_t)b[0] | ((uint32_t)n << 8) |
                           (fll_rx_ctr << 16);
            fll_reason = 0x3Du;                 /* MIC failure               */
            return 1u;
        }
        b[1] = (uint8_t)(n - 4u);
        fll_rx_ctr++;
    }
    fll_handle_rx(b, sh);
    return 0u;
}

/** @brief TIMER10 count past which an event whose next anchor is @p next
 *         takes no further packet: the longest packet each way on @p phy,
 *         the turnarounds, and the wake ahead of that anchor. */
static uint32_t conn_more_limit(uint32_t next, uint32_t phy)
{
    return next - (2u * ((phy == 1u) ? 1064u : 2120u) + 300u + 1500u)
                  * T10_PER_US;
}

/** @brief 1 while an event may go on past a packet: before @p limit, on
 *         1M or 2M, with no control PDU pending or waiting, no encryption
 *         start under way and no end of the link asked for. */
static uint8_t conn_more_ok(const tiku_flpr_shared_t *sh, uint32_t limit)
{
    return (uint8_t)(fll_host_ok() && !fll_term_sent && !fll_terminate &&
                     fll_cw_n == 0u && ls->conn_term == 0u &&
                     !(fll_tx_len != 0u && fll_tx_llid == 3u) &&
                     ls->conn_phy != 2u && sh->cmd == 0u &&
                     (int32_t)(limit - t10_now()) > 0);
}

/* A pending PDU this long is on air long enough for the next to be staged
 * meanwhile. */
#define CONN_STAGE_MIN_LEN  64u

/**
 * @brief Carry a connection event on past its first packet each way, this
 *        side's next packet armed on COMPARE[0] or @p started.
 *
 * Each good packet from the peer is answered, by the central only while
 * either side has more, until @p limit, a silence, a bad CRC or a control
 * PDU; payloads are taken and fed while the radio turns around.
 *
 * @param prev    The packet whose payload is still to be taken, or NULL.
 * @param sent    1 when the armed packet carries the pending PDU.
 * @param expect  1 to listen after the armed packet.
 * @return 0, or 1 when a MIC did not match (fll_reason is set).
 */
static uint8_t conn_more(tiku_flpr_shared_t *sh, uint32_t limit,
                         uint8_t *prev, uint8_t sent, uint8_t expect,
                         uint8_t started)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    NRF_DPPIC_Type *d = NRF_DPPIC10_NS;
    uint32_t n = 0u, t_end, close;
    uint8_t *rxb, *txp, got, h, rc, ok;

    for (;;) {
        if (!started) {
            if (!conn_wait(&r->EVENTS_READY, 20000u)) {
                d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
                r->TASKS_DISABLE = 1u;          /* TXEN never came           */
                ls->conn_tx_late = ls->conn_tx_late + 1u;
                (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
                break;
            }
            fll_tx_sent = sent;                 /* what the peer acks next   */
        }
        started = 0u;
        if (sent && fll_tx_len >= CONN_STAGE_MIN_LEN) {
            fll_feed(sh);                       /* staged while it is on air */
        }
        (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
        d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
        if (!expect) {
            break;
        }
        t_end = t->CC[3];                       /* this packet's end         */
        rxb = (prev == conn_datrx) ? conn_datrx2 : conn_datrx;
        r->PACKETPTR = (uint32_t)rxb;
        r->EVENTS_ADDRESS  = 0u;
        r->EVENTS_PHYEND   = 0u;
        r->EVENTS_DISABLED = 0u;
        r->EVENTS_CRCOK    = 0u;
        r->EVENTS_CRCERROR = 0u;
        (void)r->EVENTS_DISABLED;
        r->TASKS_RXEN = 1u;
        if (prev != (uint8_t *)0) {
            if (conn_take(prev, sh)) {
                flpr_radio_off();
                return 1u;
            }
            prev = (uint8_t *)0;
        }
        fll_feed(sh);
        close = t_end + (150u + conn_aa_us(ls->conn_phy) + CONN_RX_LATE_US)
                        * T10_PER_US;
        got = 0u;
        while ((int32_t)(t10_now() - close) < 0) {
            if (r->EVENTS_ADDRESS != 0u) {
                break;
            }
        }
        got = (uint8_t)(r->EVENTS_ADDRESS != 0u);
        if (!got) {
            flpr_radio_off();              /* the peer ended the event  */
            break;
        }
        (void)conn_wait(&r->EVENTS_PHYEND, CONN_PKT_SPINS);
        t_end = t->CC[3];
        t->CC[0] = t_end + conn_reply_ticks(ls->conn_phy);
        t->EVENTS_COMPARE[0] = 0u;
        r->EVENTS_READY = 0u;
        d->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
        (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
        r->EVENTS_DISABLED = 0u;
        __asm__ volatile ("fence iorw, iorw" ::: "memory");
        if ((int32_t)(t->CC[0] - t10_now()) < 8) {
            /* The work above outlasted the packet: no time to answer. */
            d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
            r->TASKS_DISABLE = 1u;
            ls->conn_more_late = ls->conn_more_late + 1u;
            break;
        }
        if (r->EVENTS_CRCOK == 0u) {
            d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
            break;                              /* the peer sends it again   */
        }
        n++;
        h = rxb[0];
        rc = flpr_ll_ack(&fll_sn, &fll_nesn, (uint8_t)((h >> 3) & 1u),
                         (uint8_t)((h >> 2) & 1u), (uint8_t)(rxb[1] != 0u),
                         (uint8_t)(rxb[1] == 0u || (h & 0x03u) == 0x03u ||
                                   sh->f2a_ack == sh->f2a_seq));
        if ((rc & 2u) && fll_tx_sent) {
            fll_landed();
        }
        if (rc & 1u) {
            prev = rxb;
        }
        ok = (uint8_t)(conn_more_ok(sh, limit) &&
                       !((h & 0x03u) == 0x03u && rxb[1] != 0u));
        txp = conn_pick(sh, ok, &sent);
        if (fll_central) {
            if (!ok || !((h & 0x10u) || fll_tx_len != 0u ||
                         fll_host_waits(sh))) {
                d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
                break;                          /* neither side has more     */
            }
            expect = 1u;
        } else {
            expect = (uint8_t)(ok && ((h & 0x10u) || (txp[0] & 0x10u)));
        }
        r->PACKETPTR = (uint32_t)txp;
    }
    ls->conn_more = ls->conn_more + n;
    if (n > ls->conn_more_max) {
        ls->conn_more_max = n;
    }
    if (prev != (uint8_t *)0 && conn_take(prev, sh)) {
        return 1u;
    }
    return 0u;
}

/* What each slot holds: nothing, the advertiser's or the initiator's job
 * for a link (conn_state 0), or a link. */
#define SLOT_FREE  0u
#define SLOT_JOB   1u
#define SLOT_LINK  2u
static uint8_t slot_kind[TIKU_FLPR_LINKS];

/**
 * @brief Take a connection update whose Instant event @p cec has reached:
 *        the transmit window moves @p nominal and sets @p span, and the
 *        interval @p ci and the timeout @p to change, all in TIMER10 ticks.
 */
static void fll_cu_take(uint16_t cec, uint32_t *nominal, uint32_t *span,
                        uint32_t *ci, uint32_t *to)
{
    if (!fll_cu_pending || (uint16_t)(cec - fll_cu_instant) >= 0x8000u) {
        return;
    }
    *nominal += (uint32_t)fll_cu_winoffset * 1250u * T10_PER_US;
    *span = (uint32_t)fll_cu_winsize * 1250u * T10_PER_US;
    *ci = (uint32_t)fll_cu_interval * 1250u * T10_PER_US;
    *to = (uint32_t)fll_cu_timeout * 10000u * T10_PER_US;
    ls->conn_interval = fll_cu_interval;
    ls->conn_timeout  = fll_cu_timeout;
    ls->conn_latency  = fll_cu_latency;
    fll_cu_pending = 0u;
    fll_cu_out = 0u;
    ls->conn_cu = ls->conn_cu + 1u;
    fll_cu_done(0u);
}

/** @brief The earlier of @p next and another link's next event: the time
 *         the event of the link in use is to be over by. */
static uint32_t fll_event_end(uint32_t next)
{
    uint8_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (i != fll_i && slot_kind[i] == SLOT_LINK &&
            (int32_t)(fll_links[i].h_nominal - next) < 0) {
            next = fll_links[i].h_nominal;
        }
    }
    return next;
}
/* The job under way, one at a time: 0 none, 1 advertising, 2 initiating;
 * and its slot. */
static uint8_t  job_kind, job_slot;

/* An advertiser between its events, the job's or a set's: the ADV_EXT_IND
 * it sends on the primaries; the TIMER10 ticks an event takes at most and
 * the TIMER10 time of the next; its advDelay generator and the host's gap;
 * its AUX_ADV_IND and AUX_SCAN_RSP in the pool; its kind
 * (tiku_flpr_conn_t's ext, 0 off), PHYs and secondary channel; and the
 * AdvA it answers for. */
struct fadv {
    uint8_t  extpdu[12];
    uint32_t span, next, lcg, gap_us;
    const volatile uint8_t *pdu, *rsp;
    /* A set's periodic train: the TIMER10 ticks of its interval (0 none)
     * and the start of its next AUX_SYNC_IND; its access address and CRC
     * init; that PDU in the pool; and its event counter. */
    uint32_t per_ticks, per_next, per_aa, per_crcinit;
    const volatile uint8_t *per_pdu;
    uint16_t per_ctr;
    uint8_t  ext, pri, sec, aux_ch;
    uint8_t  addr[6];
};

/* The periodic sync: its TIKU_FLPR_SYNC_ state; the train it looks for;
 * and once found its PHY, channel map, event counter, access address, CRC
 * init, interval in TIMER10 ticks, the start of its next AUX_SYNC_IND with
 * the ticks that start may be late by, the last one taken, the ticks
 * without one that lose it, and both clocks' accuracy in ppm. */
static struct {
    uint8_t  on, phy, sid, atype;
    uint8_t  addr[6], chm[5];
    uint16_t ctr;
    uint32_t aa, crcinit, ticks, next, unit, last, timeout, ppm;
} psy;
static struct fadv fadv_ctx[TIKU_FLPR_SETS + 1u];
/* The job's advertiser, behind the sets'; and the one worked on. */
#define FADV_JOB    (&fadv_ctx[TIKU_FLPR_SETS])
static struct fadv *fa = FADV_JOB;
#define adv_extpdu  (fa->extpdu)
#define adv_span    (fa->span)
#define adv_next    (fa->next)
#define adv_lcg     (fa->lcg)
#define adv_gap_us  (fa->gap_us)
#define adv_ext     (fa->ext)
#define adv_pri     (fa->pri)
#define adv_sec     (fa->sec)
#define adv_aux_ch  (fa->aux_ch)
#define adv_addr    (fa->addr)

/** @brief Work on link @p i from here on. */
static void fll_use(tiku_flpr_shared_t *sh, uint8_t i)
{
    fll_i = i;
    fll = &fll_links[i];
    ls = &sh->link[i];
}

/** @brief 1 when TIKU_FLPR_CMD_CONN_STOP waits for the link in use. */
static uint8_t fll_stopped(const tiku_flpr_shared_t *sh)
{
    return (uint8_t)(sh->cmd == TIKU_FLPR_CMD_CONN_STOP &&
                     sh->cmd_link == fll_i);
}

/* What the job hands the link it makes: its first PHY, and CSA#2. */
static uint8_t fll_begin_phy, fll_begin_csa2;

/** @brief Set the RADIO's MODE and packet format for @p phy: 0 1M, 1 2M,
 *         2 Coded S8. */
static void fll_radio_phy(NRF_RADIO_Type *r, uint32_t phy)
{
    if (phy == 2u) {
        r->MODE  = 5u;
        r->PCNF0 = (8u << 0) | (1u << 8) | (1u << 20) |
                   (3u << 24) | (2u << 22) | (3u << 29);
    } else if (phy == 1u) {
        r->MODE  = 4u;
        r->PCNF0 = (8u << 0) | (1u << 8) | (1u << 20) | (1u << 24);
    } else {
        r->MODE  = 3u;
        r->PCNF0 = (8u << 0) | (1u << 8) | (1u << 20);
    }
}

/** @brief Set the RADIO for the advertising channels: 1M, their access
 *         address and CRC init. */
static void fll_radio_adv(NRF_RADIO_Type *r)
{
    r->MODE    = 3u;
    r->PCNF0   = (8u << 0) | (1u << 8) | (1u << 20);
    r->BASE0   = 0x89BED600u;                    /* access addr 0x8E89BED6   */
    r->PREFIX0 = 0x0000008Eu;
    r->CRCINIT = 0x00555555u;                    /* advertising CRC init     */
}

/** @brief Set the RADIO for access address @p aa with CRC init
 *         @p crcinit, on @p phy. */
static void fll_radio_aa(NRF_RADIO_Type *r, uint32_t aa, uint32_t crcinit,
                         uint32_t phy)
{
    r->BASE0   = aa << 8;                        /* BALEN=3: base in top 3 B */
    r->PREFIX0 = (aa >> 24) & 0xFFu;
    r->CRCINIT = crcinit & 0x00FFFFFFu;
    fll_radio_phy(r, phy);
}

/** @brief Set the RADIO for the link in use: its access address, CRC init
 *         and PHY. */
static void fll_radio_link(NRF_RADIO_Type *r)
{
    fll_radio_aa(r, ls->conn_aa, ls->conn_crcinit, ls->conn_phy);
}

/**
 * @brief Nap until TIMER10 would read @p target, as flpr_nap_until(), and
 *        move every slot's stored times onto the timeline the nap left.
 * @return The shift, which the caller takes off the times it holds itself.
 */
static uint32_t flpr_nap_all(tiku_flpr_shared_t *sh, uint32_t target)
{
    uint32_t base = flpr_nap_until(sh, target);
    uint8_t  i;

    if (base != 0u) {
        for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
            fll_links[i].h_nominal -= base;
            fll_links[i].h_last -= base;
            fll_links[i].h_t0 -= base;
        }
        for (i = 0u; i <= TIKU_FLPR_SETS; i++) {
            fadv_ctx[i].next -= base;
            fadv_ctx[i].per_next -= base;
        }
        psy.next -= base;
        psy.last -= base;
    }
    return base;
}

/**
 * @brief Begin holding the link captured in the conn_* fields: its state
 *        reset, its timeline set from the CONNECT_IND.
 */
static void flpr_link_begin(tiku_flpr_shared_t *sh)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    uint32_t aa = ls->conn_aa, crcinit = ls->conn_crcinit;
    uint8_t  i;

    fll->h_hop = ls->conn_hop;
    fll->h_last_un = 0u;
    fll->h_event = 0u;
    fll->h_ci = (uint32_t)ls->conn_interval * 1250u * T10_PER_US;
    fll->h_to = (uint32_t)ls->conn_timeout * 10000u * T10_PER_US;
    /* The central's first packet starts anywhere in the transmit window:
     * nominal is its earliest start, span its extra length. */
    fll->h_nominal = fll->h_t0 +
                     (1250u + (uint32_t)ls->conn_winoffset * 1250u)
                     * T10_PER_US;
    fll->h_span = (uint32_t)ls->conn_winsize * 1250u * T10_PER_US;
    fll->h_last = fll->h_t0;                     /* last anchor caught       */
    fll->h_established = 0u;
    fll->h_lost = 0u;
    fll->h_cec = 0u;                             /* connEventCount (wraps)    */

    for (i = 0u; i < 5u; i++) {
        fll->h_chmap[i] = ls->conn_chm[i];
    }
    fll_central = (uint8_t)(ls->conn_role != 0u);
    fll_cenc_req = 0u;
    /* The handshake's replies start afresh: both roles count their own
     * starts, and one role's reply left behind would answer the other's
     * next start with stale SKDs and a stale key. */
    ls->enc_rsp_seq = 0u;
    ls->enc_key_seq = 0u;
    ls->ll_trace_magic = 0x4C4C5452u;
    for (i = 0u; i < 16u; i++) {
        ls->ll_trace[i] = 0xFFu;
    }
    ls->ll_trace_n = 0u;
    ls->mic_info = 0u;
    /* Reset the LL / L2CAP-transport state for this connection. */
    fll_tx_len = 0u; fll_tx_llid = 0u; fll_sent_vers = 0u; fll_tx_sent = 0u;
    fll_txn_len = 0u; fll_slot_busy = 0u;
    fll_txi = 0u; fll_tx = fll_txbuf[0];
    fll_cw_head = 0u; fll_cw_n = 0u;             /* no control PDU waiting    */
    fll_sn = 0u; fll_nesn = 0u;
    fll_cm_pending = 0u; fll_cu_pending = 0u;    /* no update armed           */
    fll_terminate = 0u;
    fll_term_sent = 0u;
    fll_reason = 0x16u;                          /* ended here, unless ...    */
    fll_enc = FLL_ENC_OFF;                       /* every link starts clear   */
    /* A start the host asked for counts from this link on: the peripheral's
     * count, or a request left from an earlier link, starts none here. */
    fll_enc_seq = ls->enc_start_seq;
    fll_enc_refresh = 0u;
    fll_rx_enc = 0u;
    fll_tx_enc = 0u;
    fll_rx_ctr = 0u;
    fll_tx_ctr = 0u;
    ls->enc_on = 0u;
    ls->dle_max = 0u;                            /* 0 = 27 octets, pre-DLE    */
    fll_phy_pending = 0u;                        /* 1M until an update        */
    fll_phy_proc = 0u;
    fll_phy_answer = 0u;
    fll_phy_pref = 0u;                           /* the default until asked   */
    fll_phy_seen = ls->phy_req_seq;              /* from this link on         */
    fll_cu_out = 0u;
    fll_cu_owed = 0u;
    fll_cu_seen = ls->cu_req_seq;
    fll_len_out = 0u;
    fll_len_want = 0u;
    fll_len_seen = ls->len_req_seq;
    fll_len_tx = 27u;
    fll_peer_rxt = 0u;
    fll_a2f_off = 0u;
    fll_len_rx = 27u;
    ls->len_tx = 27u;
    ls->len_rx = 27u;
    /* MAXLEN takes the longest payload with its MIC. */
    r->PCNF1 = (r->PCNF1 & ~0xFFu) | (TIKU_FLPR_DLE_MAX_OCTETS + 4u);
    /* A link made through an AUX_CONNECT_REQ starts on the PHY that
     * carried it, its channels by CSA#2; any other on 1M by CSA#1. */
    ls->conn_phy = fll_begin_phy; ls->conn_phy_evt = 0u;
    fll_csa2 = fll_begin_csa2;
    fll_begin_phy = 0u;
    fll_begin_csa2 = 0u;
    ls->conn_phy_mode = 0u;                      /* PHY-switch telemetry      */
    ls->conn_phy_addr = 0u; ls->conn_phy_crcok = 0u;
    ls->conn_sub = 0u;
    ls->conn_widen_us = 0u; ls->conn_late = 0u;
    ls->conn_misses = 0u; ls->conn_tx_late = 0u; ls->conn_first = 0xFFFFu;
    ls->conn_more = 0u; ls->conn_more_max = 0u; ls->conn_more_late = 0u;
    sh->nap_slack = 0x7FFFFFFF;
    ls->conn_err_min = 0x7FFFFFFF;
    ls->conn_err_max = -0x7FFFFFFF;

    r->BASE0   = aa << 8;                        /* BALEN=3: base in top 3 B */
    r->PREFIX0 = (aa >> 24) & 0xFFu;
    r->CRCINIT = crcinit & 0x00FFFFFFu;
}

/* TIMER10 ticks ahead of an event's start at which a command for another
 * slot is still let in first. */
#define FLL_DEFER_TICKS  (1000u * T10_PER_US)

/**
 * @brief Run the link's next connection event, or leave it for the next
 *        call when a command for another slot waits and there is time.
 * @return 1 when the link has ended: TIKU_FLPR_CMD_CONN_STOP,
 *         LL_TERMINATE_IND, a supervision timeout, or six intervals with
 *         no packet before the first.
 */
static uint8_t flpr_link_event(tiku_flpr_shared_t *sh)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    NRF_DPPIC_Type *d = NRF_DPPIC10_NS;
    uint8_t  hop = fll->h_hop, *chmap = fll->h_chmap;
    uint8_t  last_un = fll->h_last_un, k, i;
    uint32_t event = fll->h_event;
    uint32_t ci = fll->h_ci, to = fll->h_to;
    uint32_t nominal = fll->h_nominal, span = fll->h_span;
    uint32_t last = fll->h_last;
    uint8_t  established = fll->h_established;
    uint16_t cec = fll->h_cec;
    uint8_t  ran = 0u, ended = 1u, defer = 0u;

    for (;;) {
        uint32_t open, close, now, widen, t_end, limit = 0u;
        uint8_t  got = 0u, newdata, send_pend, expect = 0u;

        if (ran) {
            ended = 0u;                          /* one event a call          */
            break;
        }
        ran = 1u;

        /* Updates at their Instant (wrap-safe >=): the channel map before
         * this event's CSA#1 pick, a connection update's transmit window
         * after the old interval's anchor, and a PHY switch before the RX
         * arm, all where the central switches. */
        if (fll_cm_pending &&
            (uint16_t)(cec - fll_cm_instant) < 0x8000u) {
            for (i = 0u; i < 5u; i++) {
                chmap[i] = fll_cm_map[i];
                ls->conn_chm[i] = fll_cm_map[i];
            }
            fll_cm_pending = 0u;
            ls->conn_cm = ls->conn_cm + 1u;
        }
        fll_cu_take(cec, &nominal, &span, &ci, &to);
        if (fll_phy_pending &&
            (uint16_t)(cec - fll_phy_instant) < 0x8000u) {
            fll_radio_phy(r, fll_phy_new);
            fll_phy_pending = 0u;
            ls->conn_phy = fll_phy_new;
            ls->conn_phy_evt = ls->conn_events;  /* events at the switch      */
            ls->conn_phy_mode = r->MODE;         /* MODE read back            */
            fll_phy_done(0u);
        }

        if (fll_tx_len == 0u) {
            fll_slot_busy = 0u;
        } else if (fll_slot_busy < 255u) {
            fll_slot_busy++;
        }
        /* A control PDU that waited goes out first, when the slot is free
         * and no encryption start is under way (the gate host data uses). */
        if (fll_tx_len == 0u && fll_cw_n != 0u &&
            ((fll_enc == FLL_ENC_OFF && !fll_enc_refresh) ||
             fll_enc == FLL_ENC_ON)) {
            fll_queue_raw(3u, fll_cw[fll_cw_head], fll_cw_len[fll_cw_head]);
            fll_cw_head = (uint8_t)((fll_cw_head + 1u) % FLL_CW_SLOTS);
            fll_cw_n--;
        }
        /* The host asked for the link to end: an LL_TERMINATE_IND with its
         * code once the pending slot is free; the central's ack ends it. */
        if (ls->conn_term != 0u && !fll_term_sent && fll_tx_len == 0u) {
            uint8_t code = (uint8_t)ls->conn_term;
            fll_queue_ctrl(0x02u, &code, 1u);
            fll_term_sent = 1u;
        }
        /* The encryption start, a step whenever the pending slot is free:
         * LL_ENC_RSP once the M33 has SKDs and IVs, then LL_START_ENC_REQ
         * with the key (RX decrypting from here) or a refusal, and the
         * peripheral's LL_START_ENC_RSP, encrypted, once the central's is
         * in. */
        if (fll_tx_len == 0u) {
            if (fll_enc == FLL_ENC_SKD && ls->enc_rsp_seq == fll_enc_seq) {
                uint8_t rsp[12];
                for (i = 0u; i < 8u; i++) {
                    rsp[i] = ls->enc_skds[i];
                }
                for (i = 0u; i < 4u; i++) {
                    rsp[8u + i] = ls->enc_ivs[i];
                }
                fll_queue_ctrl(0x04u, rsp, 12u);     /* LL_ENC_RSP          */
                fll_enc = FLL_ENC_KEY;
            } else if (fll_enc == FLL_ENC_KEY &&
                       ls->enc_key_seq == fll_enc_seq) {
                if (ls->enc_key_status != 0u) {
                    uint8_t rej[2];
                    rej[0] = 0x03u;
                    rej[1] = ls->enc_key_status;
                    fll_queue_ctrl(0x11u, rej, 2u);  /* LL_REJECT_EXT_IND   */
                    fll_enc = FLL_ENC_OFF;
                } else {
                    for (i = 0u; i < 16u; i++) {
                        fll_sk[i] = ls->enc_sk[i];
                    }
                    for (i = 0u; i < 8u; i++) {
                        fll_iv[i] = ls->enc_iv[i];
                    }
                    /* LL_START_ENC_REQ; RX decrypts from the packet after
                     * the one it goes out in (below): the central's packet
                     * in that event is still plaintext. */
                    fll_queue_ctrl(0x05u, (const uint8_t *)0, 0u);
                    fll_rx_ctr = 0u;                 /* a session counts    */
                    fll_enc = FLL_ENC_START;         /* from 0 each way     */
                }
            } else if (fll_enc == FLL_ENC_RSP) {
                fll_tx_enc = 1u;
                fll_tx_ctr = 0u;
                fll_queue_ctrl(0x06u, (const uint8_t *)0, 0u);
                fll_enc = FLL_ENC_DONE;
            } else if (fll_enc == FLL_ENC_PAUSING) {
                /* LL_PAUSE_ENC_RSP goes encrypted, and the link is
                 * plaintext after it until the restart. */
                fll_queue_ctrl(0x0Bu, (const uint8_t *)0, 0u);
                fll_rx_enc = 0u;
                fll_tx_enc = 0u;
                fll_enc_refresh = 1u;
                fll_enc = FLL_ENC_PAUSED;
            } else if (fll_central && fll_enc == FLL_ENC_OFF &&
                       ls->enc_start_seq != fll_enc_seq &&
                       !fll_phy_proc && !fll_phy_answer) {
                /* The host's LE Enable Encryption: LL_ENC_REQ with its
                 * Rand, EDIV, SKDm and IVm; data waits for the outcome. */
                uint8_t req[22];
                for (i = 0u; i < 8u; i++) {
                    req[i] = ls->enc_rand[i];
                    req[10u + i] = ls->enc_skdm[i];
                }
                req[8] = (uint8_t)ls->enc_ediv;
                req[9] = (uint8_t)(ls->enc_ediv >> 8);
                for (i = 0u; i < 4u; i++) {
                    req[18u + i] = ls->enc_ivm[i];
                }
                fll_enc_seq = ls->enc_start_seq;
                fll_queue_ctrl(0x03u, req, 22u);
                fll_enc = FLL_CENC_RSP;
            } else if (fll_enc == FLL_CENC_KEY &&
                       ls->enc_key_seq == fll_enc_seq) {
                for (i = 0u; i < 16u; i++) {
                    fll_sk[i] = ls->enc_sk[i];
                }
                for (i = 0u; i < 8u; i++) {
                    fll_iv[i] = ls->enc_iv[i];
                }
                fll_enc = fll_cenc_req ? FLL_CENC_REQ_IN : FLL_CENC_START;
                fll_cenc_req = 0u;
            } else if (fll_enc == FLL_CENC_REQ_IN) {
                /* LL_START_ENC_RSP, the first packet encrypted; the peer's
                 * answer is encrypted too. */
                fll_tx_enc = 1u;
                fll_tx_ctr = 0u;
                fll_rx_enc = 1u;
                fll_rx_ctr = 0u;
                fll_queue_ctrl(0x06u, (const uint8_t *)0, 0u);
                fll_enc = FLL_CENC_SENT;
            }
        }
        /* PHY update and data length: the central's LL_PHY_UPDATE_IND owed,
         * else a PHY or length request the host made, when the slot is free,
         * nothing waits and neither an encryption start nor a PHY switch is
         * under way.  The instant is six events after the one the
         * indication goes out in. */
        if (fll_tx_len == 0u && fll_cw_n == 0u && !fll_phy_pending &&
            !fll_cu_pending &&
            ((fll_enc == FLL_ENC_OFF && !fll_enc_refresh) ||
             fll_enc == FLL_ENC_ON)) {
            if (fll_central && fll_cu_owed) {
                fll_cu_owed = 0u;
                fll_cu_indicate(fll_cuo_interval, fll_cuo_latency,
                                fll_cuo_timeout, cec);
            } else if (!fll_cu_out && ls->cu_req_seq != fll_cu_seen) {
                fll_cu_seen = ls->cu_req_seq;
                if (fll_central) {
                    fll_cu_out = 1u;
                    fll_cu_indicate((uint16_t)ls->cu_want_interval,
                                    (uint16_t)ls->cu_want_latency,
                                    (uint16_t)ls->cu_want_timeout, cec);
                } else {
                    uint8_t req[23];
                    uint8_t k;
                    req[0] = (uint8_t)ls->cu_want_interval;
                    req[1] = (uint8_t)(ls->cu_want_interval >> 8);
                    req[2] = req[0];
                    req[3] = req[1];
                    req[4] = (uint8_t)ls->cu_want_latency;
                    req[5] = (uint8_t)(ls->cu_want_latency >> 8);
                    req[6] = (uint8_t)ls->cu_want_timeout;
                    req[7] = (uint8_t)(ls->cu_want_timeout >> 8);
                    req[8] = 0u;                 /* PreferredPeriodicity      */
                    req[9] = (uint8_t)cec;       /* ReferenceConnEventCount   */
                    req[10] = (uint8_t)(cec >> 8);
                    for (k = 11u; k < 23u; k++) {
                        req[k] = 0xFFu;          /* Offset0..5: none          */
                    }
                    fll_cu_out = 2u;
                    fll_queue_ctrl(0x0Fu, req, 23u);
                }
            } else if (fll_central && fll_phy_answer) {
                uint8_t ind[4] = { 0u, 0u, 0u, 0u };
                uint32_t both = fll_phy_peer & fll_phy_mine();
                /* Nothing in common keeps the PHY as it is. */
                uint8_t c = (both != 0u) ? fll_phy_pick(both)
                                         : (uint8_t)ls->conn_phy;
                fll_phy_answer = 0u;
                if (c != (uint8_t)ls->conn_phy) {
                    uint16_t at = (uint16_t)(cec + 6u);
                    ind[0] = (uint8_t)(1u << c);
                    ind[1] = ind[0];
                    ind[2] = (uint8_t)at;
                    ind[3] = (uint8_t)(at >> 8);
                    fll_phy_new = c;
                    fll_phy_instant = at;
                    fll_phy_pending = 1u;
                } else if (fll_phy_proc) {
                    fll_phy_done(0u);        /* nothing to change         */
                }
                fll_phy_proc = 0u;
                fll_queue_ctrl(0x18u, ind, 4u);  /* LL_PHY_UPDATE_IND         */
            } else if (!fll_phy_proc && ls->phy_req_seq != fll_phy_seen) {
                uint8_t req[2];
                fll_phy_seen = ls->phy_req_seq;
                fll_phy_pref = (uint8_t)(ls->phy_want & 0x07u);
                req[0] = fll_phy_pref;
                req[1] = req[0];
                fll_phy_proc = 1u;
                fll_queue_ctrl(0x16u, req, 2u);  /* LL_PHY_REQ                */
            } else if (!fll_len_out && ls->len_req_seq != fll_len_seen) {
                uint8_t d[8];
                fll_len_seen = ls->len_req_seq;
                fll_len_want = (uint16_t)ls->len_want;
                fll_len_ctrdata(d);
                fll_len_out = 1u;
                fll_queue_ctrl(0x14u, d, 8u);    /* LL_LENGTH_REQ             */
            }
        }
        /* The host's next L2CAP fragment, pending or staged.  The
         * encryption start holds data back until it ends. */
        fll_feed(sh);

        fll_radio_link(r);
        k = fll_csa2 ? flpr_csa2(cec, ls->conn_aa, chmap)
                     : flpr_csa1_next(&last_un, hop, chmap);
        r->FREQUENCY = flpr_data_freq(k);
        r->DATAWHITE = 0x00890000u | (0x40u | k);
        /* The reply is built now, the pending PDU or an empty one: after
         * the central's packet only its header changes, within the 140 us
         * before the radio reads it. */
        (void)fll_build_tx(conn_txb);

        if (fll_central) {
            /* The central's event: its packet goes at the anchor, timed by
             * COMPARE[0] through DPPI, and the peripheral's answer is
             * listened for from the packet's end. */
            uint8_t got_rx = 0u;
            /* Asleep until the anchor nears; a nap moves the timeline. */
            {
                uint32_t base = flpr_nap_all(sh, nominal -
                                               CONN_TX_RAMP_TICKS);
                nominal -= base;
                last -= base;
            }
            /* What the host handed over meanwhile, pending or staged. */
            if (fll_host_waits(sh)) {
                fll_feed(sh);
                (void)fll_build_tx(conn_txb);
            }
            flpr_doze_until(sh, nominal - CONN_TX_RAMP_TICKS);
            if (sh->cmd != 0u && !fll_stopped(sh) &&
                (int32_t)(nominal - t10_now()) > (int32_t)FLL_DEFER_TICKS) {
                defer = 1u;                      /* a command comes first    */
                ended = 0u;
                break;
            }
            limit = conn_more_limit(fll_event_end(nominal + ci),
                                    ls->conn_phy);
            if (conn_more_ok(sh, limit) &&
                (fll_txn_len != 0u || fll_host_waits(sh))) {
                conn_txb[0] |= 0x10u;            /* MD: more follows        */
                if (conn_txb[1] == 0u) {
                    conn_txb[2] = conn_txb[0];
                }
            }
            t->CC[0] = nominal - CONN_TX_RAMP_TICKS;
            t->EVENTS_COMPARE[0] = 0u;
            r->SHORTS = (1u << 0) | (1u << 19);  /* READY_START, PHYEND_DIS. */
            r->PACKETPTR = (uint32_t)conn_txb;
            r->EVENTS_READY    = 0u;
            r->EVENTS_PHYEND   = 0u;
            r->EVENTS_DISABLED = 0u;
            (void)r->EVENTS_DISABLED;
            now = t10_now();
            if ((int32_t)(t->CC[0] - now) > 0) {
                d->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
                for (;;) {
                    now = t10_now();
                    if (r->EVENTS_READY != 0u ||
                        (int32_t)(now - nominal) > 0 ||
                        fll_stopped(sh)) {
                        break;
                    }
                }
                d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
            } else {
                ls->conn_late = ls->conn_late + 1u;   /* behind: go now    */
            }
            if (r->EVENTS_READY == 0u) {
                r->TASKS_TXEN = 1u;
                (void)conn_wait(&r->EVENTS_READY, 20000u);
            }
            if (fll_stopped(sh)) {
                flpr_radio_off();
                break;
            }
            (void)conn_wait(&r->EVENTS_DISABLED,
                            CONN_PKT_SPINS);
            fll_tx_sent = (uint8_t)(fll_tx_len != 0u);
            t_end = t->CC[3];                        /* this packet's end */
            /* The answer: RX at once, its ADDRESS due T_IFS plus the
             * preamble and access address after the packet's end. */
            r->PACKETPTR = (uint32_t)conn_datrx;
            r->EVENTS_ADDRESS  = 0u;
            r->EVENTS_PHYEND   = 0u;
            r->EVENTS_DISABLED = 0u;
            r->EVENTS_CRCOK    = 0u;
            r->EVENTS_CRCERROR = 0u;
            (void)r->EVENTS_DISABLED;
            r->TASKS_RXEN = 1u;
            close = t_end + (150u + conn_aa_us(ls->conn_phy) +
                             CONN_RX_LATE_US) * T10_PER_US;
            while ((int32_t)(t10_now() - close) < 0) {
                if (r->EVENTS_ADDRESS != 0u) {
                    got_rx = 1u;
                    break;
                }
            }
            if (got_rx) {
                (void)conn_wait(&r->EVENTS_PHYEND,
                                CONN_PKT_SPINS);
                t_end = t->CC[3];                /* the answer's end       */
            }
            flpr_radio_off();
            r->EVENTS_DISABLED = 0u;
            __asm__ volatile ("fence iorw, iorw" ::: "memory");
            newdata = 0u;
            if (got_rx && r->EVENTS_CRCOK != 0u) {
                uint8_t h = conn_datrx[0];
                uint8_t room = (uint8_t)(conn_datrx[1] == 0u ||
                                         (h & 0x03u) == 0x03u ||
                                         sh->f2a_ack == sh->f2a_seq);
                uint8_t rc = flpr_ll_ack(&fll_sn, &fll_nesn,
                                         (uint8_t)((h >> 3) & 1u),
                                         (uint8_t)((h >> 2) & 1u),
                                         (uint8_t)(conn_datrx[1] != 0u), room);
                if ((rc & 2u) && fll_tx_sent) {
                    fll_landed();                /* the pending PDU landed */
                    if (fll_term_sent) {
                        fll_terminate = 1u;
                    }
                }
                newdata = (uint8_t)(rc & 1u);
                last = nominal;                  /* the anchor it answered */
                if (!established) {
                    ls->conn_first = cec;
                }
                established = 1u;
                /* The event goes on while either side has more. */
                if (conn_more_ok(sh, limit) &&
                    !((h & 0x03u) == 0x03u && conn_datrx[1] != 0u) &&
                    ((h & 0x10u) || fll_tx_len != 0u || fll_host_waits(sh))) {
                    uint8_t *txp = conn_pick(sh, 1u, &send_pend);
                    t->CC[0] = t_end + conn_reply_ticks(ls->conn_phy);
                    t->EVENTS_COMPARE[0] = 0u;
                    r->EVENTS_READY = 0u;
                    r->PACKETPTR = (uint32_t)txp;
                    d->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
                    if (conn_more(sh, limit,
                                  newdata ? conn_datrx : (uint8_t *)0,
                                  send_pend, 1u, 0u)) {
                        break;
                    }
                    newdata = 0u;
                }
            } else {
                ls->conn_misses = ls->conn_misses + 1u;
            }
            if (newdata && conn_take(conn_datrx, sh)) {
                break;
            }
            ls->conn_events = ++event;
            nominal += ci;
            cec++;
            if (fll_terminate || fll_stopped(sh)) {
                break;
            }
            if (!established) {
                if (cec >= 6u) {
                    fll_reason = 0x3Eu;          /* never established      */
                    break;
                }
            } else if ((int32_t)(nominal - last) > (int32_t)to) {
                fll_reason = 0x08u;              /* supervision timeout    */
                break;
            }
            continue;
        }

        /* The window: the nominal start widened by the drift since the
         * last packet caught, early by the RX ramp, and open past the
         * latest start for the access address to arrive. */
        widen = conn_widen(nominal - last);
        open  = nominal - widen - CONN_RX_EARLY_US * T10_PER_US;
        close = nominal + span + widen +
                (conn_aa_us(ls->conn_phy) + CONN_RX_LATE_US) * T10_PER_US;
        /* Asleep until the window nears; a nap moves the timeline. */
        {
            uint32_t base = flpr_nap_all(sh, open);
            nominal -= base;
            last -= base;
            open -= base;
            close -= base;
        }
        /* What the host handed over meanwhile, pending or staged. */
        if (fll_host_waits(sh)) {
            fll_feed(sh);
            (void)fll_build_tx(conn_txb);
        }
        flpr_doze_until(sh, open);
        if (sh->cmd != 0u && !fll_stopped(sh) &&
            (int32_t)(open - t10_now()) > (int32_t)FLL_DEFER_TICKS) {
            defer = 1u;                          /* a command comes first    */
            ended = 0u;
            break;
        }
        for (;;) {
            now = t10_now();
            if ((int32_t)(now - open) >= 0) {
                break;
            }
            if (fll_stopped(sh)) {
                break;
            }
        }
        if (fll_stopped(sh)) {
            break;
        }
        if ((int32_t)(now - nominal) > 0) {
            ls->conn_late = ls->conn_late + 1u;  /* opened past its start    */
        }
        ls->conn_widen_us = widen / T10_PER_US;

        r->SHORTS = (1u << 0) | (1u << 19);      /* READY_START, PHYEND_DIS. */
        r->PACKETPTR = (uint32_t)conn_datrx;
        r->EVENTS_ADDRESS  = 0u;
        r->EVENTS_PHYEND   = 0u;
        r->EVENTS_DISABLED = 0u;
        r->EVENTS_CRCOK    = 0u;
        r->EVENTS_CRCERROR = 0u;
        (void)r->EVENTS_DISABLED;
        r->TASKS_RXEN = 1u;
        while ((int32_t)(t10_now() - close) < 0) {
            if (r->EVENTS_ADDRESS != 0u) {
                got = 1u;
                break;
            }
        }
        if (!got) {
            flpr_radio_off();
            /* Missed: keep the schedule (the central hops on regardless),
             * and the transmit window's uncertainty until a first catch. */
            ls->conn_misses = ls->conn_misses + 1u;
            nominal += ci;
            cec++;
            if (!established) {
                if (cec >= 6u) {
                    fll_reason = 0x3Eu;
                    break;                       /* never established        */
                }
            } else if ((int32_t)(nominal - last) > (int32_t)to) {
                fll_reason = 0x08u;
                break;                           /* supervision timeout      */
            }
            continue;
        }

        /* A packet: its end arms the reply 150 us later through
         * COMPARE[0]; the CRC verdict follows the end. */
        (void)conn_wait(&r->EVENTS_PHYEND,
                        CONN_PKT_SPINS);
        t_end = t->CC[3];
        t->CC[0] = t_end + conn_reply_ticks(ls->conn_phy);
        t->EVENTS_COMPARE[0] = 0u;
        d->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
        r->EVENTS_READY = 0u;                    /* the reply's ramp is next */
        r->PACKETPTR = (uint32_t)conn_txb;       /* read at the reply's START */
        (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
        r->EVENTS_DISABLED = 0u;
        __asm__ volatile ("fence iorw, iorw" ::: "memory");
        newdata = 0u;
        send_pend = (uint8_t)(fll_tx_len != 0u); /* the pre-built carries it */
        if (r->EVENTS_CRCOK != 0u) {
            uint8_t h = conn_datrx[0];
            /* An L2CAP fragment needs the f2a slot, which holds one until
             * the M33 takes it. */
            uint8_t room = (uint8_t)(conn_datrx[1] == 0u ||
                                     (h & 0x03u) == 0x03u ||
                                     sh->f2a_ack == sh->f2a_seq);
            uint8_t rc = flpr_ll_ack(&fll_sn, &fll_nesn,
                                     (uint8_t)((h >> 3) & 1u),
                                     (uint8_t)((h >> 2) & 1u),
                                     (uint8_t)(conn_datrx[1] != 0u), room);
            if ((rc & 2u) && fll_tx_sent) {
                /* The pending PDU landed (an ack of an empty PDU sent
                 * before it was queued leaves it pending): the staged one
                 * is pending now, or none is. */
                fll_landed();
                if (fll_term_sent) {
                    fll_terminate = 1u;          /* the TERMINATE_IND landed */
                }
                if (fll_enc == FLL_ENC_DONE) {
                    fll_enc = FLL_ENC_ON;        /* the START_ENC_RSP landed */
                    fll_enc_refresh = 0u;
                    ls->enc_on = ls->enc_on + 1u;   /* a start, or a refresh */
                }
            }
            newdata = (uint8_t)(rc & 1u);
            /* The anchor: the packet's start, ahead of its ADDRESS. */
            last = t->CC[4] - conn_aa_us(ls->conn_phy) * T10_PER_US;
            if (established) {
                int32_t err = (int32_t)(last - nominal);
                if (err < ls->conn_err_min) {
                    ls->conn_err_min = err;
                }
                if (err > ls->conn_err_max) {
                    ls->conn_err_max = err;
                }
            }
            nominal = last;
            span = 0u;
            if (!established) {
                ls->conn_first = cec;
            }
            established = 1u;
            if (ls->conn_phy != 0u) {
                ls->conn_phy_crcok = ls->conn_phy_crcok + 1u;
            }
            /* The reply, and whether the event goes on after it: while
             * either side has more. */
            limit = conn_more_limit(fll_event_end(nominal + ci),
                                    ls->conn_phy);
            expect = (uint8_t)(conn_more_ok(sh, limit) &&
                               !((h & 0x03u) == 0x03u && conn_datrx[1] != 0u));
            {
                uint8_t *txp = conn_pick(sh, expect, &send_pend);
                r->PACKETPTR = (uint32_t)txp;
                expect = (uint8_t)(expect &&
                                   ((h & 0x10u) || (txp[0] & 0x10u)));
            }
        }
        if (ls->conn_phy != 0u) {                /* ADDRESS off the 1M PHY    */
            ls->conn_phy_addr = ls->conn_phy_addr + 1u;
        }
        if (!conn_wait(&r->EVENTS_READY, 20000u)) {
            r->TASKS_DISABLE = 1u;               /* TXEN never came          */
            ls->conn_tx_late = ls->conn_tx_late + 1u;
            expect = 0u;
        } else {
            fll_tx_sent = send_pend;             /* what the peer acks next  */
            if (send_pend && fll_enc == FLL_ENC_START) {
                fll_rx_enc = 1u;                 /* START_ENC_REQ is out     */
            }
        }
        if (expect) {
            /* More packets in this event; the payload is taken there. */
            if (conn_more(sh, limit, newdata ? conn_datrx : (uint8_t *)0,
                          send_pend, 1u, 1u)) {
                break;
            }
        } else {
            (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
            d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
            /* The received payload, now that the reply is out: LL control
             * is answered at the next event, L2CAP goes to the M33 host. */
            if (newdata && conn_take(conn_datrx, sh)) {
                break;
            }
        }
        ls->conn_events = ++event;
        nominal += ci;
        cec++;
        if (fll_terminate || fll_stopped(sh)) {
            break;
        }
        if (established && (int32_t)(nominal - last) > (int32_t)to) {
            fll_reason = 0x08u;
            break;                               /* only bad CRCs: timeout   */
        }
    }
    fll->h_hop = hop;
    if (!defer) {
        fll->h_last_un = last_un;               /* the channel was used     */
    }
    fll->h_event = event;
    fll->h_ci = ci;
    fll->h_to = to;
    fll->h_nominal = nominal;
    fll->h_span = span;
    fll->h_last = last;
    fll->h_established = established;
    fll->h_cec = cec;
    return ended;
}

/**
 * @brief End holding the link: the RADIO back in its advertising
 *        configuration, the reason reported.  flpr_slot_close() then frees
 *        its slot.
 */
static void flpr_link_end(void)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;

    flpr_radio_off();
    /* The advertising configuration again: the next owner of the radio, a
     * beacon of the M33's among them, inherits what a link set. */
    fll_radio_adv(r);
    ls->conn_reason = fll_reason;
    ls->enc_on = 0u;                             /* none for the next link   */
}

/** @brief Advertising gap at 2 MHz: @p gap_us, 20 ms at least, plus a
 *         0..10 ms delay. */
static uint32_t flpr_adv_gap_ticks(uint32_t gap_us, uint32_t random)
{
    if (gap_us < 20000u) {
        gap_us = 20000u;
    }
    return gap_us * T10_PER_US + ((random >> 8) % 20001u);
}

/* TIMER10 ticks after an ADV_IND's end by which a request's access address
 * has arrived: T_IFS, the preamble and address at 1M, and 110 us to spare.
 * The receiver is closed then if none has. */
#define FLPR_ADV_RX_TICKS  ((150u + 40u + 110u) * T10_PER_US)

/* TIMER10 times the SCAN_RSP.  Every PHYEND is captured into CC[3] over
 * DPPI, and COMPARE[0], set FLPR_ADV_TXEN_TICKS ticks (2 MHz) past a
 * request's end, fires the RADIO's TXEN on a DPPI channel opened only for a
 * request this advertiser answers.  The RADIO's TIFS does not govern the
 * PHYEND_DISABLE + DISABLED_TXEN chain on this part: that chain replies at
 * the TX ramp's pace, well before the 150 +/- 2 us a scanner listens at.
 * 200 ticks is the value a second radio scanning this one (`rftest
 * scanreq`) measures as 150 us; this advertiser's own capture of its reply
 * (adv_tifs) reads about 40 ticks more, since its receive and transmit
 * events fire at different points in a packet. */
#define FLPR_ADV_TXEN_TICKS  200u

/* Ticks from a packet's end to the TXEN of the reply the session owes. */
static uint32_t adv_txen_ticks;

/** @brief Start TIMER10 free-running with DPPIC10 wired for timed replies,
 *         @p txen_ticks after a packet's end; or stop and unwire, on 0. */
static void flpr_conn_adv_timing(NRF_RADIO_Type *r, uint32_t txen_ticks)
{
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    NRF_DPPIC_Type *d = NRF_DPPIC10_NS;

    if (txen_ticks == 0u) {
        r->PUBLISH_PHYEND  = 0u;
        r->PUBLISH_ADDRESS = 0u;
        r->SUBSCRIBE_TXEN  = 0u;
        t->SUBSCRIBE_CLEAR      = 0u;
        t->SUBSCRIBE_CAPTURE[3] = 0u;
        t->SUBSCRIBE_CAPTURE[4] = 0u;
        t->PUBLISH_COMPARE[0]   = 0u;
        d->CHENCLR = (1u << FLPR_DPPI_CH_PHYEND) | (1u << FLPR_DPPI_CH_ADDR) |
                     (1u << FLPR_DPPI_CH_TXEN);
        t->TASKS_STOP = 1u;
        return;
    }
    t->TASKS_STOP  = 1u;
    t->TASKS_CLEAR = 1u;
    t->MODE      = 0u;
    t->BITMODE   = 3u;
    t->PRESCALER = 4u;
    t->SHORTS    = 0u;
    adv_txen_ticks = txen_ticks;
    t->EVENTS_COMPARE[0] = 0u;
    t->SUBSCRIBE_CLEAR      = 0u;
    t->SUBSCRIBE_CAPTURE[3] = FLPR_DPPI_CH_PHYEND | (1u << 31);
    t->SUBSCRIBE_CAPTURE[4] = FLPR_DPPI_CH_ADDR   | (1u << 31);
    t->PUBLISH_COMPARE[0]   = FLPR_DPPI_CH_TXEN   | (1u << 31);
    r->PUBLISH_PHYEND  = FLPR_DPPI_CH_PHYEND | (1u << 31);
    r->PUBLISH_ADDRESS = FLPR_DPPI_CH_ADDR   | (1u << 31);
    r->SUBSCRIBE_TXEN  = FLPR_DPPI_CH_TXEN   | (1u << 31);
    d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
    d->CHENSET = (1u << FLPR_DPPI_CH_PHYEND) | (1u << FLPR_DPPI_CH_ADDR);
    t->TASKS_START = 1u;
}

/**
 * @brief Is the packet just received a SCAN_REQ addressed to this advertiser?
 *
 * Runs inside the T_IFS window the reply has to meet, so it decides on the
 * length byte before touching the address: a CONNECT_IND (34) and a SCAN_REQ
 * (12) part company on the second byte.
 *
 * @param addr the advertiser address to match at conn_rx[9..14].
 * @return 1 when a SCAN_RSP is owed, 0 otherwise.
 */
static uint8_t flpr_conn_scanreq_for(const uint8_t *addr)
{
    uint32_t i;

    if (NRF_RADIO_NS->EVENTS_CRCOK == 0u ||
        conn_rx[1] != 12u || (conn_rx[0] & 0x0Fu) != 0x03u) {
        return 0u;
    }
    for (i = 0u; i < 6u; i++) {
        if (conn_rx[9u + i] != addr[i]) {
            return 0u;
        }
    }
    return 1u;
}

/**
 * @brief Take the link a CONNECT_IND or AUX_CONNECT_REQ in conn_rx asks
 *        for into the conn_* fields: LLData at conn_rx[15..36], after
 *        InitA at [3..8] and AdvA at [9..14].
 * @param t_end  TIMER10 at the PDU's end, the link's timeline origin
 */
static void flpr_adv_take_link(uint32_t t_end)
{
    uint32_t i;

    ls->conn_aa = (uint32_t)conn_rx[15] |
                  ((uint32_t)conn_rx[16] << 8) |
                  ((uint32_t)conn_rx[17] << 16) |
                  ((uint32_t)conn_rx[18] << 24);
    ls->conn_crcinit = (uint32_t)conn_rx[19] |
                       ((uint32_t)conn_rx[20] << 8) |
                       ((uint32_t)conn_rx[21] << 16);
    ls->conn_winsize = conn_rx[22];
    ls->conn_winoffset = (uint16_t)(conn_rx[23] |
                                    ((uint16_t)conn_rx[24] << 8));
    ls->conn_interval = (uint16_t)(conn_rx[25] |
                                   ((uint16_t)conn_rx[26] << 8));
    ls->conn_latency = (uint16_t)(conn_rx[27] |
                                  ((uint16_t)conn_rx[28] << 8));
    ls->conn_timeout = (uint16_t)(conn_rx[29] |
                                  ((uint16_t)conn_rx[30] << 8));
    ls->conn_sca = (uint8_t)((conn_rx[36] >> 5) & 0x07u);
    for (i = 0u; i < 5u; i++) {
        ls->conn_chm[i] = conn_rx[31u + i];
    }
    ls->conn_hop = (uint8_t)(conn_rx[36] & 0x1Fu);
    fll_sca_ppm = fll_sca_table[(conn_rx[36] >> 5) & 0x07u];
    fll->h_t0 = t_end;
    /* Peer identity for SMP f5/f6: header bit6 (TxAdd) = InitA type, bit7
     * (RxAdd) = AdvA type. */
    for (i = 0u; i < 6u; i++) {
        ls->conn_inita[i] = conn_rx[3u + i];
        ls->conn_adva[i]  = conn_rx[9u + i];
    }
    ls->conn_addr_types =
        (uint8_t)(((conn_rx[0] & 0x40u) ? 0x01u : 0x00u) |
                  ((conn_rx[0] & 0x80u) ? 0x02u : 0x00u));
}

/* The job's legacy advertiser between its events: the channel and the
 * attempt it is at. */
static uint8_t  adv_chan;
static uint32_t adv_attempt;

/** @brief Microseconds on air of a PDU with @p len payload octets on
 *         @p phy: 0 1M, 1 2M, 2 Coded S8. */
static uint32_t flpr_air_us(uint32_t phy, uint32_t len)
{
    return (phy == 2u) ? 720u + 64u * len
                       : (phy == 1u) ? 4u * (len + 11u) : 8u * (len + 10u);
}

/** @brief Hand the RADIO's next reception conn_rx, the events of the last
 *         cleared; the packet's end disables the radio. */
static void flpr_rx_arm(void)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;

    r->SHORTS = (1u << 0) | (1u << 19) | (1u << 4);
    r->PACKETPTR = (uint32_t)conn_rx;
    r->EVENTS_ADDRESS  = 0u;
    r->EVENTS_PHYEND   = 0u;
    r->EVENTS_DISABLED = 0u;
    r->EVENTS_CRCOK    = 0u;
    (void)r->EVENTS_DISABLED;
}

/**
 * @brief Where a field of the extended header of the PDU at @p b is.
 * @param b     The PDU as the RADIO holds it: S0, LENGTH, the S1 slot, then
 *              the payload
 * @param want  The field's flag bit: 0 AdvA, 1 TargetA, 3 ADI, 4 AuxPtr,
 *              5 SyncInfo
 * @return Its index in @p b, or 0 when the header has none
 */
static uint8_t flpr_ext_at(const volatile uint8_t *b, uint8_t want)
{
    static const uint8_t size[7] = { 6u, 6u, 1u, 2u, 3u, 18u, 1u };
    uint8_t hl = (uint8_t)(b[3] & 0x3Fu), at = 5u, k;

    if (b[1] < 2u || hl == 0u || hl >= b[1]) {
        return 0u;
    }
    for (k = 0u; k < 7u; k++) {
        if ((b[4] & (uint8_t)(1u << k)) != 0u) {
            if (k == want) {
                return ((uint8_t)(at + size[k]) <= (uint8_t)(4u + hl)) ? at
                                                                      : 0u;
            }
            at = (uint8_t)(at + size[k]);
        }
    }
    return 0u;
}
#define flpr_ext_field(want)  flpr_ext_at(conn_rx, (want))

/** @brief The offset an AuxPtr at @p a names, in microseconds. */
static uint32_t flpr_aux_off_us(const volatile uint8_t *a)
{
    return ((uint32_t)a[1] | (((uint32_t)a[2] & 0x1Fu) << 8)) *
           (((a[0] & 0x80u) != 0u) ? 300u : 30u);
}

/**
 * @brief Send the PDU at @p p when COMPARE[0] fires TXEN, under the
 *        RADIO's @p shorts.
 * @return 1 once the packet is under way; 0 when TXEN had not come 1 ms
 *         after the compare's time
 */
static uint8_t flpr_tx_at(const volatile uint8_t *p, uint32_t shorts)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_DPPIC_Type *d = NRF_DPPIC10_NS;

    r->SHORTS = shorts;
    r->PACKETPTR = (uint32_t)(uintptr_t)p;
    r->EVENTS_READY = 0u;
    r->EVENTS_DISABLED = 0u;
    (void)r->EVENTS_DISABLED;
    d->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
    while (r->EVENTS_READY == 0u &&
           (int32_t)(t10_now() - NRF_TIMER10_NS->CC[0]) <
               (int32_t)(1000u * T10_PER_US)) {
    }
    d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
    return (uint8_t)(r->EVENTS_READY != 0u);
}

/** @brief Microseconds from the start of the PDU at @p p, on @p phy, to
 *         the end of the last AUX_CHAIN_IND behind it. */
static uint32_t flpr_chain_us(const volatile uint8_t *p, uint32_t phy)
{
    uint32_t us = 0u;
    uint8_t  ap;

    while ((ap = flpr_ext_at(p, 4u)) != 0u) {
        us += flpr_aux_off_us(&p[ap]) + 10u;
        p += 3u + p[1];
    }
    return us + flpr_air_us(phy, p[1]);
}

/**
 * @brief Send the AUX_CHAIN_INDs behind the PDU at @p p, whose start
 *        COMPARE[0] timed: each on the channel its AuxPtr names, 10 us
 *        into the unit of that offset.
 */
static void flpr_chain_tx(const volatile uint8_t *p)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    uint8_t ap, ch;

    while ((ap = flpr_ext_at(p, 4u)) != 0u) {
        ch = (uint8_t)(p[ap] & 0x3Fu);
        t->CC[0] += (flpr_aux_off_us(&p[ap]) + 10u) * T10_PER_US;
        t->EVENTS_COMPARE[0] = 0u;
        p += 3u + p[1];
        r->FREQUENCY = flpr_data_freq(ch);
        r->DATAWHITE = 0x00890000u | (0x40u | ch);
        if ((int32_t)(t->CC[0] - t10_now()) <= 0 ||
            !flpr_tx_at(p, (1u << 0) | (1u << 19))) {
            return;                             /* behind: the chain is cut */
        }
        (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
    }
}

/**
 * @brief Set up the advertiser in use for extended advertising, its kind,
 *        PHYs, channel and PDUs taken: the ADV_EXT_IND with @p adi and the
 *        ticks an event takes.
 */
static void flpr_adv_ext_setup(uint16_t adi)
{
    /* To the end of the AUX_ADV_IND's chain; for a connectable set the
     * request and the answer, for a scannable one the request and the
     * response's chain, with their two T_IFS; 1 ms to spare. */
    adv_span = ((adv_pri == 2u) ? 7240u : 2410u) + 1000u +
               flpr_chain_us(fa->pdu, adv_sec);
    if (adv_ext == 2u) {
        adv_span += 300u + flpr_air_us(adv_sec, 34u) +
                    flpr_air_us(adv_sec, 14u);
    } else if (adv_ext == 3u) {
        adv_span += 300u + flpr_air_us(adv_sec, 12u) +
                    flpr_chain_us(fa->rsp, adv_sec);
    }
    adv_span *= T10_PER_US;
    /* ADV_EXT_IND: extended header 6 with the set's AdvMode, ADI and an
     * AuxPtr whose offset each packet fills in. */
    adv_extpdu[0] = 0x07u;
    adv_extpdu[1] = 7u;
    adv_extpdu[3] = (uint8_t)(6u | ((adv_ext == 2u) ? 0x40u : 0x00u) |
                              ((adv_ext == 3u) ? 0x80u : 0x00u));
    adv_extpdu[2] = adv_extpdu[3];
    adv_extpdu[4] = 0x18u;
    adv_extpdu[5] = (uint8_t)adi;
    adv_extpdu[6] = (uint8_t)(adi >> 8);
    adv_extpdu[7] = adv_aux_ch;
}

/**
 * @brief One extended advertising event of the advertiser in use:
 *        ADV_EXT_IND on 37, 38 and 39, each with the offset to the
 *        AUX_ADV_IND that follows on the secondary channel, every start
 *        timed by COMPARE[0]; then the AUX_CHAIN_INDs behind it.
 *
 * A connectable set listens for an AUX_CONNECT_REQ to its AdvA and answers
 * AUX_CONNECT_RSP.  A scannable set listens for an AUX_SCAN_REQ and answers
 * with its AUX_SCAN_RSP and that PDU's chain.
 *
 * @return 1 when a link was asked for and taken into the conn_* fields
 */
static uint8_t flpr_adv_ext_event(tiku_flpr_shared_t *sh)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    /* Microseconds, in the AuxPtr's 30 us units: from one ADV_EXT_IND's
     * start to the next, and from the first to the AUX_ADV_IND. */
    uint32_t gap = (adv_pri == 2u) ? 2010u : 600u;
    uint32_t aux = 3u * gap + ((adv_pri == 2u) ? 1200u : 600u);
    uint32_t t0 = t10_now() + 400u * T10_PER_US, t_end, win, i;
    uint8_t  k;

    k = (uint8_t)((fa->per_ticks != 0u) ? flpr_ext_at(fa->pdu, 5u) : 0u);
    if (k != 0u) {
        /* SyncInfo: from this AUX_ADV_IND's start to the train's first
         * AUX_SYNC_IND 300 us or more after its end, in 30 us units or
         * 300 us ones, those less 2.4576 s when over it; and that event's
         * counter.  0 where the field cannot say it. */
        volatile uint8_t *si = (volatile uint8_t *)&fa->pdu[k];
        uint32_t at = t0 + (aux + 10u) * T10_PER_US, pn = fa->per_next;
        uint32_t ctr = fa->per_ctr, unit = 0u;

        while ((int32_t)(pn - at) <
               (int32_t)((flpr_air_us(adv_sec, fa->pdu[1]) + 300u)
                         * T10_PER_US)) {
            pn += fa->per_ticks;
            ctr++;
        }
        i = (pn - at) / T10_PER_US;
        if (i < 245760u) {
            i /= 30u;
        } else {
            unit = 0x20u;
            if (i >= 2457600u) {
                i -= 2457600u;
                unit = 0x60u;
            }
            i /= 300u;
            if (i > 8191u) {
                i = 0u;
            }
        }
        si[0] = (uint8_t)i;
        si[1] = (uint8_t)((i >> 8) | unit);
        si[16] = (uint8_t)ctr;
        si[17] = (uint8_t)(ctr >> 8);
    }
    fll_radio_phy(r, adv_pri);
    for (k = 0u; k < 4u; k++) {
        /* The AUX_ADV_IND starts 10 us into the unit its offsets name. */
        uint32_t at = (k < 3u) ? k * gap : aux + 10u;
        const volatile uint8_t *p = adv_extpdu;
        uint32_t shorts = (1u << 0) | (1u << 19);

        if (k < 3u) {
            uint32_t off = (aux - k * gap) / 30u;

            adv_extpdu[8] = (uint8_t)off;
            adv_extpdu[9] = (uint8_t)((off >> 8) | ((uint32_t)adv_sec << 5));
            r->FREQUENCY = beacon_freq[k];
            r->DATAWHITE = 0x00890000u | (0x40u | beacon_widx[k]);
        } else {
            fll_radio_phy(r, adv_sec);
            r->FREQUENCY = flpr_data_freq(adv_aux_ch);
            r->DATAWHITE = 0x00890000u | (0x40u | adv_aux_ch);
            p = fa->pdu;
            /* A set that takes a request turns to RX at the packet's
             * end. */
            if (adv_ext != 1u) {
                shorts |= (1u << 3) | (1u << 4);
            }
        }
        t->CC[0] = t0 + at * T10_PER_US - CONN_TX_RAMP_TICKS;
        t->EVENTS_COMPARE[0] = 0u;
        if ((int32_t)(t->CC[0] - t10_now()) <= 0 || !flpr_tx_at(p, shorts)) {
            return 0u;                          /* behind: the event is cut */
        }
        (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
    }
    if (fa == FADV_JOB) {
        sh->adv_tx++;
    } else {
        sh->set_tx[fa - fadv_ctx]++;
    }
    if (adv_ext == 1u) {
        flpr_chain_tx(fa->pdu);
        return 0u;
    }
    /* The RX leg: a request's access address is in by T_IFS and the PHY's
     * preamble and address, with 110 us to spare. */
    flpr_rx_arm();
    t_end = t->CC[3];
    win = (150u + conn_aa_us(adv_sec) + 110u) * T10_PER_US;
    while (r->EVENTS_ADDRESS == 0u && (uint32_t)(t10_now() - t_end) < win) {
    }
    /* An AUX_CONNECT_REQ ends within its 34 octets' time of ADDRESS, an
     * AUX_SCAN_REQ sooner; a longer packet is not waited out. */
    win = t10_now() + (flpr_air_us(adv_sec, 34u) + 200u) * T10_PER_US;
    while (r->EVENTS_ADDRESS != 0u && r->EVENTS_PHYEND == 0u &&
           (int32_t)(t10_now() - win) < 0) {
    }
    if (r->EVENTS_PHYEND == 0u) {
        flpr_radio_off();
        return 0u;
    }
    /* The answer would go T_IFS after this packet's end. */
    t_end = t->CC[3];
    t->CC[0] = t_end + adv_txen_ticks - ((adv_sec == 2u) ? 40u : 0u);
    t->EVENTS_COMPARE[0] = 0u;
    (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    if (r->EVENTS_CRCOK == 0u ||
        (conn_rx[0] & 0x0Fu) != ((adv_ext == 3u) ? 0x03u : 0x05u) ||
        conn_rx[1] != ((adv_ext == 3u) ? 12u : 34u)) {
        return 0u;
    }
    for (i = 0u; i < 6u; i++) {
        if (conn_rx[9u + i] != adv_addr[i]) {
            return 0u;
        }
    }
    if (adv_ext == 3u) {
        if (flpr_tx_at(fa->rsp, (1u << 0) | (1u << 19))) {
            sh->adv_scanrsp++;
            (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
            flpr_chain_tx(fa->rsp);
        }
        return 0u;
    }
    for (i = 0u; i < 6u; i++) {
        conn_rsp[11u + i] = conn_rx[3u + i];    /* TargetA: the InitA      */
    }
    /* AUX_CONNECT_RSP, RxAdd the initiator's address type. */
    conn_rsp[0] = (uint8_t)((conn_rsp[0] & 0x4Fu) |
                            ((conn_rx[0] & 0x40u) ? 0x80u : 0x00u));
    if (!flpr_tx_at(conn_rsp, (1u << 0) | (1u << 19))) {
        return 0u;                              /* TXEN never came         */
    }
    (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
    /* The link's first window opens 2.5 ms after the request on 1M and
     * 2M and 3.75 ms on Coded, where a CONNECT_IND's opens after 1.25. */
    flpr_adv_take_link(t_end + ((adv_sec == 2u) ? 2500u : 1250u)
                               * T10_PER_US);
    fll_begin_phy = adv_sec;
    fll_begin_csa2 = 1u;
    return 1u;
}

/**
 * @brief Advertise the tiku_flpr_conn_t in arg: with @p begin take it and
 *        set the job up, else run one event on channels 37..39, answering
 *        addressed SCAN_REQs, and set adv_next.
 *
 * @return 0 while it goes on; 1 on a CONNECT_IND for this AdvA, parsed into
 *         the link's conn_* fields with conn_state 1; 2 after 4000 channel
 *         attempts.
 */
static uint8_t flpr_adv_step(tiku_flpr_shared_t *sh, uint8_t begin)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    const volatile tiku_flpr_conn_t *in =
        (const volatile tiku_flpr_conn_t *)sh->arg;
    uint32_t alen, rlen, i, spin, t_end;
    uint8_t  connected = 0u;

    if (begin) {
        alen = in->adv_len;
        adv_gap_us = in->gap_us;
        adv_chan = 0u;
        adv_attempt = 0u;

        /* advDelay: the Core spec requires a 0..10 ms pseudo-random delay per
         * advertising event.  Without one, this fixed-pace loop and a central's
         * fixed scan-window rotation can lock in antiphase and miss each other
         * for a whole session.  The LCG is seeded from mcycle, which
         * tiku_flpr_main() un-inhibits, so each session differs. */
        __asm__ volatile ("csrr %0, mcycle" : "=r"(adv_lcg));
        adv_lcg |= 1u;

        if (alen > sizeof(conn_adv)) {
            alen = sizeof(conn_adv);
        }
        for (i = 0u; i < alen; i++) {
            conn_adv[i] = in->adv[i];
        }
        rlen = in->rsp_len;
        if (rlen == 0u || rlen > sizeof(conn_rsp)) {
            rlen = alen;                             /* no response given: mirror */
            for (i = 0u; i < rlen; i++) {
                conn_rsp[i] = in->adv[i];
            }
        } else {
            for (i = 0u; i < rlen; i++) {
                conn_rsp[i] = in->rsp[i];
            }
        }
        conn_rsp[0] = 0x44u;                         /* SCAN_RSP, TxAdd = random */
        for (i = 0u; i < 6u; i++) {
            adv_addr[i] = in->addr[i];
        }
        adv_ext = in->ext;
        adv_pri = in->pri_phy;
        adv_sec = in->sec_phy;
        adv_aux_ch = in->aux_ch;
        adv_span = 5000u * T10_PER_US;
        if (adv_ext != 0u) {
            fa->pdu = &sh->pool[in->ext_at % TIKU_FLPR_POOL_BYTES];
            flpr_adv_ext_setup(in->adi);
            /* The AUX_CONNECT_RSP: extended header 13 with AdvA and
             * TargetA. */
            conn_rsp[0] = (uint8_t)(0x08u | (fa->pdu[0] & 0x40u));
            conn_rsp[1] = 14u;
            conn_rsp[2] = 0x0Du;
            conn_rsp[3] = 0x0Du;
            conn_rsp[4] = 0x03u;
            for (i = 0u; i < 6u; i++) {
                conn_rsp[5u + i] = adv_addr[i];
            }
        }
        ls->conn_state = 0u;
        ls->conn_role = 0u;                          /* the peripheral's side     */
        ls->conn_events = 0u;
        ls->conn_cm = 0u;                            /* LL update counts          */
        ls->conn_cu = 0u;
        sh->adv_tx = 0u;
        sh->adv_scanreq = 0u;
        sh->adv_scanrsp = 0u;
        sh->adv_rxother = 0u;
        sh->adv_tifs = 0u;
        sh->adv_crcbad = 0u;
        sh->adv_connother = 0u;
        sh->nap_slack = 0x7FFFFFFF;
        adv_txen_ticks = (in->txen_ticks != 0u) ? in->txen_ticks
                                                : FLPR_ADV_TXEN_TICKS;
        adv_next = t10_now();
        return 0u;
    }
    if (adv_ext != 0u && adv_attempt < 4000u) {
        /* An extended event a call, and the next after the gap. */
        flpr_hfclk_kick();
        connected = flpr_adv_ext_event(sh);
        adv_lcg = adv_lcg * 1103515245u + 12345u;
        adv_next = t10_now() + flpr_adv_gap_ticks(adv_gap_us, adv_lcg);
        adv_attempt += 3u;
    }
    for (; adv_ext == 0u && adv_attempt < 4000u && !connected;
         adv_attempt++) {
        /* An HFCLK kick per 3-channel cycle: one kick's 16-byte UARTE
         * transfer (about 1.4 ms at 115200 baud) holds the clock for one
         * cycle, not for a whole advertising session. */
        if (adv_chan == 0u) {
            flpr_hfclk_kick();
        }
        r->FREQUENCY = beacon_freq[adv_chan];
        r->DATAWHITE = 0x00890000u | (0x40u | beacon_widx[adv_chan]);
        /* TX ADV_IND, hardware turnaround to RX (DISABLED_RXEN). */
        r->SHORTS = (1u << 0) | (1u << 19) | (1u << 3) | (1u << 4);
        r->PACKETPTR = (uint32_t)conn_adv;
        r->EVENTS_DISABLED = 0u;
        (void)r->EVENTS_DISABLED;
        r->TASKS_TXEN = 1u;
        for (spin = 0u; spin < 40000u; spin++) {
            if (r->EVENTS_DISABLED != 0u) {
                break;                          /* TX done, RX ramping      */
            }
        }
        sh->adv_tx++;
        /* Hand the RX leg its buffer.  The packet's end disables the radio
         * and restarts TIMER10; whether the compare then fires a reply is
         * decided below, within T_IFS. */
        r->SHORTS = (1u << 0) | (1u << 19) | (1u << 4);
        r->PACKETPTR = (uint32_t)conn_rx;
        r->EVENTS_PHYEND   = 0u;
        r->EVENTS_END      = 0u;
        r->EVENTS_DISABLED = 0u;
        r->EVENTS_CRCOK    = 0u;
        r->EVENTS_ADDRESS  = 0u;
        NRF_TIMER10_NS->EVENTS_COMPARE[0] = 0u;
        (void)r->EVENTS_PHYEND;
        /* From the ADV_IND's end, in CC[3]: a request's access address is
         * in by FLPR_ADV_RX_TICKS, and only then is its end waited for. */
        t_end = NRF_TIMER10_NS->CC[3];
        while (r->EVENTS_ADDRESS == 0u &&
               (uint32_t)(t10_now() - t_end) < FLPR_ADV_RX_TICKS) {
        }
        if (r->EVENTS_ADDRESS != 0u) {
            for (spin = 0u; spin < 20000u; spin++) {
                if (r->EVENTS_PHYEND != 0u) {
                    break;                      /* a packet ended           */
                }
            }
        }
        if (r->EVENTS_PHYEND != 0u) {
            /* A reply would go adv_txen_ticks after this packet's end. */
            t_end = NRF_TIMER10_NS->CC[3];
            NRF_TIMER10_NS->CC[0] = t_end + adv_txen_ticks;
            NRF_TIMER10_NS->EVENTS_COMPARE[0] = 0u;
            /* The DMA writes conn_rx behind the compiler: without the fence
             * a header loaded for the previous packet is reused for this
             * one. */
            for (spin = 0u; spin < 8000u; spin++) {
                if (r->EVENTS_DISABLED != 0u) {
                    break;
                }
            }
            __asm__ volatile ("fence iorw, iorw" ::: "memory");
        }
        if (r->EVENTS_PHYEND == 0u) {
            r->TASKS_DISABLE = 1u;              /* window idle: rotate      */
            for (spin = 0u; spin < 8000u; spin++) {
                if (r->EVENTS_DISABLED != 0u) {
                    break;
                }
            }
        } else if (flpr_conn_scanreq_for(adv_addr)) {
            /* A SCAN_REQ this advertiser owes an answer: hand the DMA the
             * SCAN_RSP and open the channel that lets the compare fire
             * TXEN; close it once TXEN has fired, so the reply's own end
             * chains nothing. */
            r->PACKETPTR = (uint32_t)conn_rsp;
            r->EVENTS_READY = 0u;
            r->EVENTS_DISABLED = 0u;
            (void)r->EVENTS_DISABLED;
            NRF_DPPIC10_NS->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
            sh->adv_scanreq++;
            for (spin = 0u; spin < 20000u; spin++) {
                if (r->EVENTS_READY != 0u) {
                    break;
                }
            }
            NRF_DPPIC10_NS->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
            for (spin = 0u; spin < 40000u; spin++) {
                if (r->EVENTS_DISABLED != 0u) {
                    break;
                }
            }
            if (r->EVENTS_DISABLED != 0u) {
                sh->adv_scanrsp++;
                sh->adv_tifs = NRF_TIMER10_NS->CC[4] - t_end;
            } else {
                r->TASKS_DISABLE = 1u;          /* TXEN never came          */
                for (spin = 0u; spin < 8000u; spin++) {
                    if (r->EVENTS_DISABLED != 0u) {
                        break;
                    }
                }
            }
        } else if (r->EVENTS_CRCOK != 0u &&
                   (conn_rx[0] & 0x0Fu) == 0x05u && conn_rx[1] == 34u) {
            uint8_t match = 1u;
            for (spin = 0u; spin < 8000u; spin++) {
                if (r->EVENTS_DISABLED != 0u) {   /* the short's disable  */
                    break;
                }
            }
            __asm__ volatile ("fence iorw, iorw" ::: "memory");
            for (i = 0u; i < 6u; i++) {
                if (conn_rx[9u + i] != adv_addr[i]) {     /* AdvA at rx[9..14]  */
                    match = 0u;
                    break;
                }
            }
            if (match) {
                flpr_adv_take_link(t_end);
                connected = 1u;
            } else {
                sh->adv_connother++;            /* another advertiser's     */
            }
        } else {
            for (spin = 0u; spin < 8000u; spin++) {
                if (r->EVENTS_DISABLED != 0u) {   /* the short's disable  */
                    break;
                }
            }
            if (r->EVENTS_CRCOK != 0u) {
                sh->adv_rxother++;              /* someone else's traffic   */
            } else {
                sh->adv_crcbad++;               /* a packet that failed CRC */
            }
        }
        if (!connected) {
            adv_chan = (uint8_t)((adv_chan + 1u) % 3u);
            /* The gap, and the advDelay after each 3-channel event. */
            if (adv_chan == 0u) {
                /* The event is over: the next one after the gap. */
                adv_lcg = adv_lcg * 1103515245u + 12345u;
                adv_next = t10_now() + flpr_adv_gap_ticks(adv_gap_us, adv_lcg);
                adv_attempt++;
                break;
            }
        }
        if (sh->cmd != 0u) {                     /* honour STOP / new cmd    */
            break;
        }
    }
    if (connected) {
        /* The link's timeline starts at the CONNECT_IND's end, and
         * COMPARE[0] fires TXEN only when an event arms it. */
        NRF_DPPIC10_NS->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
        ls->conn_state = 1u;                     /* connected -> M33 sees it */
        return 1u;
    }
    if (adv_attempt >= 4000u) {
        return 2u;                               /* gave up advertising      */
    }
    return 0u;
}

/* The initiator's clock for its listening windows: mcycle at the VPR's
 * 128 MHz. */
#define FLPR_CYC_PER_MS      128000u
#define FLPR_INIT_CHAN_CYC   (10u * FLPR_CYC_PER_MS)   /* a channel's turn */

/** @brief mcycle now. */
static inline uint32_t flpr_cycles(void)
{
    uint32_t c;
    __asm__ volatile ("csrr %0, mcycle" : "=r"(c));
    return c;
}

/* The listener on the advertising channels, for the initiator and the
 * scanner: the turn it is at; the initiator's PHYs (bit 0 1M, bit 2 Coded),
 * its peer with the address type its advert gave, and its own address. */
static uint8_t  lis_turn, lis_phys, lis_ptype, lis_otype;
static uint8_t  lis_peer[6], lis_own[6];
static uint32_t lis_t0, lis_span;
/* The scanner's PHYs, in the same bits; 0 while it is off.  An active
 * scan's request with its ScanA, and its backoff (Core Vol 6 Part B
 * 4.4.3.2): scannable adverts to pass over before the next request, the
 * most that count is drawn from, and the run of responses that came (above
 * 0) or did not. */
static uint8_t  scan_phys, scan_active;
static uint8_t  scan_reqpdu[16] __attribute__((aligned(4)));
static uint16_t scan_bo_count = 1u, scan_bo_limit = 1u;
static int8_t   scan_bo_run;
static uint32_t scan_lcg = 1u;

/**
 * @brief Hand the advertising PDU in conn_rx to the M33 as a scan report,
 *        when f2a is free: its payload, with f2a_link 0xFF and f2a_llid the
 *        header's first octet, @p pri << 8, @p sec << 10, @p flags and the
 *        RSSI's magnitude << 16.
 *
 * A response, a chained PDU or one of the periodic train waits up to 150 us
 * for the report before it to be taken.
 *
 * @param sec  The secondary PHY it came on, or 3 for a primary channel
 * @return 1 when the report was handed over
 */
static uint8_t flpr_scan_report(tiku_flpr_shared_t *sh, uint32_t pri,
                                uint32_t sec, uint32_t flags)
{
    uint32_t i, n = conn_rx[1];

    if ((flags & (TIKU_FLPR_REP_RSP | TIKU_FLPR_REP_CHAIN |
                  TIKU_FLPR_REP_SYNC)) != 0u) {
        uint32_t dead = t10_now() + 150u * T10_PER_US;

        while (sh->f2a_ack != sh->f2a_seq &&
               (int32_t)(t10_now() - dead) < 0) {
        }
    }
    if (sh->f2a_ack != sh->f2a_seq) {
        return 0u;                              /* the last one waits      */
    }
    for (i = 0u; i < n; i++) {
        sh->f2a_buf[i] = conn_rx[3u + i];
    }
    sh->f2a_len = n;
    sh->f2a_link = 0xFFu;
    sh->f2a_llid = (uint32_t)conn_rx[0] | (pri << 8) | (sec << 10) | flags |
                   ((NRF_RADIO_NS->RSSISAMPLE & 0x7Fu) << 16);
    sh->f2a_seq = sh->f2a_seq + 1u;
    flpr_doorbell_to_app();
    return 1u;
}

/** @brief The scan backoff after a request whose response came (@p got)
 *         or did not: two alike in a row halve or double the limit, 1 to
 *         256, and the next count is drawn from 1 to the limit. */
static void flpr_scan_backoff(uint8_t got)
{
    if (got) {
        scan_bo_run = (int8_t)((scan_bo_run > 0) ? 2 : 1);
        if (scan_bo_run == 2 && scan_bo_limit > 1u) {
            scan_bo_limit >>= 1;
        }
    } else {
        scan_bo_run = (int8_t)((scan_bo_run < 0) ? -2 : -1);
        if (scan_bo_run == -2 && scan_bo_limit < 256u) {
            scan_bo_limit <<= 1;
        }
    }
    if (scan_bo_run == 2 || scan_bo_run == -2) {
        scan_bo_run = 0;
    }
    scan_lcg = scan_lcg * 1103515245u + 12345u;
    scan_bo_count = (uint16_t)(1u + ((scan_lcg >> 16) & (scan_bo_limit - 1u)));
}

/**
 * @brief Answer the scannable advert in conn_rx, its AdvA at @p at, with a
 *        scan request at COMPARE[0], and take the response into conn_rx.
 *
 * The advert is reported while the request goes out.  The request waits
 * its turn in the backoff.
 *
 * @param phy  The PHY of the exchange: 0 1M, 1 2M, 2 Coded
 * @param sec  The advert's secondary PHY for its report, 3 for none
 * @return 0 when no request went and the advert is still to report; 1 after
 *         a request with no response; 2 with the AdvA's response in conn_rx
 */
static uint8_t flpr_scan_ask(tiku_flpr_shared_t *sh, uint8_t at, uint32_t phy,
                             uint32_t pri, uint32_t sec)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    uint32_t dead, t_end;
    uint8_t  i, ok;

    if (scan_bo_count > 1u) {
        scan_bo_count--;
        return 0u;
    }
    /* RxAdd names the advertiser's address type. */
    scan_reqpdu[0] = (uint8_t)(0x03u |
        ((scan_active & TIKU_FLPR_SCAN_RANDOM) ? 0x40u : 0x00u) |
        ((conn_rx[0] & 0x40u) ? 0x80u : 0x00u));
    for (i = 0u; i < 6u; i++) {
        scan_reqpdu[9u + i] = conn_rx[at + i];
    }
    if (!flpr_tx_at(scan_reqpdu,
                    (1u << 0) | (1u << 19) | (1u << 3) | (1u << 4))) {
        return 0u;                              /* TXEN never came         */
    }
    (void)flpr_scan_report(sh, pri, sec, 0u);
    sh->adv_scanreq++;
    (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
    t_end = t->CC[3];                           /* the request's end       */
    flpr_rx_arm();
    dead = t_end + (150u + conn_aa_us(phy) + 110u) * T10_PER_US;
    while (r->EVENTS_ADDRESS == 0u && (int32_t)(t10_now() - dead) < 0) {
    }
    if (r->EVENTS_ADDRESS == 0u ||
        !conn_wait(&r->EVENTS_PHYEND, CONN_PKT_SPINS)) {
        flpr_radio_off();
        flpr_scan_backoff(0u);
        return 1u;
    }
    (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    /* A SCAN_RSP's AdvA leads its payload; an AUX_SCAN_RSP names it in its
     * extended header. */
    at = 3u;
    ok = (uint8_t)(r->EVENTS_CRCOK != 0u && conn_rx[1] >= 6u);
    if (sec != 3u) {
        at = flpr_ext_field(0u);
        ok = (uint8_t)(r->EVENTS_CRCOK != 0u && at != 0u &&
                       (conn_rx[0] & 0x0Fu) == 0x07u);
    } else if ((conn_rx[0] & 0x0Fu) != 0x04u) {
        ok = 0u;
    }
    for (i = 0u; ok && i < 6u; i++) {
        if (conn_rx[at + i] != scan_reqpdu[9u + i]) {
            ok = 0u;
        }
    }
    flpr_scan_backoff(ok);
    if (ok) {
        sh->adv_scanrsp++;
    }
    return (uint8_t)(1u + ok);
}

/**
 * @brief Receive into conn_rx the PDU the AuxPtr at conn_rx[@p ap] points
 *        to, when its exchange can end before TIMER10 reads @p until.
 *
 * The PDU that holds the AuxPtr came on @p phy, and ADDRESS dated it.
 * COMPARE[0] is left set for an answer T_IFS after the PDU received.
 *
 * @return The PHY the PDU came on, or 0xFF with none, or one with a bad
 *         CRC
 */
static uint32_t flpr_aux_rx(uint8_t ap, uint32_t phy, uint32_t until)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    uint8_t  ch = (uint8_t)(conn_rx[ap] & 0x3Fu);
    uint32_t unit = ((conn_rx[ap] & 0x80u) != 0u) ? 300u : 30u;
    uint32_t sec = (uint32_t)conn_rx[ap + 2u] >> 5, open, dead;

    /* It starts in the unit after its offset from the start of the PDU
     * that points to it. */
    open = t->CC[4] - conn_aa_us(phy) * T10_PER_US +
           flpr_aux_off_us(&conn_rx[ap]) * T10_PER_US;
    /* Time for the longest PDU and the exchange after it. */
    if (ch > 36u || sec > 2u ||
        (int32_t)(until - open) <
            (int32_t)(((sec == 2u) ? 24000u : 4000u) * T10_PER_US)) {
        return 0xFFu;
    }
    fll_radio_phy(r, sec);
    r->FREQUENCY = flpr_data_freq(ch);
    r->DATAWHITE = 0x00890000u | (0x40u | ch);
    flpr_rx_arm();
    /* RX on 300 us ahead; ADDRESS is in a unit, the PHY's preamble and
     * address and 100 us after the window opens. */
    while ((int32_t)(t10_now() - (open - 300u * T10_PER_US)) < 0) {
    }
    r->TASKS_RXEN = 1u;
    dead = open + (unit + conn_aa_us(sec) + 100u) * T10_PER_US;
    while (r->EVENTS_ADDRESS == 0u && (int32_t)(t10_now() - dead) < 0) {
    }
    if (r->EVENTS_ADDRESS == 0u ||
        !conn_wait(&r->EVENTS_PHYEND, CONN_PKT_SPINS)) {
        flpr_radio_off();
        return 0xFFu;
    }
    /* An answer would go T_IFS after this packet's end. */
    t->CC[0] = t->CC[3] + adv_txen_ticks - ((sec == 2u) ? 40u : 0u);
    t->EVENTS_COMPARE[0] = 0u;
    (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    if (r->EVENTS_CRCOK == 0u || (conn_rx[0] & 0x0Fu) != 0x07u) {
        return 0xFFu;
    }
    return sec;
}

/**
 * @brief Take the sync looked for from the AUX_ADV_IND in conn_rx, heard
 *        on @p phy and dated by ADDRESS: its AdvA, address type and SID
 *        are the train's, and its SyncInfo gives the next AUX_SYNC_IND.
 *
 * The M33 is told once the first AUX_SYNC_IND is in.
 */
static void flpr_sync_take(tiku_flpr_shared_t *sh, uint32_t phy)
{
    uint8_t  si = flpr_ext_field(5u), aa = flpr_ext_field(0u);
    uint8_t  ad = flpr_ext_field(3u), i;
    uint32_t us;

    if (si == 0u || aa == 0u || ad == 0u ||
        (conn_rx[ad + 1u] >> 4) != psy.sid ||
        ((conn_rx[0] >> 6) & 1u) != psy.atype) {
        return;
    }
    for (i = 0u; i < 6u; i++) {
        if (conn_rx[aa + i] != psy.addr[i]) {
            return;
        }
    }
    us = (uint32_t)conn_rx[si] | (((uint32_t)conn_rx[si + 1u] & 0x1Fu) << 8);
    psy.ticks = ((uint32_t)conn_rx[si + 2u] |
                 ((uint32_t)conn_rx[si + 3u] << 8)) * 1250u * T10_PER_US;
    if (us == 0u || psy.ticks < 7500u * T10_PER_US) {
        return;                                 /* no offset, no interval  */
    }
    /* The AUX_SYNC_IND starts within a unit of its offset from this PDU's
     * start. */
    psy.unit = ((conn_rx[si + 1u] & 0x20u) != 0u) ? 300u : 30u;
    us = us * psy.unit + (((conn_rx[si + 1u] & 0x40u) != 0u) ? 2457600u : 0u);
    psy.unit *= T10_PER_US;
    psy.last = NRF_TIMER10_NS->CC[4] - conn_aa_us(phy) * T10_PER_US;
    psy.next = psy.last + us * T10_PER_US;
    for (i = 0u; i < 5u; i++) {
        psy.chm[i] = conn_rx[si + 4u + i];
    }
    psy.chm[4] &= 0x1Fu;
    psy.ppm = fll_sca_table[conn_rx[si + 8u] >> 5] + CONN_SCA_LOCAL;
    psy.aa = (uint32_t)conn_rx[si + 9u] | ((uint32_t)conn_rx[si + 10u] << 8) |
             ((uint32_t)conn_rx[si + 11u] << 16) |
             ((uint32_t)conn_rx[si + 12u] << 24);
    psy.crcinit = (uint32_t)conn_rx[si + 13u] |
                  ((uint32_t)conn_rx[si + 14u] << 8) |
                  ((uint32_t)conn_rx[si + 15u] << 16);
    psy.ctr = (uint16_t)(conn_rx[si + 16u] | ((uint16_t)conn_rx[si + 17u] << 8));
    psy.phy = (uint8_t)phy;
    psy.on = TIKU_FLPR_SYNC_ON;
    sh->sync_phy = (uint8_t)phy;
    sh->sync_sca = (uint8_t)(conn_rx[si + 8u] >> 5);
    sh->sync_interval = (uint16_t)(conn_rx[si + 2u] |
                                   ((uint16_t)conn_rx[si + 3u] << 8));
    sh->sync_rx = 0u;
    sh->sync_miss = 0u;
}

/**
 * @brief Follow the AuxPtr of the ADV_EXT_IND in conn_rx, heard on PHY
 *        @p pri, to its AUX_ADV_IND before TIMER10 reads @p until.
 *
 * The scanner reports it, the AUX_SCAN_RSP an active scan draws, and up to
 * four AUX_CHAIN_INDs behind them.  The initiator answers its peer's
 * connectable one with AUX_CONNECT_REQ and takes the AUX_CONNECT_RSP.
 *
 * @return 1 when the initiator's link is made, or the scanner took the
 *         periodic sync looked for
 */
static uint8_t flpr_aux_follow(tiku_flpr_shared_t *sh, uint32_t pri,
                               uint8_t init, uint32_t until)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    uint8_t  ap = flpr_ext_field(4u), i;
    uint32_t sec, dead, t_end;

    if (ap == 0u) {
        if (!init) {
            (void)flpr_scan_report(sh, pri, 3u, 0u);    /* the whole advert */
        }
        return 0u;
    }
    sec = flpr_aux_rx(ap, pri, until);
    if (sec == 0xFFu) {
        return 0u;
    }
    if (!init) {
        uint32_t flags = 0u;
        uint8_t  got = 0u, gap, hops = 0u, took = 0u;

        if (psy.on == TIKU_FLPR_SYNC_SEEK) {
            flpr_sync_take(sh, sec);
            took = (uint8_t)(psy.on == TIKU_FLPR_SYNC_ON);
        }
        /* A scannable one is asked for its response, which carries the
         * set's SID to its report. */
        ap = flpr_ext_field(0u);
        if (scan_active && (conn_rx[3] >> 6) == 2u && ap != 0u) {
            i = flpr_ext_field(3u);
            if (i != 0u) {
                flags = TIKU_FLPR_REP_SID_OK |
                        ((uint32_t)(conn_rx[i + 1u] >> 4) << 24);
            }
            got = flpr_scan_ask(sh, ap, sec, pri, sec);
            if (got == 1u) {
                return 0u;                      /* asked, and no response  */
            }
            flags = (got == 2u) ? (flags | TIKU_FLPR_REP_RSP) : 0u;
        }
        gap = (uint8_t)!flpr_scan_report(sh, pri, sec, flags);
        while ((ap = flpr_ext_field(4u)) != 0u && hops++ < 4u) {
            sec = flpr_aux_rx(ap, sec, until);
            if (sec == 0xFFu) {
                break;
            }
            gap = (uint8_t)!flpr_scan_report(sh, pri, sec,
                flags | TIKU_FLPR_REP_CHAIN | (gap ? TIKU_FLPR_REP_GAP : 0u));
        }
        return took;                            /* the sync's turn nears   */
    }
    ap = flpr_ext_field(0u);
    if (ap == 0u || (conn_rx[3] >> 6) != 1u) {
        return 0u;                              /* not connectable         */
    }
    for (i = 0u; i < 6u; i++) {
        if (conn_rx[ap + i] != lis_peer[i]) {
            return 0u;
        }
    }
    /* AUX_CONNECT_REQ: RxAdd the type the peer advertises from; then RX
     * for its AUX_CONNECT_RSP. */
    lis_ptype = (uint8_t)((conn_rx[0] >> 6) & 1u);
    conn_adv[0] = (uint8_t)(0x05u | (lis_otype ? 0x40u : 0x00u) |
                            (lis_ptype ? 0x80u : 0x00u));
    if (!flpr_tx_at(conn_adv, (1u << 0) | (1u << 19) | (1u << 3) | (1u << 4))) {
        return 0u;                              /* TXEN never came         */
    }
    (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
    t_end = t->CC[3];                           /* the request's end       */
    flpr_rx_arm();
    dead = t_end + (150u + conn_aa_us(sec) + 110u) * T10_PER_US;
    while (r->EVENTS_ADDRESS == 0u && (int32_t)(t10_now() - dead) < 0) {
    }
    /* An AUX_CONNECT_RSP ends within its 14 octets' time of ADDRESS; a
     * longer packet is not waited out. */
    dead = t10_now() + (flpr_air_us(sec, 14u) + 200u) * T10_PER_US;
    while (r->EVENTS_ADDRESS != 0u && r->EVENTS_PHYEND == 0u &&
           (int32_t)(t10_now() - dead) < 0) {
    }
    if (r->EVENTS_PHYEND == 0u) {
        flpr_radio_off();
        return 0u;
    }
    (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    ap = flpr_ext_field(0u);
    if (r->EVENTS_CRCOK == 0u || (conn_rx[0] & 0x0Fu) != 0x08u || ap == 0u) {
        return 0u;
    }
    for (i = 0u; i < 6u; i++) {
        if (conn_rx[ap + i] != lis_peer[i]) {
            return 0u;
        }
    }
    /* The link's first window opens 2.5 ms after the request on 1M and
     * 2M and 3.75 ms on Coded, where a CONNECT_IND's opens after 1.25. */
    fll->h_t0 = t_end + ((sec == 2u) ? 2500u : 1250u) * T10_PER_US;
    fll_begin_phy = (uint8_t)sec;
    fll_begin_csa2 = 1u;
    return 1u;
}

/** @brief Set the RADIO's channel to data channel @p ch. */
static void flpr_radio_chan(uint8_t ch)
{
    NRF_RADIO_NS->FREQUENCY = flpr_data_freq(ch);
    NRF_RADIO_NS->DATAWHITE = 0x00890000u | (0x40u | ch);
}

/**
 * @brief One periodic advertising event of the advertiser in use: its
 *        AUX_SYNC_IND at the train's time, on the channel CSA#2 draws for
 *        the event, and the AUX_CHAIN_INDs behind it.
 */
static void flpr_per_event(tiku_flpr_shared_t *sh)
{
    static const uint8_t all[5] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x1Fu };
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;

    fll_radio_aa(r, fa->per_aa, fa->per_crcinit, adv_sec);
    flpr_radio_chan(flpr_csa2(fa->per_ctr, fa->per_aa, all));
    t->CC[0] = fa->per_next - CONN_TX_RAMP_TICKS;
    t->EVENTS_COMPARE[0] = 0u;
    if ((int32_t)(t->CC[0] - t10_now()) > 0 &&
        flpr_tx_at(fa->per_pdu, (1u << 0) | (1u << 19))) {
        (void)conn_wait(&r->EVENTS_DISABLED, CONN_PKT_SPINS);
        flpr_chain_tx(fa->per_pdu);
        sh->per_tx[fa - fadv_ctx]++;
    }
    fa->per_next += fa->per_ticks;
    fa->per_ctr++;
}

/** @brief TIMER10 ticks the sync's next AUX_SYNC_IND may start early or
 *         late by: both clocks' drift since the last one taken, and 32 us;
 *         4 ms at most. */
static uint32_t flpr_sync_widen(void)
{
    uint32_t w = (((psy.next - psy.last) / 1000u) * psy.ppm) / 1000u +
                 32u * T10_PER_US;

    return (w > 4000u * T10_PER_US) ? 4000u * T10_PER_US : w;
}

/**
 * @brief One event of the periodic sync: receive the AUX_SYNC_IND in its
 *        window on the channel CSA#2 draws, date the train by it, report
 *        it, and with @p chain up to four AUX_CHAIN_INDs behind it.
 *
 * The first one with a good CRC tells the M33 the sync is made.
 */
static void flpr_sync_event(tiku_flpr_shared_t *sh, uint8_t chain)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_TIMER_Type *t = NRF_TIMER10_NS;
    uint32_t w = flpr_sync_widen(), phy = psy.phy, dead;
    uint8_t  ap, gap, hops = 0u;

    fll_radio_aa(r, psy.aa, psy.crcinit, phy);
    flpr_radio_chan(flpr_csa2(psy.ctr, psy.aa, psy.chm));
    flpr_rx_arm();
    /* RX on 300 us ahead of the window. */
    while ((int32_t)(t10_now() - (psy.next - w - 300u * T10_PER_US)) < 0) {
    }
    r->TASKS_RXEN = 1u;
    dead = psy.next + psy.unit + w + (conn_aa_us(phy) + 100u) * T10_PER_US;
    while (r->EVENTS_ADDRESS == 0u && (int32_t)(t10_now() - dead) < 0) {
    }
    if (r->EVENTS_ADDRESS != 0u &&
        conn_wait(&r->EVENTS_PHYEND, CONN_PKT_SPINS)) {
        /* The train runs from this packet's start; one with a good CRC
         * keeps the sync from its timeout. */
        psy.next = t->CC[4] - conn_aa_us(phy) * T10_PER_US;
        psy.unit = 0u;
        (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
        __asm__ volatile ("fence iorw, iorw" ::: "memory");
        sh->sync_rx++;
        if (r->EVENTS_CRCOK != 0u && (conn_rx[0] & 0x0Fu) == 0x07u) {
            psy.last = psy.next;
            if (sh->sync_state != TIKU_FLPR_SYNC_ON) {
                sh->sync_state = TIKU_FLPR_SYNC_ON;
                flpr_doorbell_to_app();
            }
            gap = (uint8_t)!flpr_scan_report(sh, phy, phy,
                                             TIKU_FLPR_REP_SYNC);
            while (chain && (ap = flpr_ext_field(4u)) != 0u && hops++ < 4u) {
                phy = flpr_aux_rx(ap, phy,
                                  t10_now() + 60000u * T10_PER_US);
                if (phy == 0xFFu) {
                    break;
                }
                gap = (uint8_t)!flpr_scan_report(sh, phy, phy,
                    TIKU_FLPR_REP_SYNC | TIKU_FLPR_REP_CHAIN |
                    (gap ? TIKU_FLPR_REP_GAP : 0u));
            }
        }
    } else {
        flpr_radio_off();
        sh->sync_miss++;
    }
    psy.next += psy.ticks;
    psy.ctr++;
}

/** @brief The TIMER10 time periodic event @p i needs the radio from: a
 *         set's AUX_SYNC_IND to send, or with TIKU_FLPR_SETS the sync's
 *         window. */
static uint32_t flpr_per_time(uint8_t i)
{
    return (i < TIKU_FLPR_SETS)
        ? fadv_ctx[i].per_next
        : psy.next - flpr_sync_widen() - 300u * T10_PER_US;
}

/** @brief TIMER10 ticks periodic event @p i takes at most: a set's
 *         AUX_SYNC_IND and its chain, or the sync's window and the longest
 *         PDU, with 1 ms to spare. */
static uint32_t flpr_per_span(uint8_t i)
{
    return (i < TIKU_FLPR_SETS)
        ? (flpr_chain_us(fadv_ctx[i].per_pdu, fadv_ctx[i].sec) + 1000u)
              * T10_PER_US
        : 2u * flpr_sync_widen() + psy.unit +
              (flpr_air_us(psy.phy, 255u) + 1300u) * T10_PER_US;
}

/** @brief Pass over periodic event @p i: the train moves on an interval,
 *         and a sync counts the miss. */
static void flpr_per_skip(tiku_flpr_shared_t *sh, uint8_t i)
{
    if (i < TIKU_FLPR_SETS) {
        fadv_ctx[i].per_next += fadv_ctx[i].per_ticks;
        fadv_ctx[i].per_ctr++;
    } else {
        psy.next += psy.ticks;
        psy.ctr++;
        sh->sync_miss++;
    }
}

/**
 * @brief Listen on the advertising channels until TIMER10 reads @p until,
 *        a turn of FLPR_INIT_CHAN_CYC a channel, on each PHY asked for in
 *        turn.
 *
 * The scanner reports each advertising PDU, an AUX_ADV_IND through its
 * ADV_EXT_IND.  The initiator (@p init) answers its peer's ADV_IND with
 * the CONNECT_IND in conn_adv, or connects through its extended advert.
 *
 * @return 1 when the initiator's link is made, its timeline origin set, or
 *         the scanner took the periodic sync looked for
 */
static uint8_t flpr_listen(tiku_flpr_shared_t *sh, uint8_t init,
                           uint32_t until)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    NRF_DPPIC_Type *d = NRF_DPPIC10_NS;
    uint8_t  phys = init ? lis_phys : scan_phys, connected = 0u;
    uint32_t i, spin;

    while (!connected && sh->cmd == 0u && (int32_t)(until - t10_now()) > 0 &&
           !(init && (uint32_t)(flpr_cycles() - lis_t0) >= lis_span)) {
        uint32_t cw = flpr_cycles();
        uint8_t  chan = (uint8_t)(lis_turn % 3u);
        /* Coded alone, or every other round of the three channels. */
        uint32_t pri = ((phys & 1u) == 0u ||
                        ((phys & 4u) != 0u && ((lis_turn / 3u) & 1u) != 0u))
                       ? 2u : 0u;

        flpr_hfclk_kick();
        /* A channel's turn: receive until the turn ends. */
        while (!connected && (uint32_t)(flpr_cycles() - cw) < FLPR_INIT_CHAN_CYC
               && sh->cmd == 0u && (int32_t)(until - t10_now()) > 0) {
            uint8_t type;

            fll_radio_phy(r, pri);
            r->FREQUENCY = beacon_freq[chan];
            r->DATAWHITE = 0x00890000u | (0x40u | beacon_widx[chan]);
            r->SHORTS = (1u << 0) | (1u << 19) | (1u << 4);
            r->PACKETPTR = (uint32_t)conn_rx;
            r->EVENTS_PHYEND   = 0u;
            r->EVENTS_DISABLED = 0u;
            r->EVENTS_CRCOK    = 0u;
            NRF_TIMER10_NS->EVENTS_COMPARE[0] = 0u;
            (void)r->EVENTS_DISABLED;
            r->TASKS_RXEN = 1u;
            while (r->EVENTS_PHYEND == 0u &&
                   (uint32_t)(flpr_cycles() - cw) < FLPR_INIT_CHAN_CYC &&
                   sh->cmd == 0u && (int32_t)(until - t10_now()) > 0) {
            }
            if (r->EVENTS_PHYEND == 0u) {
                flpr_radio_off();           /* the turn is over        */
                break;
            }
            /* A packet ended: within T_IFS, is it the peer's ADV_IND?  The
             * request would go FLPR_ADV_TXEN_TICKS after its end.  The DMA
             * writes behind the compiler, hence the fence. */
            NRF_TIMER10_NS->CC[0] = NRF_TIMER10_NS->CC[3] + adv_txen_ticks;
            NRF_TIMER10_NS->EVENTS_COMPARE[0] = 0u;
            (void)conn_wait(&r->EVENTS_DISABLED, 8000u);
            __asm__ volatile ("fence iorw, iorw" ::: "memory");
            if (r->EVENTS_CRCOK == 0u) {
                continue;
            }
            type = (uint8_t)(conn_rx[0] & 0x0Fu);
            if (type == 0x07u) {
                connected = flpr_aux_follow(sh, pri, init, until);
            } else if (!init) {
                /* Legacy PDUs, on 1M: an advert, with the SCAN_RSP an
                 * active scan's request draws from a scannable one. */
                if (pri == 0u && type != 0x03u && type != 0x04u &&
                    type != 0x05u) {
                    uint8_t got = 0u;

                    /* The exchange takes 1 ms more: only with 300 us left
                     * of the turn at the advert's end. */
                    if (scan_active && (type == 0x00u || type == 0x06u) &&
                        conn_rx[1] >= 6u && conn_rx[1] <= 37u &&
                        (int32_t)(until - NRF_TIMER10_NS->CC[3]) >
                            (int32_t)(300u * T10_PER_US)) {
                        got = flpr_scan_ask(sh, 3u, 0u, 0u, 3u);
                    }
                    if (got == 0u) {
                        (void)flpr_scan_report(sh, 0u, 3u, 0u);
                    } else if (got == 2u) {
                        (void)flpr_scan_report(sh, 0u, 3u,
                            TIKU_FLPR_REP_RSP |
                            ((type == 0x00u) ? TIKU_FLPR_REP_CONN : 0u));
                    }
                }
            } else if (pri == 0u && type == 0x00u && conn_rx[1] >= 6u &&
                       conn_rx[1] <= 37u) {
                uint8_t match = 1u;
                for (i = 0u; i < 6u; i++) {
                    if (conn_rx[3u + i] != lis_peer[i]) {
                        match = 0u;
                        break;
                    }
                }
                if (match) {
                    /* RxAdd names the peer's type as it advertises it; the
                     * CONNECT_IND goes at COMPARE[0], T_IFS after the
                     * advert's end. */
                    lis_ptype = (uint8_t)((conn_rx[0] >> 6) & 1u);
                    conn_adv[0] = (uint8_t)(0x05u |
                                            (lis_otype ? 0x40u : 0x00u) |
                                            (lis_ptype ? 0x80u : 0x00u));
                    r->SHORTS = (1u << 0) | (1u << 19);
                    r->PACKETPTR = (uint32_t)conn_adv;
                    r->EVENTS_READY = 0u;
                    r->EVENTS_DISABLED = 0u;
                    (void)r->EVENTS_DISABLED;
                    d->CHENSET = (1u << FLPR_DPPI_CH_TXEN);
                    for (spin = 0u; spin < 20000u; spin++) {
                        if (r->EVENTS_READY != 0u) {
                            break;
                        }
                    }
                    d->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
                    if (r->EVENTS_READY != 0u &&
                        conn_wait(&r->EVENTS_DISABLED, 40000u)) {
                        connected = 1u;
                        fll->h_t0 = NRF_TIMER10_NS->CC[3];   /* its end    */
                    } else {
                        flpr_radio_off();   /* TXEN never came          */
                    }
                }
            }
            if (!connected) {
                sh->adv_rxother++;               /* someone else's advert    */
            }
        }
        lis_turn++;
    }
    return connected;
}

/**
 * @brief Connect to the peer the tiku_flpr_init_t in arg names: with
 *        @p begin take it and set the job up, else listen for the peer
 *        until TIMER10 reads @p until and connect to its advert.
 *
 * @return 0 while it goes on; 1 once the request is out, the link's
 *         conn_* fields set with conn_state 1; 2 when the peer was not
 *         heard in the argument's time.
 */
static uint8_t flpr_init_step(tiku_flpr_shared_t *sh, uint8_t begin,
                              uint32_t until)
{
    static uint8_t  chm[5];
    static uint8_t  winsize, hop, sca;
    static uint32_t aa, crcinit;
    static uint16_t winoffset, interval, latency, timeout;
    const volatile tiku_flpr_init_t *in =
        (const volatile tiku_flpr_init_t *)sh->arg;
    uint32_t i;
    uint8_t *c = conn_adv;

    if (begin) {
        lis_ptype = in->peer_type;
        lis_otype = in->own_type;
        lis_phys = (uint8_t)((in->phys & 0x05u) ? (in->phys & 0x05u) : 0x01u);
        lis_turn = 0u;
        winsize = in->winsize;
        hop = in->hop;
        sca = in->sca;
        aa = in->aa;
        crcinit = in->crcinit;
        winoffset = in->winoffset;
        interval = in->interval;
        latency = in->latency;
        timeout = in->timeout;
        lis_t0 = flpr_cycles();
        lis_span = (uint32_t)in->ms * FLPR_CYC_PER_MS;
        for (i = 0u; i < 6u; i++) {
            lis_peer[i] = in->peer[i];
            lis_own[i] = in->own[i];
        }
        for (i = 0u; i < 5u; i++) {
            chm[i] = in->chm[i];
        }
        /* The CONNECT_IND: InitA, AdvA, then the LLData; RxAdd follows the
         * peer's own TxAdd once its advert is in. */
        c[0] = (uint8_t)(0x05u | (lis_otype ? 0x40u : 0x00u) |
                         (lis_ptype ? 0x80u : 0x00u));
        c[1] = 34u;
        c[2] = lis_own[0];                               /* S1 slot (erratum 49)     */
        for (i = 0u; i < 6u; i++) {
            c[3u + i] = lis_own[i];
            c[9u + i] = lis_peer[i];
        }
        c[15] = (uint8_t)aa;        c[16] = (uint8_t)(aa >> 8);
        c[17] = (uint8_t)(aa >> 16); c[18] = (uint8_t)(aa >> 24);
        c[19] = (uint8_t)crcinit;   c[20] = (uint8_t)(crcinit >> 8);
        c[21] = (uint8_t)(crcinit >> 16);
        c[22] = winsize;
        c[23] = (uint8_t)winoffset; c[24] = (uint8_t)(winoffset >> 8);
        c[25] = (uint8_t)interval;  c[26] = (uint8_t)(interval >> 8);
        c[27] = (uint8_t)latency;   c[28] = (uint8_t)(latency >> 8);
        c[29] = (uint8_t)timeout;   c[30] = (uint8_t)(timeout >> 8);
        for (i = 0u; i < 5u; i++) {
            c[31u + i] = chm[i];
        }
        c[36] = (uint8_t)((hop & 0x1Fu) | ((sca & 0x07u) << 5));

        ls->conn_state = 0u;
        ls->conn_role = 1u;
        ls->conn_events = 0u;
        ls->conn_cm = 0u;
        ls->conn_cu = 0u;
        sh->adv_tx = 0u;
        sh->adv_scanreq = 0u;
        sh->adv_scanrsp = 0u;
        sh->adv_rxother = 0u;
        adv_txen_ticks = FLPR_ADV_TXEN_TICKS;
        return 0u;
    }
    if (flpr_listen(sh, 1u, until)) {
        /* As after a captured CONNECT_IND: the link's timeline starts at
         * the request's end, and COMPARE[0] fires TXEN only when an event
         * arms it. */
        NRF_DPPIC10_NS->CHENCLR = (1u << FLPR_DPPI_CH_TXEN);
        ls->conn_aa = aa;
        ls->conn_crcinit = crcinit;
        ls->conn_winsize = winsize;
        ls->conn_winoffset = winoffset;
        ls->conn_interval = interval;
        ls->conn_latency = latency;
        ls->conn_timeout = timeout;
        ls->conn_hop = hop;
        ls->conn_sca = sca;
        for (i = 0u; i < 5u; i++) {
            ls->conn_chm[i] = chm[i];
        }
        for (i = 0u; i < 6u; i++) {
            ls->conn_inita[i] = lis_own[i];
            ls->conn_adva[i]  = lis_peer[i];
        }
        ls->conn_addr_types = (uint8_t)((lis_otype ? 0x01u : 0x00u) |
                                        (lis_ptype ? 0x02u : 0x00u));
        fll_sca_ppm = fll_sca_table[sca & 0x07u];
        ls->conn_state = 1u;
        return 1u;
    }
    if ((uint32_t)(flpr_cycles() - lis_t0) >= lis_span) {
        return 2u;                               /* the peer was not heard   */
    }
    return 0u;
}

/* TIMER10 ticks: a central's event is not run with less than this left
 * before its anchor; the initiator stops listening this long before the
 * next event, and listens this long at a time with none due. */
#define FLL_LEAD_TICKS       (300u * T10_PER_US)
#define FLL_INIT_LEAD_TICKS  (1500u * T10_PER_US)
#define FLL_INIT_TURN_TICKS  (100000u * T10_PER_US)
/* TIMER10 ticks: a periodic event is slept for until this long before it
 * needs the radio, and passed over with less than the second left. */
#define FLPR_PER_LEAD_TICKS  (600u * T10_PER_US)
#define FLPR_PER_MIN_TICKS   (150u * T10_PER_US)

/**
 * @brief Pass over the event of the link in use that its time has gone
 *        by: a miss, with the channel selection and the counters moved on.
 * @return 1 when the link has ended by it.
 */
static uint8_t fll_skip_event(void)
{
    if (!fll_csa2) {
        (void)flpr_csa1_next(&fll->h_last_un, fll->h_hop, fll->h_chmap);
    }
    ls->conn_misses = ls->conn_misses + 1u;
    if (fll->h_lost < 255u) {
        fll->h_lost++;
    }
    fll_cu_take(fll->h_cec, &fll->h_nominal, &fll->h_span, &fll->h_ci,
                &fll->h_to);
    fll->h_nominal += fll->h_ci;
    fll->h_cec++;
    if (!fll->h_established) {
        if (fll->h_cec >= 6u) {
            fll_reason = 0x3Eu;                 /* never established         */
            return 1u;
        }
    } else if ((int32_t)(fll->h_nominal - fll->h_last) >
               (int32_t)fll->h_to) {
        fll_reason = 0x08u;                     /* supervision timeout       */
        return 1u;
    }
    return 0u;
}

/**
 * @brief 1 when link @p first, the next to have an event, is to give it up:
 *        another link's event starts within one exchange of full packets
 *        after it, and that link has been passed over more times in a row.
 *
 * Two links whose events keep overlapping take turns by it.
 */
static uint8_t fll_clash(uint8_t first)
{
    const tiku_flpr_shared_t *sh = TIKU_FLPR_SHARED;
    uint32_t phy = sh->link[first].conn_phy;
    uint32_t reach = (2u * ((phy == 1u) ? 1064u
                            : (phy == 2u) ? 17040u : 2120u) + 750u)
                     * T10_PER_US;
    uint8_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (i != first && slot_kind[i] == SLOT_LINK &&
            fll_links[i].h_lost > fll_links[first].h_lost &&
            (fll_links[i].h_nominal - fll_links[first].h_nominal) < reach) {
            return 1u;
        }
    }
    return 0u;
}

/**
 * @brief Drop the fragment the host left in a2f for a slot that holds no
 *        link: it would keep the other link's out of the mailbox.
 */
static void fll_a2f_sweep(tiku_flpr_shared_t *sh)
{
    if (sh->a2f_ack != sh->a2f_seq &&
        (sh->a2f_link >= TIKU_FLPR_LINKS ||
         slot_kind[sh->a2f_link] != SLOT_LINK)) {
        sh->a2f_ack = sh->a2f_seq;
        flpr_doorbell_to_app();
    }
}

/* 1 while TIMER10 runs wired for the links (flpr_conn_adv_timing()). */
static uint8_t timeline_on;

/** @brief Nonzero while a slot, the scanner, a set or the sync holds the
 *         radio. */
static uint8_t flpr_held(void)
{
    uint8_t k, held = scan_phys;

    for (k = 0u; k < TIKU_FLPR_LINKS; k++) {
        held |= (uint8_t)(slot_kind[k] != SLOT_FREE);
    }
    for (k = 0u; k < TIKU_FLPR_SETS; k++) {
        held |= fadv_ctx[k].ext;
    }
    return (uint8_t)(held | psy.on);
}

/** @brief With nothing left that holds the radio, stop the timeline and
 *         unwire the RADIO from TIMER10, before the M33 is told. */
static void flpr_timeline_drop(void)
{
    if (!flpr_held() && timeline_on) {
        timeline_on = 0u;
        flpr_conn_adv_timing(NRF_RADIO_NS, 0u);  /* nothing may fire TXEN    */
    }
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
}

/** @brief Take set @p i from the page: advertise it from now on, or with
 *         kind 0 stop it. */
static void flpr_set_take(tiku_flpr_shared_t *sh, uint8_t i)
{
    const volatile tiku_flpr_set_t *in = &sh->set[i];
    uint32_t ticks;
    uint8_t  k;

    fa = &fadv_ctx[i];
    adv_ext = (uint8_t)((in->kind == 1u || in->kind == 3u) ? in->kind : 0u);
    if (adv_ext == 0u) {
        return;
    }
    adv_pri = in->pri_phy;
    adv_sec = in->sec_phy;
    adv_aux_ch = in->aux_ch;
    adv_gap_us = in->gap_us;
    for (k = 0u; k < 6u; k++) {
        adv_addr[k] = in->addr[k];
    }
    fa->pdu = &sh->pool[in->adv_at % TIKU_FLPR_POOL_BYTES];
    fa->rsp = &sh->pool[in->rsp_at % TIKU_FLPR_POOL_BYTES];
    flpr_adv_ext_setup(in->adi);
    adv_lcg = flpr_cycles() | 1u;
    adv_next = t10_now();
    if ((sh->set_on & (1u << i)) == 0u) {
        sh->set_tx[i] = 0u;
    }
    /* Its periodic train.  The train the set ran before it last stopped,
     * the same access address and interval on a timeline that has run on
     * since, goes on from its counter and its times; any other starts at
     * event 0, 10 ms from now. */
    ticks = (adv_ext == 1u)
        ? (uint32_t)in->per_interval * 1250u * T10_PER_US : 0u;
    if (ticks == 0u || ticks != fa->per_ticks || in->per_aa != fa->per_aa) {
        fa->per_ctr = 0u;
        fa->per_next = adv_next + 10000u * T10_PER_US;
        sh->per_tx[i] = 0u;
    }
    fa->per_ticks = ticks;
    fa->per_pdu = &sh->pool[in->per_at % TIKU_FLPR_POOL_BYTES];
    fa->per_aa = in->per_aa;
    fa->per_crcinit = in->per_crcinit;
}

/** @brief Start the timeline: TIMER10 from zero, wired to the RADIO.  No
 *         train a set ran on an earlier timeline goes on. */
static void flpr_timeline_start(void)
{
    uint8_t k;

    for (k = 0u; k < TIKU_FLPR_SETS; k++) {
        fadv_ctx[k].per_aa = 0u;
    }
    flpr_conn_adv_timing(NRF_RADIO_NS, FLPR_ADV_TXEN_TICKS);
    timeline_on = 1u;
}

/**
 * @brief Free slot @p i and report @p state, 2 for a job that made no link
 *        or 3 for a link that ended.
 *
 * The app core takes the radio and TIMER10 back once the last slot reports
 * its end, so with nothing else held they are let go of first.
 */
static void flpr_slot_close(tiku_flpr_shared_t *sh, uint8_t i, uint32_t state)
{
    if (slot_kind[i] == SLOT_JOB) {
        job_kind = 0u;
    }
    slot_kind[i] = SLOT_FREE;
    flpr_timeline_drop();
    sh->link[i].conn_state = state;
}

/** @brief The job's slot after a step that returned @p rc: a link begun on
 *         1, the slot closed on 2. */
static void flpr_job_done(tiku_flpr_shared_t *sh, uint8_t rc)
{
    if (rc == 1u) {
        flpr_link_begin(sh);
        slot_kind[job_slot] = SLOT_LINK;
        job_kind = 0u;
    } else if (rc == 2u) {
        flpr_slot_close(sh, job_slot, 2u);
    }
}

/**
 * @brief Run the links, the job that makes the next one, the sets, the
 *        scanner and the periodic sync, from the first
 *        TIKU_FLPR_CMD_CONN_ADV, _CONN_INIT, _SCAN, _SET or _SYNC until
 *        none of them holds the radio.
 *
 * Each pass takes a command, then runs what is due first: a link's event,
 * a periodic train's, or an advertiser's that ends before those.  The
 * initiator or the scanner listens in between; another command ends all.
 */
static void flpr_links_run(tiku_flpr_shared_t *sh)
{
    NRF_RADIO_Type *r = NRF_RADIO_NS;
    uint8_t i, hold;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        slot_kind[i] = SLOT_FREE;
    }
    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        fadv_ctx[i].ext = 0u;
    }
    scan_phys = 0u;
    psy.on = TIKU_FLPR_SYNC_OFF;
    hold = 0u;
    job_kind = 0u;
    flpr_hfclk_kick();
    flpr_timeline_start();
    /* An AUX_ADV_IND's payload runs to 255 octets, as a link's does with
     * its MIC. */
    r->PCNF1 = (r->PCNF1 & ~0xFFu) | 255u;
    for (;;) {
        uint32_t cmd = sh->cmd, now;
        int32_t  d, dlink = 0, dadv = 0, dh = 0, dnext;
        uint8_t  pick = 0xFFu, any = 0u, aset = 0xFFu, hk = 0xFFu, have;
        struct fadv *an;

        fll_a2f_sweep(sh);
        if ((cmd == TIKU_FLPR_CMD_SCAN && (sh->scan_req & 0x05u) == 0u) ||
            (cmd == TIKU_FLPR_CMD_SET && sh->cmd_link < TIKU_FLPR_SETS &&
             sh->set[sh->cmd_link].kind == 0u) ||
            (cmd == TIKU_FLPR_CMD_SYNC && sh->sync_req.seek == 0u)) {
            /* The scanner, a set or the sync stops.  With nothing else
             * held the M33 takes the radio and TIMER10 back once it reads
             * scan_on 0, the set's bit clear or sync_state off, so they
             * are let go of first and nothing here touches them after. */
            if (cmd == TIKU_FLPR_CMD_SCAN) {
                scan_phys = 0u;
            } else if (cmd == TIKU_FLPR_CMD_SET) {
                fadv_ctx[sh->cmd_link].ext = 0u;
            } else {
                psy.on = TIKU_FLPR_SYNC_OFF;
            }
            flpr_timeline_drop();
            if (cmd == TIKU_FLPR_CMD_SCAN) {
                sh->scan_on = 0u;
            } else if (cmd == TIKU_FLPR_CMD_SET) {
                sh->set_on = sh->set_on & ~(1u << sh->cmd_link);
            } else {
                sh->sync_state = TIKU_FLPR_SYNC_OFF;
            }
            sh->cmd = 0u;
            if (!timeline_on) {
                break;
            }
            continue;
        }
        if ((cmd == TIKU_FLPR_CMD_CONN_ADV || cmd == TIKU_FLPR_CMD_CONN_INIT ||
             cmd == TIKU_FLPR_CMD_SCAN || cmd == TIKU_FLPR_CMD_SET ||
             cmd == TIKU_FLPR_CMD_SYNC || cmd == TIKU_FLPR_CMD_HOLD) &&
            !timeline_on) {
            /* The last slot's end stopped the timeline. */
            flpr_timeline_start();
        }
        if (cmd == TIKU_FLPR_CMD_HOLD) {
            /* The sets send nothing while the M33 rewrites the pool. */
            hold = (uint8_t)(sh->pool_hold != 0u);
            sh->pool_held = hold;
            sh->cmd = 0u;
        } else if (cmd == TIKU_FLPR_CMD_SYNC) {
            /* The train to look for while the scanner runs. */
            psy.sid = sh->sync_req.sid;
            psy.atype = (uint8_t)(sh->sync_req.addr_type & 1u);
            for (i = 0u; i < 6u; i++) {
                psy.addr[i] = sh->sync_req.addr[i];
            }
            psy.timeout = (uint32_t)sh->sync_req.timeout * 10000u *
                          T10_PER_US;
            psy.on = TIKU_FLPR_SYNC_SEEK;
            sh->sync_state = TIKU_FLPR_SYNC_SEEK;
            sh->cmd = 0u;
        } else if (cmd == TIKU_FLPR_CMD_SET) {
            i = (uint8_t)sh->cmd_link;
            if (i < TIKU_FLPR_SETS) {
                flpr_set_take(sh, i);
                if (fadv_ctx[i].ext != 0u) {
                    sh->set_on = sh->set_on | (1u << i);
                }
            }
            sh->cmd = 0u;
        } else if (cmd == TIKU_FLPR_CMD_SCAN) {
            scan_phys = (uint8_t)(sh->scan_req & 0x05u);
            scan_active = (uint8_t)(sh->scan_req &
                (TIKU_FLPR_SCAN_ACTIVE | TIKU_FLPR_SCAN_RANDOM));
            if ((scan_active & TIKU_FLPR_SCAN_ACTIVE) == 0u) {
                scan_active = 0u;
            }
            /* SCAN_REQ: ScanA, then the AdvA each request fills in. */
            scan_reqpdu[1] = 12u;
            for (i = 0u; i < 6u; i++) {
                scan_reqpdu[3u + i] = sh->scan_addr[i];
            }
            scan_lcg = flpr_cycles() | 1u;
            scan_bo_count = 1u;
            scan_bo_limit = 1u;
            scan_bo_run = 0;
            sh->scan_on = scan_phys;
            sh->cmd = 0u;
        } else if (cmd == TIKU_FLPR_CMD_CONN_ADV ||
                   cmd == TIKU_FLPR_CMD_CONN_INIT) {
            i = (uint8_t)sh->cmd_link;
            if (i < TIKU_FLPR_LINKS && slot_kind[i] == SLOT_FREE &&
                job_kind == 0u) {
                fll_use(sh, i);
                fll_radio_adv(r);
                fa = FADV_JOB;
                if (cmd == TIKU_FLPR_CMD_CONN_ADV) {
                    (void)flpr_adv_step(sh, 1u);
                    job_kind = 1u;
                } else {
                    (void)flpr_init_step(sh, 1u, 0u);
                    job_kind = 2u;
                }
                job_slot = i;
                slot_kind[i] = SLOT_JOB;
            } else if (i < TIKU_FLPR_LINKS && slot_kind[i] == SLOT_FREE) {
                sh->link[i].conn_state = 2u;    /* one job at a time         */
            }
            sh->cmd = 0u;
        } else if (cmd == TIKU_FLPR_CMD_CONN_STOP) {
            i = (uint8_t)sh->cmd_link;
            sh->cmd = 0u;
            if (i < TIKU_FLPR_LINKS) {
                if (slot_kind[i] == SLOT_LINK) {
                    fll_use(sh, i);
                    flpr_link_end();
                    flpr_slot_close(sh, i, 3u);
                } else {
                    flpr_slot_close(sh, i, 2u);
                }
            }
        } else if (cmd != 0u) {
            break;
        }

        now = t10_now();
        for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
            if (slot_kind[i] == SLOT_LINK) {
                d = (int32_t)(fll_links[i].h_nominal - now);
                if (pick == 0xFFu || d < dlink) {
                    pick = i;
                    dlink = d;
                }
                any = 1u;
            }
        }
        if (pick != 0xFFu && fll_clash(pick)) {
            fll_use(sh, pick);
            if (fll_skip_event()) {
                flpr_link_end();
                flpr_slot_close(sh, pick, 3u);
            }
            continue;
        }
        if (psy.on == TIKU_FLPR_SYNC_ON &&
            (uint32_t)(now - psy.last) > psy.timeout) {
            /* The sync's timeout went by without a packet: it is lost. */
            psy.on = TIKU_FLPR_SYNC_OFF;
            flpr_timeline_drop();
            sh->sync_state = TIKU_FLPR_SYNC_LOST;
            flpr_doorbell_to_app();
            if (!timeline_on) {
                break;
            }
            continue;
        }
        /* The periodic event due first: a set's AUX_SYNC_IND, or with
         * TIKU_FLPR_SETS the sync's.  One whose time has come too near is
         * passed over, and so is one that would run into the next link
         * event; a link event due sooner goes first. */
        for (i = 0u; i <= TIKU_FLPR_SETS; i++) {
            if ((i < TIKU_FLPR_SETS)
                    ? (hold || fadv_ctx[i].ext == 0u ||
                       fadv_ctx[i].per_ticks == 0u)
                    : (psy.on != TIKU_FLPR_SYNC_ON)) {
                continue;
            }
            while ((d = (int32_t)(flpr_per_time(i) - now)) <
                   (int32_t)FLPR_PER_MIN_TICKS) {
                flpr_per_skip(sh, i);
            }
            if (hk == 0xFFu || d < dh) {
                hk = i;
                dh = d;
            }
        }
        if (hk != 0xFFu && pick != 0xFFu) {
            if (dlink <= dh) {
                hk = 0xFFu;
            } else if (dh + (int32_t)flpr_per_span(hk) >= dlink) {
                flpr_per_skip(sh, hk);
                continue;
            }
        }
        have = (uint8_t)(hk != 0xFFu || pick != 0xFFu);
        dnext = (hk != 0xFFu) ? dh : dlink;
        any |= (uint8_t)(have | psy.on);
        /* The advertiser due first, the job's or a set's, of those whose
         * event fits: it ends, begun at its time or now if that has gone
         * by, before the next link or periodic event. */
        for (i = 0u; i <= TIKU_FLPR_SETS; i++) {
            an = &fadv_ctx[i];
            if ((i == TIKU_FLPR_SETS) ? (job_kind != 1u) : (an->ext == 0u)) {
                continue;
            }
            any = 1u;
            if (hold && i < TIKU_FLPR_SETS) {
                continue;                       /* its PDUs are in hand    */
            }
            d = (int32_t)(an->next - now);
            if ((!have || ((d > 0) ? d : 0) + (int32_t)an->span < dnext) &&
                (aset == 0xFFu || d < dadv)) {
                aset = i;
                dadv = d;
            }
        }
        an = &fadv_ctx[(aset != 0xFFu) ? aset : 0u];
        if (!any && job_kind == 0u && scan_phys == 0u) {
            break;                              /* nothing left to run       */
        }
        if (job_kind == 2u || scan_phys != 0u) {
            /* The initiator, or else the scanner, until the next event of
             * a link or a periodic train, or of the advertiser when that
             * fits, nears. */
            uint32_t until = (!have)
                ? now + FLL_INIT_TURN_TICKS
                : now + (uint32_t)dnext - FLL_INIT_LEAD_TICKS;
            if (aset != 0xFFu &&
                (int32_t)(an->next - FLL_INIT_LEAD_TICKS - until) < 0) {
                until = an->next - FLL_INIT_LEAD_TICKS;
            }
            if ((int32_t)(until - now) > (int32_t)FLL_INIT_LEAD_TICKS) {
                fll_radio_adv(r);
                if (job_kind == 2u) {
                    fll_use(sh, job_slot);
                    flpr_job_done(sh, flpr_init_step(sh, 0u, until));
                } else if (sh->loan_want != 0u) {
                    /* The M33 waits for the radio: a nap lends it. */
                    until -= flpr_nap_all(sh, until);
                    flpr_doze_until(sh, until);
                } else {
                    (void)flpr_listen(sh, 0u, until);
                }
                continue;
            }
        }
        if (aset != 0xFFu) {
            /* The advertiser's event, asleep until it: a nap with the
             * clocks off, a doze for what a nap leaves, then the poll. */
            (void)flpr_nap_all(sh, an->next);
            flpr_doze_until(sh, an->next);
            while ((int32_t)(t10_now() - an->next) < 0 && sh->cmd == 0u) {
            }
            if (sh->cmd != 0u) {
                continue;
            }
            fa = an;
            fll_radio_adv(r);
            if (aset == TIKU_FLPR_SETS) {
                fll_use(sh, job_slot);
                flpr_job_done(sh, flpr_adv_step(sh, 0u));
            } else {
                /* A set's event, and the next after the gap. */
                flpr_hfclk_kick();
                (void)flpr_adv_ext_event(sh);
                adv_lcg = adv_lcg * 1103515245u + 12345u;
                adv_next = t10_now() + flpr_adv_gap_ticks(adv_gap_us, adv_lcg);
            }
        } else if (hk != 0xFFu) {
            /* The periodic event, asleep until FLPR_PER_LEAD_TICKS before
             * it needs the radio. */
            (void)flpr_nap_all(sh, flpr_per_time(hk) - FLPR_PER_LEAD_TICKS);
            flpr_doze_until(sh, flpr_per_time(hk) - FLPR_PER_LEAD_TICKS);
            if (sh->cmd != 0u) {
                continue;
            }
            flpr_hfclk_kick();
            if (hk < TIKU_FLPR_SETS) {
                fa = &fadv_ctx[hk];
                flpr_per_event(sh);
            } else {
                /* A chain is followed with no link's event to keep. */
                flpr_sync_event(sh, (uint8_t)(pick == 0xFFu));
            }
            fll_radio_adv(r);
        } else if (pick == 0xFFu) {
            /* Nothing is due: asleep until a command, or 100 ms. */
            flpr_doze_until(sh, now + 100000u * T10_PER_US);
        } else {
            /* Its time gone by, the event is passed over: the central's
             * packet would leave late, the peripheral's has begun. */
            fll_use(sh, pick);
            if (fll_central
                ? (int32_t)(now - (fll->h_nominal - FLL_LEAD_TICKS)) > 0
                : (int32_t)(now - (fll->h_nominal + fll->h_span)) > 0) {
                if (!fll_skip_event()) {
                    continue;
                }
            } else {
                fll->h_lost = 0u;
                if (!flpr_link_event(sh)) {
                    continue;
                }
            }
            flpr_link_end();
            flpr_slot_close(sh, pick, 3u);
        }
    }
    /* Whatever another job's command found still held ends here. */
    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        if (slot_kind[i] == SLOT_LINK) {
            fll_use(sh, i);
            flpr_link_end();
            flpr_slot_close(sh, i, 3u);
        } else if (slot_kind[i] == SLOT_JOB) {
            flpr_slot_close(sh, i, 2u);
        }
    }
    fll_use(sh, 0u);
    scan_phys = 0u;
    psy.on = TIKU_FLPR_SYNC_OFF;
    for (i = 0u; i < TIKU_FLPR_SETS; i++) {
        fadv_ctx[i].ext = 0u;
    }
    if (timeline_on) {
        timeline_on = 0u;
        flpr_conn_adv_timing(r, 0u);             /* nothing may fire TXEN    */
    }
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
    sh->scan_on = 0u;
    sh->set_on = 0u;
    if (sh->sync_state != TIKU_FLPR_SYNC_LOST) {
        sh->sync_state = TIKU_FLPR_SYNC_OFF;    /* lost stays for the M33  */
    }
    sh->pool_held = 0u;
}

void tiku_flpr_main(void);

/**
 * @brief Trap landing: record the fault, park, wait for a restart order.
 *
 * Writes the fault magic, cause and epc, then calls tiku_flpr_main() again
 * on TIKU_FLPR_CMD_RESTART.  Re-setting CPURUN resumes at the current PC,
 * so this call is the only way to restart the payload.
 */
__attribute__((used, noreturn))
void tiku_flpr_fault(void)
{
    tiku_flpr_shared_t *sh = TIKU_FLPR_SHARED;
    uint32_t cause, epc;

    __asm__ volatile ("csrr %0, mcause" : "=r"(cause));
    __asm__ volatile ("csrr %0, mepc"   : "=r"(epc));
    sh->fault_cause = cause;
    sh->fault_epc   = epc;
    sh->fault_count = sh->fault_count + 1u;
    sh->magic = TIKU_FLPR_MAGIC_FAULT;
    __asm__ volatile ("fence" ::: "memory");

    while (sh->cmd != TIKU_FLPR_CMD_RESTART) {
    }
    sh->cmd = 0u;
    sh->rsp = 0u;
    /* Re-run the payload by calling its entry.  With MIE clear and no
     * interrupts, a trap leaves only mepc and mcause set, so a plain call is
     * enough; tiku_flpr_main() writes the magic again.  flpr_trap reset the
     * stack; gp is still valid and .bss keeps its values. */
    tiku_flpr_main();
    for (;;) {
    }
}

/**
 * @brief Echo service: mirror a new app->flpr message back and raise
 *        the doorbell to the app core.
 */
static void flpr_echo_pump(tiku_flpr_shared_t *sh, uint32_t *last_seq)
{
    uint32_t seq = sh->a2f_seq;
    uint32_t len, i;

    if (seq == *last_seq) {
        return;
    }
    *last_seq = seq;
    /* The M33 writes buf and len before seq; the fence keeps this core's
     * reads in the same order, so len belongs to this message and not the
     * previous one. */
    __asm__ volatile ("fence" ::: "memory");
    len = sh->a2f_len;
    if (len > TIKU_FLPR_MSG_CAP) {
        len = TIKU_FLPR_MSG_CAP;
    }
    /* The 4-byte message FLT! executes an illegal instruction, so a test
     * can fault the payload; the trap lands in tiku_flpr_fault() through
     * mtvec. */
    if (len == 4u &&
        sh->a2f_buf[0] == (uint8_t)'F' && sh->a2f_buf[1] == (uint8_t)'L' &&
        sh->a2f_buf[2] == (uint8_t)'T' && sh->a2f_buf[3] == (uint8_t)'!') {
        __asm__ volatile ("unimp");
    }
    for (i = 0u; i < len; i++) {
        sh->f2a_buf[i] = sh->a2f_buf[i];
    }
    sh->f2a_len = len;
    sh->f2a_seq = sh->f2a_seq + 1u;
    flpr_doorbell_to_app();
}

/**
 * @brief Payload entry from crt0 (at the first start and at each start out
 *        of a park) and from tiku_flpr_fault() on a restart: publish the
 *        magic, then serve the command word forever.
 */
void tiku_flpr_main(void)
{
    tiku_flpr_shared_t *sh = TIKU_FLPR_SHARED;
    volatile uint32_t pace;
    /* last_seq starts at the mailbox's current sequence: after a fault
     * restart the FLT! message is still in the buffer, and consuming it
     * again would fault the payload again. */
    uint32_t last_seq = sh->a2f_seq;

    beacon_on = 0u;
    fll = &fll_links[0];
    fll_i = 0u;
    ls = &sh->link[0];

    /* Enable the VPR's RT-peripheral interface (keyed VPRNORDICCTRL CSR,
     * 0x7C0: NORDICKEY=0x507D<<16 | ENABLERTPERIPH).  Until this runs, the
     * VEVIF half of VPR00 (tasks, events, INTEN; offsets below 0x800) reads
     * zero and ignores writes from both sides.  Host-side control (INITPC,
     * CPURUN; 0x800 and up) works regardless. */
    __asm__ volatile ("csrw 0x7C0, %0" :: "r"((0x507Du << 16) | 1u));

    /* Un-inhibit the machine counters (mcountinhibit, 0x320) so mcycle
     * counts: flpr_adv_step() seeds its advDelay from it, and a RISC-V core
     * may reset with the counters gated. */
    __asm__ volatile ("csrw 0x320, zero");

    flpr_sleep_init();

    /* A start of the core the app core stopped in its park: the park is
     * left. */
    if (sh->rsp == TIKU_FLPR_RSP_PARKED) {
        sh->cmd = 0u;
        sh->rsp = 0u;
    }
    sh->heartbeat = 0u;
    sh->magic = TIKU_FLPR_MAGIC;

    for (;;) {
        /* Park (see tiku_flpr_ipc.h): the heartbeat stops while parked.
         * The app core stops and resets a parked core at once, and its
         * start then runs this image again from its entry; the poll here is
         * for a core it left running, whose park RESUME ends. */
        if (sh->cmd == TIKU_FLPR_CMD_PARK) {
            sh->rsp = TIKU_FLPR_RSP_PARKED;
            while (sh->cmd != TIKU_FLPR_CMD_RESUME) {
                for (pace = 0u; pace < 8000u; pace++) {
                }
            }
            sh->cmd = 0u;
            sh->rsp = 0u;
        }
        if (sh->cmd == TIKU_FLPR_CMD_SPIN) {
            /* Compute-only load: a register-only inner loop of 4096
             * iterations with one shared-memory store per pass, so the
             * current is this core's execution.  .spin_iters is re-read every
             * pass, so the app core ends the load early by writing 0. */
            uint32_t done = 0u;
            sh->spin_passes = 0u;
            sh->cmd = 0u;
            while (done < sh->spin_iters) {
                register uint32_t n = 4096u;
                __asm__ volatile (".p2align 4\n"
                                  "1: addi %0, %0, -1\n\t"
                                  "   bnez %0, 1b\n"
                                  : "+r" (n) : : );
                done++;
                sh->spin_passes = done;
            }
            sh->rsp = TIKU_FLPR_RSP_SPIN_DONE;
        }
        if (sh->cmd == TIKU_FLPR_CMD_PULSE) {
            tiku_flpr_pulse_t p;
            p.half_cycles = ((const volatile tiku_flpr_pulse_t *)
                             sh->a2f_buf)->half_cycles;
            p.edges = ((const volatile tiku_flpr_pulse_t *)
                       sh->a2f_buf)->edges;
            sh->cmd = 0u;
            flpr_pulse(&p);                    /* blocking, bounded        */
            sh->rsp = TIKU_FLPR_RSP_PULSE_DONE;
        }
        if (sh->cmd == TIKU_FLPR_CMD_BEACON) {
            const volatile tiku_flpr_beacon_t *b =
                (const volatile tiku_flpr_beacon_t *)sh->a2f_buf;
            uint32_t i, n = b->pdu_len;
            if (n > sizeof(beacon_pdu)) {
                n = sizeof(beacon_pdu);
            }
            for (i = 0u; i < n; i++) {
                beacon_pdu[i] = b->pdu[i];
            }
            beacon_pace_iters = b->pace_iters;
            sh->beacon_bursts = 0u;
            beacon_on = 1u;
            sh->cmd = 0u;
        }
        if (sh->cmd == TIKU_FLPR_CMD_BEACON_STOP) {
            beacon_on = 0u;
            sh->cmd = 0u;
            sh->rsp = TIKU_FLPR_RSP_BEACON_STOPPED;
        }
        if (sh->cmd == TIKU_FLPR_CMD_RXPROBE) {
            sh->rx_done = 0u;
            sh->cmd = 0u;
            flpr_rxprobe(sh);                    /* blocking, bounded        */
        }
        if (sh->cmd == TIKU_FLPR_CMD_CONN_ADV ||
            sh->cmd == TIKU_FLPR_CMD_CONN_INIT ||
            sh->cmd == TIKU_FLPR_CMD_SCAN ||
            sh->cmd == TIKU_FLPR_CMD_SET ||
            sh->cmd == TIKU_FLPR_CMD_SYNC ||
            sh->cmd == TIKU_FLPR_CMD_HOLD) {
            flpr_links_run(sh);                  /* until nothing holds it   */
        }
        if (sh->cmd == TIKU_FLPR_CMD_CONN_STOP) {
            if (sh->cmd_link < TIKU_FLPR_LINKS) {
                sh->link[sh->cmd_link].conn_state = 2u;
            }
            sh->cmd = 0u;
        }
        if (beacon_on) {
            uint32_t remaining = beacon_pace_iters;
            flpr_beacon_burst();
            sh->beacon_bursts = sh->beacon_bursts + 1u;
            sh->heartbeat = sh->heartbeat + 1u;
            /* Check for STOP or PARK after at most 12800 iterations. */
            while (remaining != 0u) {
                volatile uint32_t s;
                uint32_t slice = remaining < 12800u ? remaining : 12800u;
                for (s = 0u; s < slice; s++) {
                }
                remaining -= slice;
                if (sh->cmd != 0u) {
                    break;
                }
            }
            continue;
        }
        flpr_echo_pump(sh, &last_seq);
        sh->heartbeat = sh->heartbeat + 1u;
        for (pace = 0u; pace < 8000u; pace++) {
        }
    }
}
