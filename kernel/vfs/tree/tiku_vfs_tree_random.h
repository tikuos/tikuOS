/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_random.h - Expose hardware entropy through VFS character nodes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_VFS_TREE_RANDOM_H_
#define TIKU_VFS_TREE_RANDOM_H_

#include <kernel/vfs/tiku_vfs.h>

/**
 * @brief Read handler: one 32-bit word from the TRNG as eight hex digits.
 *
 * @param buf  Output buffer
 * @param max  Its size in bytes
 * @return Characters formatted, or TIKU_VFS_EIO when the TRNG has no word
 */
int tiku_vfs_random_text(char *buf, size_t max);

/** @brief Descriptor of a random node: raw bytes, at most 64 a call. */
extern const tiku_vfs_desc_t tiku_vfs_random_desc;

/** @brief Initializer for a random character node called @p name_. */
#define TIKU_VFS_RANDOM_NODE(name_) \
    { (name_), TIKU_VFS_FILE, tiku_vfs_random_text, NULL, NULL, 0, &tiku_vfs_random_desc }

#endif
