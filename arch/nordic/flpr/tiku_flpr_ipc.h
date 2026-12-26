/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_flpr_ipc.h - shared-memory layout between the M33 app core and FLPR.
 *
 * Included by both the arm-none-eabi and riscv-none-elf builds, so it stays
 * plain C99 plus <stdint.h>.  The shared page is the top 2.75 KB of the
 * FLPR SRAM carve; the layout is below.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Carve layout (the app linker scripts and tiku_flpr.ld match it), at
 * 0x20038000 on the nRF54L15 and nRF54LM20A/B, 0x20027000 on the nRF54LV10A
 * and nRF54L10:
 *   base           FLPR .text/.rodata/.data/.bss   (image, loader-placed)
 *   ...            FLPR stack (grows down from the shared page)
 *   base + 0x7500  tiku_flpr_shared_t              (this header)
 *
 * SRAM is uncached for both masters.  A sender writes the payload, then a
 * barrier, then the sequence word or flag; every field is volatile.
 */


#ifndef TIKU_FLPR_IPC_H_
#define TIKU_FLPR_IPC_H_

#include <stdint.h>

/* Carve geometry used by the loader.  The MEMORY regions in the app-core
 * scripts (nrf54l15.ld, nrf54lm20a.ld, nrf54lv10a.ld) and the base the
 * Makefile hands tiku_flpr.ld repeat these values and must match.  The base
 * is 4 KB-aligned: MPC00 overrides it at 4 KB granularity. */
#if defined(TIKU_DEVICE_NRF54LV10A) || defined(TIKU_DEVICE_NRF54L10)
#define TIKU_FLPR_RAM_BASE   0x20027000u
#else
#define TIKU_FLPR_RAM_BASE   0x20038000u
#endif
#define TIKU_FLPR_RAM_SIZE   0x8000u                     /* 32 KB carve    */
#define TIKU_FLPR_PAGE_BYTES  0xB00u                    /* the shared page */
#define TIKU_FLPR_SHARED_ADDR (TIKU_FLPR_RAM_BASE + TIKU_FLPR_RAM_SIZE \
                               - TIKU_FLPR_PAGE_BYTES)   /* its top 2.75 KB */

/** @brief Advertising sets the firmware runs beside the job that makes a
 *         link. */
#define TIKU_FLPR_SETS        2u
/** @brief Octets of the page's pool of advertising PDUs. */
#define TIKU_FLPR_POOL_BYTES  1024u

/** @brief Links the firmware holds at a time. */
#define TIKU_FLPR_LINKS       2u
/** @brief Bytes of a command's argument in the page. */
#define TIKU_FLPR_ARG_BYTES   128u

/** @brief Written to .magic by tiku_flpr_main() once the payload reaches C. */
#define TIKU_FLPR_MAGIC      0x464C5052u                 /* 'FLPR'         */
/** @brief Written to .magic by the trap handler: the payload has faulted,
 *         recorded why, and waits for TIKU_FLPR_CMD_RESTART. */
#define TIKU_FLPR_MAGIC_FAULT 0x464C5021u                /* 'FLP!'         */

/**
 * @brief Bytes in each single-slot mailbox, one per direction.
 *
 * The sender fills buf and len, then bumps seq; the receiver acts on a seq
 * change.  The next message overwrites the slot, so the consumer paces the
 * sender (a2f_ack on the connection path).  The page stays within 2.75 KB.
 */
#define TIKU_FLPR_MSG_CAP  240u

/**
 * @brief Largest LL data-PDU payload the controller offers in LL_LENGTH_RSP,
 *        the most the spec allows.
 *
 * It sets the RADIO MAXLEN (on a link, plus the 4-octet MIC) and bounds the
 * connection RX/TX buffers.
 */
#define TIKU_FLPR_DLE_MAX_OCTETS  251u
/** @brief Air time of that payload on 1M PHY, in us: (octets + 14) * 8, the
 *         14 being preamble 1 + access address 4 + header 2 + MIC 4 + CRC 3.
 *         The formula gives the spec's 2120 us for 251 octets. */
#define TIKU_FLPR_DLE_MAX_TIME    ((TIKU_FLPR_DLE_MAX_OCTETS + 14u) * 8u)
/** @brief Microseconds those octets take on the Coded PHY at S8, with the
 *         MIC. */
#define TIKU_FLPR_DLE_MAX_TIME_CODED  17040u
/** @brief Buffer for a whole radio packet: S0 + LENGTH + S1 + payload (up to
 *         MAXLEN, 255 with the MIC) + slack, word-aligned. */
#define TIKU_FLPR_DLE_BUF_SIZE    260u
/** @brief Bytes in each mailbox: a coprocessor message (TIKU_FLPR_MSG_CAP)
 *         or one LL data payload, the larger. */
#define TIKU_FLPR_MAILBOX_BYTES   256u

/** @brief One link's share of the page: its connection, as the CONNECT_IND
 *         gave it and as it runs, and its procedures with the host. */
typedef struct {
    /* Connection state.  The FLPR advertises connectably, captures the
     * CONNECT_IND and holds the link.  conn_state: 0 advertising,
     * 1 connected, 2 gave up or stopped, 3 link ended.  The fields after it
     * are the parsed CONNECT_IND LLData. */
    volatile uint32_t conn_state;
    volatile uint32_t conn_aa;
    volatile uint32_t conn_crcinit;
    volatile uint32_t conn_events;      /* connection events serviced      */
    volatile uint16_t conn_interval;    /* 1.25 ms units                   */
    volatile uint16_t conn_timeout;     /* 10 ms units                     */
    volatile uint16_t conn_winoffset;
    volatile uint8_t  conn_hop;
    volatile uint8_t  conn_winsize;
    volatile uint8_t  conn_chm[5];
    /* Peer identity from the CONNECT_IND, for SMP f5/f6, which bind the LTK
     * to both device addresses.  InitA is the central (initiator, address
     * A); AdvA is local (peripheral, responder, address B).
     * conn_addr_types: bit0 = InitA type, bit1 = AdvA type (1 = random). */
    volatile uint8_t  conn_inita[6];    /* initiator (central) address = A  */
    volatile uint8_t  conn_adva[6];     /* advertiser (local) address   = B  */
    volatile uint8_t  conn_addr_types;  /* bit0 InitA, bit1 AdvA (1=random)  */

    /* LL encryption startup, the peripheral's side.  On LL_ENC_REQ the
     * FLPR posts the central's Rand, EDIV, SKDm and IVm (enc_rand, enc_ediv
     * below) and bumps enc_req_seq; the M33 returns SKDs and IVs at the
     * same enc_rsp_seq (the FLPR sends LL_ENC_RSP), then the session key
     * and IV, or a reason to refuse, at that enc_key_seq.  The FLPR runs
     * the start and counts in enc_on each one that ends with both ways
     * encrypting, a key refresh another; all as on air, least octet first,
     * but for enc_sk (most significant first). */
    volatile uint32_t enc_req_seq;      /* FLPR: LL_ENC_REQ seen (params set) */
    volatile uint32_t enc_rsp_seq;      /* M33: SKDs and IVs ready            */
    volatile uint8_t  enc_skdm[8];      /* FLPR->M33: the central's SKD       */
    volatile uint8_t  enc_ivm[4];       /* FLPR->M33: the central's IV        */
    volatile uint8_t  enc_skds[8];      /* M33->FLPR: the local SKD           */
    volatile uint8_t  enc_ivs[4];       /* M33->FLPR: the local IV            */
    volatile uint8_t  enc_sk[16];       /* M33: session key                   */
    volatile uint8_t  enc_iv[8];        /* M33: IV = IVm || IVs               */
    volatile uint32_t enc_on;           /* FLPR: starts this link, 0 = none   */

    /* After answering LL_LENGTH_REQ the FLPR publishes the effective max LL
     * payload, min(peer MaxRxOctets, TIKU_FLPR_DLE_MAX_OCTETS) and at least
     * 27; the M33 host sets its L2CAP fragment size from it.  It reads 0
     * until an LL_LENGTH_REQ arrives (27-octet payloads). */
    volatile uint32_t dle_max;          /* FLPR->M33: negotiated max octets   */

    /* PHY update.  The FLPR applies LL_PHY_UPDATE_IND at its Instant
     * (RADIO MODE and PCNF0) and publishes the new PHY and the conn_events
     * count at the switch. */
    volatile uint32_t conn_phy;        /* current PHY: 0 1M, 1 2M, 2 Coded S8 */
    volatile uint32_t conn_phy_evt;    /* conn_events value when PHY applied  */
    /* PHY-switch telemetry: conn_phy_mode is RADIO->MODE read back after the
     * switch (4 = 2M, 5 = Coded); conn_phy_addr and conn_phy_crcok count the
     * ADDRESS and CRCOK events caught while the PHY is not 1M. */
    volatile uint32_t conn_phy_mode;   /* FLPR: MODE readback at the switch   */
    volatile uint32_t conn_phy_addr;   /* FLPR: post-switch ADDRESS events    */
    volatile uint32_t conn_phy_crcok;  /* FLPR: post-switch CRCOK events      */
    volatile uint32_t conn_sub;        /* unused, 0; the host tracks the CCCD */
    volatile uint32_t conn_widen_us;   /* last event window's widening, us    */
    volatile uint32_t conn_late;       /* windows opened after their nominal  */
                                       /* start (the FLPR was busy)           */
    volatile uint32_t conn_cm;         /* LL_CHANNEL_MAP_UPDATE_INDs applied  */
    volatile uint32_t conn_cu;         /* LL_CONNECTION_UPDATE_INDs applied   */

    /* Connection-event telemetry: windows that closed with no packet,
     * replies whose TXEN never fired (armed past their moment), and the
     * connEventCount of the first packet caught (0xFFFF until then). */
    volatile uint32_t conn_misses;
    volatile uint32_t conn_tx_late;
    volatile uint32_t conn_first;

    /* The CONNECT_IND's peripheral latency and the central's clock accuracy
     * (its SCA field, 0..7), and why the last link ended, as an HCI reason:
     * 0x3E never established, 0x08 supervision timeout, 0x16 ended here,
     * else the code the central's LL_TERMINATE_IND carried. */
    volatile uint16_t conn_latency;
    volatile uint8_t  conn_sca;
    volatile uint8_t  conn_reason;
    /* M33 -> FLPR: nonzero asks for the link to end with this code in an
     * LL_TERMINATE_IND; it ends once the central acknowledges it. */
    volatile uint32_t conn_term;

    /* The rest of LL_ENC_REQ for the host's LTK request, and the M33's
     * answer to it: enc_key_status 0 with the key in enc_sk and enc_iv, or
     * the reason LL_REJECT_EXT_IND carries, at enc_key_seq. */
    volatile uint8_t  enc_rand[8];      /* FLPR->M33: Rand                    */
    volatile uint16_t enc_ediv;         /* FLPR->M33: EDIV                    */
    volatile uint8_t  enc_key_status;   /* M33->FLPR: 0 key given, else why   */
    volatile uint8_t  enc_pad;
    volatile uint32_t enc_key_seq;      /* M33: the key, or the refusal       */
    /* The role the link is held in, and the central's encryption start.
     * The M33 puts Rand, EDIV, SKDm and IVm in enc_rand, enc_ediv, enc_skdm
     * and enc_ivm and bumps enc_start_seq; the FLPR sends LL_ENC_REQ, puts
     * the peripheral's SKDs and IVs in enc_skds and enc_ivs at enc_rsp_seq,
     * takes the key at enc_key_seq as the other role does, and counts the
     * start in enc_on once both ways encrypt.  The peripheral's refusal, an
     * LL_REJECT_IND's code, lands in enc_fail. */
    volatile uint32_t conn_role;        /* FLPR: 0 peripheral, 1 central      */
    volatile uint32_t enc_start_seq;    /* M33: LL_ENC_REQ wanted             */
    volatile uint32_t enc_fail;         /* FLPR->M33: refused, with the code  */
    /* A trace of the link: the last 16 LL control opcodes received (0xFF
     * empty), with 0x80 set on one that came encrypted, and the header,
     * length and counter of a packet whose MIC failed. */
    volatile uint32_t ll_trace_magic;   /* 'LLTR' */
    volatile uint8_t  ll_trace[16];
    volatile uint32_t ll_trace_n;
    volatile uint32_t mic_info;         /* hdr | len << 8 | ctr << 16         */
    /* PHY update on request.  The M33 puts the PHYs it wants in phy_want
     * (bit 0 1M, 1 2M, 2 Coded: HCI's mask) and bumps phy_req_seq; the FLPR
     * runs the procedure in its role.  It bumps phy_done_seq, with
     * phy_status 0 or an HCI error code, when that procedure ends and when
     * an update the peer started switches the PHY.  phy_allow is the set the
     * FLPR takes on a link until the host asks on it (LE Set Default PHY;
     * 0: all three); after that, the PHYs it asked for. */
    volatile uint32_t phy_req_seq;      /* M33: a PHY update wanted           */
    volatile uint32_t phy_want;         /* M33: its PHYs, HCI mask            */
    volatile uint32_t phy_allow;        /* M33: the peer's choice, HCI mask   */
    volatile uint32_t phy_done_seq;     /* FLPR: an update ended or switched  */
    volatile uint32_t phy_status;       /* FLPR: 0, or an HCI error code      */
    /* Data length.  The M33 puts the octets it wants to send in len_want
     * and bumps len_req_seq; the FLPR sends LL_LENGTH_REQ.  When an
     * LL_LENGTH_REQ or LL_LENGTH_RSP changes the octets each way, the FLPR
     * puts them in len_tx and len_rx (27 to TIKU_FLPR_DLE_MAX_OCTETS) and
     * bumps len_done_seq. */
    volatile uint32_t len_req_seq;      /* M33: an LL_LENGTH_REQ wanted       */
    volatile uint32_t len_want;         /* M33: the octets to send            */
    volatile uint32_t len_done_seq;     /* FLPR: len_tx or len_rx changed     */
    volatile uint32_t len_tx;           /* FLPR: octets a PDU sends           */
    volatile uint32_t len_rx;           /* FLPR: octets a PDU receives        */
    /* Connection update.  The M33 puts the interval it wants (1.25 ms),
     * the latency and the supervision timeout (10 ms) in cu_want_* and
     * bumps cu_req_seq; the FLPR sends LL_CONNECTION_UPDATE_IND as central
     * and LL_CONNECTION_PARAM_REQ as peripheral.  It bumps cu_done_seq,
     * with cu_status 0 or an HCI error code, when an update applies (this
     * side's or the peer's) and when the peer refuses a request. */
    volatile uint32_t cu_req_seq;       /* M33: an update wanted              */
    volatile uint32_t cu_want_interval; /* M33: 1.25 ms units                 */
    volatile uint32_t cu_want_latency;  /* M33: events the peripheral skips   */
    volatile uint32_t cu_want_timeout;  /* M33: 10 ms units                   */
    volatile uint32_t cu_done_seq;      /* FLPR: an update applied or refused */
    volatile uint32_t cu_status;        /* FLPR: 0, or an HCI error code      */
    volatile int32_t  conn_err_min;     /* FLPR: a caught packet's start      */
    volatile int32_t  conn_err_max;     /*   against its nominal, in ticks    */
    /* Packets past the first each way inside connection events: the link's
     * count, and the most in one event. */
    volatile uint32_t conn_more;        /* FLPR: exchanges past an event's    */
                                        /* first                              */
    volatile uint32_t conn_more_max;    /* FLPR: the most in one event        */
    volatile uint32_t conn_more_late;   /* FLPR: events ended by a reply this */
                                        /* side had no time left to arm       */
} tiku_flpr_link_t;

/**
 * @brief An advertising set's extended advertising, for TIKU_FLPR_CMD_SET:
 *        ADV_EXT_IND on the three primary channels points at the
 *        AUX_ADV_IND at adv_at in the pool, sent on data channel aux_ch.
 *
 * A scannable set answers an AUX_SCAN_REQ to addr with the AUX_SCAN_RSP at
 * rsp_at.  PHYs are 0 1M, 1 2M, 2 Coded.
 */
typedef struct {
    uint8_t  kind;                      /* 0 off, 1 not connectable,       */
                                        /* 3 scannable                     */
    uint8_t  pri_phy;                   /* primary: 0 or 2                 */
    uint8_t  sec_phy;
    uint8_t  aux_ch;                    /* 0..36                           */
    uint16_t adi;                       /* DID, and the SID in the top 4   */
    uint16_t adv_at;                    /* the AUX_ADV_IND, in the pool    */
    uint16_t rsp_at;                    /* the AUX_SCAN_RSP, in the pool   */
    uint8_t  addr[6];                   /* the set's AdvA                  */
    uint32_t gap_us;                    /* microseconds from one event to  */
                                        /* the next, before the 0..10 ms   */
                                        /* delay; 0 = 20000                */
    /* Periodic advertising, for a set that is not scannable: an
     * AUX_SYNC_IND every per_interval, on the secondary PHY and the
     * channels CSA#2 draws for per_aa.  The AUX_ADV_IND then carries a
     * SyncInfo, whose offset and event counter the FLPR fills in. */
    uint16_t per_interval;              /* 1.25 ms units; 0 none           */
    uint16_t per_at;                    /* the AUX_SYNC_IND, in the pool   */
    uint32_t per_aa;                    /* the train's access address      */
    uint32_t per_crcinit;               /* ... and CRC init, 24 bits       */
} tiku_flpr_set_t;

/**
 * @brief The periodic train TIKU_FLPR_CMD_SYNC looks for: the scanner
 *        takes the SyncInfo of an AUX_ADV_IND from this address and SID,
 *        and the FLPR then receives each AUX_SYNC_IND.
 */
typedef struct {
    uint8_t  seek;                      /* 1 look for it, 0 stop           */
    uint8_t  sid;                       /* the set's SID                   */
    uint8_t  addr_type;                 /* 1 random                        */
    uint8_t  addr[6];                   /* AdvA                            */
    uint8_t  pad;
    uint16_t timeout;                   /* without a packet, 10 ms units   */
} tiku_flpr_sync_t;

/** @brief The shared page at TIKU_FLPR_SHARED_ADDR. */
typedef struct {
    volatile uint32_t magic;        /* TIKU_FLPR_MAGIC once main() runs   */
    volatile uint32_t heartbeat;    /* increments while un-parked          */
    volatile uint32_t cmd;          /* app -> flpr command word            */
    volatile uint32_t rsp;          /* flpr -> app response word           */

    /* app -> flpr mailbox */
    volatile uint32_t a2f_seq;
    volatile uint32_t a2f_len;
    volatile uint8_t  a2f_buf[TIKU_FLPR_MAILBOX_BYTES];

    /* flpr -> app mailbox (doorbell: VPR EVENTS_TRIGGERED[20] -> IRQ 76) */
    volatile uint32_t f2a_seq;
    volatile uint32_t f2a_len;
    volatile uint8_t  f2a_buf[TIKU_FLPR_MAILBOX_BYTES];

    /* Beacon offload: bursts sent since TIKU_FLPR_CMD_BEACON. */
    volatile uint32_t beacon_bursts;

    /* Fault record, written by the trap handler before the fault park.
     * fault_count survives restarts within one launch; the cause and epc
     * describe the most recent trap only. */
    volatile uint32_t fault_count;
    volatile uint32_t fault_cause;      /* mcause                          */
    volatile uint32_t fault_epc;        /* mepc                            */

    /* RX probe results (TIKU_FLPR_CMD_RXPROBE): ADDRESS and CRCOK counts on
     * advertising channel 37, the head of the first CRC-valid packet, and
     * rx_done set to 1 when the probe ends. */
    volatile uint32_t rx_addr_evts;     /* ADDRESS matches in the window   */
    volatile uint32_t rx_crcok_evts;    /* CRC-valid packets               */
    volatile uint32_t rx_done;          /* probe finished                  */
    volatile uint8_t  rx_first[16];     /* head of 1st CRC-valid packet    */
    volatile uint32_t rx_first_len;
    volatile uint32_t a2f_ack;         /* last a2f L2CAP fragment the         */
                                       /* controller consumed for TX (==      */
                                       /* a2f_seq means the slot is free)     */
    volatile uint32_t f2a_llid;        /* RX fragment boundary                */
                                       /* (2 = start of L2CAP PDU, 1 = cont)  */
    volatile uint32_t a2f_llid;        /* TX fragment boundary                */
    /* L2CAP transport: while a connection is held the mailbox carries L2CAP
     * fragments ([{len}{CID}payload...] split across data PDUs), not NUS
     * bytes.  RX: each received L2CAP data PDU goes to f2a with f2a_llid
     * (2 start, 1 continuation), doorbelled, paced by f2a_ack, for the M33
     * host to recombine and run ATT/GATT.  TX: the host's fragments arrive on a2f with
     * a2f_llid, paced by a2f_ack; the controller wraps each in a data PDU
     * with that LLID.  The FLPR never parses ATT. */

    /* Compute-only load (TIKU_FLPR_CMD_SPIN): a register-only loop that
     * drives no pin and leaves the radio alone, so its current is the VPR
     * core's.  spin_passes counts the work done. */
    volatile uint32_t spin_iters;      /* M33->FLPR: outer passes requested   */
    volatile uint32_t spin_passes;     /* FLPR->M33: outer passes retired     */

    /* Advertising telemetry.  A central initiating a connection answers an
     * ADV_IND with a CONNECT_IND; a host discovering devices sends a
     * SCAN_REQ and expects a SCAN_RSP at T_IFS.  The counts separate the
     * two. */
    volatile uint32_t adv_tx;          /* ADV_IND PDUs transmitted            */
    volatile uint32_t adv_scanreq;     /* SCAN_REQs addressed to this AdvA,   */
                                       /* and those the scanner sent          */
    volatile uint32_t adv_scanrsp;     /* SCAN_RSPs transmitted in reply, by  */
                                       /* the job and the sets, and those the */
                                       /* scanner's requests drew             */
    volatile uint32_t adv_rxother;     /* other CRC-good PDUs in the window   */
    volatile uint32_t adv_tifs;        /* last reply's ADDRESS, TIMER10 ticks */
                                       /* since the request's end             */

    /* The last f2a fragment the M33 took (== f2a_seq: the slot is free).
     * Until it is taken, the controller leaves the next L2CAP data PDU
     * unacknowledged, and the central sends it again. */
    volatile uint32_t f2a_ack;
    /* Advertising RX windows that ended on a bad CRC, and CONNECT_INDs for
     * another advertiser. */
    volatile uint32_t adv_crcbad;
    volatile uint32_t adv_connother;

    /* Naps between radio events.  The FLPR puts the TIMER10 time it must be
     * running again by in nap_target, bumps nap_req_seq, raises the doorbell
     * and waits in WFI.  The M33 stops TIMER10 and releases the crystal and
     * constant latency; before the target it takes both again, restarts
     * TIMER10 from zero, puts the old timeline's value at that zero in
     * nap_base, copies the request into nap_ack_seq and triggers VEVIF task
     * TIKU_FLPR_WAKE_TASK.  A nap refused is acknowledged at once with
     * nap_base 0 and TIMER10 left running. */
    volatile uint32_t nap_req_seq;      /* FLPR: a nap wanted                 */
    volatile uint32_t nap_target;       /* FLPR: TIMER10 ticks to be up by    */
    volatile uint32_t nap_ack_seq;      /* M33: the nap is over, or refused   */
    volatile uint32_t nap_base;         /* M33: ticks the timeline moved back */
    volatile uint32_t nap_count;        /* M33: naps taken                    */
    volatile uint32_t nap_wake_us;      /* M33: longest alarm to restart, us  */
    volatile int32_t  nap_slack;        /* FLPR: least ticks to spare at a
                                         * nap's end, negative when late      */
    /* The link a2f's fragment is for, and the one f2a's came on. */
    volatile uint32_t a2f_link;
    volatile uint32_t f2a_link;
    /* The link TIKU_FLPR_CMD_CONN_ADV, _CONN_INIT and _CONN_STOP act on,
     * and the argument of the first two: a tiku_flpr_conn_t or a
     * tiku_flpr_init_t. */
    volatile uint32_t cmd_link;
    volatile uint8_t  arg[TIKU_FLPR_ARG_BYTES];
    tiku_flpr_link_t  link[TIKU_FLPR_LINKS];
    /* The scanner: the PHYs the M33 wants scanned (bit 0 1M, bit 2 Coded,
     * 0 none) with TIKU_FLPR_SCAN_ACTIVE and TIKU_FLPR_SCAN_RANDOM, taken
     * at TIKU_FLPR_CMD_SCAN, and the PHYs the FLPR scans.  Its reports come
     * through f2a with f2a_link 0xFF: an advertising PDU's payload, and in
     * f2a_llid the header's first octet, the primary PHY << 8, the
     * secondary << 10 (3: none), the TIKU_FLPR_REP_ flags and the RSSI's
     * magnitude << 16. */
    volatile uint32_t scan_req;
    volatile uint32_t scan_on;
    /* Nonzero while the M33 waits for the radio: the scanner then naps
     * where it would listen, and a nap is what lends the radio. */
    volatile uint32_t loan_want;
    /* The ScanA of an active scan's requests, taken with scan_req. */
    volatile uint8_t  scan_addr[6];
    volatile uint8_t  scan_pad[2];
    /* The advertising sets: what TIKU_FLPR_CMD_SET takes for the set in
     * cmd_link, the sets the FLPR advertises (a bit each) and the events
     * each has sent. */
    volatile tiku_flpr_set_t set[TIKU_FLPR_SETS];
    volatile uint32_t set_on;
    volatile uint32_t set_tx[TIKU_FLPR_SETS];
    /* The extended advertising PDUs as the RADIO sends them: S0, LENGTH,
     * the S1 slot, then the payload; a PDU with an AuxPtr has the PDU that
     * points to right behind it.  The M33 writes a PDU while no set or job
     * that sends it runs. */
    volatile uint8_t  pool[TIKU_FLPR_POOL_BYTES];
    /* The periodic sync: what TIKU_FLPR_CMD_SYNC takes; its state, with
     * the train's PHY, interval (1.25 ms units) and the advertiser's clock
     * accuracy (SCA, 0..7) once it is found; and the AUX_SYNC_INDs taken
     * and missed.  Its reports come as the scanner's, with
     * TIKU_FLPR_REP_SYNC. */
    volatile tiku_flpr_sync_t sync_req;
    volatile uint32_t sync_state;
    volatile uint8_t  sync_phy;
    volatile uint8_t  sync_sca;
    volatile uint16_t sync_interval;
    volatile uint32_t sync_rx;
    volatile uint32_t sync_miss;
    /* Periodic advertising events each set has sent. */
    volatile uint32_t per_tx[TIKU_FLPR_SETS];
    /* The pool's hold: the M33 asks with pool_hold and
     * TIKU_FLPR_CMD_HOLD, and while pool_held reads 1 the sets send
     * nothing, so their PDUs may be rewritten and each set handed over
     * again; their periodic trains keep their time meanwhile. */
    volatile uint32_t pool_hold;
    volatile uint32_t pool_held;
} tiku_flpr_shared_t;

/** @brief sync_state: no sync; looking for the train; receiving it; lost
 *         after the timeout without a packet. */
#define TIKU_FLPR_SYNC_OFF     0u
#define TIKU_FLPR_SYNC_SEEK    1u
#define TIKU_FLPR_SYNC_ON      2u
#define TIKU_FLPR_SYNC_LOST    3u

/** @brief scan_req: answer scannable adverts with a scan request. */
#define TIKU_FLPR_SCAN_ACTIVE  0x10u
/** @brief scan_req: scan_addr is a random address (the request's TxAdd). */
#define TIKU_FLPR_SCAN_RANDOM  0x20u
/** @brief A report's f2a_llid: the PDU answers this scanner's request. */
#define TIKU_FLPR_REP_RSP      (1u << 12)
/** @brief A report's f2a_llid: an AUX_CHAIN_IND, more of the last report. */
#define TIKU_FLPR_REP_CHAIN    (1u << 13)
/** @brief A report's f2a_llid: the advert a response answers was an
 *         ADV_IND. */
#define TIKU_FLPR_REP_CONN     (1u << 14)
/** @brief A report's f2a_llid: a PDU before it in its chain was not handed
 *         over. */
#define TIKU_FLPR_REP_GAP      (1u << 15)
/** @brief A report's f2a_llid: with TIKU_FLPR_REP_SID_OK, the SID of the
 *         AUX_ADV_IND a response answers, << 24. */
#define TIKU_FLPR_REP_SID_OK   (1u << 28)
/** @brief A report's f2a_llid: a PDU of the periodic train in sync. */
#define TIKU_FLPR_REP_SYNC     (1u << 29)

_Static_assert(sizeof(tiku_flpr_shared_t) <= TIKU_FLPR_PAGE_BYTES,
               "the shared page is the carve's top 2.75 KB");

/**
 * @brief TIKU_FLPR_CMD_CONN_ADV input, in arg: the connectable ADV PDU,
 *        the AdvA, and the SCAN_RSP that answers a SCAN_REQ.
 *
 * A scanner's duplicate filter drops a response that repeats the advert
 * byte for byte; rsp_len 0 mirrors the advert anyway.
 */
typedef struct {
    uint32_t adv_len;                   /* bytes in adv[] ([S0][LEN][S1]..) */
    uint8_t  addr[6];                   /* AdvA to match in the CONNECT_IND */
    uint8_t  adv[48];
    uint32_t rsp_len;                   /* bytes in rsp[]; 0 = mirror adv   */
    uint8_t  rsp[48];
    uint32_t txen_ticks;                /* TIMER10 ticks from a SCAN_REQ's  */
                                        /* end to the reply's TXEN; 0 =     */
                                        /* the controller's own figure      */
    uint32_t gap_us;                    /* microseconds from one advertising */
                                        /* event to the next, before the     */
                                        /* 0..10 ms delay; 0 = 20000         */
    /* Extended advertising: ADV_EXT_IND on the three primary channels
     * points at the AUX_ADV_IND at ext_at in the page's pool, sent on data
     * channel aux_ch.  PHYs are 0 1M, 1 2M, 2 Coded. */
    uint8_t  ext;                       /* 0 legacy, 1 not connectable,     */
                                        /* 2 connectable                    */
    uint8_t  pri_phy;                   /* primary: 0 or 2                  */
    uint8_t  sec_phy;
    uint8_t  aux_ch;                    /* 0..36                            */
    uint16_t adi;                       /* DID, and the SID in the top 4    */
    uint16_t ext_at;                    /* the AUX_ADV_IND, in the pool     */
} tiku_flpr_conn_t;

/* TIKU_FLPR_CMD_CONN_INIT's argument in arg: the peer to connect to,
 * this side's address, and the CONNECT_IND's LLData, all as they go on air
 * (least octet first).  The FLPR listens on the three advertising channels
 * for the peer's ADV_IND for up to ms, answers it with the CONNECT_IND at
 * T_IFS, and then holds the link as its central. */
typedef struct {
    uint8_t  peer[6];                   /* AdvA to connect to               */
    uint8_t  peer_type;                 /* 1 random: the CONNECT_IND's RxAdd */
    uint8_t  own_type;                  /* 1 random: its TxAdd              */
    uint8_t  own[6];                    /* InitA                            */
    uint8_t  winsize;                   /* transmitWindowSize, 1.25 ms      */
    uint8_t  hop;                       /* hopIncrement, 5..16              */
    uint32_t aa;                        /* access address                   */
    uint32_t crcinit;                   /* CRC init, 24 bits                */
    uint16_t winoffset;                 /* transmitWindowOffset, 1.25 ms    */
    uint16_t interval;                  /* connInterval, 1.25 ms            */
    uint16_t latency;                   /* peripheral latency               */
    uint16_t timeout;                   /* supervision timeout, 10 ms       */
    uint8_t  chm[5];                    /* channel map, 37 bits             */
    uint8_t  sca;                       /* this clock's accuracy, 0..7      */
    uint16_t ms;                        /* how long to look for the peer    */
    uint8_t  phys;                      /* where to look: bit 0 1M, bit 2   */
                                        /* Coded; 0 is 1M                   */
} tiku_flpr_init_t;

_Static_assert(sizeof(tiku_flpr_conn_t) <= TIKU_FLPR_ARG_BYTES &&
               sizeof(tiku_flpr_init_t) <= TIKU_FLPR_ARG_BYTES,
               "a command's argument fits the page's arg[]");

/*
 * Command words (cmd) and their responses (rsp).  Clearing CPURUN does not
 * halt a running VPR, so stop first parks the firmware in a polling loop;
 * the app core then clears CPURUN and resets the parked core, which stays
 * stopped.  Start sets CPURUN, and the core runs the image the one load of
 * this power-on left in the carve again from INITPC; statics outside .bss
 * keep the values they had.
 */
/** @brief Park in a polling loop; the firmware answers TIKU_FLPR_RSP_PARKED. */
#define TIKU_FLPR_CMD_PARK    1u
/** @brief Leave the park, for a firmware the app core left running in it. */
#define TIKU_FLPR_CMD_RESUME  2u
/**
 * @brief Emit a 50% duty waveform on the VIO pin (bit 7 = P2.07 = LED3).
 *
 * Parameters in a2f_buf as tiku_flpr_pulse_t: `edges` toggles, `half_cycles`
 * FLPR cycles apart.  The app core routes the pin to the VPR
 * (PIN_CNF.CTRLSEL); the firmware answers TIKU_FLPR_RSP_PULSE_DONE.
 */
#define TIKU_FLPR_CMD_PULSE   3u
/**
 * @brief Beacon offload: one 3-channel BLE burst per interval, each with the
 *        UARTE21 HF-clock kick, until TIKU_FLPR_CMD_BEACON_STOP.
 *
 * Parameters in a2f_buf as tiku_flpr_beacon_t.  The app core programs the
 * radio link config while RADIO is secure, makes RADIO and UARTE21
 * non-secure (SPU) and holds CONSTLAT; .beacon_bursts counts the bursts.
 */
#define TIKU_FLPR_CMD_BEACON      4u
/** @brief End beacon mode; the answer is TIKU_FLPR_RSP_BEACON_STOPPED. */
#define TIKU_FLPR_CMD_BEACON_STOP 5u
/**
 * @brief Listen on advertising channel 37 and report in the rx_* fields.
 *
 * The M33 programs the link config (MODE, PCNF, advertising access address,
 * CRC) while RADIO is secure, then makes RADIO and UARTE21 non-secure.
 */
#define TIKU_FLPR_CMD_RXPROBE     6u
/**
 * @brief Advertise the tiku_flpr_conn_t in arg, capture the CONNECT_IND
 *        into the conn_* fields, then hold the link.
 *
 * Same security handoff as the beacon.
 */
#define TIKU_FLPR_CMD_CONN_ADV    7u
/** @brief Stop advertising or end the held link (conn_state 2 or 3). */
#define TIKU_FLPR_CMD_CONN_STOP   8u
/**
 * @brief Compute-only load: .spin_iters outer passes of a register-only loop.
 *
 * The count goes to .spin_passes and the firmware answers
 * TIKU_FLPR_RSP_SPIN_DONE.  The inner loop touches no pin, radio or shared
 * memory; the M33 times the load on its own clock.
 */
#define TIKU_FLPR_CMD_SPIN        9u
/**
 * @brief Leave the fault park: the trap handler calls tiku_flpr_main() again.
 *
 * Valid only while magic reads TIKU_FLPR_MAGIC_FAULT; .bss is not re-zeroed.
 */
#define TIKU_FLPR_CMD_RESTART    10u
#define TIKU_FLPR_CMD_CONN_INIT  11u
/** @brief Take scan_req: listen on the advertising channels of those PHYs
 *         whenever no link's or advertiser's event is due, and report what
 *         is heard; with 0, stop. */
#define TIKU_FLPR_CMD_SCAN       12u
/** @brief Take set[cmd_link]: advertise it from now on beside the links,
 *         the job and the scanner, or with kind 0 stop it; set_on follows.
 *         A set that runs is taken again, its periodic train kept. */
#define TIKU_FLPR_CMD_SET        13u
/** @brief Take sync_req: look for that periodic train while the scanner
 *         runs and then receive it, or stop; sync_state follows. */
#define TIKU_FLPR_CMD_SYNC       14u
/** @brief Take pool_hold: while it is nonzero no set sends from the pool;
 *         pool_held follows. */
#define TIKU_FLPR_CMD_HOLD       15u
/** @brief Response words the firmware writes to rsp. */
#define TIKU_FLPR_RSP_PARKED  1u
/** @brief VEVIF task the app core triggers to end a WFI of the firmware;
 *         VPR00 takes tasks 16 to 22 from the bus. */
#define TIKU_FLPR_WAKE_TASK   16u
/** @brief VEVIF event the firmware raises as its doorbell to the app core:
 *         the one VPR00 event with an interrupt enable (INTEN bit 20). */
#define TIKU_FLPR_DOORBELL_EVENT  20u
#define TIKU_FLPR_RSP_PULSE_DONE 2u
#define TIKU_FLPR_RSP_BEACON_STOPPED 3u
#define TIKU_FLPR_RSP_SPIN_DONE      4u

/** @brief TIKU_FLPR_CMD_PULSE parameters. */
typedef struct {
    uint32_t half_cycles;           /* FLPR cycles per half-period          */
    uint32_t edges;                 /* number of transitions to emit        */
} tiku_flpr_pulse_t;

/** @brief TIKU_FLPR_CMD_BEACON parameters. */
typedef struct {
    uint32_t pace_iters;            /* cycles divided by 10 per interval */
    uint32_t pdu_len;
    uint8_t  pdu[48];               /* [S0][LEN][S1][payload...] layout     */
} tiku_flpr_beacon_t;

/** @brief The pulse engine's VIO bit: VIO bit 7 == P2.07 == DK LED3 on the
 *         nRF54L15-DK.  The nRF54LV10A has no P2 and no pulse engine. */
#define TIKU_FLPR_VIO_BIT     7u

/** @brief The shared page. */
#define TIKU_FLPR_SHARED  ((tiku_flpr_shared_t *)TIKU_FLPR_SHARED_ADDR)

#endif /* TIKU_FLPR_IPC_H_ */
