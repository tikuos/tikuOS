/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_board_tikucomputer_apollo_msp.h - TikuComputer-Apollo board, MSP430 side.
 *
 * The MSP430FR5994 sits on the same pins and nets as on the TikuComputer-nRF,
 * so this header takes that board's and changes what differs: the name, the
 * coprocessor (an Apollo510, switched on at boot) and its reset, active high.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_BOARD_TIKUCOMPUTER_APOLLO_MSP_H_
#define TIKU_BOARD_TIKUCOMPUTER_APOLLO_MSP_H_

#include <arch/msp430/boards/tiku_board_tikucomputer_msp.h>

/*---------------------------------------------------------------------------*/
/* BOARD IDENTIFICATION                                                      */
/*---------------------------------------------------------------------------*/

#undef  TIKU_BOARD_NAME
/** Human-readable board name. */
#define TIKU_BOARD_NAME             "TikuComputer-Apollo (MSP430)"

/*
 * The console is on J11 by default.  With TIKU_BOARD_CONSOLE_SEL 1 it is on
 * the UART to the Apollo510, whose shell reaches it with uart relay.
 */

/*---------------------------------------------------------------------------*/
/* CLOCK                                                                     */
/*---------------------------------------------------------------------------*/

/**
 * @brief 1: Y1 may be unfitted.  The crystal gets 0.8 s to start; without it
 *        the tick runs from the VLO at its rate measured awake, and so about
 *        14 % slow in deep idle (LPM3), where this board's VLO runs slower.
 */
#define TIKU_BOARD_LFXT_OPTIONAL    1

/*---------------------------------------------------------------------------*/
/* SAFE STATE AT BOOT                                                        */
/*---------------------------------------------------------------------------*/

#undef  TIKU_BOARD_PINS_SAFE_INIT
/**
 * @brief The TikuComputer-nRF's safe state, then P3.4 high: the Apollo510's
 *        1.8 V rail goes on at every boot (J4 on CTL+EN).  P3.5 is left an
 *        input, and R31 holds Q1 off, so the Apollo510 is out of reset.
 */
#define TIKU_BOARD_PINS_SAFE_INIT()                                            \
    do {                                                                       \
        P2DIR &= (uint8_t)~BIT6;                                               \
        P2OUT &= (uint8_t)~BIT6;                                               \
        P2REN |= BIT6;                                                         \
        P3DIR &= (uint8_t)~(BIT5 | BIT6);                                      \
        P4OUT |= BIT0;                                                         \
        P5OUT |= BIT3;                                                         \
        P3OUT |= BIT4;                                                         \
    } while(0)

/*---------------------------------------------------------------------------*/
/* BOARD CONTROLS                                                            */
/*---------------------------------------------------------------------------*/

/** @brief 1: P3.5 high asserts the coprocessor's reset; it turns Q1 on, which
 *         pulls the Apollo510's RSTN low (tiku_board_tikucomputer_msp.c). */
#define TIKU_BOARD_CTL_RESET_HIGH   1

#undef  TIKU_BOARD_CTL_COPROC_NAME
/** @brief The board command's word for the coprocessor. */
#define TIKU_BOARD_CTL_COPROC_NAME  "apollo"

/*---------------------------------------------------------------------------*/
/* PEER                                                                      */
/*---------------------------------------------------------------------------*/

#undef  TIKU_BOARD_PEER_NAME
/** @brief The Apollo510 as this side's peer (TIKU_PEER_ENABLE=1), started at
 *         boot; it rides the link UART, or the console line with
 *         TIKU_BOARD_CONSOLE_SEL 1. */
#define TIKU_BOARD_PEER_NAME        "apollo"

#endif /* TIKU_BOARD_TIKUCOMPUTER_APOLLO_MSP_H_ */
