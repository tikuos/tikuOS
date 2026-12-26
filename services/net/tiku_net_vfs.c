/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_vfs.c - /sys/net managed VFS subtrees and kernel ops bridge.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_net_vfs.h"
#include "tiku_net_mgr.h"
#include "tiku_net_ntp.h"
#include <kernel/vfs/tiku_vfs.h>
#include <kernel/vfs/tree/tiku_vfs_tree_net.h>
#include <kernel/vfs/tree/tiku_vfs_tree_net_ops.h>
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>
#include <stdio.h>
#include <string.h>

static tiku_net_vfs_profile_t vfs_profile;

static const tiku_vfs_desc_t text_desc = TIKU_VFS_DESC(
    TIKU_VFS_T_STR, TIKU_VFS_U_NONE, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t num_desc = TIKU_VFS_DESC(
    TIKU_VFS_T_U32, TIKU_VFS_U_NONE, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t bool_desc = TIKU_VFS_DESC(
    TIKU_VFS_T_BOOL, TIKU_VFS_U_BOOL, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t secret_desc = TIKU_VFS_DESC_FLAGS(
    TIKU_VFS_T_STR, TIKU_VFS_U_NONE, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE,
    TIKU_VFS_DF_SECRET);

/*---------------------------------------------------------------------------*/
/* PARSING HELPERS                                                           */
/*---------------------------------------------------------------------------*/

/** @brief @p len less the spaces, tabs and line ends at the end of @p buf. */
static size_t
trim_line(const char *buf, size_t len)
{
    while (len > 0u && (buf[len - 1u] == '\n' || buf[len - 1u] == '\r' ||
                        buf[len - 1u] == ' '  || buf[len - 1u] == '\t')) {
        len--;
    }
    return len;
}

/** @brief @p len less one LF, CR or CR LF; a passphrase keeps its spaces. */
static size_t
trim_eol(const char *buf, size_t len)
{
    if (len > 0u && buf[len - 1u] == '\n') {
        len--;
    }
    if (len > 0u && buf[len - 1u] == '\r') {
        len--;
    }
    return len;
}

/** @brief Parse the dotted quad that is the whole line at @p buf into @p out;
 *         1, or 0 when it is not one. */
static int
parse_quad(const char *buf, size_t len, uint8_t out[4])
{
    unsigned i;
    size_t pos = 0u;

    len = trim_line(buf, len);
    for (i = 0u; i < 4u; i++) {
        unsigned v = 0u;
        unsigned digits = 0u;

        while (pos < len && buf[pos] >= '0' && buf[pos] <= '9') {
            if (++digits > 3u) {
                return 0;
            }
            v = v * 10u + (unsigned)(buf[pos++] - '0');
        }
        if (digits == 0u || v > 255u) {
            return 0;
        }
        out[i] = (uint8_t)v;
        if (i < 3u && (pos == len || buf[pos++] != '.')) {
            return 0;
        }
    }
    return pos == len;
}

/** @brief Print @p a as a dotted quad and a newline; snprintf()'s return. */
static int
fmt_quad(char *buf, size_t max, const uint8_t a[4])
{
    return snprintf(buf, max, "%u.%u.%u.%u\n", a[0], a[1], a[2], a[3]);
}

/*---------------------------------------------------------------------------*/
/* COMMON /sys/net MANAGER NODES                                             */
/*---------------------------------------------------------------------------*/
/*
 * A node's handler has its path above it.  A read returns the text's length,
 * a write TIKU_VFS_OK or a negative TIKU_VFS_* error.
 */

/** @brief /sys/net/transports: the registered transports' ids, one a line. */
static int
transports_read(char *buf, size_t max)
{
    unsigned i;
    unsigned n = tiku_net_mgr_slot_count();
    size_t pos = 0u;

    if (max > 0u) {
        buf[0] = '\0';
    }
    for (i = 0u; i < n; i++) {
        if (tiku_net_mgr_slot_registered(i)) {
            const char *id = tiku_net_mgr_slot_id(i);
            int w = snprintf((pos < max) ? buf + pos : NULL,
                             (pos < max) ? max - pos : 0u,
                             "%s\n", id);
            if (w > 0) {
                pos += (size_t)w;
            }
        }
    }
    return (int)pos;
}

/** @brief /sys/net/active: the active transport's id, or "none". */
static int
active_read(char *buf, size_t max)
{
    tiku_net_snapshot_t s;
    tiku_net_mgr_snapshot(&s);
    return snprintf(buf, max, "%s\n", s.active_id);
}

/** @brief /sys/net/active: switch to the transport named, or to none with
 *         "none"; TIKU_VFS_EBUSY during a switch. */
static int
active_write(const char *buf, size_t len)
{
    char id[TIKU_NET_ID_MAX + 1u];

    len = trim_line(buf, len);
    if (len == 0u || len > TIKU_NET_ID_MAX) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(id, buf, len);
    id[len] = '\0';
    return tiku_net_mgr_activate(id);
}

/** @brief /sys/net/target: the id a switch goes to, the active one's outside a
 *         switch. */
static int
target_read(char *buf, size_t max)
{
    tiku_net_snapshot_t s;
    tiku_net_mgr_snapshot(&s);
    return snprintf(buf, max, "%s\n", s.target_id);
}

/** @brief /sys/net/state: the manager's state, by name. */
static int
state_read(char *buf, size_t max)
{
    tiku_net_snapshot_t s;
    tiku_net_mgr_snapshot(&s);
    return snprintf(buf, max, "%s\n", tiku_net_mgr_state_name(s.state));
}

/** @brief /sys/net/generation: the count of changes to the manager's state. */
static int
generation_read(char *buf, size_t max)
{
    tiku_net_snapshot_t s;
    tiku_net_mgr_snapshot(&s);
    return snprintf(buf, max, "%lu\n", (unsigned long)s.snapshot_gen);
}

/** @brief /sys/net/last_error: the manager's last error, empty for none. */
static int
last_error_read(char *buf, size_t max)
{
    tiku_net_snapshot_t s;
    tiku_net_mgr_snapshot(&s);
    return snprintf(buf, max, "%s\n", s.last_error);
}

/** @brief /sys/net/ipv4/netmask: the netmask in use. */
static int
ipv4_netmask_read(char *buf, size_t max)
{
    return fmt_quad(buf, max, tiku_kits_net_ipv4_get_netmask());
}

/** @brief /sys/net/ipv4/gateway: the gateway in use, 0.0.0.0 for none. */
static int
ipv4_gateway_read(char *buf, size_t max)
{
    return fmt_quad(buf, max, tiku_kits_net_ipv4_get_gateway());
}

static const tiku_vfs_node_t node_transports = {
    .name = "transports", .type = TIKU_VFS_FILE,
    .read = transports_read, .desc = &text_desc
};
static const tiku_vfs_node_t node_active = {
    .name = "active", .type = TIKU_VFS_FILE,
    .read = active_read, .write = active_write, .desc = &text_desc,
    .req_cap = TIKU_VFS_CAP_NET
};
static const tiku_vfs_node_t node_target = {
    .name = "target", .type = TIKU_VFS_FILE,
    .read = target_read, .desc = &text_desc
};
static const tiku_vfs_node_t node_state = {
    .name = "state", .type = TIKU_VFS_FILE,
    .read = state_read, .desc = &text_desc
};
static const tiku_vfs_node_t node_generation = {
    .name = "generation", .type = TIKU_VFS_FILE,
    .read = generation_read, .desc = &num_desc
};
static const tiku_vfs_node_t node_last_error = {
    .name = "last_error", .type = TIKU_VFS_FILE,
    .read = last_error_read, .desc = &text_desc
};
static const tiku_vfs_node_t node_ipv4_netmask = {
    .name = "netmask", .type = TIKU_VFS_FILE,
    .read = ipv4_netmask_read, .desc = &text_desc
};
static const tiku_vfs_node_t node_ipv4_gateway = {
    .name = "gateway", .type = TIKU_VFS_FILE,
    .read = ipv4_gateway_read, .desc = &text_desc
};

/*---------------------------------------------------------------------------*/
/* CAPABILITIES/<id> AND CONFIG/<id> SUBTREES                                */
/*---------------------------------------------------------------------------*/
/*
 * A config read gives the staged value and a write stages one: the manager
 * uses it after "apply".  A slot with no transport registered gives
 * TIKU_VFS_ENOENT; a write to the active transport, or to the one a switch
 * goes to, gives TIKU_VFS_EBUSY.
 */

/** @brief The transport kind as text, "none" for one with no name here. */
static const char *
kind_name(tiku_net_kind_t k)
{
    switch (k) {
    case TIKU_NET_KIND_SLIP:     return "slip";
    case TIKU_NET_KIND_WIFI:     return "wifi";
    case TIKU_NET_KIND_ETHERNET: return "ethernet";
    default:                     return "none";
    }
}

/** @brief capabilities/<id>: one line, the kind and a 0 or 1 a capability. */
static int
cap_read_slot(unsigned idx, char *buf, size_t max)
{
    const tiku_net_transport_t *t = tiku_net_mgr_get(idx);

    if (t == NULL) {
        return TIKU_VFS_ENOENT;
    }
    return snprintf(
        buf, max,
        "kind=%s static=%u dhcp=%u dhcp_renew=%u scan=%u "
        "open=%u wpa2=%u wpa3=%u vault=%u ap=%u counters=%u\n",
        kind_name(t->kind),
        (t->caps & TIKU_NET_CAP_STATIC)        ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_DHCP)          ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_DHCP_RENEW)    ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_WIFI_SCAN)     ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_WIFI_OPEN)     ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_WIFI_WPA2)     ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_WIFI_WPA3)     ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_WIFI_VAULT)    ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_WIFI_AP)       ? 1u : 0u,
        (t->caps & TIKU_NET_CAP_LINK_COUNTERS) ? 1u : 0u);
}

/** @brief config/<id>/mode: "dhcp" or "static". */
static int
cfg_mode_r(unsigned idx, char *buf, size_t max)
{
    tiku_net_config_t c;
    int rc = tiku_net_mgr_get_staged(idx, &c);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    return snprintf(buf, max, "%s\n",
                    c.mode == TIKU_NET_MODE_DHCP ? "dhcp" : "static");
}

/** @brief config/<id>/mode: stage "static" or "dhcp". */
static int
cfg_mode_w(unsigned idx, const char *buf, size_t len)
{
    len = trim_line(buf, len);
    if (len == 6u && memcmp(buf, "static", 6u) == 0) {
        return tiku_net_mgr_stage_mode(idx, TIKU_NET_MODE_STATIC);
    }
    if (len == 4u && memcmp(buf, "dhcp", 4u) == 0) {
        return tiku_net_mgr_stage_mode(idx, TIKU_NET_MODE_DHCP);
    }
    return TIKU_VFS_EINVAL;
}

/** @brief config/<id>/address: the static address. */
static int
cfg_addr_r(unsigned idx, char *buf, size_t max)
{
    tiku_net_config_t c;
    int rc = tiku_net_mgr_get_staged(idx, &c);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    return fmt_quad(buf, max, c.address);
}

/** @brief config/<id>/address: stage a static address. */
static int
cfg_addr_w(unsigned idx, const char *buf, size_t len)
{
    uint8_t a[4];
    if (!parse_quad(buf, len, a)) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_net_mgr_stage_address(idx, a);
}

/** @brief config/<id>/netmask: the static netmask. */
static int
cfg_mask_r(unsigned idx, char *buf, size_t max)
{
    tiku_net_config_t c;
    int rc = tiku_net_mgr_get_staged(idx, &c);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    return fmt_quad(buf, max, c.netmask);
}

/** @brief config/<id>/netmask: stage a static netmask. */
static int
cfg_mask_w(unsigned idx, const char *buf, size_t len)
{
    uint8_t m[4];
    if (!parse_quad(buf, len, m)) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_net_mgr_stage_netmask(idx, m);
}

/** @brief config/<id>/gateway: the static gateway, 0.0.0.0 for none. */
static int
cfg_gw_r(unsigned idx, char *buf, size_t max)
{
    tiku_net_config_t c;
    int rc = tiku_net_mgr_get_staged(idx, &c);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    return fmt_quad(buf, max, c.gateway);
}

/** @brief config/<id>/gateway: stage a gateway, or "none". */
static int
cfg_gw_w(unsigned idx, const char *buf, size_t len)
{
    uint8_t g[4];
    len = trim_line(buf, len);
    if (len == 4u && memcmp(buf, "none", 4u) == 0) {
        memset(g, 0, sizeof g);
        return tiku_net_mgr_stage_gateway(idx, g);
    }
    if (!parse_quad(buf, len, g)) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_net_mgr_stage_gateway(idx, g);
}

/** @brief config/<id>/dns: the DNS server set, or "auto" with none set. */
static int
cfg_dns_r(unsigned idx, char *buf, size_t max)
{
    tiku_net_config_t c;
    int rc = tiku_net_mgr_get_staged(idx, &c);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    if (!c.dns_set) {
        return snprintf(buf, max, "auto\n");
    }
    return fmt_quad(buf, max, c.dns);
}

/** @brief config/<id>/dns: stage a DNS server, or "auto" to set none. */
static int
cfg_dns_w(unsigned idx, const char *buf, size_t len)
{
    uint8_t d[4];
    len = trim_line(buf, len);
    if (len == 4u && memcmp(buf, "auto", 4u) == 0) {
        return tiku_net_mgr_stage_dns(idx, NULL);
    }
    if (!parse_quad(buf, len, d)) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_net_mgr_stage_dns(idx, d);
}

/** @brief config/<id>/apply: "apply" checks the staged values together and
 *         commits them for the transport's next activation. */
static int
cfg_apply_w(unsigned idx, const char *buf, size_t len)
{
    len = trim_line(buf, len);
    if (len != 5u || memcmp(buf, "apply", 5u) != 0) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_net_mgr_apply_config(idx);
}

/** @brief Slot @p i's handlers and config/<id> nodes: a VFS handler is not told
 *         its node, so each slot has functions with its index in them. */
#define SLOT_HANDLERS(i)                                                      \
    static int cap_r_##i(char *b, size_t m) { return cap_read_slot(i, b, m); } \
    static int cmode_r_##i(char *b, size_t m) { return cfg_mode_r(i, b, m); }  \
    static int cmode_w_##i(const char *b, size_t l) { return cfg_mode_w(i, b, l); } \
    static int caddr_r_##i(char *b, size_t m) { return cfg_addr_r(i, b, m); }  \
    static int caddr_w_##i(const char *b, size_t l) { return cfg_addr_w(i, b, l); } \
    static int cmask_r_##i(char *b, size_t m) { return cfg_mask_r(i, b, m); }  \
    static int cmask_w_##i(const char *b, size_t l) { return cfg_mask_w(i, b, l); } \
    static int cgw_r_##i(char *b, size_t m) { return cfg_gw_r(i, b, m); }      \
    static int cgw_w_##i(const char *b, size_t l) { return cfg_gw_w(i, b, l); } \
    static int cdns_r_##i(char *b, size_t m) { return cfg_dns_r(i, b, m); }    \
    static int cdns_w_##i(const char *b, size_t l) { return cfg_dns_w(i, b, l); } \
    static int capply_w_##i(const char *b, size_t l) { return cfg_apply_w(i, b, l); } \
    static const tiku_vfs_node_t cfg_children_##i[] = {                       \
        { .name = "mode",    .type = TIKU_VFS_FILE, .read = cmode_r_##i,      \
          .write = cmode_w_##i, .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET }, \
        { .name = "address", .type = TIKU_VFS_FILE, .read = caddr_r_##i,      \
          .write = caddr_w_##i, .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET }, \
        { .name = "netmask", .type = TIKU_VFS_FILE, .read = cmask_r_##i,      \
          .write = cmask_w_##i, .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET }, \
        { .name = "gateway", .type = TIKU_VFS_FILE, .read = cgw_r_##i,        \
          .write = cgw_w_##i,   .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET }, \
        { .name = "dns",     .type = TIKU_VFS_FILE, .read = cdns_r_##i,       \
          .write = cdns_w_##i,  .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET }, \
        { .name = "apply",   .type = TIKU_VFS_FILE, .write = capply_w_##i,    \
          .desc = &text_desc,   .req_cap = TIKU_VFS_CAP_NET }                 \
    }

SLOT_HANDLERS(0);
SLOT_HANDLERS(1);
SLOT_HANDLERS(2);
SLOT_HANDLERS(3);

typedef int (*cap_read_fn)(char *, size_t);
static const cap_read_fn cap_readers[4] = {
    cap_r_0, cap_r_1, cap_r_2, cap_r_3
};
static const tiku_vfs_node_t *const cfg_child_tables[4] = {
    cfg_children_0, cfg_children_1, cfg_children_2, cfg_children_3
};

static tiku_vfs_node_t cap_nodes[TIKU_NET_TRANSPORTS_MAX];
static tiku_vfs_node_t cfg_dir_nodes[TIKU_NET_TRANSPORTS_MAX];
static tiku_vfs_node_t dir_capabilities;
static tiku_vfs_node_t dir_config;

/*---------------------------------------------------------------------------*/
/* NTP SUBTREE (/sys/net/ntp)                                                */
/*---------------------------------------------------------------------------*/

/** @brief ntp/state: the time synchronisation's state, by name. */
static int
ntp_state_r(char *buf, size_t max)
{
    tiku_net_ntp_status_t s;
    tiku_net_ntp_status(&s);
    return snprintf(buf, max, "%s\n", tiku_net_ntp_state_name(s.state));
}

/** @brief ntp/server: the server's host name or address. */
static int
ntp_server_r(char *buf, size_t max)
{
    tiku_net_ntp_status_t s;
    tiku_net_ntp_status(&s);
    return snprintf(buf, max, "%s\n", s.server);
}

/** @brief ntp/server: set the server, checked for its characters and length;
 *         TIKU_VFS_EBUSY during a synchronisation. */
static int
ntp_server_w(const char *buf, size_t len)
{
    len = trim_line(buf, len);
    return tiku_net_ntp_set_server(buf, len);
}

/** @brief ntp/sync: "sync" starts a synchronisation; ntp/state follows it. */
static int
ntp_sync_w(const char *buf, size_t len)
{
    len = trim_line(buf, len);
    if (len != 4u || memcmp(buf, "sync", 4u) != 0) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_net_mgr_ntp_sync();
}

/** @brief ntp/last_sync: the last synchronisation, UTC in seconds, or 0. */
static int
ntp_last_sync_r(char *buf, size_t max)
{
    tiku_net_ntp_status_t s;
    tiku_net_ntp_status(&s);
    return snprintf(buf, max, "%lu\n", (unsigned long)s.last_sync_utc);
}

/** @brief ntp/last_error: the last synchronisation error, empty for none. */
static int
ntp_last_error_r(char *buf, size_t max)
{
    tiku_net_ntp_status_t s;
    tiku_net_ntp_status(&s);
    return snprintf(buf, max, "%s\n", s.last_error);
}

static const tiku_vfs_node_t ntp_children[] = {
    { .name = "state",      .type = TIKU_VFS_FILE, .read = ntp_state_r,
      .desc = &text_desc },
    { .name = "server",     .type = TIKU_VFS_FILE, .read = ntp_server_r,
      .write = ntp_server_w, .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET },
    { .name = "sync",       .type = TIKU_VFS_FILE, .write = ntp_sync_w,
      .desc = &text_desc, .req_cap = TIKU_VFS_CAP_NET },
    { .name = "last_sync",  .type = TIKU_VFS_FILE, .read = ntp_last_sync_r,
      .desc = &num_desc },
    { .name = "last_error", .type = TIKU_VFS_FILE, .read = ntp_last_error_r,
      .desc = &text_desc }
};

static const tiku_vfs_node_t dir_ntp = {
    .name = "ntp", .type = TIKU_VFS_DIR,
    .children = ntp_children,
    .child_count = sizeof ntp_children / sizeof ntp_children[0]
};

/*---------------------------------------------------------------------------*/
/* SLIP SUBTREE (/sys/net/slip)                                              */
/*---------------------------------------------------------------------------*/
/* Each read returns TIKU_VFS_ENOTSUP while no SLIP transport is registered. */

/** @brief slip/active: 1 while SLIP is the active transport, else 0. */
static int
slip_active_r(char *buf, size_t max)
{
    tiku_net_slip_stats_t s;
    int rc = tiku_net_mgr_slip_stats(&s);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    return snprintf(buf, max, "%u\n", (unsigned)s.active);
}

/** @brief slip/active: "1" makes SLIP the active transport, "0" stops it. */
static int
slip_active_w(const char *buf, size_t len)
{
    len = trim_line(buf, len);
    if (len == 1u && buf[0] == '1') {
        return tiku_net_mgr_slip_set_active(1u);
    }
    if (len == 1u && buf[0] == '0') {
        return tiku_net_mgr_slip_set_active(0u);
    }
    return TIKU_VFS_EINVAL;
}

/** @brief slip/baud: the serial rate set for reporting, in baud. */
static int
slip_baud_r(char *buf, size_t max)
{
    tiku_net_slip_stats_t s;
    int rc = tiku_net_mgr_slip_stats(&s);
    return rc == TIKU_VFS_OK ? snprintf(buf, max, "%lu\n", (unsigned long)s.baud) : rc;
}

/** @brief slip/tx_pkts: the datagrams sent. */
static int
slip_tx_r(char *buf, size_t max)
{
    tiku_net_slip_stats_t s;
    int rc = tiku_net_mgr_slip_stats(&s);
    return rc == TIKU_VFS_OK ? snprintf(buf, max, "%lu\n", (unsigned long)s.tx_pkts) : rc;
}

/** @brief slip/rx_pkts: the datagrams received. */
static int
slip_rx_r(char *buf, size_t max)
{
    tiku_net_slip_stats_t s;
    int rc = tiku_net_mgr_slip_stats(&s);
    return rc == TIKU_VFS_OK ? snprintf(buf, max, "%lu\n", (unsigned long)s.rx_pkts) : rc;
}

/** @brief slip/rx_err: the frames received that were shorter than an IPv4
 *         header or longer than the MTU. */
static int
slip_err_r(char *buf, size_t max)
{
    tiku_net_slip_stats_t s;
    int rc = tiku_net_mgr_slip_stats(&s);
    return rc == TIKU_VFS_OK ? snprintf(buf, max, "%lu\n", (unsigned long)s.rx_err) : rc;
}

/** @brief slip/tx_drops: the datagrams not sent. */
static int
slip_drops_r(char *buf, size_t max)
{
    tiku_net_slip_stats_t s;
    int rc = tiku_net_mgr_slip_stats(&s);
    return rc == TIKU_VFS_OK ? snprintf(buf, max, "%lu\n", (unsigned long)s.tx_drops) : rc;
}

static const tiku_vfs_node_t slip_children[] = {
    { .name = "active",   .type = TIKU_VFS_FILE, .read = slip_active_r,
      .write = slip_active_w, .desc = &bool_desc, .req_cap = TIKU_VFS_CAP_NET },
    { .name = "baud",     .type = TIKU_VFS_FILE, .read = slip_baud_r,
      .desc = &num_desc },
    { .name = "tx_pkts",  .type = TIKU_VFS_FILE, .read = slip_tx_r,
      .desc = &num_desc },
    { .name = "rx_pkts",  .type = TIKU_VFS_FILE, .read = slip_rx_r,
      .desc = &num_desc },
    { .name = "rx_err",   .type = TIKU_VFS_FILE, .read = slip_err_r,
      .desc = &num_desc },
    { .name = "tx_drops", .type = TIKU_VFS_FILE, .read = slip_drops_r,
      .desc = &num_desc }
};

static const tiku_vfs_node_t dir_slip = {
    .name = "slip", .type = TIKU_VFS_DIR,
    .children = slip_children,
    .child_count = sizeof slip_children / sizeof slip_children[0]
};

/*---------------------------------------------------------------------------*/
/* DHCP ACTION AND WI-FI EXTENSIONS                                          */
/*---------------------------------------------------------------------------*/

/** @brief /sys/net/dhcp/action: "start", "reconnect", "renew", "rebind" or
 *         "release". */
static int
dhcp_action_w(const char *buf, size_t len)
{
    char act[16];

    len = trim_line(buf, len);
    if (len == 0u || len >= sizeof act) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(act, buf, len);
    act[len] = '\0';
    return tiku_net_mgr_dhcp_action(act);
}

static const tiku_vfs_node_t node_dhcp_action = {
    .name = "action", .type = TIKU_VFS_FILE,
    .write = dhcp_action_w, .desc = &text_desc,
    .req_cap = TIKU_VFS_CAP_NET
};

/** @brief wifi/power: 1 while Wi-Fi is the active transport and has not
 *         failed, else 0; TIKU_VFS_ENOTSUP without one. */
static int
wifi_power_r(char *buf, size_t max)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    tiku_net_snapshot_t s;
    unsigned on = 0u;

    if (idx < 0) {
        return TIKU_VFS_ENOTSUP;
    }
    tiku_net_mgr_snapshot(&s);
    if (strcmp(s.active_id, tiku_net_mgr_slot_id((unsigned)idx)) == 0 &&
        s.state != TIKU_NET_STATE_OFFLINE && s.state != TIKU_NET_STATE_FAILED) {
        on = 1u;
    }
    return snprintf(buf, max, "%u\n", on);
}

/** @brief wifi/power: "1" makes Wi-Fi the active transport, "0" stops it. */
static int
wifi_power_w(const char *buf, size_t len)
{
    len = trim_line(buf, len);
    if (len == 1u && buf[0] == '1') {
        return tiku_net_mgr_wifi_power(1u);
    }
    if (len == 1u && buf[0] == '0') {
        return tiku_net_mgr_wifi_power(0u);
    }
    return TIKU_VFS_EINVAL;
}

/** @brief wifi/scan_generation: the count of scans completed. */
static int
wifi_scan_gen_r(char *buf, size_t max)
{
    tiku_net_snapshot_t s;
    tiku_net_mgr_snapshot(&s);
    return snprintf(buf, max, "%lu\n", (unsigned long)s.wifi_scan_gen);
}

static const tiku_vfs_node_t node_wifi_power = {
    .name = "power", .type = TIKU_VFS_FILE,
    .read = wifi_power_r, .write = wifi_power_w,
    .desc = &bool_desc, .req_cap = TIKU_VFS_CAP_NET
};

static const tiku_vfs_node_t node_wifi_scan_gen = {
    .name = "scan_generation", .type = TIKU_VFS_FILE,
    .read = wifi_scan_gen_r, .desc = &num_desc
};

/** @brief wifi/vault/state: the encrypted profile's state, by name. */
static int
vault_state_r(char *buf, size_t max)
{
    static const char *const names[] = {
        "absent", "locked", "unlocked", "busy", "failed"
    };
    unsigned st = (unsigned)tiku_net_mgr_wifi_vault_state();
    return snprintf(buf, max, "%s\n",
                    st < sizeof names / sizeof names[0] ? names[st] : "unknown");
}

/** @brief wifi/vault/save: encrypt the profile under the passphrase written,
 *         less its line end, and store it. */
static int
vault_save_w(const char *buf, size_t len)
{
    len = trim_eol(buf, len);
    return tiku_net_mgr_wifi_vault_save(buf, len);
}

/** @brief wifi/vault/unlock: decrypt the stored profile with the passphrase
 *         written, less its line end. */
static int
vault_unlock_w(const char *buf, size_t len)
{
    len = trim_eol(buf, len);
    return tiku_net_mgr_wifi_vault_unlock(buf, len);
}

static const tiku_vfs_node_t vault_children[] = {
    { .name = "state",  .type = TIKU_VFS_FILE, .read = vault_state_r,
      .desc = &text_desc },
    { .name = "save",   .type = TIKU_VFS_FILE, .write = vault_save_w,
      .desc = &secret_desc, .req_cap = TIKU_VFS_CAP_NET | TIKU_VFS_CAP_FS },
    { .name = "unlock", .type = TIKU_VFS_FILE, .write = vault_unlock_w,
      .desc = &secret_desc, .req_cap = TIKU_VFS_CAP_NET | TIKU_VFS_CAP_FS }
};

static const tiku_vfs_node_t dir_vault = {
    .name = "vault", .type = TIKU_VFS_DIR,
    .children = vault_children,
    .child_count = sizeof vault_children / sizeof vault_children[0]
};

/*---------------------------------------------------------------------------*/
/* KERNEL OPS BINDING AND MOUNT ENTRYPOINT                                   */
/*---------------------------------------------------------------------------*/

static const tiku_vfs_net_ops_t managed_net_ops = {
    .ipv4_address_write = tiku_net_mgr_ipv4_address_write,
    .dns_override_write = tiku_net_mgr_dns_override_write
};

#if TIKU_VFS_NET_WIFI
static const tiku_vfs_wifi_ops_t managed_wifi_ops = {
    .scan             = tiku_net_mgr_wifi_scan,
    .disconnect       = tiku_net_mgr_wifi_disconnect,
    .forget           = tiku_net_mgr_wifi_forget,
    .connect          = tiku_net_mgr_wifi_connect,
    .profile_lifetime = tiku_net_mgr_wifi_profile_lifetime
};
#endif

/** @brief Fill capabilities/ and config/ with a node for each of the manager's
 *         slots, named by its id. */
static void
rebuild_slot_subtrees(void)
{
    unsigned i;
    unsigned n = tiku_net_mgr_slot_count();

    if (n > TIKU_NET_TRANSPORTS_MAX) {
        n = TIKU_NET_TRANSPORTS_MAX;
    }
    for (i = 0u; i < n; i++) {
        const char *id = tiku_net_mgr_slot_id(i);

        memset(&cap_nodes[i], 0, sizeof cap_nodes[i]);
        cap_nodes[i].name = id;
        cap_nodes[i].type = TIKU_VFS_FILE;
        cap_nodes[i].read = cap_readers[i];
        cap_nodes[i].desc = &text_desc;

        memset(&cfg_dir_nodes[i], 0, sizeof cfg_dir_nodes[i]);
        cfg_dir_nodes[i].name = id;
        cfg_dir_nodes[i].type = TIKU_VFS_DIR;
        cfg_dir_nodes[i].children = cfg_child_tables[i];
        cfg_dir_nodes[i].child_count = 6u;
    }

    memset(&dir_capabilities, 0, sizeof dir_capabilities);
    dir_capabilities.name = "capabilities";
    dir_capabilities.type = TIKU_VFS_DIR;
    dir_capabilities.children = (n > 0u) ? cap_nodes : NULL;
    dir_capabilities.child_count = n;

    memset(&dir_config, 0, sizeof dir_config);
    dir_config.name = "config";
    dir_config.type = TIKU_VFS_DIR;
    dir_config.children = (n > 0u) ? cfg_dir_nodes : NULL;
    dir_config.child_count = n;
}

void
tiku_net_vfs_set_profile(const tiku_net_vfs_profile_t *profile)
{
    if (profile != NULL) {
        vfs_profile = *profile;
    } else {
        memset(&vfs_profile, 0, sizeof vfs_profile);
    }
}

/** @brief tiku_vfs_mount(), by a name that fits the mount lists below. */
static int
try_mount(const char *parent, const tiku_vfs_node_t *node)
{
    return tiku_vfs_mount(parent, node);
}

int
tiku_net_vfs_mount(void)
{
    int rc;

    if (tiku_vfs_resolve("/sys/net") == NULL) {
        return TIKU_VFS_ENOENT;
    }
    if (tiku_vfs_resolve("/sys/net/transports") != NULL) {
        return TIKU_VFS_ECONFLICT;
    }

    rebuild_slot_subtrees();

    /* 11 common mounts: 9 under /sys/net + 2 under /sys/net/ipv4. */
    if ((rc = try_mount("/sys/net", &node_transports)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &dir_capabilities)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &node_active)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &node_target)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &node_state)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &node_generation)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &node_last_error)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &dir_config)) != TIKU_VFS_OK ||
        (rc = try_mount("/sys/net", &dir_ntp)) != TIKU_VFS_OK) {
        goto fail;
    }

    if (tiku_vfs_resolve("/sys/net/ipv4") != NULL) {
        if ((rc = try_mount("/sys/net/ipv4", &node_ipv4_netmask)) != TIKU_VFS_OK ||
            (rc = try_mount("/sys/net/ipv4", &node_ipv4_gateway)) != TIKU_VFS_OK) {
            goto fail;
        }
    }

    if (vfs_profile.has_slip || tiku_net_mgr_find_kind(TIKU_NET_KIND_SLIP) >= 0) {
        if ((rc = try_mount("/sys/net", &dir_slip)) != TIKU_VFS_OK) {
            goto fail;
        }
    }

    if (tiku_vfs_resolve("/sys/net/dhcp") != NULL) {
        if ((rc = try_mount("/sys/net/dhcp", &node_dhcp_action)) != TIKU_VFS_OK) {
            goto fail;
        }
    }

    if (tiku_vfs_resolve("/sys/net/wifi") != NULL) {
        if ((rc = try_mount("/sys/net/wifi", &node_wifi_power)) != TIKU_VFS_OK ||
            (rc = try_mount("/sys/net/wifi", &node_wifi_scan_gen)) != TIKU_VFS_OK) {
            goto fail;
        }
        if (vfs_profile.has_wifi_vault) {
            if ((rc = try_mount("/sys/net/wifi", &dir_vault)) != TIKU_VFS_OK) {
                goto fail;
            }
        }
    }

    tiku_vfs_tree_net_set_ops(&managed_net_ops);
#if TIKU_VFS_NET_WIFI
    tiku_vfs_tree_wifi_set_ops(&managed_wifi_ops);
#endif
    return TIKU_VFS_OK;

fail:
    tiku_vfs_tree_net_set_ops(NULL);
#if TIKU_VFS_NET_WIFI
    tiku_vfs_tree_wifi_set_ops(NULL);
#endif
    return rc;
}
