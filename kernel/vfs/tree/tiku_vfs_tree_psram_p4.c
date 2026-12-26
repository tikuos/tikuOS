/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_psram_p4.c - /sys/psram VFS nodes (ESP32-P4 PSRAM).
 *
 * Passive status of the PSRAM that boot attaches to the tier: state, verified
 * size, interface clock and the last completed initialization stage.  No
 * node is writable, and no read initializes the device.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_vfs_tree_psram.h"
#include <arch/esp32p4/tiku_psram_arch.h>
#include <kernel/memory/tiku_mem.h>
#include <stdio.h>

/** @brief Report whether the verified mapping still owns its allocator span. */
static int state_read(char *out, size_t size)
{
    const uint8_t *base;
    tiku_mem_stats_t stats;
    int attached = tiku_tier_span_stats(TIKU_MEM_PSRAM, 0, &base, &stats) == TIKU_MEM_OK &&
        (uintptr_t)base == TIKU_P4_PSRAM_BASE && stats.total_bytes == tiku_p4_psram_size();
    return snprintf(out, size, "%s\n", attached ? "up" :
                    tiku_p4_psram_size() ? "mapped" : "unavailable");
}
/** @brief Return verified capacity; reads never initialize the device. */
static int size_read(char *out, size_t size)
{
    return snprintf(out, size, "%lu\n", (unsigned long)tiku_p4_psram_size());
}
/** @brief Report the bus clock, which follows the CPU clock, or zero when
 *         not initialized. */
static int hz_read(char *out, size_t size)
{
    return snprintf(out, size, "%lu\n", (unsigned long)tiku_p4_psram_hz());
}
/** @brief Report the last completed initialization stage without hardware writes. */
static int stage_read(char *out, size_t size)
{
    return snprintf(out, size, "%u\n", tiku_p4_psram_stage());
}
static const tiku_vfs_desc_t state_desc = TIKU_VFS_DESC(
    TIKU_VFS_T_STR, TIKU_VFS_U_NONE, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t number_desc = TIKU_VFS_DESC(
    TIKU_VFS_T_U32, TIKU_VFS_U_NONE, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
const tiku_vfs_node_t tiku_vfs_tree_psram_children[] = {
    {"state", TIKU_VFS_FILE, state_read, NULL, NULL, 0, &state_desc},
    {"size", TIKU_VFS_FILE, size_read, NULL, NULL, 0, &number_desc},
    {"hz", TIKU_VFS_FILE, hz_read, NULL, NULL, 0, &number_desc},
    {"stage", TIKU_VFS_FILE, stage_read, NULL, NULL, 0, &number_desc}
};
_Static_assert(sizeof tiku_vfs_tree_psram_children / sizeof tiku_vfs_tree_psram_children[0]
               == TIKU_VFS_TREE_PSRAM_NCHILD, "P4 PSRAM child count");
