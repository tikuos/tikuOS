/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_process_resources.h - Named arena reservations and worker counters for registered processes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_PROCESS_RESOURCES_H
#define TIKU_PROCESS_RESOURCES_H
#include "tiku_process.h"
#include <kernel/memory/tiku_mem.h>
#include <kernel/threads/tiku_thread.h>

/** @brief A named reservation whose backing and capacity belong to an arena. */
typedef struct {
    const char *name;
    const tiku_arena_t *arena;
} tiku_process_reservation_t;

#if TIKU_PROCESS_MODULE_STATS
/** @brief Loaded segment sizes, package size on its medium and an owner's heap observations. */
typedef struct {
    uint32_t code, data, package, heap_capacity, heap_used, heap_peak;
    uint8_t stopping; /**< The supervisor requested shutdown and retains the worker. */
} tiku_process_module_stats_t;
#endif

/** @brief Static resources attached by the owner. Worker stacks can lie
 *  within a reservation and do not contribute again to its total. */
typedef struct tiku_process_resources {
    const tiku_process_reservation_t *reservations;
    size_t count;
    const tiku_thread_t *worker;
#if TIKU_PROCESS_MODULE_STATS
    /** Copy byte counts and shutdown status for the active instance on the kernel thread. */
    void (*module_stats)(const tiku_process_t *, tiku_process_module_stats_t *);
#endif
} tiku_process_resources_t;

#if TIKU_PROCESS_IMAGE_ENABLE
/** @brief Linked bytes resident in SRAM and PSRAM and stored in flash. */
typedef struct {
    uint32_t sram, psram, flash;
} tiku_process_image_bytes_t;

typedef struct {
    const tiku_process_t *process;
    tiku_process_image_bytes_t bytes;
} tiku_process_image_owner_t;

/** @brief Image builder supplies section totals and component footprints by process address. */
typedef struct {
    tiku_process_image_bytes_t total;
    tiku_process_image_owner_t owners[TIKU_PROCESS_MAX];
} tiku_process_image_t;

extern const tiku_process_image_t tiku_process_image;

/** @brief Return the linked component's footprint, or NULL for an unlisted process. */
const tiku_process_image_bytes_t *tiku_process_image_bytes(const tiku_process_t *process);
#endif

/** @brief Total capacity in active PSRAM arenas owned by this process. */
uint32_t tiku_process_psram_reserved(const tiku_process_t *process);

/** @brief Write the owned arena capacities and worker counters. Return the
 *  byte count, or -1 when the buffer cannot hold the complete report. */
int tiku_process_resources_read(const tiku_process_t *process, char *buf, size_t cap);
#endif
