/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_process_resources.c - Named arena reservations and worker counters for registered processes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_process_resources.h"
#include <kernel/vfs/tiku_vfs_text.h>
#include <stdio.h>

/*---------------------------------------------------------------------------*/
/* PRIVATE HELPERS                                                           */
/*---------------------------------------------------------------------------*/

/** @brief Printable name of @p tier, "unknown" for a value outside the enum. */
static const char *tier_name(tiku_mem_tier_t tier)
{
    static const char *const names[TIKU_MEM_TIER_COUNT] = {
        [TIKU_MEM_SRAM] = "SRAM", [TIKU_MEM_NVM] = "NVM",
        [TIKU_MEM_HIFRAM] = "HIFRAM", [TIKU_MEM_PSRAM] = "PSRAM"
    };
    if ((unsigned)tier < TIKU_MEM_TIER_COUNT && names[tier]) return names[tier];
    return "unknown";
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

#if TIKU_PROCESS_IMAGE_ENABLE
const tiku_process_image_bytes_t *tiku_process_image_bytes(const tiku_process_t *process)
{
    if (!process) return NULL;
    for (unsigned i = 0; i < TIKU_PROCESS_MAX; ++i) {
        if (tiku_process_image.owners[i].process == process)
            return &tiku_process_image.owners[i].bytes;
    }
    return NULL;
}
#endif

#if TIKU_PROCESS_MODULE_STATS
const char *tiku_process_reported_state(const tiku_process_t *process)
{
    const tiku_process_resources_t *resources = process->resources;
    if (resources && resources->module_stats) {
        tiku_process_module_stats_t stats = {0};
        resources->module_stats(process, &stats);
        if (stats.stopping) return "stopping";
    }
    return tiku_process_state_str(process->state);
}
#endif

uint32_t tiku_process_psram_reserved(const tiku_process_t *process)
{
    const tiku_process_resources_t *r = process ? process->resources : NULL;
    uint32_t sum = 0;
    for (size_t i = 0; r && i < r->count; ++i) {
        const tiku_arena_t *a = r->reservations[i].arena;
        if (a->active && a->tier == TIKU_MEM_PSRAM) sum += a->capacity;
    }
    return sum;
}

int tiku_process_resources_read(const tiku_process_t *process, char *buf, size_t cap)
{
    const tiku_process_resources_t *r = process ? process->resources : NULL;
    if (!buf || !cap || !process) return -1;
    size_t used = 0;
    buf[0] = 0;
#if TIKU_PROCESS_IMAGE_ENABLE
    const tiku_process_image_bytes_t *image = tiku_process_image_bytes(process);
    if (image) {
        int n = snprintf(buf, cap, "image SRAM=%lu PSRAM=%lu flash=%lu bytes\n",
                         (unsigned long)image->sram, (unsigned long)image->psram,
                         (unsigned long)image->flash);
        if (n < 0 || (size_t)n >= cap) return -1;
        used = (size_t)n;
    }
#endif
    for (size_t i = 0; r && i < r->count; ++i) {
        const tiku_arena_t *a = r->reservations[i].arena;
        if (!a->active) continue;
        int n = snprintf(buf + used, cap - used, "%s %s reserved=%lu bytes\n",
                         r->reservations[i].name, tier_name(a->tier),
                         (unsigned long)a->capacity);
        if (n < 0 || (size_t)n >= cap - used) return -1;
        used += (size_t)n;
    }
#if TIKU_PROCESS_MODULE_STATS
    if (r && r->module_stats) {
        tiku_process_module_stats_t m;
        r->module_stats(process, &m);
        int n = snprintf(buf + used, cap - used,
                         "module code=%lu data=%lu package=%lu bytes\n"
                         "heap used=%lu peak=%lu bytes\n",
                         (unsigned long)m.code, (unsigned long)m.data, (unsigned long)m.package,
                         (unsigned long)m.heap_used, (unsigned long)m.heap_peak);
        if (n < 0 || (size_t)n >= cap - used) return -1;
        used += (size_t)n;
    }
#endif
    for (unsigned i = 0; r && r->worker && i < tiku_thread_count(); ++i) {
        const tiku_thread_t *worker = tiku_thread_get(i);
        if (worker != r->worker) continue;
        char cycles[TIKU_VFS_U64_MAX];
        int n = snprintf(buf + used, cap - used,
                         "worker %u %s stack=%lu bytes switches=%u cycles=%s\n",
                         i, worker->name ? worker->name : "(unnamed)",
                         (unsigned long)worker->stack_size,
                         (unsigned)tiku_thread_switches(worker),
                         tiku_vfs_u64(cycles, tiku_thread_cycles(worker)));
        if (n < 0 || (size_t)n >= cap - used) return -1;
        used += (size_t)n;
        break;
    }
    return (int)used;
}
