/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_boot_vfs.c - firmware namespace assembly.
 *
 * tiku_boot_vfs_init() assembles the VFS tree at boot from the core subtrees
 * and the providers the build includes; tiku_boot_vfs_restore() assembles it
 * again after a diagnostic has replaced the root, and remounts the drivers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku.h"
#include "tiku_boot_vfs.h"
#include <kernel/vfs/tiku_vfs_tree.h>
#include <kernel/drivers/tiku_drv_registry.h>
#ifdef TIKU_APPLICATION_HEADER
#include TIKU_APPLICATION_HEADER
#endif
#if (TIKU_IPC_ENABLE + 0)
#include <kernel/vfs/tree/tiku_vfs_tree_ipc.h>
#if (TIKU_PEER_ENABLE + 0)
#include <services/peer/tiku_peer_vfs.h>
#include <services/peer/tiku_peer_mount.h>
#endif
#endif
#if (TIKU_MAILBOX_ENABLE + 0)
#include <services/mailbox/tiku_mailbox_vfs.h>
#endif
#if TIKU_SHELL_ENABLE
#include <shell/tiku_shell_vfs.h>
#endif
#if TIKU_INIT_ENABLE
#include <services/init/tiku_init_vfs.h>
#endif
#if TIKU_MCP_ENABLE
#include <services/tinymcp/tiku_mcp_vfs.h>
#endif
#if TIKU_SHELL_ENABLE && TIKU_SHELL_CMD_BASIC
#include <basic/tiku_basic_vfs.h>
#endif
#if TIKU_SD_FAT_ENABLE
#include <services/storage/tiku_sd_vfs.h>
#endif
#if TIKU_MEDIA_FS_ENABLE
#include <services/storage/tiku_media_vfs.h>
#endif
#if TIKU_MIC_ENABLE
#include <services/audio/tiku_mic_vfs.h>
#endif
#if TIKU_SPEAKER_ENABLE
#include <services/audio/tiku_speaker_vfs.h>
#endif
#if TIKU_MIC_ENABLE || TIKU_SPEAKER_ENABLE
#include <services/audio/tiku_audio_vfs.h>
#endif
#if (TIKU_NET_MGR_ENABLE + 0)
#include <services/net/tiku_net_vfs.h>
#endif
#if TIKU_APPL_GUI
#include "tiku_gui.h"
#include "tiku_draw.h"
#endif

/**
 * @brief Build the tree from the core subtrees and the node of each provider
 *        the build includes, BASIC's under /data; then mount the network's.
 * @return tiku_vfs_tree_init()'s status
 */
static int assemble(void)
{
    tiku_vfs_boot_node_t nodes[TIKU_VFS_BOOT_NODES_MAX
#ifdef TIKU_APPLICATION_HEADER
        + 1u
#endif
    ];
    tiku_vfs_tree_config_t config = {0};

    config.nodes = nodes;
#if (TIKU_IPC_ENABLE + 0)
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/sys", tiku_vfs_tree_ipc_get()
    };
#endif
#if (TIKU_PEER_ENABLE + 0)
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/sys", tiku_peer_vfs_get()
    };
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/", tiku_peer_mount_get()
    };
#endif
#if (TIKU_MAILBOX_ENABLE + 0)
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/", tiku_mailbox_vfs_get()
    };
#endif
#if TIKU_SHELL_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/sys", tiku_shell_vfs_rules()
    };
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/sys", tiku_shell_vfs_jobs()
    };
#endif
#if TIKU_INIT_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/sys", tiku_init_vfs_get()
    };
#endif
#if TIKU_MCP_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/sys", tiku_mcp_vfs_get()
    };
#endif
#if TIKU_SHELL_ENABLE && TIKU_SHELL_CMD_BASIC
    config.data_children = tiku_basic_vfs_get();
    config.data_child_count = 1;
#endif
#if TIKU_APPL_GUI
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/", tiku_gui_vfs_get()
    };
#endif
#if TIKU_SD_FAT_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/", tiku_sd_vfs_files()};
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/sys", tiku_sd_vfs_status()};
#endif
#if TIKU_MEDIA_FS_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/", tiku_media_vfs_files()};
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/sys", tiku_media_vfs_status()};
#endif
#if TIKU_MIC_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/dev", tiku_mic_vfs_dev()};
#endif
#if TIKU_SPEAKER_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/dev", tiku_speaker_vfs_dev()};
#endif
#if TIKU_MIC_ENABLE || TIKU_SPEAKER_ENABLE
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){"/sys", tiku_audio_vfs_sys()};
#endif
#ifdef TIKU_APPLICATION_HEADER
    nodes[config.node_count++] = (tiku_vfs_boot_node_t){
        "/", tiku_application_vfs_get()
    };
#endif
    {
        int status = tiku_vfs_tree_init(&config);
#if (TIKU_NET_MGR_ENABLE + 0)
        if (status == 0) {
            status = tiku_net_vfs_mount();
            if (status != 0) {
                tiku_vfs_init(NULL);
            }
        }
#endif
        return status;
    }
}

int tiku_boot_vfs_init(void)
{
    int status = assemble();

#if TIKU_APPL_GUI
    if (status == 0) {
        tiku_draw_init();
    }
#endif
    return status;
}

int tiku_boot_vfs_restore(void)
{
    int status = assemble();

    if (status == 0) {
        tiku_drv_remount_all();
    }
    return status;
}
