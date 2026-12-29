/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree.h - system VFS tree.
 *
 * Builds and initialises the root tree with /sys, /dev, /proc and /data.  The
 * node handlers live in the per-subtree modules under kernel/vfs/tree/; this is
 * the only header the rest of the system needs to bring the whole tree up.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_VFS_TREE_H_
#define TIKU_VFS_TREE_H_

#include "tiku_vfs.h"

/** @brief /sys/peer and /mnt, mounted by a build with the board's peers. */
#if (TIKU_PEER_ENABLE + 0)
#define TIKU_VFS_BOOT_PEER_NODES 2u
#else
#define TIKU_VFS_BOOT_PEER_NODES 0u
#endif

/** @brief /mailbox, mounted by a build with the shared FRAM mailbox. */
#if (TIKU_MAILBOX_ENABLE + 0)
#define TIKU_VFS_BOOT_MAILBOX_NODES 1u
#else
#define TIKU_VFS_BOOT_MAILBOX_NODES 0u
#endif

/** @brief Most subtrees a tree config mounts under "/", "/sys" or "/dev". */
#if (TIKU_IPC_ENABLE + 0)
#define TIKU_VFS_BOOT_NODES_MAX (6u + TIKU_VFS_BOOT_PEER_NODES + \
    TIKU_VFS_BOOT_MAILBOX_NODES + \
    TIKU_VFS_AUDIO_MOUNTS + 2u * (TIKU_SD_FAT_ENABLE + TIKU_MEDIA_FS_ENABLE))
#else
#define TIKU_VFS_BOOT_NODES_MAX (5u + TIKU_VFS_BOOT_MAILBOX_NODES + \
    TIKU_VFS_AUDIO_MOUNTS + 2u * (TIKU_SD_FAT_ENABLE + TIKU_MEDIA_FS_ENABLE))
#endif
/** @brief Most static children a tree config places under /data. */
#define TIKU_VFS_DATA_CHILDREN_MAX 1u

/** @brief Optional subtree attached under "/", "/sys" or "/dev" at boot. */
typedef struct {
    const char *parent;            /**< "/", "/sys" or "/dev"              */
    const tiku_vfs_node_t *node;   /**< subtree root, its name free there  */
} tiku_vfs_boot_node_t;

/**
 * @brief The optional providers tiku_vfs_tree_init() adds to the core tree.
 * @note Provider nodes and child tables must outlive the published tree.
 */
typedef struct {
    const tiku_vfs_node_t *data_children;  /**< static /data children,
                                                listed before its files  */
    uint8_t data_child_count;              /**< entries in data_children */
    const tiku_vfs_boot_node_t *nodes;     /**< subtrees to mount        */
    uint8_t node_count;                    /**< entries in nodes         */
} tiku_vfs_tree_config_t;

/**
 * @brief Assemble the core tree and optional providers; NULL means core only.
 * Subtree hardware initialization runs once. Later calls rebuild the namespace.
 * @return OK or a VFS error; on failure no root or mounts remain published.
 * @note Call after hardware and process initialization, with dispatch stopped.
 */
int tiku_vfs_tree_init(const tiku_vfs_tree_config_t *config);

#endif /* TIKU_VFS_TREE_H_ */
