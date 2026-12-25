/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_ieee154_arch.c - IEEE 802.15.4 250 kbps O-QPSK PHY on the nRF54L RADIO.
 *
 * RADIO mode 0xF does the O-QPSK/DSSS PHY and SFD sync in hardware; software
 * programs the packet format and drives TXEN/RXEN.  A frame is [PHR][PSDU]
 * with CRCINC set, so the PHR length counts the 2-byte FCS.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <hal/tiku_ieee154_hal.h>
#include <arch/nordic/tiku_radio_arch.h>    /* HFXO, TX power, BLE restore */
#include <arch/nordic/tiku_crypto_arch.h>   /* AES-CCM* over the BA411E    */
#include <arch/nordic/tiku_device_select.h> /* MDK register types + RADIO */
#include <arch/nordic/tiku_timer_arch.h>    /* tick rate, before clock.h */
#include <kernel/timers/tiku_clock.h>       /* RX wall-clock timeout */
#include <kernel/cpu/tiku_watchdog.h>       /* kick during a long listen */
#include <hal/tiku_cpu.h>                   /* the take's atomic section */
#if (TIKU_FLPR_ENABLE + 0)
#include <arch/nordic/tiku_flpr_arch.h>     /* the radio borrowed in a nap */
#endif
#include <string.h>

#define RADIO  NRF_RADIO_S

/* CRC-16-CCITT (x^16+x^12+x^5+1), init 0 -- the 802.15.4 FCS. */
#define TIKU_154_CRC_POLY  0x00011021u
#define TIKU_154_CRC_INIT  0x00000000u
#define TIKU_154_SFD       0xA7u            /* 802.15.4 start-of-frame */

/* EasyDMA frame buffers, word-aligned: [PHR][frame of up to 127 bytes]. */
static uint8_t tx_frame[1u + TIKU_154_MAX_FRAME] __attribute__((aligned(4)));
static uint8_t rx_frame[1u + TIKU_154_MAX_FRAME] __attribute__((aligned(4)));
static uint8_t cur_chan = TIKU_154_CHAN_MIN;
static volatile uint8_t listening;          /* background RX armed       */
static uint8_t in_154;                      /* between mode_154 and leave */

/*
 * Beside the FLPR's Bluetooth.  While the firmware holds the radio for a
 * job, each operation here borrows it inside a nap of the firmware
 * (tiku_flpr_arch_radio_borrow()), sets the 15.4 link config, and gives it
 * back before the nap ends; a receive that outlasts a nap goes on in the
 * next.  The background listen opens with each nap and is shut at its end,
 * from interrupt handlers, and keeps the frame it had for the take.
 */
#if (TIKU_FLPR_ENABLE + 0)
static uint8_t lent;                        /* an operation has the loan */
#endif
static uint8_t listen_want;                 /* listen() since the last op */
static volatile uint8_t held;               /* 1 good, 2 bad CRC         */
static uint8_t held_frame[1u + TIKU_154_MAX_FRAME];
static int8_t  held_rssi;

/* Microseconds of a nap an operation needs, by kind. */
#define R154_NEED_TX_US     6000u           /* the longest frame, ramps  */
#define R154_NEED_SHORT_US  3000u           /* CCA, energy detect        */
#define R154_NEED_RX_US     1500u           /* a receive worth arming    */
/* Longest wait for such a nap, in milliseconds. */
#define R154_WAIT_MS        2000u

/** @brief 1 while the FLPR's firmware holds the radio. */
static int r154_shared(void)
{
#if (TIKU_FLPR_ENABLE + 0)
    return tiku_flpr_arch_radio_shared();
#else
    return 0;
#endif
}

static void radio_154_linkcfg(uint8_t channel);

/**
 * @brief The radio for one operation: borrowed from the firmware when it
 *        holds it, and in the 15.4 link config.
 * @return 0, or -1 when no nap of @p need_us came within @p wait_ms.
 */
static int r154_take(uint32_t need_us, uint32_t wait_ms)
{
#if (TIKU_FLPR_ENABLE + 0)
    if (tiku_flpr_arch_radio_shared()) {
        if (tiku_flpr_arch_radio_borrow(need_us, wait_ms) != 0) {
            return -1;
        }
        lent = 1u;
        radio_154_linkcfg(cur_chan);
        return 0;
    }
#else
    (void)need_us; (void)wait_ms;
#endif
    if (RADIO->MODE != RADIO_MODE_MODE_Ieee802154_250Kbit) {
        radio_154_linkcfg(cur_chan);        /* a Bluetooth job has ended */
    }
    return 0;
}

/** @brief Give a borrowed radio back; the radio is disabled. */
static void r154_give(void)
{
#if (TIKU_FLPR_ENABLE + 0)
    if (lent) {
        lent = 0u;
        tiku_flpr_arch_radio_return();
    }
#endif
}

/** @brief 1 when a borrowed radio is due back. */
static int r154_over(void)
{
#if (TIKU_FLPR_ENABLE + 0)
    return lent && tiku_flpr_arch_radio_left_us() <= 0;
#else
    return 0;
#endif
}

int tiku_ieee154_arch_available(void)
{
    return 1;
}

/**
 * @brief Program the 15.4 link config and tune to @p channel (clamped 11..26).
 *
 * Sets MODE, PCNF, CRC, SFD, TXPOWER and FREQUENCY and clears SHORTS; it does
 * not change the RADIO state, which must be DISABLED.
 */
static void radio_154_linkcfg(uint8_t channel)
{
    if (channel < TIKU_154_CHAN_MIN) {
        channel = TIKU_154_CHAN_MIN;
    } else if (channel > TIKU_154_CHAN_MAX) {
        channel = TIKU_154_CHAN_MAX;
    }
    cur_chan = channel;

    RADIO->MODE = RADIO_MODE_MODE_Ieee802154_250Kbit;      /* 0xF */
    /* [PHR: 8-bit LENGTH][PSDU]; 32-bit zero preamble; LENGTH counts the
     * FCS (CRCINC).  No S0/S1. */
    RADIO->PCNF0 = ((uint32_t)8u << RADIO_PCNF0_LFLEN_Pos) |
        ((uint32_t)RADIO_PCNF0_PLEN_32bitZero << RADIO_PCNF0_PLEN_Pos) |
        ((uint32_t)RADIO_PCNF0_CRCINC_Include << RADIO_PCNF0_CRCINC_Pos);
    /* MAXLEN 127; BALEN 0 (no access address); little-endian; WHITEEN 0. */
    RADIO->PCNF1 = ((uint32_t)TIKU_154_MAX_FRAME << RADIO_PCNF1_MAXLEN_Pos);

    RADIO->CRCCNF =
        ((uint32_t)RADIO_CRCCNF_LEN_Two << RADIO_CRCCNF_LEN_Pos) |
        ((uint32_t)RADIO_CRCCNF_SKIPADDR_Ieee802154 <<
         RADIO_CRCCNF_SKIPADDR_Pos);
    RADIO->CRCPOLY = TIKU_154_CRC_POLY;
    RADIO->CRCINIT = TIKU_154_CRC_INIT;
    RADIO->SFD     = TIKU_154_SFD;

    RADIO->TXPOWER = tiku_radio_arch_txpower_code();    /* shared with BLE */
    /* Channel k -> 2405 + 5(k-11) MHz; FREQUENCY register is MHz-2400. */
    RADIO->FREQUENCY = 5u + (5u * (uint32_t)(channel - TIKU_154_CHAN_MIN));
    RADIO->SHORTS = 0u;
}

/**
 * @brief End a background listen: disable the radio, which every other
 *        operation here starts from.
 */
static void listen_end(void)
{
    uint32_t spin;

    listen_want = 0u;
#if (TIKU_FLPR_ENABLE + 0)
    if (tiku_flpr_arch_radio_shared()) {
        tiku_flpr_arch_radio_listen(0);     /* shut, if a nap has it open */
        return;
    }
#endif
    if (!listening) {
        return;
    }
    listening = 0u;
    RADIO->SHORTS = 0u;
    RADIO->EVENTS_DISABLED = 0u;
    RADIO->TASKS_DISABLE = 1u;
    for (spin = 0u; spin < 200000u; spin++) {
        if (RADIO->EVENTS_DISABLED != 0u) {
            break;
        }
    }
}

/* The RADIO is shared with BLE: 15.4 mode replaces the BLE link config, and
 * the caller's radio claim (tiku_ble_adv_154_claim) keeps BLE off it. */
int tiku_ieee154_arch_mode_154(uint8_t channel)
{
    listen_end();
    in_154 = 1u;
#if (TIKU_FLPR_ENABLE + 0)
    if (tiku_flpr_arch_radio_shared()) {
        /* The link config is set at each loan; the naps keep the clocks. */
        tiku_ieee154_arch_set_channel(channel);
        tiku_flpr_arch_radio_want(1);
        return 0;
    }
#endif
    radio_154_linkcfg(channel);
    return 0;
}

void tiku_ieee154_arch_leave(void)
{
    listen_end();
    in_154 = 0u;
    held = 0u;
#if (TIKU_FLPR_ENABLE + 0)
    tiku_flpr_arch_radio_want(0);
    if (tiku_flpr_arch_radio_shared()) {
        return;                                 /* its config is restored    */
    }
#endif
    tiku_radio_arch_init();                     /* restore BLE link config    */
}

void tiku_ieee154_arch_hold(int on)
{
    if (r154_shared()) {
        return;                                 /* the firmware's job holds   */
    }
    tiku_radio_arch_constlat_hold(on);          /* erratum 20 around TXEN     */
}

int tiku_ieee154_arch_ccm_star(int decrypt, const uint8_t key[16],
                               const uint8_t nonce[13], const uint8_t *aad,
                               size_t aad_len, const uint8_t *m, size_t m_len,
                               uint8_t mic_len, uint8_t *out, uint8_t *mic)
{
    return tiku_crypto_arch_aes_ccm_star(decrypt, key, 16u, nonce, aad,
                                         aad_len, m, m_len, mic_len, out, mic);
}

void tiku_ieee154_arch_set_channel(uint8_t channel)
{
    if (channel < TIKU_154_CHAN_MIN) {
        channel = TIKU_154_CHAN_MIN;
    } else if (channel > TIKU_154_CHAN_MAX) {
        channel = TIKU_154_CHAN_MAX;
    }
    cur_chan = channel;
    if (r154_shared()) {
        return;                                 /* tuned at the next loan     */
    }
    RADIO->FREQUENCY = 5u + (5u * (uint32_t)(channel - TIKU_154_CHAN_MIN));
}

int tiku_ieee154_arch_tx(const uint8_t *psdu, uint8_t len)
{
    uint32_t spin;
    int rc;

    if (len > TIKU_154_MAX_PSDU) {
        return -1;
    }
    listen_end();
    if (r154_take(R154_NEED_TX_US, R154_WAIT_MS) != 0) {
        return -2;
    }
    tx_frame[0] = (uint8_t)(len + 2u);          /* PHR: payload + 2-byte FCS  */
    if (len != 0u) {
        memcpy(&tx_frame[1], psdu, len);
    }
    RADIO->PACKETPTR = (uint32_t)tx_frame;
    RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_READY_START_Pos) |
                    ((uint32_t)1u << RADIO_SHORTS_PHYEND_DISABLE_Pos);
    RADIO->EVENTS_PHYEND   = 0u;
    RADIO->EVENTS_DISABLED = 0u;

    tiku_radio_arch_hfclk_kick();               /* HFXO up (erratum-safe)     */
    RADIO->TASKS_TXEN = 1u;
    for (spin = 0u; spin < 2000000u; spin++) {
        if (RADIO->EVENTS_DISABLED != 0u) {
            break;
        }
    }
    rc = (RADIO->EVENTS_DISABLED != 0u) ? 0 : -2;
    r154_give();
    return rc;
}

int tiku_ieee154_arch_rx(uint8_t *buf, uint8_t cap, uint32_t timeout_ms,
                         int8_t *rssi)
{
    tiku_clock_time_t start = tiku_clock_time();
    tiku_clock_time_t dl =
        (tiku_clock_time_t)(((uint32_t)TIKU_CLOCK_SECOND * timeout_ms) /
                            1000u);
    uint32_t spin = 0u;
    uint8_t  got = 0u, done = 0u, crcok = 0u;

    listen_end();
    /* One listen, or one in each nap the firmware lends until the frame or
     * the timeout. */
    while (!got && !done) {
        if (r154_take(R154_NEED_RX_US, timeout_ms) != 0) {
            return 0;                           /* no nap in the time         */
        }
        RADIO->PACKETPTR = (uint32_t)rx_frame;
        /* RSSI is measured at the frame's start delimiter (ADDRESS), so
         * the sample read after END belongs to the frame. */
        RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_READY_START_Pos) |
                        ((uint32_t)1u << RADIO_SHORTS_ADDRESS_RSSISTART_Pos);
        RADIO->EVENTS_END      = 0u;
        RADIO->EVENTS_CRCOK    = 0u;
        RADIO->EVENTS_CRCERROR = 0u;
        RADIO->EVENTS_DISABLED = 0u;

        tiku_radio_arch_hfclk_kick();
        RADIO->TASKS_RXEN = 1u;

        for (;;) {
            if (RADIO->EVENTS_END != 0u) {
                got = 1u;
                break;
            }
            spin++;
            if ((spin & 0xFFu) == 0u && r154_over()) {
                break;                          /* the loan is due back       */
            }
            if ((spin & 0xFFFFu) == 0u) {       /* ~every 64k iters           */
                tiku_radio_arch_hfclk_kick();   /* re-arm HFXO across listen  */
                tiku_watchdog_kick();
                if ((tiku_clock_time_t)(tiku_clock_time() - start) >= dl) {
                    done = 1u;                  /* listen window elapsed      */
                    break;
                }
            }
        }
        if (rssi != 0) {
            *rssi = (int8_t)(-(int)(RADIO->RSSISAMPLE & 0x7Fu));
        }
        RADIO->SHORTS = 0u;
        RADIO->EVENTS_DISABLED = 0u;
        RADIO->TASKS_DISABLE = 1u;
        for (spin = 0u; spin < 200000u; spin++) {
            if (RADIO->EVENTS_DISABLED != 0u) {
                break;
            }
        }
        crcok = (uint8_t)(RADIO->CRCSTATUS ==
                          RADIO_CRCSTATUS_CRCSTATUS_CRCOk);
        r154_give();
        if ((tiku_clock_time_t)(tiku_clock_time() - start) >= dl) {
            done = 1u;
        }
    }
    if (!got) {
        return 0;                               /* timeout                    */
    }
    if (!crcok) {
        return -1;                              /* frame with bad FCS         */
    }
    {
        uint8_t phr  = rx_frame[0];
        uint8_t plen = (phr >= 2u) ? (uint8_t)(phr - 2u) : 0u;  /* strip FCS  */
        if (plen > cap) {
            plen = cap;
        }
        if (plen != 0u) {
            memcpy(buf, &rx_frame[1], plen);
        }
        return (int)plen;
    }
}

int tiku_ieee154_arch_ed(uint8_t channel, int8_t *dbm)
{
    uint32_t spin;
    int lvl = -1;

    listen_end();
    if (r154_take(R154_NEED_SHORT_US, R154_WAIT_MS) != 0) {
        return -1;
    }
    radio_154_linkcfg(channel);
    /* EDPERIOD is fixed at 0x20 (128 us) on this silicon (Min==Max==Default);
     * leaving it 0 makes every ED period zero-length and EDEND never fires. */
    RADIO->EDCTRL = ((uint32_t)8u << RADIO_EDCTRL_EDCNT_Pos) |
                    ((uint32_t)0x20u << RADIO_EDCTRL_EDPERIOD_Pos);
    /* The measurement runs on shorts: RXEN ramps to READY, READY_EDSTART
     * starts the ED, EDEND_DISABLE turns the radio off.  An EDSTART issued
     * from software after polling READY races the ramp, and the ED does not
     * run. */
    RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_READY_EDSTART_Pos) |
                    ((uint32_t)1u << RADIO_SHORTS_EDEND_DISABLE_Pos);
    RADIO->EVENTS_EDEND    = 0u;
    RADIO->EVENTS_DISABLED = 0u;

    tiku_radio_arch_hfclk_kick();
    RADIO->TASKS_RXEN = 1u;
    for (spin = 0u; spin < 4000000u; spin++) {
        if (RADIO->EVENTS_EDEND != 0u) {
            break;
        }
        if ((spin & 0xFFFFu) == 0u) {
            tiku_watchdog_kick();               /* keep it fed while waiting  */
        }
    }
    if (RADIO->EVENTS_EDEND != 0u) {
        lvl = (int)(RADIO->EDSAMPLE & 0xFFu);
    } else {
        RADIO->SHORTS = 0u;
        RADIO->TASKS_DISABLE = 1u;
    }
    for (spin = 0u; spin < 200000u; spin++) {   /* let EDEND_DISABLE settle   */
        if (RADIO->EVENTS_DISABLED != 0u) {
            break;
        }
    }
    RADIO->SHORTS = 0u;
    r154_give();
    if (lvl >= 0 && dbm != 0) {
        *dbm = (int8_t)(-94 + lvl);             /* approx nRF ED level -> dBm */
    }
    return lvl;
}

/* ACK frame template in EasyDMA form: [PHR][FCF_lo][FCF_hi][seq].  PHR = 5
 * (3-byte MHR + 2-byte FCS, counted via CRCINC); FCF 0x0002 = ACK, no
 * addressing.  Only [3] (seq) changes per frame. */
static uint8_t ack_tmpl[4] __attribute__((aligned(4))) =
    { 5u, 0x02u, 0x00u, 0u };

int tiku_ieee154_arch_rx_ack(uint8_t *buf, uint8_t cap, uint32_t timeout_ms,
                             int8_t *rssi, uint16_t my_pan, uint16_t my_addr,
                             uint8_t *did_ack)
{
    tiku_clock_time_t start = tiku_clock_time();
    tiku_clock_time_t dl =
        (tiku_clock_time_t)(((uint32_t)TIKU_CLOCK_SECOND * timeout_ms) /
                            1000u);
    uint32_t spin = 0u;
    uint8_t  got = 0u, ack = 0u, done = 0u, crcok;

    listen_end();
    /* One listen, or one in each nap the firmware lends until the frame or
     * the timeout. */
    for (;;) {
        if (r154_take(R154_NEED_RX_US, timeout_ms) != 0) {
            return 0;                            /* no nap in the time        */
        }
        RADIO->TIFS = 192u;                      /* aTurnaroundTime (12 sym)  */
        RADIO->PACKETPTR = (uint32_t)rx_frame;
        /* RX with the turnaround pre-armed; commit or abort inside the
         * window. */
        RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_READY_START_Pos) |
                        ((uint32_t)1u << RADIO_SHORTS_ADDRESS_RSSISTART_Pos) |
                        ((uint32_t)1u << RADIO_SHORTS_PHYEND_DISABLE_Pos) |
                        ((uint32_t)1u << 2);     /* DISABLED_TXEN             */
        RADIO->EVENTS_END      = 0u;
        RADIO->EVENTS_PHYEND   = 0u;
        RADIO->EVENTS_CRCOK    = 0u;
        RADIO->EVENTS_CRCERROR = 0u;
        RADIO->EVENTS_DISABLED = 0u;

        tiku_radio_arch_hfclk_kick();
        RADIO->TASKS_RXEN = 1u;

        for (;;) {
            if (RADIO->EVENTS_END != 0u) {
                got = 1u;
                break;
            }
            spin++;
            if ((spin & 0xFFu) == 0u && r154_over()) {
                break;                           /* the loan is due back      */
            }
            if ((spin & 0xFFFFu) == 0u) {
                tiku_radio_arch_hfclk_kick();
                tiku_watchdog_kick();
                if ((tiku_clock_time_t)(tiku_clock_time() - start) >= dl) {
                    done = 1u;
                    break;
                }
            }
        }
        if (got) {
            break;
        }
        RADIO->SHORTS = 0u;                      /* cancel the arm            */
        RADIO->EVENTS_DISABLED = 0u;
        RADIO->TASKS_DISABLE = 1u;
        for (spin = 0u; spin < 200000u; spin++) {
            if (RADIO->EVENTS_DISABLED != 0u) {
                break;
            }
        }
        RADIO->TIFS = 0u;
        r154_give();
        if (done ||
            (tiku_clock_time_t)(tiku_clock_time() - start) >= dl) {
            return 0;
        }
    }
    /* T_IFS window (~192 us): the auto-TXEN is pending.  Commit an ACK only
     * for a CRC-OK DATA frame with AR set whose destination PAN and short
     * address are my_pan/my_addr; otherwise abort. */
    {
        uint16_t fcf  = (uint16_t)(rx_frame[1] | ((uint16_t)rx_frame[2] << 8));
        uint8_t  ftyp = (uint8_t)(fcf & 0x07u);
        uint8_t  areq = (uint8_t)((fcf >> 5) & 1u);
        uint16_t dpan = (uint16_t)(rx_frame[4] | ((uint16_t)rx_frame[5] << 8));
        uint16_t dadr = (uint16_t)(rx_frame[6] | ((uint16_t)rx_frame[7] << 8));
        uint8_t  crcok = (RADIO->CRCSTATUS == RADIO_CRCSTATUS_CRCSTATUS_CRCOk);
        uint8_t  forus = (uint8_t)((dpan == my_pan) && (dadr == my_addr));
        /* Legacy short destinations include PAN, address and sequence. */
        if (rx_frame[0] >= 9u && rx_frame[0] <= 127u &&
            (fcf & 0x0C00u) == 0x0800u &&
            (fcf & 0x3000u) <= 0x1000u && (fcf & 0x0100u) == 0u &&
            crcok && ftyp == 1u && areq && forus) {
            ack_tmpl[3] = rx_frame[3];           /* echo the seq              */
            RADIO->PACKETPTR = (uint32_t)ack_tmpl;
            RADIO->EVENTS_PHYEND = 0u;
            /* DISABLED_TXEN is dropped: left armed, the DISABLED that ends
             * the ACK would start a second TX. */
            RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_READY_START_Pos) |
                            ((uint32_t)1u << RADIO_SHORTS_PHYEND_DISABLE_Pos);
            ack = 1u;
        } else {
            RADIO->SHORTS = 0u;
            RADIO->TASKS_DISABLE = 1u;           /* cancel the pending TXEN   */
        }
    }
    if (rssi != 0) {
        *rssi = (int8_t)(-(int)(RADIO->RSSISAMPLE & 0x7Fu));
    }
    /* Wait for DISABLED: the ACK TX completes, or the abort lands. */
    RADIO->EVENTS_DISABLED = 0u;
    for (spin = 0u; spin < 600000u; spin++) {
        if (RADIO->EVENTS_DISABLED != 0u) {
            break;
        }
    }
    RADIO->SHORTS = 0u;
    RADIO->TIFS = 0u;
    crcok = (uint8_t)(RADIO->CRCSTATUS == RADIO_CRCSTATUS_CRCSTATUS_CRCOk);
    r154_give();
    if (did_ack != 0) {
        *did_ack = ack;
    }
    if (!crcok) {
        return -1;
    }
    {
        uint8_t phr  = rx_frame[0];
        uint8_t plen = (phr >= 2u) ? (uint8_t)(phr - 2u) : 0u;
        if (plen > cap) {
            plen = cap;
        }
        if (plen != 0u) {
            memcpy(buf, &rx_frame[1], plen);
        }
        return (int)plen;
    }
}

int tiku_ieee154_arch_cca(void)
{
    uint32_t spin;
    int idle = 0;

    listen_end();
    if (r154_take(R154_NEED_SHORT_US, R154_WAIT_MS) != 0) {
        return 0;                               /* no nap: taken as busy     */
    }
    /* Energy-detect CCA against a fixed ED threshold of 20; the
     * RXREADY_CCASTART short starts the measurement when the ramp ends. */
    RADIO->CCACTRL =
        ((uint32_t)RADIO_CCACTRL_CCAMODE_EdMode << RADIO_CCACTRL_CCAMODE_Pos) |
        ((uint32_t)20u << RADIO_CCACTRL_CCAEDTHRES_Pos);
    RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_RXREADY_CCASTART_Pos);
    RADIO->EVENTS_CCAIDLE  = 0u;
    RADIO->EVENTS_CCABUSY  = 0u;
    RADIO->EVENTS_DISABLED = 0u;

    tiku_radio_arch_hfclk_kick();
    RADIO->TASKS_RXEN = 1u;
    for (spin = 0u; spin < 2000000u; spin++) {
        if (RADIO->EVENTS_CCAIDLE != 0u) {
            idle = 1;
            break;
        }
        if (RADIO->EVENTS_CCABUSY != 0u) {
            break;
        }
    }
    RADIO->SHORTS = 0u;
    RADIO->EVENTS_DISABLED = 0u;
    RADIO->TASKS_DISABLE = 1u;
    for (spin = 0u; spin < 200000u; spin++) {
        if (RADIO->EVENTS_DISABLED != 0u) {
            break;
        }
    }
    r154_give();
    return idle;
}

/*
 * Background listen: one frame at a time into rx_frame.  With READY_START
 * and no END short the radio rests in RXIDLE after a frame until take()
 * copies it and starts the next, so a frame that ends before the take is
 * not received.
 */
/** @brief Arm the background receive; the radio is in the 15.4 link
 *         config and disabled. */
static void listen_arm(void)
{
    RADIO->PACKETPTR = (uint32_t)rx_frame;
    RADIO->SHORTS = ((uint32_t)1u << RADIO_SHORTS_READY_START_Pos) |
                    ((uint32_t)1u << RADIO_SHORTS_ADDRESS_RSSISTART_Pos);
    RADIO->EVENTS_END      = 0u;
    RADIO->EVENTS_DISABLED = 0u;
    tiku_radio_arch_hfclk_kick();
    RADIO->TASKS_RXEN = 1u;
    listening = 1u;
}

/** @brief Keep the frame the listen has ended on, good or bad, for the
 *         take; the caller has interrupts masked. */
static void listen_keep(void)
{
    if (held == 0u && RADIO->EVENTS_END != 0u) {
        RADIO->EVENTS_END = 0u;
        if (RADIO->CRCSTATUS == RADIO_CRCSTATUS_CRCSTATUS_CRCOk) {
            memcpy(held_frame, rx_frame, sizeof held_frame);
            held_rssi = (int8_t)(-(int)(RADIO->RSSISAMPLE & 0x7Fu));
            held = 1u;
        } else {
            held = 2u;
        }
    }
}

#if (TIKU_FLPR_ENABLE + 0)
/** @brief The firmware's nap has lent the radio: listen through it. */
static void listen_open(void)
{
    radio_154_linkcfg(cur_chan);
    listen_arm();
}

/** @brief The loan ends: keep a frame received, and stop. */
static void listen_shut(void)
{
    listen_keep();
    listening = 0u;
}
#endif

int tiku_ieee154_arch_listen(void)
{
    if (!in_154) {
        return -1;
    }
    listen_end();
    listen_want = 1u;
#if (TIKU_FLPR_ENABLE + 0)
    if (tiku_flpr_arch_radio_shared()) {
        tiku_flpr_arch_radio_listener(listen_open, listen_shut);
        tiku_flpr_arch_radio_listen(1);
        return 0;
    }
#endif
    if (RADIO->MODE != RADIO_MODE_MODE_Ieee802154_250Kbit) {
        radio_154_linkcfg(cur_chan);            /* a Bluetooth job has ended  */
    }
    listen_arm();
    return 0;
}

int tiku_ieee154_arch_listen_take(uint8_t *buf, uint8_t cap, int8_t *rssi)
{
    int n = 0;
    uint8_t was;

    /* A listen that a Bluetooth job's start or end stopped goes on, the
     * way the radio is held now. */
    if (listen_want && !listening && held == 0u) {
#if (TIKU_FLPR_ENABLE + 0)
        if (tiku_flpr_arch_radio_shared()) {
            tiku_flpr_arch_radio_want(1);
            tiku_flpr_arch_radio_listener(listen_open, listen_shut);
            tiku_flpr_arch_radio_listen(1);
        } else
#endif
        {
            if (RADIO->MODE != RADIO_MODE_MODE_Ieee802154_250Kbit) {
                radio_154_linkcfg(cur_chan);
            }
            listen_arm();
        }
    }
    /* The listen may be shut by an interrupt handler: the radio is read
     * with interrupts masked, and only while it listens. */
    tiku_atomic_enter();
    if (listening) {
        listen_keep();
        if (held != 0u) {
            tiku_radio_arch_hfclk_kick();
            RADIO->TASKS_START = 1u;            /* RXIDLE -> RX: next frame  */
        }
    }
    was = held;
    if (was == 1u) {
        uint8_t phr  = held_frame[0];
        uint8_t plen = (phr >= 2u) ? (uint8_t)(phr - 2u) : 0u;
        if (plen > cap) {
            plen = cap;
        }
        if (plen != 0u) {
            memcpy(buf, &held_frame[1], plen);
        }
        if (rssi != 0) {
            *rssi = held_rssi;
        }
        n = (int)plen;
    } else if (was == 2u) {
        n = -1;
    }
    held = 0u;
    tiku_atomic_exit();
    return n;
}

void tiku_ieee154_arch_listen_stop(void)
{
    listen_end();
    held = 0u;
}

void tiku_ieee154_arch_yield(void)
{
    uint8_t want = listen_want;

    listen_end();
    listen_want = want;
}
