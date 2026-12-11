/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nvm_nor_ra8p1.c - Mapped NOR region and its sector redo record.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_xflash_arch.h"
#include <kernel/memory/tiku_nvm_mirror.h>
#include <kernel/memory/tiku_nvm_meter.h>
#include <kernel/memory/tiku_nvm_region.h>
#include <kernel/cpu/tiku_watchdog.h>
#include <string.h>

#define SECTOR       TIKU_RA8P1_XFLASH_SECTOR
#define REGION_START 0x00400000u
#define DESKTOP_LOAD 0x03c00000u
#define REDO_DATA    (DESKTOP_LOAD - 2u * SECTOR)
#define REDO_HEADER  (DESKTOP_LOAD - SECTOR)
#define REDO_MAGIC   0x524e3852u
#define PROGRAM_UNIT 64u

typedef struct {
    uint32_t magic;
    uint32_t address;
    uint32_t crc;
    uint32_t check;
} redo_header_t;

static uint64_t sector_buffer[SECTOR / sizeof(uint64_t)];
static unsigned initialized, online, writing;

/** @brief Return the SPI-mapped read address for a flash offset. */
static const uint8_t *mapped(uint32_t offset)
{
    return (const uint8_t *)(TIKU_RA8P1_XFLASH_ADDR + offset);
}

/** @brief Erase a sector and verify every byte reached the erased state. */
static int erase(uint32_t address)
{
    tiku_nvm_mark_t mark = tiku_nvm_meter_begin();
    int rc = tiku_ra8p1_xflash_erase_sector(address);
    tiku_nvm_meter_end(mark, 0, 0, 1);
    if (rc || tiku_ra8p1_xflash_refresh()) return -1;
    const uint8_t *p = mapped(address);
    for (size_t i = 0; i < SECTOR; i++) {
        if (p[i] != 0xffu) return -1;
    }
    tiku_watchdog_kick();
    return 0;
}

/** @brief Meter one short program of the redo record. */
static int stamp(uint32_t address, const void *src, uint8_t bytes)
{
    tiku_nvm_mark_t mark = tiku_nvm_meter_begin();
    int rc = tiku_ra8p1_xflash_program(address, src, bytes);
    tiku_nvm_meter_end(mark, bytes, 1, 0);
    return rc;
}

/** @brief Replace a sector from the aligned buffer and verify the result. */
static int replace(uint32_t address)
{
    const uint8_t *image = (const uint8_t *)sector_buffer;
    size_t first = 0, end = SECTOR;

    if (erase(address)) return -1;
    while (first < end && image[first] == 0xffu) first++;
    while (end > first && image[end - 1u] == 0xffu) end--;
    if (first < end) {
        first &= ~(size_t)(PROGRAM_UNIT - 1u);
        end = (end + PROGRAM_UNIT - 1u) & ~(size_t)(PROGRAM_UNIT - 1u);
        tiku_nvm_mark_t mark = tiku_nvm_meter_begin();
        int rc = tiku_ra8p1_xflash_write(address + first, image + first, end - first);
        tiku_nvm_meter_end(mark, end - first, (end - first) / PROGRAM_UNIT, 0);
        if (rc || tiku_ra8p1_xflash_refresh()) return -1;
    }
    tiku_watchdog_kick();
    return memcmp(mapped(address), image, SECTOR) ? -1 : 0;
}

/** @brief Replay a published sector image after an interrupted target write. */
static int recover(void)
{
    redo_header_t header;
    memcpy(&header, mapped(REDO_HEADER), sizeof header);
    if (header.magic != REDO_MAGIC) return 0;
    if (header.address < REGION_START || header.address >= REDO_DATA ||
        header.address % SECTOR ||
        header.check != tiku_nvm_crc32(&header.address, 2u * sizeof(uint32_t))) {
        return -1;
    }
    memcpy(sector_buffer, mapped(REDO_DATA), SECTOR);
    if (header.crc != tiku_nvm_crc32(sector_buffer, SECTOR)) return -1;
    return memcmp(mapped(header.address), sector_buffer, SECTOR)
        ? replace(header.address) : 0;
}

/** @brief Commit the redo image before changing the target sector. */
static int commit(uint32_t address)
{
    redo_header_t header = {
        .magic = REDO_MAGIC,
        .address = address,
        .crc = tiku_nvm_crc32(sector_buffer, SECTOR),
    };
    header.check = tiku_nvm_crc32(&header.address, 2u * sizeof(uint32_t));

    /* Keep the most recent redo image until its header is erased. A cut
     * while recycling the header can replay the same committed bytes. */
    if (erase(REDO_HEADER) || replace(REDO_DATA) ||
        stamp(REDO_HEADER + 4u, &header.address, 8u) ||
        stamp(REDO_HEADER + 12u, &header.check, 4u) ||
        tiku_ra8p1_xflash_refresh() ||
        memcmp(mapped(REDO_HEADER) + 4u, (const uint8_t *)&header + 4u,
               sizeof header - 4u) ||
        stamp(REDO_HEADER, &header.magic, 4u) ||
        tiku_ra8p1_xflash_refresh() ||
        memcmp(mapped(REDO_HEADER), &header, sizeof header)) {
        return -1;
    }
    return replace(address);
}

/** @brief Update the addressed sectors, preserving bytes outside the write. */
static int region_write(tiku_nvm_backend_t *be, size_t off,
                        const void *data, size_t len)
{
    const uint8_t *src = data;
    uintptr_t source = (uintptr_t)src;
    uintptr_t base = (uintptr_t)be->base;
    if (!online || writing || off > be->size || len > be->size - off ||
        (len && !src) || len > UINTPTR_MAX - source) {
        return -1;
    }
    if (!len) return 0;
    if (source < base + be->size && source + len > base) return -1;

    writing = 1;
    while (len) {
        uint32_t address = REGION_START + (off & ~(size_t)(SECTOR - 1u));
        size_t within = off % SECTOR;
        size_t count = len < SECTOR - within ? len : SECTOR - within;
        if (memcmp(mapped(address) + within, src, count)) {
            memcpy(sector_buffer, mapped(address), SECTOR);
            memcpy((uint8_t *)sector_buffer + within, src, count);
            if (commit(address)) {
                online = 0;
                break;
            }
        }
        off += count;
        src += count;
        len -= count;
    }
    writing = 0;
    return online ? 0 : -1;
}

const tiku_nvm_backend_t *tiku_nvm_backend_get(void)
{
    static tiku_nvm_backend_t region = {
        .base = (uint8_t *)(TIKU_RA8P1_XFLASH_ADDR + REGION_START),
        .size = REDO_DATA - REGION_START,
        .write = region_write,
    };
    if (!initialized) {
        uint8_t id[3];
        initialized = 1;
        online = !tiku_ra8p1_xflash_read_id(id) &&
            id[0] == TIKU_RA8P1_XFLASH_ID0 && id[1] == TIKU_RA8P1_XFLASH_ID1 &&
            id[2] == TIKU_RA8P1_XFLASH_ID2 &&
            !tiku_ra8p1_xflash_spi_clock(1) && !tiku_ra8p1_xflash_mmap_enable() &&
            !recover();
    }
    return online ? &region : NULL;
}
