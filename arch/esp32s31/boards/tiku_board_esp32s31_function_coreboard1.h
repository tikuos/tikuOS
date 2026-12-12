/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_board_esp32s31_function_coreboard1.h - Function CoreBoard pins.
 *
 * ESP32-S31-WROOM-3 module (16 MiB flash, 16 MiB PSRAM); I2C0 carries the ES8311
 * codec (0x18).  The LED, BOOT button, codec audio and Ethernet have no driver.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_BOARD_ESP32S31_FUNCTION_COREBOARD1_H_
#define TIKU_BOARD_ESP32S31_FUNCTION_COREBOARD1_H_

#define TIKU_BOARD_NAME "ESP32-S31-Function-CoreBoard-1"

/* UART0, to the board's CP2102N USB-to-UART bridge; UART_BAUD= on the make
 * line sets its rate. */
#ifndef TIKU_BOARD_UART_BAUD
#define TIKU_BOARD_UART_BAUD 115200UL
#endif
#define TIKU_BOARD_UART_TX_PIN 58u
#define TIKU_BOARD_UART_RX_PIN 59u

/* The codec's SDA and SCL have no pull-up on the board (schematic V1.0,
 * sheet 3: 0-ohm series resistors and 22 pF to ground), so the pads' own
 * pull-ups hold the bus high. */
#define TIKU_BOARD_I2C_SDA_PIN 51u
#define TIKU_BOARD_I2C_SCL_PIN 50u
#define TIKU_BOARD_I2C_BRW_100K 400u
#define TIKU_BOARD_I2C_INTERNAL_PULLUP 1

#define TIKU_BOARD_GPIO_READONLY 1
#define TIKU_BOARD_LED_COUNT 0
#define TIKU_BOARD_BTN_COUNT 0

#endif /* TIKU_BOARD_ESP32S31_FUNCTION_COREBOARD1_H_ */
