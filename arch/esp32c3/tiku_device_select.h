/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_device_select.h - route ESP32-C3 builds to their device header.
 *
 * The Makefile defines TIKU_DEVICE_ESP32C3 from the MCU name and the board
 * macro from BOARD; another variant adds an #elif here.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_DEVICE_SELECT_H_
#define TIKU_ESP32C3_DEVICE_SELECT_H_

#if defined(TIKU_DEVICE_ESP32C3)
#include <arch/esp32c3/devices/tiku_device_esp32c3.h>
#else
#error "No TikuOS ESP32-C3 device selected. Define TIKU_DEVICE_ESP32C3."
#endif

/*---------------------------------------------------------------------------*/
/* BOARD                                                                     */
/*---------------------------------------------------------------------------*/

#if defined(TIKU_BOARD_ESP32C3_LCDKIT)
#include <arch/esp32c3/boards/tiku_board_esp32c3_lcdkit.h>
#else
#error "No TikuOS ESP32-C3 board selected. Define TIKU_BOARD_ESP32C3_LCDKIT."
#endif

#endif /* TIKU_ESP32C3_DEVICE_SELECT_H_ */
