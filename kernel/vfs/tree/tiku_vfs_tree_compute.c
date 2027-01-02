/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_compute.c - /sys/compute VFS nodes over kernel/compute.
 *
 * provider names what auto mode uses, mode switches the calls to reference C
 * and back, and ops counts the calls each has run.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_vfs_tree_compute.h"
#include <kernel/compute/tiku_compute.h>
#include <stdio.h>
#include <string.h>

/** @brief Read handler for /sys/compute/mode: "auto" or "reference". */
static int compute_mode_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n",
                    tiku_compute_mode() == TIKU_COMPUTE_MODE_REFERENCE
                        ? "reference" : "auto");
}

/** @brief Write handler for /sys/compute/mode: "auto" or "reference", with or
 *         without a newline. */
static int compute_mode_write(const char *buf, size_t len)
{
    if (len != 0u && buf[len - 1u] == '\n') {
        len--;
    }
    if (len == 9u && memcmp(buf, "reference", 9) == 0) {
        tiku_compute_mode_set(TIKU_COMPUTE_MODE_REFERENCE);
        return 0;
    }
    if (len == 4u && memcmp(buf, "auto", 4) == 0) {
        tiku_compute_mode_set(TIKU_COMPUTE_MODE_AUTO);
        return 0;
    }
    return TIKU_VFS_EINVAL;
}

/** @brief Read handler for /sys/compute/ops: "vector=<n> reference=<n>". */
static int compute_ops_read(char *buf, size_t max)
{
    tiku_compute_stats_t s;

    tiku_compute_stats(&s);
    return snprintf(buf, max, "vector=%lu reference=%lu\n",
                    (unsigned long)s.vector, (unsigned long)s.reference);
}

/** @brief Read handler for /sys/compute/provider: what auto mode uses. */
static int compute_provider_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", tiku_compute_provider_name());
}

const tiku_vfs_node_t tiku_vfs_tree_compute_children[] = {
    { "mode",     TIKU_VFS_FILE, compute_mode_read, compute_mode_write,
      NULL, 0, NULL, NULL, TIKU_VFS_CAP_SYS },
    { "ops",      TIKU_VFS_FILE, compute_ops_read,      NULL, NULL, 0 },
    { "provider", TIKU_VFS_FILE, compute_provider_read, NULL, NULL, 0 },
};

_Static_assert(sizeof tiku_vfs_tree_compute_children /
                       sizeof tiku_vfs_tree_compute_children[0] ==
                   TIKU_VFS_TREE_COMPUTE_NCHILD,
               "TIKU_VFS_TREE_COMPUTE_NCHILD");
