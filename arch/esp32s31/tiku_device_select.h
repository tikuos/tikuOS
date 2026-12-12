/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_device_select.h - ESP32-S31 identity, SRAM configuration and board.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32S31_DEVICE_SELECT_H_
#define TIKU_ESP32S31_DEVICE_SELECT_H_
#define TIKU_DEVICE_NAME "ESP32-S31 rev 0.0"
#define TIKU_DEVICE_RAM_START 0x2f000000UL
#define TIKU_DEVICE_RAM_SIZE (512UL * 1024UL)
#if TIKU_MEM_NVM_ENABLE
#define TIKU_DEVICE_RAM_USABLE (384UL * 1024UL)
#else
#define TIKU_DEVICE_RAM_USABLE (64UL * 1024UL)
#endif
#define TIKU_DEVICE_FRAM_START 0UL
#define TIKU_DEVICE_FRAM_END 0x00ffffffUL
#define TIKU_DEVICE_FRAM_SIZE 0x01000000UL
#define TIKU_DEVICE_NVM_LABEL "Flash"
/* The image, its statics, the durable image and the SRAM tier share this
 * window at the bank's start. */
#define TIKU_DEVICE_IMAGE_WINDOW_SIZE TIKU_DEVICE_RAM_USABLE
/* The init table's region in the durable image (TIKU_INIT_ENABLE). */
#define TIKU_DEVICE_FRAM_CONFIG_SIZE 576u
#define TIKU_DEVICE_XOSC_HZ 40000000UL
#if defined(TIKU_BOARD_ESP32S31_KORVO1)
#include "boards/tiku_board_esp32s31_korvo1.h"
#elif defined(TIKU_BOARD_ESP32S31_FUNCTION_COREBOARD1)
#include "boards/tiku_board_esp32s31_function_coreboard1.h"
#else
#error "Select an ESP32-S31 board: esp32s31_korvo1 or esp32s31_function_coreboard1"
#endif
#endif
