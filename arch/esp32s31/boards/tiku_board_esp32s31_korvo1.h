/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_board_esp32s31_korvo1.h - ESP32-S31-Korvo-1 console and I2C pins.
 *
 * I2C0 carries the GT1151 touch controller (0x14) and the ES8389 codec
 * (0x10), with the board's pull-ups.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_BOARD_ESP32S31_KORVO1_H_
#define TIKU_BOARD_ESP32S31_KORVO1_H_

#define TIKU_BOARD_NAME "ESP32-S31-Korvo-1"

/* UART0, to the board's CP2102N USB-to-UART bridge; UART_BAUD= on the make
 * line sets its rate. */
#ifndef TIKU_BOARD_UART_BAUD
#define TIKU_BOARD_UART_BAUD 115200UL
#endif
#define TIKU_BOARD_UART_TX_PIN 58u
#define TIKU_BOARD_UART_RX_PIN 59u

#define TIKU_BOARD_I2C_SDA_PIN 0u
#define TIKU_BOARD_I2C_SCL_PIN 1u
#define TIKU_BOARD_I2C_BRW_100K 400u

#define TIKU_BOARD_GPIO_READONLY 1
#define TIKU_BOARD_LED_COUNT 0
#define TIKU_BOARD_BTN_COUNT 0

#endif /* TIKU_BOARD_ESP32S31_KORVO1_H_ */
