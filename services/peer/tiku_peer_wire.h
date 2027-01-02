/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_peer_wire.h - a peer driver for a carrier of whole messages.
 *
 * One physical link, a channel per service, and on each channel the IPC wire
 * session, whose hello tells this side when the peer is there and when it
 * has come back as a new instance.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_PEER_WIRE_H_
#define TIKU_PEER_WIRE_H_

#include <interfaces/peer/tiku_peer.h>
#include <services/ipc/tiku_ipc_mux.h>
#include <services/ipc/tiku_ipc_wire.h>
#include <kernel/timers/tiku_clock.h>

#if (TIKU_PEER_ENABLE + 0)

/** @brief Most services one wire peer carries. */
#ifndef TIKU_PEER_WIRE_SERVICES
#define TIKU_PEER_WIRE_SERVICES  3u
#endif

/** @brief The channel of the signals, which no service takes. */
#define TIKU_PEER_WIRE_SIGNAL  (TIKU_IPC_MUX_CHANNELS - 1u)

/** @brief Ticks a session waits between passes with nothing to send or
 *         retry, on a medium whose interrupt requests its service. */
#ifndef TIKU_PEER_WIRE_REST
#define TIKU_PEER_WIRE_REST  TIKU_CLOCK_SECOND
#endif

/**
 * @brief What the board supplies for one wire peer.
 *
 * link is called once, at bind, and its link stays open.  carrier opens or
 * parks the medium under it around a start and a stop; NULL means it is up
 * from boot.  power, reset and powered are NULL on the worker side.
 */
typedef struct {
    tiku_link_t *(*link)(void);
    int          (*carrier)(uint8_t up);
    int          (*power)(uint8_t on);
    int          (*reset)(void);
    uint8_t      (*powered)(void);
    /** Called at bind with the peer's first endpoint, or NULL: 1 for a medium
     *  that serves the sessions with no pass a tick (an interrupt requests
     *  the endpoint's service, or a pump hands them their frames), else 0. */
    uint8_t      (*attend)(uint16_t first_endpoint);
    /** Check (apply 0) or set (1) the medium's speed in bits a second: 0,
     *  1 while it is still sending, -1 for no setting; NULL: fixed. */
    int          (*speed)(uint32_t bits, uint8_t apply);
    /** Bytes the medium has received since boot; NULL: not counted. */
    uint32_t     (*heard)(void);
} tiku_peer_wire_board_t;

/** @brief One wire peer: what it is, then its state. */
typedef struct {
    const tiku_peer_t            *peer;
    const tiku_peer_wire_board_t *board;
    uint16_t                      frame_size;   /**< wire frame, 80 to 256 */
    tiku_clock_time_t             start_ticks;  /**< unanswered this long: LOST */
    uint32_t                      byte_rate;    /**< message bytes a second
                                                     at speed; 0: one faster
                                                     than the tick */
    uint32_t                      speed;        /**< starting speed in bits a
                                                     second; 0: fixed */

    tiku_ipc_mux_t                mux;
    tiku_ipc_wire_t               wire[TIKU_PEER_WIRE_SERVICES];
    tiku_link_t                   watch;        /**< the medium's link as the
                                                     channels use it */
    tiku_link_t                  *medium;
    uint64_t                      seen_epoch;   /**< the peer instance last seen */
    tiku_clock_time_t             waiting_since;
    tiku_clock_time_t             clean_since;  /**< last time every byte heard
                                                     was in a whole frame */
    uint32_t                      now_speed;
    uint32_t                      heard_at;     /**< bytes heard at the last
                                                     whole frame */
    uint16_t                      first_endpoint;
    uint16_t                      restarts;
    uint16_t                      fallbacks;    /**< returns to speed */
    uint8_t                       bound;
    uint8_t                       carrier_up;
    uint8_t                       framed;       /**< a whole frame came in */
} tiku_peer_wire_t;

/** @brief Seconds and bytes of what the medium hears with no whole frame in
 *         it, away from the starting speed, before the driver goes back. */
#ifndef TIKU_PEER_WIRE_GUARD_S
#define TIKU_PEER_WIRE_GUARD_S      3u
#endif
#define TIKU_PEER_WIRE_GUARD_BYTES  16u

/** @brief The driver; a peer's context is its tiku_peer_wire_t. */
extern const tiku_peer_ops_t tiku_peer_wire_ops;

/**
 * @brief The board's link UART as a whole-message link, opened once.
 *
 * Reads and writes nothing while the UART is parked, so the link stays open
 * across a stop and the next start.
 */
tiku_link_t *tiku_peer_uart_link(void);

/** @brief Open (1) or park (0) the board's link UART.  @return 0 or -1 */
int tiku_peer_uart_carrier(uint8_t up);

/** @brief Have the link UART's interrupt request service of @p endpoint when
 *         a frame's last byte is in and when a write has been sent.
 *  @return 1, or 0 from a port whose UART has no such interrupt */
uint8_t tiku_peer_uart_attend(uint16_t endpoint);

/** @brief The board's speed call on the link UART: the board's speed member
 *         of tiku_peer_wire_board_t; it waits for frames the link holds. */
int tiku_peer_uart_speed(uint32_t bits, uint8_t apply);

/** @brief Bytes read from the link UART since boot. */
uint32_t tiku_peer_uart_heard(void);

#endif /* TIKU_PEER_ENABLE */
#endif /* TIKU_PEER_WIRE_H_ */
