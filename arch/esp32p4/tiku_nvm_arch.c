/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nvm_arch.c - P4 alternating flash mirrors for SRAM durable objects.
 *
 * Boot restores the newer valid 16 KiB mirror, up to this firmware's size,
 * or a zeroed image when both mirrors are blank.  A flush writes a changed
 * image to the other mirror, header word 0 last.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <hal/tiku_mem_hal.h>
#include <string.h>
#include "tiku_nvm_arch.h"
#include "tiku_flash_arch.h"
#include "tiku_mmap_arch.h"
#include "tiku_boot_arch.h"
#include "tiku_irq_arch.h"

extern uint8_t __uninit_start[], __uninit_end[];
#define MIRROR_BYTES (TIKU_P4_FLASH_MIRROR_A_END - TIKU_P4_FLASH_MIRROR_A_START)
#define PAYLOAD_BYTES (MIRROR_BYTES - TIKU_NVM_MIRROR_HDR_BYTES)
static uint8_t snapshot[PAYLOAD_BYTES];
static const uint32_t offsets[2] = {
    TIKU_P4_FLASH_MIRROR_A_START, TIKU_P4_FLASH_MIRROR_B_START
};
static int selected = -1, initialized, active, flushing;
static uint32_t generation, commits;
static tiku_nvm_restore_t restored = TIKU_NVM_RESTORE_CRC_FAIL;

#if defined(TIKU_BOARD_ESP32_P4X_FUNCTION_EV_BOARD)
/* The P4X runs its desktop from mapped PSRAM. The ECO7 ROM transfers flash
 * through internal SRAM while the foreground owns the flash interface. */
static uint32_t mirror[2][MIRROR_BYTES / 4];
/** @brief The ROM's flash routines need no preparation here; always 1. */
static int source_ready(void)
{
    return 1;
}
/** @brief Read mirror @p slot into its SRAM buffer and return that; NULL when
 *         the read failed. */
static const uint32_t *header(unsigned slot)
{
    return tiku_p4x_boot_read(offsets[slot], mirror[slot], sizeof mirror[slot]) ? NULL
                                                                                : mirror[slot];
}
/** @brief Mirror @p slot as it was last read, without a read of the flash,
 *         which takes milliseconds. */
static const uint32_t *last_read(unsigned slot) { return mirror[slot]; }

#define erase tiku_p4x_boot_erase
#define program tiku_p4x_boot_program
#else
/** @brief Whether the flash is mapped and answers with its JEDEC id. */
static int source_ready(void)
{
    return tiku_p4_mmap_ready() && tiku_p4_flash_jedec();
}
#define erase tiku_p4_flash_erase_sector
#define program tiku_p4_flash_program
/** @brief Return the cache-coherent mapped header for one mirror. */
static const uint32_t *header(unsigned slot)
{
    return (const uint32_t *)(uintptr_t)(TIKU_P4_FLASH_VIRTUAL + offsets[slot]);
}
/** @brief Mirror @p slot, as header() returns it. */
static const uint32_t *last_read(unsigned slot) { return header(slot); }

#endif

/** @brief The committed image in mirror @p slot and its length in *@p n; NULL
 *         and 0 when the mirror cannot be read or holds none. */
static const uint8_t *slot_image(unsigned slot, size_t *n)
{
    const uint32_t *h = header(slot);
    *n = 0;
    return h ? tiku_nvm_mirror_image(h, MIRROR_BYTES, n) : NULL;
}

/** @brief Whether the last reading of the selected mirror holds the @p size
 *         bytes in snapshot. */
static int unchanged(size_t size)
{
    size_t n, i;
    const uint8_t *old = selected < 0 ? NULL
        : tiku_nvm_mirror_image(last_read((unsigned)selected), MIRROR_BYTES, &n);

    if (!old || n != size) return 0;
    for (i = 0; i < size; i++) if (snapshot[i] != old[i]) return 0;
    return 1;
}

/** @brief Check the complete reservation, including an uncommitted payload. */
static int blank(unsigned slot)
{
    const uint8_t *p = (const uint8_t *)header(slot);
    unsigned i;
    if (!p)
        return 0;
    for (i = 0; i < MIRROR_BYTES; i++) if (p[i] != 255) return 0;
    return 1;
}

int tiku_p4_nvm_init(void)
{
    size_t live = (uintptr_t)__uninit_end - (uintptr_t)__uninit_start, n, i;
    const uint8_t *image;
    unsigned slot;
    uint32_t state;
    if (tiku_p4_in_isr() || !source_ready() || live > PAYLOAD_BYTES)
        return -1;
    state = TIKU_P4_IRQ_SAVE();
    if (initialized) { TIKU_P4_IRQ_RESTORE(state); return active ? 0 : -1; }
    initialized = 1;
    for (i = 0; i < live; i++) __uninit_start[i] = 0;
    for (slot = 0; slot < 2; slot++) {
        const uint32_t *h = header(slot);
        if (!h) {
            TIKU_P4_IRQ_RESTORE(state);
            return -1;
        }
        image = tiku_nvm_mirror_image(h, MIRROR_BYTES, &n);
        if (image && (selected < 0 ||
            (h[3] - generation != 0 && h[3] - generation < 0x80000000u))) {
            selected = (int)slot;
            generation = h[3];
        }
    }
    if (selected >= 0) {
        image = slot_image((unsigned)selected, &n);
        /* A saved image longer than this firmware's is restored up to the
         * live size; tiku_persist_move_boot() moves cells from the whole
         * saved image by key. */
        if (!image) {
            TIKU_P4_IRQ_RESTORE(state);
            return -1;
        }
        if (n > live) n = live;
        for (i = 0; i < n; i++) __uninit_start[i] = image[i];
        restored = TIKU_NVM_RESTORE_V2_OK;
        active = 1;
    } else if (blank(0) && blank(1)) {
        restored = TIKU_NVM_RESTORE_VIRGIN;
        active = 1;
    }
    TIKU_P4_IRQ_RESTORE(state);
    return active ? 0 : -1;
}

tiku_nvm_restore_t tiku_mem_arch_nvm_restore_status(void) { return restored; }
uint32_t tiku_p4_nvm_commits(void) { return commits; }

const uint8_t *tiku_mem_arch_durable(size_t *len)
{
    size_t n;
    const uint8_t *image = NULL;
    if (len) *len = 0;
    if (active && selected >= 0 && source_ready()) {
        image = slot_image((unsigned)selected, &n);
        if (image && len) *len = n;
    }
    return image;
}

uint8_t *tiku_mem_arch_durable_live(size_t *len)
{
    if (len) *len = active ? (uintptr_t)__uninit_end - (uintptr_t)__uninit_start : 0;
    return active ? __uninit_start : NULL;
}

void tiku_mem_arch_nvm_read(uint8_t *dst, const uint8_t *src,
                            tiku_mem_arch_size_t len)
{
    while (len--) *dst++ = *src++;
}

void tiku_mem_arch_nvm_write(uint8_t *dst, const uint8_t *src,
                             tiku_mem_arch_size_t len)
{
    while (len--) *dst++ = *src++;
}

int tiku_mem_arch_nvm_flush_status(void)
{
    size_t size = (uintptr_t)__uninit_end - (uintptr_t)__uninit_start, i, n;
    uint32_t state, at, part, h[4];
    unsigned target;
    const uint8_t *old;
    int result = -1;
    if (tiku_p4_in_isr() || !active || !source_ready() || size > PAYLOAD_BYTES)
        return -1;
    state = TIKU_P4_IRQ_SAVE();
    if (flushing) { TIKU_P4_IRQ_RESTORE(state); return -1; }
    flushing = 1;
    for (i = 0; i < size; i++) snapshot[i] = __uninit_start[i];
    TIKU_P4_IRQ_RESTORE(state);
    if (unchanged(size)) { result = 0; goto done; }
    /* The alternate slot is erased only while the selected one reads back
     * valid; a reading that failed before is made good here. */
    if (selected >= 0 && !tiku_mem_arch_durable(&n)) goto done;
    if (unchanged(size)) { result = 0; goto done; }
    target = selected == 0 ? 1 : 0;
    h[0] = TIKU_NVM_MIRROR_MAGIC_V2;
    h[1] = tiku_nvm_crc32(snapshot, size);
    h[2] = (uint32_t)size;
    h[3] = generation + 1;
    for (at = 0; at < MIRROR_BYTES; at += TIKU_P4_FLASH_SECTOR_SIZE)
        if (erase(offsets[target] + at))
            goto done;
    for (at = 0; at < size; at += part) {
        part = size - at > 4096 ? 4096 : (uint32_t)size - at;
        if (program(offsets[target] + TIKU_NVM_MIRROR_HDR_BYTES + at, snapshot + at, part))
            goto done;
    }
    if (program(offsets[target] + 4, h + 1, 12) || program(offsets[target], h, 4))
        goto done;
    old = slot_image(target, &n);
    if (!old || n != size)
        goto done;
    const uint32_t *verified = header(target);
    if (!verified || verified[3] != h[3])
        goto done;
    selected = (int)target;
    generation = h[3];
    commits++;
    result = 0;
done:
    state = TIKU_P4_IRQ_SAVE();
    flushing = 0;
    TIKU_P4_IRQ_RESTORE(state);
    return result;
}

void tiku_mem_arch_nvm_flush(void) { (void)tiku_mem_arch_nvm_flush_status(); }
