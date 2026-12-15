/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_boot_arch.h - watchdog handoff from the P4 ROM loader.
 *
 * Declares the early-boot calls that stop the watchdogs a ROM boot can
 * leave running and park CPU1 and, without its payload, the LP core.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32P4_BOOT_ARCH_H_
#define TIKU_ESP32P4_BOOT_ARCH_H_

#include <stdint.h>

/** @brief Disable boot watchdogs and enable the super-watchdog's auto-feed. */
void tiku_esp32p4_boot_watchdogs_disable(void);

/** @brief Hold CPU1, and the LP core in an image without its payload, in
 *         reset with their clocks disabled. */
void tiku_esp32p4_boot_park_cores(void);

#if defined(TIKU_BOARD_ESP32_P4X_FUNCTION_EV_BOARD)
/** @brief Hand the ROM download pads on GPIO7 and GPIO8 to the board I2C bus. */
void tiku_p4x_boot_i2c_pads(void);
/** @brief Configure the ECO7 ROM flash geometry for the P4X 16 MiB device. */
int tiku_p4x_boot_flash_init(void);
/** @brief Copy word-aligned flash bytes into initialized RAM during CPU0 boot. */
int tiku_p4x_boot_read(uint32_t offset, void *dest, uint32_t size);
/** @brief Erase an aligned 4 KiB sector through the P4X boot ROM. */
int tiku_p4x_boot_erase(uint32_t offset);
/** @brief Program aligned words through an internal SRAM transfer buffer. */
int tiku_p4x_boot_program(uint32_t offset, const void *src, uint32_t length);
#endif
#endif
