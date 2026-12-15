/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_net_ops.h - kernel-side operations hooks for /sys/net.
 *
 * Lets a network manager service intercept writes and lifecycle descriptions
 * on the static /sys/net and /sys/net/wifi nodes without kernel code
 * including any service or shell header.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_VFS_TREE_NET_OPS_H_
#define TIKU_VFS_TREE_NET_OPS_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Optional service callbacks for static /sys/net/ipv4 and dns nodes.
 *
 * Any NULL member falls back to the unmanaged direct kit call.
 */
typedef struct {
    int (*ipv4_address_write)(const uint8_t addr[4]);
    int (*dns_override_write)(const uint8_t *addr);
} tiku_vfs_net_ops_t;

/**
 * @brief Optional service callbacks for static /sys/net/wifi nodes.
 *
 * Any NULL member falls back to the unmanaged direct driver call.
 */
typedef struct {
    int (*scan)(void);
    int (*disconnect)(void);
    int (*forget)(void);
    int (*connect)(const char *ssid, const char *password, uint8_t auth);
    int (*profile_lifetime)(char *buf, size_t max);
} tiku_vfs_wifi_ops_t;

/**
 * @brief Bind (or clear with NULL) the service callbacks for /sys/net.
 *
 * The caller retains ownership of @p ops for the lifetime of the VFS.
 */
void tiku_vfs_tree_net_set_ops(const tiku_vfs_net_ops_t *ops);

/**
 * @brief Bind (or clear with NULL) the service callbacks for /sys/net/wifi.
 *
 * The caller retains ownership of @p ops for the lifetime of the VFS.
 */
void tiku_vfs_tree_wifi_set_ops(const tiku_vfs_wifi_ops_t *ops);

#ifdef __cplusplus
}
#endif

#endif /* TIKU_VFS_TREE_NET_OPS_H_ */
