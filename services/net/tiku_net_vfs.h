/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_vfs.h - /sys/net service-owned VFS mounts and kernel ops binding.
 *
 * Mounts the network manager, configuration, NTP, SLIP, DHCP action, Wi-Fi
 * power/scan_generation/vault nodes under /sys/net after core VFS assembly,
 * on both initial boot and tiku_boot_vfs_restore().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NET_VFS_H_
#define TIKU_NET_VFS_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Profile flags describing which optional subtrees to mount under /sys/net. */
typedef struct {
    uint8_t has_slip;       /**< Mount /sys/net/slip subtree */
    uint8_t has_wifi_vault; /**< Mount /sys/net/wifi/vault when /sys/net/wifi exists */
} tiku_net_vfs_profile_t;

/**
 * @brief Configure the optional subtrees mounted by tiku_net_vfs_mount().
 *
 * Call before tiku_boot_vfs_init() (or before tiku_net_vfs_mount() in tests).
 */
void tiku_net_vfs_set_profile(const tiku_net_vfs_profile_t *profile);

/**
 * @brief Mount service-owned nodes under /sys/net and bind kernel ops hooks.
 *
 * Safe to invoke again after tiku_vfs_init() clears the mount table on
 * tiku_boot_vfs_restore(): re-attaches the live manager namespace without
 * resetting manager state, hardware, or timers.
 *
 * @return TIKU_VFS_OK on success, or negative TIKU_VFS_* error on failure.
 */
int tiku_net_vfs_mount(void);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_NET_VFS_H_ */
