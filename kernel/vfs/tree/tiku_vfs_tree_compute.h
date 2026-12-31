/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_compute.h - /sys/compute VFS nodes over kernel/compute.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_VFS_TREE_COMPUTE_H_
#define TIKU_VFS_TREE_COMPUTE_H_

#include <kernel/vfs/tiku_vfs.h>

/** @brief Entry count of /sys/compute; a _Static_assert beside the table
 *         checks it. */
#define TIKU_VFS_TREE_COMPUTE_NCHILD  3

/** @brief /sys/compute children: mode, ops, provider. */
extern const tiku_vfs_node_t tiku_vfs_tree_compute_children[];

#endif /* TIKU_VFS_TREE_COMPUTE_H_ */
