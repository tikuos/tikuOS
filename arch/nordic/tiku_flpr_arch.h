/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_flpr_arch.h - nRF54L FLPR (VPR RISC-V) coprocessor control.
 *
 * App-core side of the coprocessor: load and start the embedded image, park
 * and resume it, and drive the firmware's services (mailbox, pulse engine,
 * beacon, RX probe, BLE controller, compute load) through the shared page.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NORDIC_FLPR_ARCH_H_
#define TIKU_NORDIC_FLPR_ARCH_H_

#include <stdint.h>
#include <arch/nordic/flpr/tiku_flpr_ipc.h>   /* tiku_flpr_init_t */

/**
 * @brief Start the coprocessor: load the image the first time, then run a
 *        parked firmware again or restart a faulted one.
 *
 * The first call copies the embedded image into the carve, scrubs the shared
 * page, sets INITPC and CPURUN, and arms the doorbell once the magic appears.
 * The image is never reloaded in the same power-on.
 *
 * @return 0 on success, -1 if the embedded image is missing or oversized, or
 *         a faulted or parked payload does not come back.
 */
int tiku_flpr_arch_start(void);

/**
 * @brief Park the firmware and wait (bounded) for the answer, then stop and
 *        reset the parked core; tiku_flpr_arch_start() runs the loaded
 *        image again from its entry.
 */
void tiku_flpr_arch_stop(void);

/** @brief 1 when the image has been loaded and the firmware is not parked. */
int tiku_flpr_arch_running(void);

/** @brief The payload's boot/fault magic, raw; 0 before the first launch. */
uint32_t tiku_flpr_arch_magic(void);

/** @brief 1 when the firmware has stamped its magic (reached main()). */
int tiku_flpr_arch_alive(void);

/** @brief Current heartbeat counter from the shared page. */
uint32_t tiku_flpr_arch_heartbeat(void);

/**
 * @brief 1 while the firmware holds a job that stops or slows its heartbeat:
 *        beacon mode, or a connection advertise or hold.
 */
int tiku_flpr_arch_busy(void);

/** @brief Embedded image size in bytes (0 if the build carries none). */
uint32_t tiku_flpr_arch_image_size(void);

/**
 * @brief Send one message (<= TIKU_FLPR_MSG_CAP bytes) to the firmware.
 * @return 0 on success, negative when not running / oversized.
 */
int tiku_flpr_arch_send(const void *data, uint32_t len);

/** @brief Capture a pending flpr->app message as the doorbell ISR would. */
void tiku_flpr_arch_poll(void);

/** @brief Count of flpr->app messages captured (ISR or pull). */
uint32_t tiku_flpr_arch_reply_seq(void);

/** @brief Copy the most recent reply into @p out; returns its length. */
uint32_t tiku_flpr_arch_reply(void *out, uint32_t cap);

/**
 * @brief Command a waveform from the pulse engine and verify it.
 *
 * Blocks while the firmware emits @p edges transitions at 50%% duty with
 * @p period_us microsecond period on P2.07 (LED3), sampling the same pad
 * from this core the whole time.
 *
 * @param measured  Out: transitions observed by this core's sampler.
 * @param ms        Out: wall-clock milliseconds the pattern took (pace
 *                  calibration: expected = period_us * edges / 2000).
 * @return 0 done, -1 bad args / not running / no pulse engine (the
 *         nRF54LV10A, which has no P2), -2 firmware never finished.
 */
int tiku_flpr_arch_pulse(uint32_t period_us, uint32_t edges,
                         uint32_t *measured, uint32_t *ms);

/**
 * @brief Start a compute-only load on the coprocessor (non-blocking).
 *
 * Returns once the command is posted, so the caller can sleep while the
 * coprocessor works.  The load drives no pin and leaves the radio alone.
 *
 * @param iters Outer passes; each is 4096 register-only inner iterations.
 * @return 0 if handed over, -1 if the coprocessor is not running.
 */
int tiku_flpr_arch_spin_start(uint32_t iters);

/** @brief Outer passes the coprocessor has retired so far. */
uint32_t tiku_flpr_arch_spin_passes(void);

/** @brief End a compute load early; the firmware returns to its main loop. */
void tiku_flpr_arch_spin_abort(void);

/** @brief Non-zero once the coprocessor has finished the requested passes. */
int tiku_flpr_arch_spin_done(void);

/**
 * @brief Run a fixed compute load and time it against the GRTC.
 *
 * Blocks until the passes finish.  The coprocessor shares HCLK128M with the
 * application core, so the same work takes half as long at 128 MHz as at
 * 64 MHz.
 *
 * @note The app core busy-polls while waiting and contends for the shared
 *       SRAM, which slows the coprocessor; tiku_flpr_arch_spin_start() leaves
 *       the app core free to sleep.
 * @param iters   Outer passes to run.
 * @param passes  Out: passes retired (may be NULL).
 * @param us      Out: elapsed GRTC microseconds (may be NULL).
 * @return 0 on completion, -1 if not running, -2 if it never reported done.
 */
int tiku_flpr_arch_spin_timed(uint32_t iters, uint32_t *passes, uint32_t *us);

/**
 * @brief Offload duty-cycled BLE beaconing to the coprocessor.
 *
 * Makes RADIO and UARTE21 non-secure and starts beacon mode.
 *
 * @note The radio link-config registers must already be programmed
 *       (tiku_radio_arch_init) and the session CONSTLAT hold taken.  While
 *       offloaded the M33 does not touch RADIO or UARTE21.
 * @param pdu          RAM-format PDU ([S0][LEN][S1][payload...]).
 * @param len          Buffer bytes (<= 48).
 * @param interval_ms  Burst interval.
 * @return 0 on success, negative if not running / bad args.
 */
int tiku_flpr_arch_beacon(const uint8_t *pdu, uint32_t len,
                          uint32_t interval_ms);

/** @brief Stop the offloaded beacon and restore peripheral security. */
void tiku_flpr_arch_beacon_stop(void);

/** @brief Bursts transmitted by the coprocessor since beacon start. */
uint32_t tiku_flpr_arch_beacon_bursts(void);

/**
 * @brief Listen on advertising channel 37 from the FLPR and report what it
 *        heard.
 *
 * Blocks while the FLPR listens (1500 RX windows), with RADIO and UARTE21
 * non-secure for the duration.
 *
 * @note Same handoff as the beacon: the link config is programmed and the
 *       CONSTLAT hold taken before the call.
 * @param addr_evts   Out: ADDRESS matches (AA matched, CRC unchecked).
 * @param crcok_evts  Out: CRC-valid packets received.
 * @param first       Out: head bytes of the first CRC-valid packet.
 * @param cap         Capacity of @p first.
 * @param flen        Out: bytes written to @p first.
 * @return 0 done, -1 not running, -2 firmware never finished.
 */
int tiku_flpr_arch_rxprobe(uint32_t *addr_evts, uint32_t *crcok_evts,
                           uint8_t *first, uint32_t cap, uint32_t *flen);

/** @brief Parsed CONNECT_IND the FLPR captured. */
typedef struct {
    uint32_t aa;            /**< data-channel access address        */
    uint32_t crcinit;       /**< 24-bit CRC init                    */
    uint16_t interval;      /**< connInterval, 1.25 ms units        */
    uint16_t timeout;       /**< supervision timeout, 10 ms units   */
    uint8_t  hop;           /**< hopIncrement                       */
    uint8_t  winsize;       /**< transmitWindowSize units           */
} tiku_flpr_conn_info_t;

/**
 * @brief Advertise connectably from the FLPR and capture the CONNECT_IND.
 *
 * Blocks until a central connects, the FLPR gives up, or the M33's spin
 * bound runs out.  On -2 the FLPR is stopped and the radio secure again; on
 * 0 the FLPR holds the link, non-secure, until tiku_flpr_arch_conn_stop().
 *
 * @note Same handoff as the beacon: tiku_radio_arch_init has run and the
 *       CONSTLAT hold is taken.
 * @param adv      Connectable ADV PDU ([S0=0x40][LEN][S1][AdvA][AD...]).
 * @param adv_len  Bytes in @p adv (<= 48).
 * @param addr     AdvA to match in the CONNECT_IND (6 bytes).
 * @param rsp      SCAN_RSP PDU answering a SCAN_REQ; 0 length leaves the
 *                 controller mirroring the advert, which a scanner's
 *                 duplicate filter may drop as a repeat.
 * @param rsp_len  bytes in @p rsp.
 * @param out      Filled with the parsed CONNECT_IND when connected.
 * @return 0 connected (out filled), -1 not running / bad args, -2 gave up.
 */
int tiku_flpr_arch_conn_capture(const uint8_t *adv, uint32_t adv_len,
                                const uint8_t *rsp, uint32_t rsp_len,
                                const uint8_t *addr,
                                tiku_flpr_conn_info_t *out);

/** @brief Connection-event telemetry: see tiku_flpr_arch_conn_timing(). */
typedef struct {
    uint32_t misses;        /**< event windows that closed empty    */
    uint32_t late_opens;    /**< windows opened past their start    */
    uint32_t late_tx;       /**< replies whose TXEN never fired     */
    uint32_t first;         /**< connEventCount of the first catch  */
    uint32_t widen_us;      /**< the last window's widening, us     */
    uint16_t interval;      /**< connInterval, 1.25 ms units        */
    uint16_t winoffset;     /**< CONNECT_IND transmit window offset */
    uint8_t  winsize;       /**< and its size, 1.25 ms units        */
} tiku_flpr_conn_timing_t;

/** @brief The held link's event telemetry and its CONNECT_IND window. */
void tiku_flpr_arch_conn_timing(tiku_flpr_conn_timing_t *out);

/** @brief The held link's parameters, from its CONNECT_IND. */
typedef struct {
    uint16_t interval;      /**< connInterval, 1.25 ms units        */
    uint16_t latency;       /**< peripheral latency, in events      */
    uint16_t timeout;       /**< supervision timeout, 10 ms units   */
    uint8_t  sca;           /**< the central's SCA field, 0..7      */
} tiku_flpr_conn_params_t;

/** @brief Fill @p out with the held link's parameters. */
void tiku_flpr_arch_conn_params(tiku_flpr_conn_params_t *out);

/**
 * @brief Why the last link ended, as an HCI reason: 0x3E never established,
 *        0x08 supervision timeout, 0x16 ended here, else the code the
 *        central's LL_TERMINATE_IND carried; 0 while none has ended.
 */
uint8_t tiku_flpr_arch_conn_reason(void);

/**
 * @brief Ask the FLPR to end the held link: an LL_TERMINATE_IND carrying
 *        @p reason, the link ending once the central acknowledges it.
 */
void tiku_flpr_arch_conn_terminate(uint8_t reason);

/** @brief 1 while the FLPR is holding a live connection. */
int tiku_flpr_arch_conn_active(void);

/**
 * @brief Advertising telemetry for the last (or running) advertise session.
 *
 * @param tx      ADV_IND PDUs transmitted.
 * @param scanreq SCAN_REQs addressed to this advertiser.
 * @param scanrsp SCAN_RSPs transmitted in reply.
 * @param other   other CRC-good PDUs seen in the post-ADV window.
 */
void tiku_flpr_arch_adv_counts(uint32_t *tx, uint32_t *scanreq,
                               uint32_t *scanrsp, uint32_t *other);

/** @brief TIMER10 ticks (2 MHz) from the end of the last answered SCAN_REQ
 *         to the ADDRESS event of the SCAN_RSP. */
uint32_t tiku_flpr_arch_adv_tifs(void);

/** @brief TIMER10 ticks from a SCAN_REQ's end to the reply's TXEN, handed
 *         to the controller at the next advertise; 0 = its own figure. */
extern uint32_t tiku_flpr_arch_adv_txen_ticks;

/** @brief Microseconds from one advertising event to the next that the next
 *         advertise uses, before the 0..10 ms delay each event adds; 0 for
 *         the firmware's 20 ms. */
extern uint32_t tiku_flpr_arch_adv_gap_us;

/** @brief Raw conn_state: 0 advertising, 1 connected, 2 gave up, 3 ended. */
uint32_t tiku_flpr_arch_conn_state(void);

/** @brief Connection events the FLPR has serviced (rising = link alive). */
uint32_t tiku_flpr_arch_conn_events(void);

/**
 * @brief Peer and local address from the CONNECT_IND, for SMP f5/f6.
 * @param inita out: initiator (central) address A (6 B, little-endian); or
 *              NULL.
 * @param adva  out: advertiser (local) address B (6 B); or NULL.
 * @return address-type bitfield: bit0 InitA, bit1 AdvA (1 = random,
 *         0 = public).
 */
uint8_t tiku_flpr_arch_conn_addrs(uint8_t inita[6], uint8_t adva[6]);

/**
 * @brief A new LL_ENC_REQ from the central: answered at once with SKDs and
 *        IVs (the FLPR sends LL_ENC_RSP); @p rand and @p ediv get what the
 *        host looks its key up by.  @return 1 for a new request, else 0.
 */
int tiku_flpr_arch_enc_request(uint8_t rand[8], uint16_t *ediv);

/**
 * @brief The host's answer to the request: @p ltk (least octet first, as
 *        HCI carries it) becomes the session key and the FLPR starts
 *        encryption; NULL has it refused with PIN or Key Missing.
 */
void tiku_flpr_arch_enc_key(const uint8_t ltk[16]);

/** @brief The encryption starts the held link has finished, both ways
 *         encrypting: 0 none yet, one more for each key refresh. */
uint32_t tiku_flpr_arch_enc_on(void);

/**
 * @brief Both steps at once for a caller that holds the key: a new
 *        request answered with @p ltk.
 * @return 1 on the call that serviced a request (SK now readable), else 0.
 */
int tiku_flpr_arch_enc_service(const uint8_t ltk[16]);

/** @brief Copy the session key (valid once enc_service() has returned 1). */
void tiku_flpr_arch_enc_sk(uint8_t sk[16]);

/** @brief Copy the session IV = IVm||IVs (valid after enc_service() == 1). */
void tiku_flpr_arch_enc_iv(uint8_t iv[8]);

/** @brief Effective max LL payload after LL_LENGTH_REQ: 0 before one, then
 *         min(peer MaxRxOctets, TIKU_FLPR_DLE_MAX_OCTETS), at least 27. */
uint32_t tiku_flpr_arch_dle_max(void);

/** @brief Current PHY (0 = 1M, 1 = 2M, 2 = Coded S8); @p at_evt gets
 *         conn_events at the switch. */
uint32_t tiku_flpr_arch_conn_phy(uint32_t *at_evt);

/** @brief Ask the FLPR to update the link's PHY to one of @p want (HCI
 *         mask: bit 0 1M, 1 2M, 2 Coded); tiku_flpr_arch_phy_done() then
 *         counts its end. */
void tiku_flpr_arch_phy_request(uint32_t want);

/** @brief Ask the FLPR to update the link to @p interval (1.25 ms units),
 *         @p latency (events) and @p timeout (10 ms units): as central it
 *         indicates them, as peripheral it asks the central. */
void tiku_flpr_arch_cu_request(uint32_t interval, uint32_t latency,
                               uint32_t timeout);

/** @brief Connection updates applied or refused so far; @p status (may be
 *         NULL) gets the last one's, 0 or an HCI error code. */
uint32_t tiku_flpr_arch_cu_done(uint32_t *status);

/** @brief Ask the FLPR to send LL_LENGTH_REQ offering to send @p octets
 *         (27 to TIKU_FLPR_DLE_MAX_OCTETS) a PDU. */
void tiku_flpr_arch_len_request(uint32_t octets);

/** @brief Data length changes so far; @p tx and @p rx (may be NULL) get the
 *         octets a PDU carries each way now. */
uint32_t tiku_flpr_arch_len_done(uint32_t *tx, uint32_t *rx);

/** @brief The PHYs (HCI mask, 0 for all) a link takes until the host asks
 *         for others on it. */
void tiku_flpr_arch_phy_allow(uint32_t mask);

/** @brief PHY updates ended or switched so far; @p status (may be NULL)
 *         gets the last one's, 0 or an HCI error code. */
uint32_t tiku_flpr_arch_phy_done(uint32_t *status);

/** @brief PHY-switch telemetry: MODE read back at the switch, and ADDRESS
 *         and CRCOK events caught off the 1M PHY.  Any pointer may be NULL. */
void tiku_flpr_arch_conn_phy_diag(uint32_t *mode, uint32_t *addr,
                                  uint32_t *crcok);

/**
 * @brief LL updates the FLPR applied this connection.
 * @param chan_map  out: LL_CHANNEL_MAP_UPDATE_INDs followed to their Instant.
 * @param conn_upd  out: LL_CONNECTION_UPDATE_INDs followed to their Instant.
 * @return chan_map + conn_upd.
 */
uint32_t tiku_flpr_arch_conn_updates(uint32_t *chan_map, uint32_t *conn_upd);

/**
 * @brief Stop the FLPR's advertising or end its held link, then make the
 *        RADIO secure again.
 *
 * @note While conn_state is 1, or 0 on a running FLPR, sends
 *       TIKU_FLPR_CMD_CONN_STOP and waits, bounded, for conn_state 2 or 3.
 *       Otherwise only the radio is made secure.
 */
void tiku_flpr_arch_conn_stop(void);

/**
 * @brief Start connectable extended advertising on the FLPR without
 *        blocking: its ADV_EXT_INDs on the primary PHY point at the
 *        AUX_ADV_IND at @p at in the pool, on data channel @p aux_ch and
 *        the secondary PHY.
 *
 * @param at       The AUX_ADV_IND in the pool as the RADIO sends it: S0,
 *                 LENGTH, the S1 slot, the payload
 * @param addr     Its AdvA, which an AUX_CONNECT_REQ must name
 * @param pri_phy  0 1M or 2 Coded
 * @param sec_phy  0 1M, 1 2M or 2 Coded
 * @param adi      The ADI both PDUs carry: DID, the SID in the top 4
 * @return 0 handed over, -1 not running / bad args.  Poll conn_active().
 */
int tiku_flpr_arch_conn_start_ext(uint16_t at, const uint8_t *addr,
                                  uint8_t pri_phy, uint8_t sec_phy,
                                  uint8_t aux_ch, uint16_t adi);

/**
 * @brief The page's pool of advertising PDUs, TIKU_FLPR_POOL_BYTES long.
 *
 * A PDU is written only while no set and no job that sends it runs.
 */
uint8_t *tiku_flpr_arch_pool(void);

/**
 * @brief Hand the FLPR advertising set @p set, below TIKU_FLPR_SETS: it
 *        advertises @p in beside the links, the job and the scanner; with
 *        kind 0 it stops, and the call waits until it is off the radio.
 * @return 0, or -1 with the FLPR not running or a bad argument
 */
int tiku_flpr_arch_set(uint8_t set, const tiku_flpr_set_t *in);

/**
 * @brief Ask the FLPR's sets to send nothing from the pool (@p on 1), and
 *        wait until they do not, or let them go on (0).
 *
 * While held the pool may be rewritten and each set handed over again with
 * tiku_flpr_arch_set(); a set's periodic train keeps its time and counter.
 *
 * @return 0, or -1 with the FLPR not running or the hold not taken
 */
int tiku_flpr_arch_pool_hold(uint8_t on);

/** @brief Extended advertising events set @p set has sent since it
 *         started. */
uint32_t tiku_flpr_arch_set_events(uint8_t set);

/**
 * @brief Hand the FLPR the periodic train to sync to: it takes the train
 *        from the scanner's reception and then receives each AUX_SYNC_IND;
 *        with seek 0 the sync ends, and the call waits until it is off the
 *        radio.
 * @return 0, or -1 with the FLPR not running or a bad argument
 */
int tiku_flpr_arch_sync(const tiku_flpr_sync_t *req);

/**
 * @brief The periodic sync's TIKU_FLPR_SYNC_ state.
 * @param phy       When not NULL, the train's PHY: 0 1M, 1 2M, 2 Coded
 * @param interval  When not NULL, its interval in 1.25 ms units
 * @param sca       When not NULL, the advertiser's clock accuracy, 0..7
 */
uint8_t tiku_flpr_arch_sync_state(uint8_t *phy, uint16_t *interval,
                                  uint8_t *sca);

/**
 * @brief Start advertising and holding a link on the FLPR without blocking.
 * @return 0 handed over, -1 not running / bad args.  Poll conn_active().
 */
int tiku_flpr_arch_conn_start(const uint8_t *adv, uint32_t adv_len,
                              const uint8_t *rsp, uint32_t rsp_len,
                              const uint8_t *addr);

/**
 * @brief Connect to a peer as the central: the FLPR listens for its
 *        ADV_IND, answers with the CONNECT_IND @p init describes and holds
 *        the link.  Non-blocking; conn_state() says how it went.
 * @return 0, or -1 with the FLPR not running
 */
int tiku_flpr_arch_conn_init(const tiku_flpr_init_t *init);

/** @brief The role the FLPR holds its link in: 0 peripheral, 1 central. */
uint32_t tiku_flpr_arch_conn_role(void);

/**
 * @brief As the central, start encryption with @p ltk: the FLPR sends
 *        LL_ENC_REQ with @p rand, @p ediv and fresh SKDm and IVm.
 * @return 0, or -1 with no link held as the central
 */
int tiku_flpr_arch_enc_start(const uint8_t rand[8], uint16_t ediv,
                             const uint8_t ltk[16]);

/**
 * @brief The central's key: once the FLPR has the peripheral's SKDs, derive
 *        the session key from the LTK of enc_start() and hand it over.
 * @return 1 on the call that does, 0 otherwise
 */
int tiku_flpr_arch_enc_central_service(void);

/** @brief The peripheral's refusal of the central's LL_ENC_REQ, as its
 *         error code, once; 0 when there was none. */
uint32_t tiku_flpr_arch_enc_fail(void);

/** @brief Always 0: the controller never sets conn_sub; the host stack
 *         tracks the NUS CCCD. */
int tiku_flpr_arch_conn_subscribed(void);

/**
 * @brief Select the link, 0 to TIKU_FLPR_LINKS - 1, that the conn_, enc_,
 *        phy_, len_ and cu_ calls address from here on; link 0 at start.
 *
 * An interrupt handler that selects puts the earlier selection back.
 *
 * @return The link selected before.
 */
uint8_t tiku_flpr_arch_link_select(uint8_t link);

/** @brief Is a received L2CAP fragment waiting? (peek, no consume). */
int tiku_flpr_arch_conn_rx_ready(void);

/** @brief The link the waiting fragment came on, or 0xFF for a scan
 *         report: an advertising PDU's payload. */
uint8_t tiku_flpr_arch_conn_rx_link(void);

/** @brief A waiting scan report's PDU header octet, with its primary PHY
 *         << 8, its secondary << 10 (3: none) and the RSSI's magnitude
 *         << 16; PHYs are 0 1M, 1 2M, 2 Coded. */
uint32_t tiku_flpr_arch_conn_rx_info(void);

/** @brief Let go of what waits in the mailbox, unread. */
void tiku_flpr_arch_conn_rx_drop(void);

/**
 * @brief Start the FLPR's scanner on the PHYs in @p mode (bit 0 1M, bit 2
 *        Coded), or stop it with 0 and wait until it is off the radio.
 *
 * It listens whenever no link's or advertiser's event is due, and naps
 * instead while the M33 waits for the radio; its reports come as
 * conn_rx_link() 0xFF.
 *
 * @param mode   The PHYs, with TIKU_FLPR_SCAN_ACTIVE to send scan requests
 *               and TIKU_FLPR_SCAN_RANDOM when @p scana is a random address
 * @param scana  The requests' ScanA, 6 octets least first; not read for a
 *               passive scan
 * @return 0, or -1 with the FLPR not running
 */
int tiku_flpr_arch_scan(uint8_t mode, const uint8_t *scana);

/**
 * @brief 1 while the firmware holds the radio for a job, so that this core
 *        reaches it through tiku_flpr_arch_radio_borrow() alone.
 */
int tiku_flpr_arch_radio_shared(void);

/**
 * @brief Say that a borrower uses the firmware's naps (@p on 1) or no
 *        longer does: while it does, a nap keeps the crystal and constant
 *        latency on.
 */
void tiku_flpr_arch_radio_want(int on);

/**
 * @brief Borrow the radio inside a nap of the firmware, for an operation.
 *
 * It comes secure, disabled and set as the firmware left it, and goes back
 * with tiku_flpr_arch_radio_return() before tiku_flpr_arch_radio_left_us()
 * runs out: a later return delays the firmware's next radio event.
 *
 * @param need_us  Least microseconds of the nap the operation needs.
 * @param wait_ms  Longest wait for such a nap.
 * @return 0 with the radio, -1 when no nap offered it in time.
 */
int tiku_flpr_arch_radio_borrow(uint32_t need_us, uint32_t wait_ms);

/** @brief Give a borrowed radio back, disabled, with the firmware's
 *         settings restored. */
void tiku_flpr_arch_radio_return(void);

/** @brief Microseconds of the loan left, negative when overdue, 0 with no
 *         loan. */
int32_t tiku_flpr_arch_radio_left_us(void);

/**
 * @brief Set the two calls of a background listen: @p open with the radio
 *        just borrowed, to start receiving, and @p shut to stop before it
 *        goes back.  Both run with interrupts masked, @p open from the
 *        doorbell's handler and @p shut from the nap alarm's as well.
 */
void tiku_flpr_arch_radio_listener(void (*open)(void), void (*shut)(void));

/** @brief Turn the background listen on, opened in each nap from the one
 *         under way, or off, shutting one that is open. */
void tiku_flpr_arch_radio_listen(int on);

/**
 * @brief Set the call made at each doorbell of the FLPR, from its interrupt
 *        handler, or NULL for none.
 *
 * The firmware rings when it has passed a received fragment on and when it
 * has taken the host's, so the call can empty and fill the mailbox inside
 * a connection event.
 */
void tiku_flpr_arch_bell_set(void (*fn)(void));

/**
 * @brief Pop the L2CAP fragment the controller forwarded; count (0 if none).
 * @param llid out (may be NULL): 2 = start of an L2CAP PDU, 1 = continuation.
 */
int tiku_flpr_arch_conn_recv(uint8_t *buf, uint32_t cap, uint8_t *llid);

/**
 * @brief Hand one L2CAP fragment to the controller for TX; count, or -2 if
 *        the previous fragment is still unconsumed (retry).
 * @param llid 2 = start of an L2CAP PDU, 1 = continuation.
 */
int tiku_flpr_arch_conn_send(const uint8_t *buf, uint32_t len, uint8_t llid);

#endif /* TIKU_NORDIC_FLPR_ARCH_H_ */
