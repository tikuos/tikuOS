/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sd_volume.h - Sector reads from the FAT32 volume of a removable SD card.
 *
 * The card stays identified between calls while the SDMMC controller serves
 * the radio. Every call belongs to the scheduler context, except
 * tiku_sd_volume_generation().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_SD_VOLUME_H_
#define TIKU_SD_VOLUME_H_

#include <stdint.h>

/** @brief Sectors one read transfers at most. */
#define TIKU_SD_VOLUME_READ_MAX 8u

/** @brief Interval between looks at the slot, in milliseconds. */
#ifndef TIKU_SD_VOLUME_LOOK_MS
#define TIKU_SD_VOLUME_LOOK_MS 3000u
#endif

/** @brief Card clock in hertz: 400 kHz through 20 MHz. */
#ifndef TIKU_SD_VOLUME_HZ
#define TIKU_SD_VOLUME_HZ 20000000u
#endif

/** @brief Result of a read. BUSY transferred nothing and permits a retry. */
typedef enum {
    TIKU_SD_VOLUME_OK = 0,
    TIKU_SD_VOLUME_BUSY = 1,
    TIKU_SD_VOLUME_NONE = -1,   /**< no volume is held */
    TIKU_SD_VOLUME_INVALID = -2, /**< the sectors lie outside the volume */
    TIKU_SD_VOLUME_IO = -3      /**< the transfer failed; the volume is given up */
} tiku_sd_volume_result_t;

/**
 * @brief Look at the slot once the interval since the last look has passed.
 *
 * Without a volume a look identifies the card and takes its first FAT32
 * volume. With one it asks the card for its status, and gives the volume up
 * when the card does not answer.
 *
 * @return Nonzero while a volume is held
 */
int tiku_sd_volume_poll(void);

/**
 * @brief Read @p count sectors, one through TIKU_SD_VOLUME_READ_MAX, from
 *        sector @p lba of the volume.
 */
tiku_sd_volume_result_t tiku_sd_volume_read(uint32_t lba, uint32_t count, void *data);

/** @brief Give the volume up and turn the card off. Nonzero when the
 *  controller is busy: the card stays on until a later call. */
int tiku_sd_volume_close(void);

/**
 * @brief Number of the volume held, from any thread; zero for none.
 * @note Each volume taken has a new number, the same card put back included.
 */
uint32_t tiku_sd_volume_generation(void);

#endif /* TIKU_SD_VOLUME_H_ */
