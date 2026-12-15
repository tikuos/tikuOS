/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_region_arch.c - S31 internal SRAM classification.
 *
 * Lists the image window of internal SRAM as SRAM, with the durable image the
 * flash mirrors hold (.uninit) as NVM between its two parts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku.h"
#include <kernel/memory/tiku_mem.h>

extern uint8_t __uninit_start[], __uninit_end[];

static tiku_mem_region_t regions[3];
static tiku_mem_arch_size_t region_count;

const struct tiku_mem_region *
tiku_region_arch_get_table(tiku_mem_arch_size_t *count)
{
    if (region_count == 0u) {
        uintptr_t bank = (uintptr_t)TIKU_DEVICE_RAM_START;
        uintptr_t end = bank + TIKU_DEVICE_IMAGE_WINDOW_SIZE;
        uintptr_t start = (uintptr_t)__uninit_start, stop = (uintptr_t)__uninit_end;
        regions[region_count++] = (tiku_mem_region_t){(const uint8_t *)bank,
            (tiku_mem_arch_size_t)(start - bank), TIKU_MEM_REGION_SRAM};
        if (stop > start)
            regions[region_count++] = (tiku_mem_region_t){__uninit_start,
                (tiku_mem_arch_size_t)(stop - start), TIKU_MEM_REGION_NVM};
        regions[region_count++] = (tiku_mem_region_t){__uninit_end,
            (tiku_mem_arch_size_t)(end - stop), TIKU_MEM_REGION_SRAM};
    }
    if (count) *count = region_count;
    return regions;
}
