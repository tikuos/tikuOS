/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_random.h - Random bytes through VFS character nodes.
 *
 * They come from the crypto service where the build has it, and otherwise
 * from the entropy source TIKU_VFS_TRNG_HEADER names.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_VFS_TREE_RANDOM_H_
#define TIKU_VFS_TREE_RANDOM_H_

#include <kernel/vfs/tiku_vfs.h>

/** @brief 1 when the build has a source for the nodes below. */
#if (TIKU_CRYPTO_ENABLE + 0) || defined(TIKU_VFS_TRNG_HEADER)
#define TIKU_VFS_HAS_RANDOM 1
#else
#define TIKU_VFS_HAS_RANDOM 0
#endif

/**
 * @brief Read handler: one random 32-bit word as eight hex digits.
 *
 * @param buf  Output buffer
 * @param max  Its size in bytes
 * @return Characters formatted, or TIKU_VFS_EIO when there is no word
 */
int tiku_vfs_random_text(char *buf, size_t max);

/** @brief Descriptor of a random node: raw bytes, at most 64 a call. */
extern const tiku_vfs_desc_t tiku_vfs_random_desc;

/** @brief Initializer for a random character node called @p name_. */
#define TIKU_VFS_RANDOM_NODE(name_) \
    { (name_), TIKU_VFS_FILE, tiku_vfs_random_text, NULL, NULL, 0, &tiku_vfs_random_desc }

#endif
