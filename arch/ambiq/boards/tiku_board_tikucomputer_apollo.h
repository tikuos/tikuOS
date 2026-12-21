/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_board_tikucomputer_apollo.h - the Apollo510 of TikuComputer-Apollo 0.1.
 *
 * The board's compute processor, an AP510NFA beside an always-on
 * MSP430FR5994.  Every pad is 1.8 V and reaches the MSP430 side through level
 * translators.  The 32.768 kHz crystal is not fitted.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_BOARD_TIKUCOMPUTER_APOLLO_H_
#define TIKU_BOARD_TIKUCOMPUTER_APOLLO_H_

#include <arch/ambiq/tiku_gpio_arch.h>

/*---------------------------------------------------------------------------*/
/* BOARD IDENTIFICATION                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Human-readable board name. */
#define TIKU_BOARD_NAME             "TikuComputer-Apollo (Apollo510)"

/*---------------------------------------------------------------------------*/
/* CLOCKS                                                                    */
/*---------------------------------------------------------------------------*/

/**
 * @brief 0: the 32.768 kHz crystal Y2 is not on every board.  The system
 *        timer counts it where it runs, and otherwise the internal
 *        oscillator divided to 32,787 Hz (arch/ambiq/tiku_htimer_arch.c).
 */
#define TIKU_BOARD_STIMER_XTAL      0

/*---------------------------------------------------------------------------*/
/* POWER                                                                     */
/*---------------------------------------------------------------------------*/

/**
 * @brief 1: deep sleep powers down each 1 MB shared SRAM group that holds no
 *        static buffer and no tier reservation; memory outside a reservation
 *        there does not outlast the sleep.  Boards without it keep them all.
 */
#define TIKU_BOARD_SSRAM_DROP       1

/**
 * @brief 1: before a deep sleep the SPI's and the I2C's IOMs power down when
 *        idle, and the link UART when quiet, so the buck can idle
 *        (arch/ambiq/tiku_spi_arch.c, tiku_i2c_arch.c, tiku_uart_link_arch.c).
 */
#define TIKU_BOARD_SPI_REST         1
#define TIKU_BOARD_I2C_REST         1
#define TIKU_BOARD_LINK_REST        1

/*---------------------------------------------------------------------------*/
/* LED                                                                       */
/*---------------------------------------------------------------------------*/

/**
 * @name LED D1 (green), on pad 43 through a level translator, active high.
 * TIKU_BOARD_LEDn counts from 1 and backs /dev/led(n-1).
 * @{
 */
#define TIKU_BOARD_LED_COUNT        1
#define TIKU_BOARD_LED1_PIN         43U
#define TIKU_BOARD_LED1_INIT()      tiku_ambiq_gpio_init_output(TIKU_BOARD_LED1_PIN)
#define TIKU_BOARD_LED1_ON()        tiku_ambiq_gpio_set(TIKU_BOARD_LED1_PIN, 1)
#define TIKU_BOARD_LED1_OFF()       tiku_ambiq_gpio_set(TIKU_BOARD_LED1_PIN, 0)
#define TIKU_BOARD_LED1_TOGGLE()    tiku_ambiq_gpio_toggle(TIKU_BOARD_LED1_PIN)
/** @} */

/*---------------------------------------------------------------------------*/
/* CONSOLE UART                                                              */
/*---------------------------------------------------------------------------*/

/*
 * The console is RTT by default (the Makefile's choice for this board), and
 * pad 66 is then held high (TIKU_BOARD_PINS_SAFE_INIT).  A build with
 * TIKU_CONSOLE=uart puts it on UART1, which the board brings to J5 at 3.3 V:
 * TX on pad 66, RX on pad 68, FUNCSEL 5.
 */
#define TIKU_BOARD_UART_TX_PIN      66U     /**< UART1 TX pad, J5 pin 1. */
#define TIKU_BOARD_UART_RX_PIN      68U     /**< UART1 RX pad, J5 pin 2. */
#define TIKU_BOARD_UART_PIN_FUNCSEL 5U      /**< FUNCSEL for pads 66/68. */
/** @brief Empty: the UART driver muxes the console pads itself. */
#define TIKU_BOARD_UART_PINS_INIT() do { } while (0)

/*---------------------------------------------------------------------------*/
/* LINK UART TO THE MSP430                                                   */
/*---------------------------------------------------------------------------*/

/**
 * @name The UART to the MSP430 (its eUSCI_A1), TIKU_BOARD_LINK_BAUD 8N1
 * UART0 on pads 78 (TX) and 74 (RX), through a level translator to the
 * MSP430's P2.6 and P2.5.  arch/ambiq/tiku_uart_link_arch.c drives it; the
 * MSP430 side must be built with the same starting speed.
 * @{
 */
#define TIKU_BOARD_LINK_UART        0
#define TIKU_BOARD_LINK_TX_PIN      78U
#define TIKU_BOARD_LINK_RX_PIN      74U
#define TIKU_BOARD_LINK_FUNCSEL     4U
#ifndef TIKU_BOARD_LINK_BAUD
#define TIKU_BOARD_LINK_BAUD        9600
#endif
/** @} */

/*---------------------------------------------------------------------------*/
/* BUTTONS                                                                   */
/*---------------------------------------------------------------------------*/

/**
 * @name Buttons
 * The board has none: INIT does nothing and PRESSED returns 0.
 * @{
 */
#define TIKU_BOARD_BTN1_INIT()      do { } while (0)
#define TIKU_BOARD_BTN1_PRESSED()   (0)
#define TIKU_BOARD_BTN2_INIT()      do { } while (0)
#define TIKU_BOARD_BTN2_PRESSED()   (0)
/** @} */

/*---------------------------------------------------------------------------*/
/* BIT-BANG PIN                                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief Default bit-bang pad for the tiku_bitbang demo: port 4 pin 1.
 *
 * The (port, pin) GPIO API maps to pad (port - 1) * 8 + pin, so this is pad
 * 25, on J12.  Override either value from the build.
 */
#ifndef TIKU_BOARD_BSCAT_PORT
#define TIKU_BOARD_BSCAT_PORT       4U   /**< Port 4 -> pad base 24. */
#endif
#ifndef TIKU_BOARD_BSCAT_PIN
#define TIKU_BOARD_BSCAT_PIN        1U   /**< pin 1 -> pad 25. */
#endif

/*---------------------------------------------------------------------------*/
/* BUS GATES                                                                 */
/*---------------------------------------------------------------------------*/

/*
 * The portable ADC and I2C layers build when their gate macro is defined,
 * whatever its value.  This port's ADC driver works, and its I2C driver runs
 * on IOM5 (below); its 1-Wire driver touches no hardware.  No Ambiq code
 * reads the 1-Wire, I2C0 or SPI0 pad macros; the sensor port's pads are
 * TIKU_BOARD_SPI_* and TIKU_BOARD_I2C_* below.
 */
/** @brief ADC driver is available. */
#define TIKU_BOARD_ADC_AVAILABLE    1
/** @brief I2C gate: defined, so the I2C bus API builds. */
#define TIKU_BOARD_I2C_BRW_100K     1
/** @brief No 1-Wire bus: /dev/sensors carries no ds18b20 node. */
#define TIKU_BOARD_OW_AVAILABLE     0
/** @brief 1-Wire pad (unused). */
#define TIKU_BOARD_OW_PIN           13U

/** @brief I2C0 SDA pad (unused). */
#define TIKU_BOARD_I2C0_SDA_PIN     0U
/** @brief I2C0 SCL pad (unused). */
#define TIKU_BOARD_I2C0_SCL_PIN     1U

/** @brief SPI0 MISO pad (unused). */
#define TIKU_BOARD_SPI0_MISO_PIN    2U
/** @brief SPI0 SCK pad (unused). */
#define TIKU_BOARD_SPI0_SCK_PIN     3U
/** @brief SPI0 MOSI pad (unused). */
#define TIKU_BOARD_SPI0_MOSI_PIN    4U

/*---------------------------------------------------------------------------*/
/* SHARED BUS HANDSHAKE                                                      */
/*---------------------------------------------------------------------------*/

/**
 * @brief The shared bus's handshake, in GPIO interface numbers (pad =
 *        (port - 1) x 8 + pin).  This side holds the bus by default: pad 81
 *        (to MSP430 P3.6) is its busy line, pad 7 (from P3.7) the MSP430's
 *        request.
 */
#define TIKU_BOARD_SHARE_REQ_PORT   1u
#define TIKU_BOARD_SHARE_REQ_PIN    7u
#define TIKU_BOARD_SHARE_BUSY_PORT  11u
#define TIKU_BOARD_SHARE_BUSY_PIN   1u

/*---------------------------------------------------------------------------*/
/* PEER                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief The MSP430 as this side's peer (TIKU_PEER_ENABLE=1): its services
 *         ride the link UART.  The MSP430 switches this side on and off. */
#define TIKU_BOARD_PEER_NAME        "msp"

/*---------------------------------------------------------------------------*/
/* SENSOR-PORT SPI (IOM4) AND THE FRAM                                       */
/*---------------------------------------------------------------------------*/

/*
 * IOM4 reaches J10 and the FM25V10 (U12) through a level translator and the
 * board's bus switches.  The MSP430 switches the sensor rail on and turns the
 * switches to this side (MUX_SEL high, MUX_EN_N low); until it has, a read
 * returns zeros.
 */
/** @brief IOM instance the sensor port's SPI is wired to (I/O Master 4). */
#define TIKU_BOARD_SPI_IOM_MODULE   4U
/**
 * @brief SPI clock in Hz: the highest IOM rate at which the FM25V10's
 *        replies, through the translator and bus switches, arrive in time
 *        to be sampled.
 */
#define TIKU_BOARD_SPI_HZ           24000000UL
/**
 * @name IOM4 SPI pads and their FUNCSEL values
 * @{
 */
#define TIKU_BOARD_SPI_SCK_PIN      34U
#define TIKU_BOARD_SPI_SCK_FUNCSEL  1U
#define TIKU_BOARD_SPI_MOSI_PIN     35U
#define TIKU_BOARD_SPI_MOSI_FUNCSEL 1U
#define TIKU_BOARD_SPI_MISO_PIN     36U
#define TIKU_BOARD_SPI_MISO_FUNCSEL 0U
/** @} */

/**
 * @name The FM25V10 (U12, 128 KB)
 * Its chip select is pad 49, which the GPIO interface numbers port 7, pin 1.
 * @{
 */
#define TIKU_BOARD_FRAM_SPI_SIZE        131072UL
#define TIKU_BOARD_FRAM_SPI_ADDR_BYTES  3u
#define TIKU_BOARD_FRAM_SPI_CS_PORT     7u
#define TIKU_BOARD_FRAM_SPI_CS_PIN      1u
/** @} */

/*---------------------------------------------------------------------------*/
/* SENSOR-PORT I2C (IOM5) AND THE I2C FRAM                                   */
/*---------------------------------------------------------------------------*/

/*
 * IOM5 reaches J9, J10 and the FM24V02A (U13) through U25 (TXS0102) and the
 * bus switches, with the same rail and switch conditions as the SPI above.
 */
/** @brief IOM instance the sensor port's I2C is wired to (I/O Master 5). */
#define TIKU_BOARD_I2C_IOM_MODULE   5
/**
 * @name IOM5 I2C pads and their FUNCSEL values (M5SCL, M5SDAWIR3)
 * @{
 */
#define TIKU_BOARD_I2C_SCL_PIN      47U
#define TIKU_BOARD_I2C_SCL_FUNCSEL  0U
#define TIKU_BOARD_I2C_SDA_PIN      48U
#define TIKU_BOARD_I2C_SDA_FUNCSEL  0U
/** @} */

/**
 * @name The FM24V02A (U13, 32 KB) at address 0x50
 * @{
 */
#define TIKU_BOARD_FRAM_I2C_SIZE    32768UL
#define TIKU_BOARD_FRAM_I2C_ADDR    0x50u
/** @} */

/**
 * @brief I2C speed the FRAM layer opens the bus at: Fast-mode Plus (1 MHz),
 *        the IOM's fastest, which U25 and the FM24V02A also take.
 */
#define TIKU_BOARD_FRAM_I2C_SPEED   TIKU_I2C_SPEED_FAST_PLUS

/*---------------------------------------------------------------------------*/
/* SAFE STATE AT BOOT                                                        */
/*---------------------------------------------------------------------------*/

/** @brief Pad 1: the sensor port's chip select A, through a level translator
 *         to S_CS, which R19 (10k) pulls up to the sensor rail. */
#define TIKU_BOARD_SENS_CS_A_PIN    1U

/** @brief Drive @p pad high: the output level first, then the output. */
#define TIKU_BOARD_PAD_HIGH(pad)                                               \
    do {                                                                       \
        tiku_ambiq_gpio_set((pad), 1);                                         \
        tiku_ambiq_gpio_init_output(pad);                                      \
    } while (0)

/**
 * @brief The pads that feed a level translator and that no driver configures,
 *        driven high at boot: pad 1 (chip select A deselected) and, with the
 *        console on RTT, pad 66 (UART1 TX idle).  An unconfigured pad leaves
 *        the translator's input floating, which draws current, and pad 1 low
 *        holds S_CS low against R19.
 */
#if defined(TIKU_CONSOLE_RTT)
#define TIKU_BOARD_PINS_SAFE_INIT()                                            \
    do {                                                                       \
        TIKU_BOARD_PAD_HIGH(TIKU_BOARD_SENS_CS_A_PIN);                         \
        TIKU_BOARD_PAD_HIGH(TIKU_BOARD_UART_TX_PIN);                           \
    } while (0)
#else
#define TIKU_BOARD_PINS_SAFE_INIT()                                            \
    TIKU_BOARD_PAD_HIGH(TIKU_BOARD_SENS_CS_A_PIN)
#endif

/*---------------------------------------------------------------------------*/
/* PARTS NOT FITTED                                                          */
/*---------------------------------------------------------------------------*/

/*
 * The board wires no eMMC, PSRAM, NOR flash or USB.  This header defines none
 * of their pad blocks, and the Makefile refuses their drivers for this board.
 */

#endif /* TIKU_BOARD_TIKUCOMPUTER_APOLLO_H_ */
