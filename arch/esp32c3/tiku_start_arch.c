/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_start_arch.c - ESP32-C3 guard over a start from flash.
 *
 * The mark is a word of the RTC block, which every reset but a power-on
 * keeps, and the RTC watchdog times the start.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#include "tiku_start_arch.h"
#include "tiku_esp32c3_regs.h"

/* TIKU_ESP32C3_START_GUARD=0 builds an image that may reset before the
 * scheduler runs, such as a test that spans resets. */
#ifndef TIKU_ESP32C3_START_GUARD
#define TIKU_ESP32C3_START_GUARD 1
#endif

#define START_UNPROVEN  0x54534E50UL        /* "PNST" */

/* The watchdog counts the 136 kHz slow clock and doubles this hold: 8 s, and
 * more or less by the oscillator's spread. */
#define START_HOLD      544000UL

static uint8_t start_guarded;

/** @brief Write the RTC watchdog's hold and configuration under its key. */
static void rwdt_write(uint32_t hold, uint32_t conf) {
    TIKU_REG32(ESP32C3_RWDT_WPROTECT) = ESP32C3_WDT_WKEY;
    TIKU_REG32(ESP32C3_RWDT_CONFIG0) = 0UL;
    TIKU_REG32(ESP32C3_RWDT_CONFIG1) = hold;
    TIKU_REG32(ESP32C3_RWDT_FEED) = ESP32C3_RWDT_FEED_NOW;
    TIKU_REG32(ESP32C3_RWDT_CONFIG0) = conf;
    TIKU_REG32(ESP32C3_RWDT_WPROTECT) = 0UL;
}

void tiku_esp32c3_start_guard(void) {
    /* Left set, this bit sends every later reset to download mode. */
    TIKU_REG32(ESP32C3_RTC_OPTION1) &= ~ESP32C3_RTC_FORCE_DOWNLOAD;
    if ((TIKU_REG32(ESP32C3_GPIO_STRAP) & ESP32C3_STRAP_FLASH_BOOT) == 0UL ||
        !TIKU_ESP32C3_START_GUARD) {
        return;
    }
    if (TIKU_REG32(ESP32C3_RTC_START_MARK) == START_UNPROVEN) {
        TIKU_REG32(ESP32C3_RTC_START_MARK) = 0UL;
        tiku_esp32c3_download_mode();
    }
    TIKU_REG32(ESP32C3_RTC_START_MARK) = START_UNPROVEN;
    rwdt_write(START_HOLD, ESP32C3_RWDT_EN | ESP32C3_RWDT_STG0_CORE_RESET |
                           ESP32C3_RWDT_RESET_LONG);
    start_guarded = 1U;
}

void tiku_esp32c3_start_proven(void) {
    if (start_guarded) {
        start_guarded = 0U;
        rwdt_write(0UL, 0UL);
        TIKU_REG32(ESP32C3_RTC_START_MARK) = 0UL;
    }
}

int tiku_esp32c3_start_guarded(void) {
    return start_guarded;
}

void tiku_esp32c3_download_mode(void) {
    /* The guard's watchdog runs on through a reset of the core and would
     * reset the chip every 8 s in download mode. */
    rwdt_write(0UL, 0UL);
    TIKU_REG32(ESP32C3_RTC_OPTION1) |= ESP32C3_RTC_FORCE_DOWNLOAD;
    ESP32C3_ROM_SOFTWARE_RESET();
    for (;;) {
    }
}
