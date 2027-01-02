/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_flash_arch.c - ESP32-C3 in-package flash over the ROM's routines.
 *
 * Erase and program go through SPI1 with the cache suspended, then the bytes
 * they touched are invalidated so the next read sees them.  A source in
 * flash, unreadable meanwhile, is copied to SRAM a piece at a time first.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tiku_flash_arch.h"
#include "tiku_irq_arch.h"
#include "tiku_esp32c3_regs.h"
#include "kernel/memory/tiku_nvm_meter.h"
#include "kernel/memory/tiku_nvm_media.h"

#define ROM_OK          0
#define CMD_READ_ID     0x9FU

/* Words staged for a source that is not word-aligned: the ROM loads whole
 * words. */
#define STAGE_WORDS     16U

/* Bytes of a source outside SRAM copied to SRAM at a time, with the cache
 * on, before each program: flash does not answer while the cache is
 * suspended. */
#define PIECE_BYTES     256U

static uint8_t  flash_up;
static uint32_t flash_id;
static uint32_t flash_stage[STAGE_WORDS];
static uint32_t flash_piece[PIECE_BYTES / 4U];

/** @brief The window address of flash offset @p addr. */
static uintptr_t window(uint32_t addr) {
    return TIKU_FLASH_MMAP_BASE + addr;
}

/** @brief Whether [addr, addr + len) lies inside the part. */
static int in_part(uint32_t addr, uint32_t len) {
    return addr <= TIKU_FLASH_SIZE_BYTES && len <= TIKU_FLASH_SIZE_BYTES - addr;
}

/** @brief The part's three identity bytes, by the controller's own command. */
static uint32_t flash_read_id(void) {
    TIKU_REG32(ESP32C3_SPI1_W0) = 0UL;
    TIKU_REG32(ESP32C3_SPI1_CMD) = ESP32C3_SPI1_READ_ID;
    for (unsigned spins = 10000U; spins > 0U; spins--) {
        if (TIKU_REG32(ESP32C3_SPI1_CMD) == 0UL) {
            return TIKU_REG32(ESP32C3_SPI1_W0) & 0xFFFFFFUL;
        }
    }
    return 0UL;
}

tiku_flash_err_t tiku_flash_init(void) {
    uint32_t rom_word = 0UL;

    flash_up = 0U;
    /* The pins of the flash in the package (ishspi 0), legacy mode off. */
    ESP32C3_ROM_FLASH_ATTACH(0UL, 0);
    if (ESP32C3_ROM_FLASH_CONFIG(0UL, TIKU_FLASH_SIZE_BYTES,
                                 TIKU_FLASH_BLOCK_SIZE, TIKU_FLASH_SECTOR_SIZE,
                                 TIKU_FLASH_PAGE_SIZE, 0xFFFFUL) != ROM_OK) {
        return TIKU_FLASH_ERR_IO;
    }
    if (ESP32C3_ROM_FLASH_UNLOCK() != ROM_OK) {
        return TIKU_FLASH_ERR_IO;
    }
    flash_id = flash_read_id();

    /* The cache clocked, reset and on with an empty table: after a load
     * through download mode it is none of these.  Then the whole part,
     * one-to-one, in 64 KB pages, and both of the cache's buses: code and
     * data reads share the table. */
    ESP32C3_ROM_CACHE_BOOT_INIT();
    if (ESP32C3_ROM_MMU_SET(0UL, TIKU_FLASH_MMAP_BASE, 0UL, 64UL,
                            TIKU_FLASH_SIZE_BYTES / 0x10000UL, 0UL) != 0) {
        return TIKU_FLASH_ERR_IO;
    }
    TIKU_REG32(ESP32C3_ICACHE_CTRL1) &= ~ESP32C3_ICACHE_SHUT_BOTH;
    ESP32C3_ROM_CACHE_INVAL_ALL();

    /* A read of offset 0 through the window must match the ROM's read. */
    if (ESP32C3_ROM_FLASH_READ(0UL, &rom_word, 4) != ROM_OK ||
        rom_word != *(volatile const uint32_t *)(uintptr_t)window(0UL)) {
        return TIKU_FLASH_ERR_IO;
    }
    flash_up = 1U;
    return TIKU_FLASH_OK;
}

int tiku_flash_ready(void) {
    return flash_up;
}

uint32_t tiku_flash_jedec_id(void) {
    return flash_id;
}

const uint8_t *tiku_flash_map(uint32_t addr) {
    if (!flash_up || addr >= TIKU_FLASH_SIZE_BYTES) {
        return NULL;
    }
    return (const uint8_t *)(uintptr_t)window(addr);
}

tiku_flash_err_t tiku_flash_read(uint32_t addr, void *buf, uint32_t len) {
    if (!flash_up) {
        return TIKU_FLASH_ERR_DOWN;
    }
    if (buf == NULL || !in_part(addr, len)) {
        return TIKU_FLASH_ERR_PARAM;
    }
    memcpy(buf, (const void *)(uintptr_t)window(addr), len);
    return TIKU_FLASH_OK;
}

/**
 * @brief Hold the lines that may not run while the cache is suspended.
 *
 * Those are the handlers whose code is in flash, and the thread switch,
 * which could resume a thread running there.
 *
 * @return The lines held, for tiku_esp32c3_irq_release()
 */
static uint32_t flash_quiet(void) {
    return tiku_esp32c3_irq_hold(tiku_esp32c3_irq_flash_lines() |
                                  (1UL << TIKU_ESP32C3_LINE_SWITCH));
}

/** @brief tiku_flash_erase_sector() without the meter. */
static tiku_flash_err_t flash_erase_raw(uint32_t addr) {
    uint32_t sector = addr / TIKU_FLASH_SECTOR_SIZE;
    uint32_t autoload, held;
    int rc;

    if (!flash_up) {
        return TIKU_FLASH_ERR_DOWN;
    }
    if (addr >= TIKU_FLASH_SIZE_BYTES) {
        return TIKU_FLASH_ERR_PARAM;
    }
    held = flash_quiet();
    autoload = ESP32C3_ROM_CACHE_SUSPEND();
    rc = ESP32C3_ROM_FLASH_ERASE(sector);
    ESP32C3_ROM_CACHE_RESUME(autoload);
    ESP32C3_ROM_CACHE_INVAL(window(sector * TIKU_FLASH_SECTOR_SIZE),
                            TIKU_FLASH_SECTOR_SIZE);
    tiku_esp32c3_irq_release(held);
    return rc == ROM_OK ? TIKU_FLASH_OK : TIKU_FLASH_ERR_IO;
}

tiku_flash_err_t tiku_flash_erase_sector(uint32_t addr) {
    tiku_nvm_mark_t t0 = tiku_nvm_meter_begin();
    tiku_flash_err_t rc = flash_erase_raw(addr);

    if (rc == TIKU_FLASH_OK) {
        tiku_nvm_meter_end(t0, 0u, 0u, 1u);
    }
    return rc;
}

/**
 * @brief Program whole words at a word-aligned address.
 *
 * A source that is not word-aligned is copied through flash_stage first.
 */
static int program_words(uint32_t addr, const uint8_t *src, uint32_t len) {
    if (((uintptr_t)src & 3U) == 0U) {
        return ESP32C3_ROM_FLASH_WRITE(addr, (const uint32_t *)(const void *)src,
                                        (int32_t)len);
    }
    while (len > 0UL) {
        uint32_t n = (len > sizeof flash_stage) ? (uint32_t)sizeof flash_stage
                                                : len;

        memcpy(flash_stage, src, n);
        if (ESP32C3_ROM_FLASH_WRITE(addr, flash_stage, (int32_t)n) != ROM_OK) {
            return -1;
        }
        addr += n;
        src  += n;
        len  -= n;
    }
    return ROM_OK;
}

/** @brief Whether [p, p + len) lies in SRAM, which the ROM's routines can
 *         read with the cache suspended. */
static int in_sram(const void *p, uint32_t len) {
    uintptr_t a = (uintptr_t)p;

    return a >= ESP32C3_SRAM_BASE && a < ESP32C3_SRAM_END &&
           len <= ESP32C3_SRAM_END - a;
}

static tiku_flash_err_t flash_program_raw(uint32_t addr, const void *buf,
                                          uint32_t len);

/**
 * @brief Program from a source outside SRAM, such as constants in flash.
 *
 * Each piece is copied to flash_piece with the cache on, then programmed as
 * an SRAM source.
 *
 * @return TIKU_FLASH_OK, or the first piece's error with the pieces before it
 *         programmed
 */
static tiku_flash_err_t program_pieces(uint32_t addr, const uint8_t *s,
                                       uint32_t len) {
    while (len > 0UL) {
        uint32_t n = len > PIECE_BYTES ? PIECE_BYTES : len;
        tiku_flash_err_t rc;

        memcpy(flash_piece, s, n);
        rc = flash_program_raw(addr, flash_piece, n);
        if (rc != TIKU_FLASH_OK) {
            return rc;
        }
        addr += n;
        s    += n;
        len  -= n;
    }
    return TIKU_FLASH_OK;
}

/** @brief tiku_flash_program() without the meter. */
static tiku_flash_err_t flash_program_raw(uint32_t addr, const void *buf,
                                          uint32_t len) {
    const uint8_t *s = (const uint8_t *)buf;
    uint32_t start = addr, total = len;
    uint32_t autoload, held;
    int rc = ROM_OK;

    if (!flash_up) {
        return TIKU_FLASH_ERR_DOWN;
    }
    if (buf == NULL || !in_part(addr, len)) {
        return TIKU_FLASH_ERR_PARAM;
    }
    if (!in_sram(buf, len)) {
        return program_pieces(addr, s, len);
    }
    held = flash_quiet();
    autoload = ESP32C3_ROM_CACHE_SUSPEND();
    while (len > 0UL && rc == ROM_OK) {
        uint32_t off = addr & 3UL;

        if (off == 0UL && len >= 4UL) {
            uint32_t n = len & ~3UL;

            rc = program_words(addr, s, n);
            addr += n;
            s    += n;
            len  -= n;
        } else {
            /* A partial word: ones elsewhere leave its other bytes as they
             * are, since programming can only clear bits. */
            uint32_t n = 4UL - off;
            uint8_t w[4] = {0xFFU, 0xFFU, 0xFFU, 0xFFU};

            if (n > len) {
                n = len;
            }
            memcpy(&w[off], s, n);
            memcpy(&flash_stage[0], w, 4U);
            rc = ESP32C3_ROM_FLASH_WRITE(addr - off, flash_stage, 4);
            addr += n;
            s    += n;
            len  -= n;
        }
    }
    ESP32C3_ROM_CACHE_RESUME(autoload);
    ESP32C3_ROM_CACHE_INVAL(window(start & ~3UL),
                            ((start & 3UL) + total + 3UL) & ~3UL);
    tiku_esp32c3_irq_release(held);
    return rc == ROM_OK ? TIKU_FLASH_OK : TIKU_FLASH_ERR_IO;
}

tiku_flash_err_t tiku_flash_program(uint32_t addr, const void *buf, uint32_t len) {
    tiku_nvm_mark_t t0 = tiku_nvm_meter_begin();
    tiku_flash_err_t rc = flash_program_raw(addr, buf, len);

    if (rc == TIKU_FLASH_OK) {
        tiku_nvm_meter_end(t0, len, tiku_nvm_units(addr, len, TIKU_NVM_MEDIA_UNIT),
                           0u);
    }
    return rc;
}
