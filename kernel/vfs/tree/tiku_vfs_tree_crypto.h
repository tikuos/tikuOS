/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_crypto.h - /sys/crypto VFS nodes over kernel/crypto.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_VFS_TREE_CRYPTO_H_
#define TIKU_VFS_TREE_CRYPTO_H_

#include <kernel/vfs/tiku_vfs.h>

/** @brief Entry count of /sys/crypto; a _Static_assert beside the table
 *         checks it. */
#define TIKU_VFS_TREE_CRYPTO_NCHILD  5

/** @brief /sys/crypto children: algs, engine, mode, ops, power. */
extern const tiku_vfs_node_t tiku_vfs_tree_crypto_children[];

#endif /* TIKU_VFS_TREE_CRYPTO_H_ */
