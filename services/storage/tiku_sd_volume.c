/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sd_volume.c - Card discovery and sector reads between radio transfers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_sd_volume.h"
#include <arch/esp32p4/tiku_sdcard_arch.h>
#include <kernel/fs/tiku_media_probe.h>
#include <kernel/timers/tiku_clock.h>

static tiku_p4_sdcard_t card;
static uint32_t first, sectors;          /* the volume, in card sectors */
static uint32_t held, taken;             /* its number, and the last one given */
static tiku_clock_time_t looked_at;
static uint8_t looked, opened;           /* opened: the driver holds the card */
static uint8_t empty;                    /* the card has no FAT32 volume */

/*---------------------------------------------------------------------------*/
/* THE CARD                                                                  */
/*---------------------------------------------------------------------------*/

/** @brief Give the volume up and close the card; -1 when the controller is
 *  busy, and the next look closes it. */
static int drop(void)
{
    __atomic_store_n(&held, 0u, __ATOMIC_RELEASE);
    empty = 0;
    if (opened && tiku_p4_sdcard_close() != TIKU_IPC_OK) {
        return -1;
    }
    opened = 0;
    return 0;
}

/** @brief Select the widest bus and fastest clock the card takes. */
static int speed_up(void)
{
    int width = tiku_p4_sdcard_width(&card, 4);

    if (width != TIKU_IPC_OK && width != TIKU_IPC_UNSUPPORTED) {
        return -1;
    }
    return tiku_p4_sdcard_clock(&card, TIKU_SD_VOLUME_HZ);
}

/**
 * @brief Find the first FAT32 volume that 32-bit sector numbers reach.
 * @return 1 when found, 0 for a card without one, -1 when it does not read
 */
static int find_volume(void)
{
    tiku_media_probe_t media;
    tiku_media_result_t result =
        tiku_media_probe(&media, card.sectors, tiku_p4_sdcard_read, &card);

    if (result != TIKU_MEDIA_OK) {
        return result == TIKU_MEDIA_IO ? -1 : 0;
    }
    for (unsigned i = 0; i < media.count; i++) {
        const tiku_media_partition_t *p = &media.parts[i];

        if (p->fs == TIKU_MEDIA_FAT32 && p->geometry_valid && p->volume_sectors &&
            p->first + p->volume_sectors <= UINT32_MAX) {
            first = (uint32_t)p->first;
            sectors = (uint32_t)p->volume_sectors;
            return 1;
        }
    }
    return 0;
}

/** @brief Identify the card in the slot and take its volume. A card without
 *  one stays with the driver, so that later looks only check on it. */
static void take(void)
{
    tiku_ipc_err_t result;
    int found;

    if (drop() != 0) {
        return;
    }
    result = tiku_p4_sdcard_open(&card);
    if (result == TIKU_IPC_BUSY) {
        looked = 0;     /* the next poll looks again */
        return;
    }
    opened = 1;
    if (result != TIKU_IPC_OK || speed_up() != 0 || (found = find_volume()) < 0 ||
        tiku_p4_sdcard_park() != TIKU_IPC_OK) {
        (void)drop();
        return;
    }
    if (!found) {
        empty = 1;
        return;
    }
    if (++taken == 0u) {
        taken = 1;
    }
    __atomic_store_n(&held, taken, __ATOMIC_RELEASE);
}

/** @brief Ask the card for its status; one that is gone, or was powered off,
 *  does not answer at its address. */
static void check(void)
{
    tiku_ipc_err_t result = tiku_p4_sdcard_resume(&card);

    if (result == TIKU_IPC_BUSY) {
        return;
    }
    if (result != TIKU_IPC_OK || tiku_p4_sdcard_sync(&card) != 0 ||
        tiku_p4_sdcard_park() != TIKU_IPC_OK) {
        (void)drop();
    }
}

/*---------------------------------------------------------------------------*/
/* THE VOLUME                                                                */
/*---------------------------------------------------------------------------*/

int tiku_sd_volume_poll(void)
{
    tiku_clock_time_t now = tiku_clock_time();

    if (!looked || (tiku_clock_time_t)(now - looked_at) >=
                       TIKU_CLOCK_MS_TO_TICKS(TIKU_SD_VOLUME_LOOK_MS)) {
        looked = 1;
        looked_at = now;
        if (held || empty) {
            check();
        } else {
            take();
        }
    }
    return held != 0u;
}

tiku_sd_volume_result_t tiku_sd_volume_read(uint32_t lba, uint32_t count, void *data)
{
    tiku_ipc_err_t result;

    if (!held) {
        return TIKU_SD_VOLUME_NONE;
    }
    if (!data || !count || count > TIKU_SD_VOLUME_READ_MAX || lba >= sectors ||
        count > sectors - lba) {
        return TIKU_SD_VOLUME_INVALID;
    }
    result = tiku_p4_sdcard_resume(&card);
    if (result == TIKU_IPC_BUSY) {
        return TIKU_SD_VOLUME_BUSY;
    }
    if (result != TIKU_IPC_OK || tiku_p4_sdcard_blocks(&card, 0, first + lba, count, data) != 0 ||
        tiku_p4_sdcard_park() != TIKU_IPC_OK) {
        (void)drop();
        looked = 0;
        return TIKU_SD_VOLUME_IO;
    }
    return TIKU_SD_VOLUME_OK;
}

int tiku_sd_volume_close(void)
{
    return drop();
}

uint32_t tiku_sd_volume_generation(void)
{
    return __atomic_load_n(&held, __ATOMIC_ACQUIRE);
}
