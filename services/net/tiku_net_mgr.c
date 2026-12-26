/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_mgr.c - single-owner network transport manager.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_net_mgr.h"
#include "tiku_net_ntp.h"
#include "tiku_net_slip.h"
#include "tiku_net_vfs.h"
#if (defined(TIKU_KITS_NET_WIFI_ENABLE) && TIKU_KITS_NET_WIFI_ENABLE) && \
    ((defined(TIKU_DRV_WIFI_ESP_ENABLE) && TIKU_DRV_WIFI_ESP_ENABLE) || \
     (defined(TIKU_DRV_WIFI_CYW43_ENABLE) && TIKU_DRV_WIFI_CYW43_ENABLE) || \
     (defined(TIKU_DRV_WIFI_IPC_ENABLE) && TIKU_DRV_WIFI_IPC_ENABLE) || \
     (defined(TIKU_DRV_WIFI_HOSTED_ENABLE) && TIKU_DRV_WIFI_HOSTED_ENABLE))
#include "tiku_net_wifi.h"
#define NET_MGR_HAS_WIFI_ADAPTER 1
#else
#define NET_MGR_HAS_WIFI_ADAPTER 0
#endif
#include <tiku.h>
#include <kernel/vfs/tiku_vfs.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/timers/tiku_timer.h>
#include <kernel/process/tiku_process.h>
#include <interfaces/wireless/tiku_wireless.h>
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>
#include <tikukits/net/ipv4/tiku_kits_net_udp.h>
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
#include <tikukits/net/ipv4/tiku_kits_net_dns.h>
#endif
#if defined(TIKU_KITS_NET_DHCP_ENABLE) && TIKU_KITS_NET_DHCP_ENABLE
#include <tikukits/net/ipv4/tiku_kits_net_dhcp.h>
#endif
#if defined(TIKU_KITS_NET_TCP_ENABLE) && TIKU_KITS_NET_TCP_ENABLE
#include <tikukits/net/ipv4/tiku_kits_net_tcp.h>
#endif
#include <stdio.h>
#include <string.h>

#ifndef TIKU_NET_STOP_TIMEOUT_TICKS
#define TIKU_NET_STOP_TIMEOUT_TICKS ((tiku_clock_time_t)(5u * TIKU_CLOCK_SECOND))
#endif

#define TIKU_NET_VAULT_KEY_MIN 12u
#define TIKU_NET_VAULT_KEY_MAX 128u

typedef struct {
    char                 id[TIKU_NET_ID_MAX + 1u];
    uint8_t              prepared;
    uint8_t              registered;
    uint8_t              configured;
    tiku_net_transport_t desc;
    tiku_net_config_t    staged;
    tiku_net_config_t    committed;
} mgr_slot_t;

static mgr_slot_t slots[TIKU_NET_TRANSPORTS_MAX];
static unsigned slot_count;

static tiku_net_state_t mgr_state;
static int active_idx = -1;
static int pending_target_idx = -1;
static uint8_t pending_disable;
static uint32_t snapshot_gen;
static uint32_t link_gen;
static uint32_t wifi_scan_gen;
static uint8_t wifi_scan_was_busy;
static uint8_t wifi_ap_active;
static uint8_t dhcp_started_for_gen;
static uint32_t dhcp_started_gen;
static uint8_t lease_tracking;
static uint32_t lease_bound_sec;
static uint32_t lease_duration_sec;
static uint8_t lease_t1_sent;
static uint8_t lease_t2_sent;
#if defined(TIKU_KITS_NET_DHCP_ENABLE) && TIKU_KITS_NET_DHCP_ENABLE
static tiku_clock_time_t dhcp_last_poll;
#endif
static tiku_clock_time_t stop_deadline;
static char mgr_last_error[TIKU_NET_ERROR_MAX + 1u];

static const uint8_t zero_ip[4] = {0u, 0u, 0u, 0u};

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

void
tiku_net_mgr_wipe_secret(void *ptr, size_t len)
{
    volatile unsigned char *p = (volatile unsigned char *)ptr;

    while (len-- > 0u) {
        *p++ = 0u;
    }
}

/** @brief Whether @p id is 1..TIKU_NET_ID_MAX of a-z, 0-9, '-' and '_', and not
 *         "none", which names no transport. */
static int
valid_id(const char *id)
{
    size_t n;

    if (id == NULL || id[0] == '\0' || strcmp(id, "none") == 0) {
        return 0;
    }
    for (n = 0u; id[n] != '\0'; n++) {
        unsigned char c = (unsigned char)id[n];
        if (n >= TIKU_NET_ID_MAX) {
            return 0;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) {
            return 0;
        }
    }
    return 1;
}

/** @brief Whether @p ip is 0.0.0.0, which stands for no address. */
static int
is_zero_ip(const uint8_t ip[4])
{
    return (ip[0] | ip[1] | ip[2] | ip[3]) == 0u;
}

/** @brief Whether @p ip can be a host's: first octet 1..223 and not 127. */
static int
valid_host_ip(const uint8_t ip[4])
{
    return ip[0] != 0u && ip[0] != 127u && ip[0] < 224u;
}

/** @brief Count a change of the manager's state in /sys/net/generation. */
static void
bump_snapshot(void)
{
    snapshot_gen++;
}

/** @brief Set the last-error text, at most TIKU_NET_ERROR_MAX; NULL clears. */
static void
set_error(const char *msg)
{
    snprintf(mgr_last_error, sizeof mgr_last_error, "%s", msg ? msg : "");
}

/** @brief Whether a transport is being started or stopped. */
static int
is_transitioning(void)
{
    return mgr_state == TIKU_NET_STATE_STARTING ||
           mgr_state == TIKU_NET_STATE_STOPPING;
}

/** @brief Whether slot @p index is active or the one a transition goes to. */
static int
slot_busy(unsigned index)
{
    return (active_idx == (int)index) ||
           (is_transitioning() && pending_target_idx == (int)index);
}

/**
 * @brief Check @p cfg against the transport's capabilities.
 *
 * A static one needs a host address, a contiguous netmask and a gateway that
 * is 0.0.0.0 or a host, in the address's subnet except on SLIP.  A DNS server,
 * when set, is a host address.
 *
 * @return TIKU_VFS_OK or TIKU_VFS_EINVAL
 */
static int
validate_config(const mgr_slot_t *s, const tiku_net_config_t *cfg)
{
    if (s == NULL || !s->registered || cfg == NULL) {
        return TIKU_VFS_EINVAL;
    }
    if (cfg->mode == TIKU_NET_MODE_DHCP) {
        if ((s->desc.caps & TIKU_NET_CAP_DHCP) == 0u) {
            return TIKU_VFS_EINVAL;
        }
    } else if (cfg->mode == TIKU_NET_MODE_STATIC) {
        if ((s->desc.caps & TIKU_NET_CAP_STATIC) == 0u) {
            return TIKU_VFS_EINVAL;
        }
        if (!valid_host_ip(cfg->address)) {
            return TIKU_VFS_EINVAL;
        }
        if (!tiku_kits_net_ipv4_mask_valid(cfg->netmask)) {
            return TIKU_VFS_EINVAL;
        }
        if (!is_zero_ip(cfg->gateway)) {
            if (!valid_host_ip(cfg->gateway)) {
                return TIKU_VFS_EINVAL;
            }
            if (s->desc.kind != TIKU_NET_KIND_SLIP &&
                !tiku_kits_net_ipv4_same_subnet(cfg->address, cfg->gateway,
                                                cfg->netmask)) {
                return TIKU_VFS_EINVAL;
            }
        }
    } else {
        return TIKU_VFS_EINVAL;
    }
    if (cfg->dns_set && !valid_host_ip(cfg->dns)) {
        return TIKU_VFS_EINVAL;
    }
    return TIKU_VFS_OK;
}

/** @brief Publish DNS server precedence and flush stale answers. */
static void
apply_dns_config(const tiku_net_config_t *cfg)
{
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    if (cfg != NULL && cfg->dns_set) {
        (void)tiku_kits_net_dns_set_default_override(cfg->dns);
    } else {
        (void)tiku_kits_net_dns_set_default_override(NULL);
    }
    tiku_kits_net_dns_cache_flush();
#else
    (void)cfg;
#endif
}

/** @brief Clear effective IPv4 address, netmask, gateway and cancel upper ops. */
static void
clear_effective_ip(void)
{
    tiku_net_ntp_abort();
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    (void)tiku_kits_net_dns_abort();
    tiku_kits_net_dns_cache_flush();
#endif
    tiku_kits_net_ipv4_set_addr(zero_ip);
    tiku_kits_net_ipv4_set_netmask(zero_ip);
    tiku_kits_net_ipv4_set_gateway(zero_ip);
#if defined(TIKU_KITS_NET_TCP_ENABLE) && TIKU_KITS_NET_TCP_ENABLE
    tiku_kits_net_tcp_link_down();
#endif
}

/** @brief Stop DHCP client, releasing a bound lease while link is still up. */
static void
stop_dhcp(int send_release)
{
#if defined(TIKU_KITS_NET_DHCP_ENABLE) && TIKU_KITS_NET_DHCP_ENABLE
    tiku_kits_net_dhcp_state_t st = tiku_kits_net_dhcp_get_state();

    if (send_release &&
        (st == TIKU_KITS_NET_DHCP_STATE_BOUND ||
         st == TIKU_KITS_NET_DHCP_STATE_RENEWING ||
         st == TIKU_KITS_NET_DHCP_STATE_REBINDING)) {
        (void)tiku_kits_net_dhcp_release();
    }
    tiku_kits_net_dhcp_init();
#else
    (void)send_release;
#endif
    lease_tracking = 0u;
    lease_t1_sent = 0u;
    lease_t2_sent = 0u;
    dhcp_started_for_gen = 0u;
}

/** @brief Complete activation of slot @p idx after any prior link has stopped. */
static int
finish_activate(int idx)
{
    mgr_slot_t *s;
    int rc;

    if (idx < 0 || (unsigned)idx >= slot_count || !slots[idx].registered) {
        active_idx = -1;
        pending_target_idx = -1;
        pending_disable = 0u;
        mgr_state = TIKU_NET_STATE_OFFLINE;
        set_error("");
        bump_snapshot();
        return TIKU_VFS_OK;
    }

    s = &slots[idx];
    rc = validate_config(s, &s->committed);
    if (rc != TIKU_VFS_OK) {
        active_idx = -1;
        pending_target_idx = -1;
        pending_disable = 0u;
        mgr_state = TIKU_NET_STATE_FAILED;
        set_error("invalid transport config");
        bump_snapshot();
        return rc;
    }

    link_gen++;
    mgr_state = TIKU_NET_STATE_STARTING;
    pending_target_idx = idx;
    pending_disable = 0u;

    rc = s->desc.start(s->desc.ctx, link_gen);
    if (rc != 0) {
        tiku_kits_net_ipv4_set_link(NULL);
        clear_effective_ip();
        active_idx = -1;
        pending_target_idx = -1;
        mgr_state = TIKU_NET_STATE_FAILED;
        snprintf(mgr_last_error, sizeof mgr_last_error,
                 "start failed: %s", s->id);
        bump_snapshot();
        return rc;
    }

    active_idx = idx;
    pending_target_idx = -1;
    dhcp_started_for_gen = 0u;
    lease_tracking = 0u;
    wifi_scan_was_busy = 0u;
    set_error("");

    apply_dns_config(&s->committed);

    if (s->committed.mode == TIKU_NET_MODE_STATIC) {
        tiku_kits_net_ipv4_set_addr(s->committed.address);
        tiku_kits_net_ipv4_set_netmask(s->committed.netmask);
        tiku_kits_net_ipv4_set_gateway(s->committed.gateway);
        if (s->desc.link_ready == NULL || s->desc.link_ready(s->desc.ctx)) {
            mgr_state = TIKU_NET_STATE_READY;
        } else {
            mgr_state = TIKU_NET_STATE_IDLE;
        }
    } else {
        tiku_kits_net_ipv4_set_addr(zero_ip);
        tiku_kits_net_ipv4_set_netmask(zero_ip);
        tiku_kits_net_ipv4_set_gateway(zero_ip);
        if (s->desc.link_ready != NULL && s->desc.link_ready(s->desc.ctx)) {
            mgr_state = TIKU_NET_STATE_ACQUIRING;
        } else {
            mgr_state = TIKU_NET_STATE_IDLE;
        }
    }

    bump_snapshot();
    return TIKU_VFS_OK;
}

/**
 * @brief Take the active link down, then activate slot @p next_idx, or none
 *        with @p want_disable.
 *
 * An adapter that stops asynchronously leaves the state STOPPING, and the
 * activation to the poll, which waits TIKU_NET_STOP_TIMEOUT_TICKS for it.
 *
 * @return TIKU_VFS_OK, also with the stop pending; else the stop's or the
 *         activation's error
 */
static int
begin_teardown(int next_idx, uint8_t want_disable)
{
    mgr_slot_t *old;
    int stop_rc;

    if (active_idx < 0) {
        return finish_activate(want_disable ? -1 : next_idx);
    }

    old = &slots[active_idx];

    /* 1. Close old link generation to new work. */
    link_gen++;

    /* 2. Abort SNTP and DNS and flush cached answers. */
    tiku_net_ntp_abort();
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    (void)tiku_kits_net_dns_abort();
    tiku_kits_net_dns_cache_flush();
#endif

    /* 3. Stop DHCP polling and release a bound lease while radio/link works. */
    stop_dhcp(1);

    /* 4. Reset adapter (ARP/RX/TCP) or signal TCP link down directly. */
    if (old->desc.reset_adapter != NULL) {
        old->desc.reset_adapter(old->desc.ctx);
    } else {
#if defined(TIKU_KITS_NET_TCP_ENABLE) && TIKU_KITS_NET_TCP_ENABLE
        tiku_kits_net_tcp_link_down();
#endif
    }
    tiku_kits_net_ipv4_set_addr(zero_ip);
    tiku_kits_net_ipv4_set_netmask(zero_ip);
    tiku_kits_net_ipv4_set_gateway(zero_ip);
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    (void)tiku_kits_net_dns_set_default_override(NULL);
    tiku_kits_net_dns_cache_flush();
#endif
    tiku_kits_net_ipv4_set_link(NULL);

    /* 5. Stop the old adapter and await synchronous or asynchronous ack. */
    stop_rc = old->desc.stop(old->desc.ctx);
    if (stop_rc < 0) {
        active_idx = -1;
        pending_target_idx = -1;
        pending_disable = 0u;
        mgr_state = TIKU_NET_STATE_FAILED;
        snprintf(mgr_last_error, sizeof mgr_last_error,
                 "stop failed: %s", old->id);
        bump_snapshot();
        return stop_rc;
    }
    if (stop_rc > 0) {
        mgr_state = TIKU_NET_STATE_STOPPING;
        pending_target_idx = want_disable ? -1 : next_idx;
        pending_disable = want_disable;
        stop_deadline = tiku_clock_time() + TIKU_NET_STOP_TIMEOUT_TICKS;
        bump_snapshot();
        return TIKU_VFS_OK;
    }

    active_idx = -1;
    return finish_activate(want_disable ? -1 : next_idx);
}

/*---------------------------------------------------------------------------*/
/* REGISTRATION AND INITIALISATION                                           */
/*---------------------------------------------------------------------------*/

void
tiku_net_mgr_init(void)
{
    memset(slots, 0, sizeof slots);
    slot_count = 0u;
    mgr_state = TIKU_NET_STATE_OFFLINE;
    active_idx = -1;
    pending_target_idx = -1;
    pending_disable = 0u;
    snapshot_gen = 1u;
    link_gen = 1u;
    wifi_scan_gen = 0u;
    wifi_scan_was_busy = 0u;
    wifi_ap_active = 0u;
    dhcp_started_for_gen = 0u;
    dhcp_started_gen = 0u;
    lease_tracking = 0u;
    lease_bound_sec = 0u;
    lease_duration_sec = 0u;
    lease_t1_sent = 0u;
    lease_t2_sent = 0u;
    mgr_last_error[0] = '\0';
    tiku_net_ntp_init();
}

int
tiku_net_mgr_prepare(const char *id)
{
    int existing;

    if (!valid_id(id)) {
        return TIKU_VFS_EINVAL;
    }
    existing = tiku_net_mgr_find(id);
    if (existing >= 0) {
        return existing;
    }
    if (slot_count >= TIKU_NET_TRANSPORTS_MAX) {
        return TIKU_VFS_E2BIG;
    }
    snprintf(slots[slot_count].id, sizeof slots[slot_count].id, "%s", id);
    slots[slot_count].prepared = 1u;
    slots[slot_count].registered = 0u;
    slots[slot_count].configured = 0u;
    return (int)(slot_count++);
}

int
tiku_net_mgr_register(const tiku_net_transport_t *desc)
{
    int idx;
    mgr_slot_t *s;

    if (desc == NULL || !valid_id(desc->id) ||
        desc->start == NULL || desc->stop == NULL) {
        return TIKU_VFS_EINVAL;
    }
    idx = tiku_net_mgr_find(desc->id);
    if (idx >= 0) {
        if (slots[idx].registered) {
            return TIKU_VFS_ECONFLICT;
        }
    } else {
        idx = tiku_net_mgr_prepare(desc->id);
        if (idx < 0) {
            return idx;
        }
    }

    s = &slots[idx];
    s->desc = *desc;
    s->desc.id = s->id;
    if (!s->configured) {
        s->staged = desc->default_cfg;
        s->committed = desc->default_cfg;
        s->configured = 1u;
    }
    s->registered = 1u;
    bump_snapshot();
    return idx;
}

unsigned
tiku_net_mgr_slot_count(void)
{
    return slot_count;
}

unsigned
tiku_net_mgr_registered_count(void)
{
    unsigned i;
    unsigned n = 0u;

    for (i = 0u; i < slot_count; i++) {
        if (slots[i].registered) {
            n++;
        }
    }
    return n;
}

const char *
tiku_net_mgr_slot_id(unsigned index)
{
    return (index < slot_count && slots[index].prepared) ? slots[index].id
                                                         : NULL;
}

int
tiku_net_mgr_slot_registered(unsigned index)
{
    return (index < slot_count && slots[index].registered) ? 1 : 0;
}

int
tiku_net_mgr_find(const char *id)
{
    unsigned i;

    if (id == NULL) {
        return -1;
    }
    for (i = 0u; i < slot_count; i++) {
        if (slots[i].prepared && strcmp(slots[i].id, id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const tiku_net_transport_t *
tiku_net_mgr_get(unsigned index)
{
    if (index >= slot_count || !slots[index].registered) {
        return NULL;
    }
    return &slots[index].desc;
}

int
tiku_net_mgr_find_kind(tiku_net_kind_t kind)
{
    unsigned i;

    for (i = 0u; i < slot_count; i++) {
        if (slots[i].registered && slots[i].desc.kind == kind) {
            return (int)i;
        }
    }
    return -1;
}

/*---------------------------------------------------------------------------*/
/* SNAPSHOTS AND PER-TRANSPORT CONFIG                                        */
/*---------------------------------------------------------------------------*/

void
tiku_net_mgr_snapshot(tiku_net_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    out->state = mgr_state;
    if (active_idx >= 0 && (unsigned)active_idx < slot_count) {
        snprintf(out->active_id, sizeof out->active_id, "%s",
                 slots[active_idx].id);
    } else {
        snprintf(out->active_id, sizeof out->active_id, "none");
    }
    if (is_transitioning()) {
        if (pending_disable || pending_target_idx < 0) {
            snprintf(out->target_id, sizeof out->target_id, "none");
        } else {
            snprintf(out->target_id, sizeof out->target_id, "%s",
                     slots[pending_target_idx].id);
        }
    } else {
        snprintf(out->target_id, sizeof out->target_id, "%s", out->active_id);
    }
    out->snapshot_gen = snapshot_gen;
    out->link_gen = link_gen;
    out->wifi_scan_gen = wifi_scan_gen;
    snprintf(out->last_error, sizeof out->last_error, "%s", mgr_last_error);
    out->transport_count = (uint8_t)tiku_net_mgr_registered_count();
}

const char *
tiku_net_mgr_state_name(tiku_net_state_t state)
{
    static const char *const names[] = {
        "offline", "starting", "idle", "joining",
        "acquiring", "ready", "stopping", "failed"
    };
    unsigned idx = (unsigned)state;

    return (idx < sizeof names / sizeof names[0]) ? names[idx] : "unknown";
}

int
tiku_net_mgr_get_staged(unsigned index, tiku_net_config_t *out)
{
    if (index >= slot_count || !slots[index].registered || out == NULL) {
        return TIKU_VFS_ENOENT;
    }
    *out = slots[index].staged;
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_get_committed(unsigned index, tiku_net_config_t *out)
{
    if (index >= slot_count || !slots[index].registered || out == NULL) {
        return TIKU_VFS_ENOENT;
    }
    *out = slots[index].committed;
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_stage_mode(unsigned index, tiku_net_addr_mode_t mode)
{
    if (index >= slot_count || !slots[index].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (slot_busy(index)) {
        return TIKU_VFS_EBUSY;
    }
    if (mode == TIKU_NET_MODE_DHCP &&
        (slots[index].desc.caps & TIKU_NET_CAP_DHCP) == 0u) {
        return TIKU_VFS_EINVAL;
    }
    if (mode != TIKU_NET_MODE_STATIC && mode != TIKU_NET_MODE_DHCP) {
        return TIKU_VFS_EINVAL;
    }
    slots[index].staged.mode = mode;
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_stage_address(unsigned index, const uint8_t addr[4])
{
    if (index >= slot_count || !slots[index].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (slot_busy(index)) {
        return TIKU_VFS_EBUSY;
    }
    if (addr == NULL || !valid_host_ip(addr)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(slots[index].staged.address, addr, 4u);
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_stage_netmask(unsigned index, const uint8_t mask[4])
{
    if (index >= slot_count || !slots[index].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (slot_busy(index)) {
        return TIKU_VFS_EBUSY;
    }
    if (mask == NULL || !tiku_kits_net_ipv4_mask_valid(mask)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(slots[index].staged.netmask, mask, 4u);
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_stage_gateway(unsigned index, const uint8_t gw[4])
{
    if (index >= slot_count || !slots[index].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (slot_busy(index)) {
        return TIKU_VFS_EBUSY;
    }
    if (gw == NULL) {
        return TIKU_VFS_EINVAL;
    }
    if (!is_zero_ip(gw) && !valid_host_ip(gw)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(slots[index].staged.gateway, gw, 4u);
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_stage_dns(unsigned index, const uint8_t *dns)
{
    if (index >= slot_count || !slots[index].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (slot_busy(index)) {
        return TIKU_VFS_EBUSY;
    }
    if (dns == NULL) {
        memset(slots[index].staged.dns, 0, 4u);
        slots[index].staged.dns_set = 0u;
        return TIKU_VFS_OK;
    }
    if (!valid_host_ip(dns)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(slots[index].staged.dns, dns, 4u);
    slots[index].staged.dns_set = 1u;
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_apply_config(unsigned index)
{
    int rc;

    if (index >= slot_count || !slots[index].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (slot_busy(index)) {
        return TIKU_VFS_EBUSY;
    }
    rc = validate_config(&slots[index], &slots[index].staged);
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    slots[index].committed = slots[index].staged;
    bump_snapshot();
    return TIKU_VFS_OK;
}

/*---------------------------------------------------------------------------*/
/* ACTIVATION AND SHARED VFS OPERATIONS                                      */
/*---------------------------------------------------------------------------*/

int
tiku_net_mgr_activate(const char *id)
{
    int want_disable = (id == NULL || id[0] == '\0' || strcmp(id, "none") == 0);
    int idx = -1;

    if (is_transitioning()) {
        return TIKU_VFS_EBUSY;
    }
    if (want_disable) {
        if (active_idx < 0) {
            if (mgr_state == TIKU_NET_STATE_FAILED) {
                mgr_state = TIKU_NET_STATE_OFFLINE;
                set_error("");
                bump_snapshot();
            }
            return TIKU_VFS_OK;
        }
        return begin_teardown(-1, 1u);
    }

    idx = tiku_net_mgr_find(id);
    if (idx < 0 || !slots[idx].registered) {
        return TIKU_VFS_ENOENT;
    }
    if (active_idx == idx) {
        return TIKU_VFS_OK;
    }
    /* Validate target committed settings before disturbing the active link. */
    if (validate_config(&slots[idx], &slots[idx].committed) != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    return begin_teardown(idx, 0u);
}

int
tiku_net_mgr_ipv4_address_write(const uint8_t addr[4])
{
    unsigned i;
    int sole = -1;

    if (addr == NULL || !valid_host_ip(addr)) {
        return TIKU_VFS_EINVAL;
    }
    if (active_idx >= 0 || is_transitioning() ||
        tiku_kits_net_ipv4_get_link() != NULL) {
        return TIKU_VFS_EBUSY;
    }
    for (i = 0u; i < slot_count; i++) {
        if (slots[i].registered) {
            if (sole >= 0) {
                /* Ambiguous on a multi-transport board; use /sys/net/config/<id>. */
                return TIKU_VFS_EINVAL;
            }
            sole = (int)i;
        }
    }
    if (sole < 0) {
        return TIKU_VFS_ENOTSUP;
    }
    memcpy(slots[sole].staged.address, addr, 4u);
    memcpy(slots[sole].committed.address, addr, 4u);
    tiku_kits_net_ipv4_set_addr(addr);
    bump_snapshot();
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_dns_override_write(const uint8_t *addr)
{
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    if (addr != NULL && !valid_host_ip(addr)) {
        return TIKU_VFS_EINVAL;
    }
    if (tiku_kits_net_dns_get_state() == TIKU_KITS_NET_DNS_STATE_SENT) {
        return TIKU_VFS_EBUSY;
    }
    if (tiku_kits_net_dns_set_default_override(addr) != TIKU_KITS_NET_OK) {
        return TIKU_VFS_EBUSY;
    }
    tiku_kits_net_dns_cache_flush();
    if (active_idx >= 0) {
        if (addr != NULL) {
            memcpy(slots[active_idx].committed.dns, addr, 4u);
            slots[active_idx].committed.dns_set = 1u;
            memcpy(slots[active_idx].staged.dns, addr, 4u);
            slots[active_idx].staged.dns_set = 1u;
        } else {
            memset(slots[active_idx].committed.dns, 0, 4u);
            slots[active_idx].committed.dns_set = 0u;
            memset(slots[active_idx].staged.dns, 0, 4u);
            slots[active_idx].staged.dns_set = 0u;
        }
    }
    bump_snapshot();
    return TIKU_VFS_OK;
#else
    (void)addr;
    return TIKU_VFS_ENOTSUP;
#endif
}

int
tiku_net_mgr_dhcp_action(const char *action)
{
#if defined(TIKU_KITS_NET_DHCP_ENABLE) && TIKU_KITS_NET_DHCP_ENABLE
    mgr_slot_t *s;
    uint8_t mac[6];

    if (action == NULL) {
        return TIKU_VFS_EINVAL;
    }
    if (active_idx < 0 || is_transitioning()) {
        return TIKU_VFS_ENOTSUP;
    }
    s = &slots[active_idx];
    if ((s->desc.caps & TIKU_NET_CAP_DHCP) == 0u ||
        s->committed.mode != TIKU_NET_MODE_DHCP) {
        return TIKU_VFS_ENOTSUP;
    }
    if (strcmp(action, "start") == 0 || strcmp(action, "reconnect") == 0) {
        if (s->desc.link_ready != NULL && !s->desc.link_ready(s->desc.ctx)) {
            return TIKU_VFS_ENOTSUP;
        }
        stop_dhcp(0);
        clear_effective_ip();
        memset(mac, 0, sizeof mac);
        if (s->desc.get_hwaddr != NULL) {
            (void)s->desc.get_hwaddr(s->desc.ctx, mac);
        }
        tiku_kits_net_udp_init();
        tiku_kits_net_dhcp_init();
        if (tiku_kits_net_dhcp_start(mac) != TIKU_KITS_NET_OK) {
            mgr_state = TIKU_NET_STATE_FAILED;
            set_error("dhcp start failed");
            bump_snapshot();
            return TIKU_VFS_EIO;
        }
        dhcp_started_for_gen = 1u;
        dhcp_started_gen = link_gen;
        dhcp_last_poll = tiku_clock_time();
        mgr_state = TIKU_NET_STATE_ACQUIRING;
        set_error("");
        bump_snapshot();
        return TIKU_VFS_OK;
    }
    if (strcmp(action, "renew") == 0) {
        int8_t rc = tiku_kits_net_dhcp_renew();
        if (rc != TIKU_KITS_NET_OK) {
            return (rc == TIKU_KITS_NET_ERR_PARAM) ? TIKU_VFS_EINVAL
                                                   : TIKU_VFS_EIO;
        }
        lease_t1_sent = 1u;
        dhcp_last_poll = tiku_clock_time();
        bump_snapshot();
        return TIKU_VFS_OK;
    }
    if (strcmp(action, "rebind") == 0) {
        int8_t rc = tiku_kits_net_dhcp_rebind();
        if (rc != TIKU_KITS_NET_OK) {
            return (rc == TIKU_KITS_NET_ERR_PARAM) ? TIKU_VFS_EINVAL
                                                   : TIKU_VFS_EIO;
        }
        lease_t2_sent = 1u;
        dhcp_last_poll = tiku_clock_time();
        bump_snapshot();
        return TIKU_VFS_OK;
    }
    if (strcmp(action, "release") == 0) {
        stop_dhcp(1);
        clear_effective_ip();
        mgr_state = TIKU_NET_STATE_IDLE;
        set_error("");
        bump_snapshot();
        return TIKU_VFS_OK;
    }
    return TIKU_VFS_EINVAL;
#else
    (void)action;
    return TIKU_VFS_ENOTSUP;
#endif
}

/*---------------------------------------------------------------------------*/
/* MANAGED WI-FI, SLIP AND NTP CONTROLS                                      */
/*---------------------------------------------------------------------------*/

int
tiku_net_mgr_wifi_power(uint8_t on)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);

    if (idx < 0) {
        return TIKU_VFS_ENOTSUP;
    }
    if (on) {
        return tiku_net_mgr_activate(slots[idx].id);
    }
    if (active_idx == idx) {
        return tiku_net_mgr_activate("none");
    }
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_wifi_scan(void)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    int rc;

    if (idx < 0 || slots[idx].desc.wifi_scan == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    if (active_idx != idx || is_transitioning()) {
        return TIKU_VFS_ENOTSUP;
    }
    rc = slots[idx].desc.wifi_scan(slots[idx].desc.ctx);
    if (rc == TIKU_VFS_OK) {
        wifi_scan_was_busy = 1u;
        bump_snapshot();
    }
    return rc;
}

int
tiku_net_mgr_wifi_connect(const char *ssid, const char *password, uint8_t auth)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    char ssid_copy[TIKU_WIRELESS_SSID_MAX + 1u];
    char psk_copy[TIKU_WIRELESS_PSK_MAX + 1u];
    size_t ssid_len;
    size_t psk_len;
    int rc;

    if (idx < 0 || slots[idx].desc.wifi_connect == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    if (active_idx != idx || is_transitioning()) {
        return TIKU_VFS_ENOTSUP;
    }
    if (ssid == NULL || ssid[0] == '\0') {
        return TIKU_VFS_EINVAL;
    }
    ssid_len = strlen(ssid);
    if (ssid_len > TIKU_WIRELESS_SSID_MAX) {
        return TIKU_VFS_EINVAL;
    }

    if (auth == TIKU_WIRELESS_AUTH_OPEN) {
        if ((slots[idx].desc.caps & TIKU_NET_CAP_WIFI_OPEN) == 0u) {
            return TIKU_VFS_ENOTSUP;
        }
        psk_len = 0u;
    } else if (auth == TIKU_WIRELESS_AUTH_WPA2_PSK) {
        if ((slots[idx].desc.caps & TIKU_NET_CAP_WIFI_WPA2) == 0u) {
            return TIKU_VFS_ENOTSUP;
        }
        if (password == NULL) {
            return TIKU_VFS_EINVAL;
        }
        psk_len = strlen(password);
        if (psk_len < 8u || psk_len > TIKU_WIRELESS_PSK_MAX) {
            return TIKU_VFS_EINVAL;
        }
    } else if (auth == TIKU_WIRELESS_AUTH_WPA3_SAE) {
        if ((slots[idx].desc.caps & TIKU_NET_CAP_WIFI_WPA3) == 0u) {
            return TIKU_VFS_ENOTSUP;
        }
        if (password == NULL) {
            return TIKU_VFS_EINVAL;
        }
        psk_len = strlen(password);
        if (psk_len < 1u || psk_len > TIKU_WIRELESS_PSK_MAX) {
            return TIKU_VFS_EINVAL;
        }
    } else {
        return TIKU_VFS_EINVAL;
    }

    memcpy(ssid_copy, ssid, ssid_len);
    ssid_copy[ssid_len] = '\0';
    if (psk_len > 0u) {
        memcpy(psk_copy, password, psk_len);
    }
    psk_copy[psk_len] = '\0';

    /* Quiesce any prior DHCP/IP session before associating to a new AP. */
    stop_dhcp(1);
    clear_effective_ip();

    rc = slots[idx].desc.wifi_connect(slots[idx].desc.ctx,
                                      ssid_copy, psk_copy, auth);
    tiku_net_mgr_wipe_secret(psk_copy, sizeof psk_copy);
    if (rc == TIKU_VFS_OK) {
        mgr_state = TIKU_NET_STATE_JOINING;
        set_error("");
        bump_snapshot();
    }
    return rc;
}

int
tiku_net_mgr_wifi_disconnect(void)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    int rc;

    if (idx < 0 || slots[idx].desc.wifi_disconnect == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    if (active_idx != idx || is_transitioning()) {
        return TIKU_VFS_ENOTSUP;
    }
    stop_dhcp(1);
    clear_effective_ip();
    rc = slots[idx].desc.wifi_disconnect(slots[idx].desc.ctx);
    if (rc == TIKU_VFS_OK) {
        mgr_state = TIKU_NET_STATE_IDLE;
        set_error("");
        bump_snapshot();
    }
    return rc;
}

int
tiku_net_mgr_wifi_forget(void)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    int rc;

    if (idx < 0 || slots[idx].desc.wifi_forget == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    if (is_transitioning()) {
        return TIKU_VFS_EBUSY;
    }
    if (active_idx == idx) {
        stop_dhcp(1);
        clear_effective_ip();
        if (slots[idx].desc.wifi_ap_stop_service != NULL) {
            slots[idx].desc.wifi_ap_stop_service(slots[idx].desc.ctx);
        }
        wifi_ap_active = 0u;
    }
    rc = slots[idx].desc.wifi_forget(slots[idx].desc.ctx);
    if (active_idx == idx) {
        int radio_up = (slots[idx].desc.wifi_is_up != NULL)
                       ? slots[idx].desc.wifi_is_up(slots[idx].desc.ctx)
                       : 1;
        if (!radio_up) {
            link_gen++;
            tiku_net_ntp_abort();
            tiku_kits_net_ipv4_set_link(NULL);
            active_idx = -1;
            mgr_state = (rc == TIKU_VFS_OK) ? TIKU_NET_STATE_OFFLINE
                                            : TIKU_NET_STATE_FAILED;
            if (rc != TIKU_VFS_OK) {
                set_error("wifi forget failed");
            } else {
                set_error("");
            }
        } else if (rc == TIKU_VFS_OK) {
            mgr_state = TIKU_NET_STATE_IDLE;
            set_error("");
        }
    }
    bump_snapshot();
    return rc;
}

int
tiku_net_mgr_wifi_profile_lifetime(char *buf, size_t max)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);

    if (idx >= 0 && slots[idx].desc.wifi_profile_lifetime != NULL) {
        return slots[idx].desc.wifi_profile_lifetime(slots[idx].desc.ctx,
                                                     buf, max);
    }
    if (idx >= 0 && (slots[idx].desc.caps & TIKU_NET_CAP_WIFI_VAULT) != 0u) {
        return snprintf(buf, max, "profiles=ram; saved=explicit-vault; "
                        "passwords=write-only\n");
    }
    return snprintf(buf, max, "profiles=ram; saved=session-only; "
                    "passwords=write-only\n");
}

tiku_net_vault_state_t
tiku_net_mgr_wifi_vault_state(void)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);

    if (idx < 0 || (slots[idx].desc.caps & TIKU_NET_CAP_WIFI_VAULT) == 0u ||
        slots[idx].desc.wifi_vault_state == NULL) {
        return TIKU_NET_VAULT_ABSENT;
    }
    return slots[idx].desc.wifi_vault_state(slots[idx].desc.ctx);
}

int
tiku_net_mgr_wifi_vault_save(const char *passphrase, size_t len)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    char key_copy[TIKU_NET_VAULT_KEY_MAX + 1u];
    int rc;

    if (idx < 0 || (slots[idx].desc.caps & TIKU_NET_CAP_WIFI_VAULT) == 0u ||
        slots[idx].desc.wifi_vault_save == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    if (is_transitioning()) {
        return TIKU_VFS_EBUSY;
    }
    if (passphrase == NULL || len < TIKU_NET_VAULT_KEY_MIN ||
        len > TIKU_NET_VAULT_KEY_MAX) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(key_copy, passphrase, len);
    key_copy[len] = '\0';

    /* Quiesce IP while preserving association if required by the driver. */
    if (active_idx == idx) {
        stop_dhcp(1);
        clear_effective_ip();
        if (slots[idx].desc.wifi_ap_stop_service != NULL) {
            slots[idx].desc.wifi_ap_stop_service(slots[idx].desc.ctx);
        }
        wifi_ap_active = 0u;
    }
    rc = slots[idx].desc.wifi_vault_save(slots[idx].desc.ctx, key_copy, len);
    tiku_net_mgr_wipe_secret(key_copy, sizeof key_copy);
    if (active_idx == idx) {
        if (slots[idx].desc.wifi_is_up != NULL &&
            !slots[idx].desc.wifi_is_up(slots[idx].desc.ctx)) {
            /* Driver stopped the radio for flash save: reflect actual off state. */
            link_gen++;
            tiku_net_ntp_abort();
            tiku_kits_net_ipv4_set_link(NULL);
            active_idx = -1;
            mgr_state = (rc == TIKU_VFS_OK) ? TIKU_NET_STATE_OFFLINE
                                            : TIKU_NET_STATE_FAILED;
        } else {
            /* Driver kept the radio up: re-enter IP acquisition on next poll. */
            link_gen++;
            dhcp_started_for_gen = 0u;
            dhcp_started_gen = 0u;
            lease_tracking = 0u;
            if (slots[idx].committed.mode == TIKU_NET_MODE_STATIC &&
                (slots[idx].desc.link_ready == NULL ||
                 slots[idx].desc.link_ready(slots[idx].desc.ctx))) {
                tiku_kits_net_ipv4_set_addr(slots[idx].committed.address);
                tiku_kits_net_ipv4_set_netmask(slots[idx].committed.netmask);
                tiku_kits_net_ipv4_set_gateway(slots[idx].committed.gateway);
                mgr_state = TIKU_NET_STATE_READY;
            } else {
                mgr_state = TIKU_NET_STATE_IDLE;
            }
        }
    }
    if (rc != TIKU_VFS_OK) {
        set_error("vault save failed");
    } else {
        set_error("");
    }
    bump_snapshot();
    return rc;
}

int
tiku_net_mgr_wifi_vault_unlock(const char *passphrase, size_t len)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_WIFI);
    char key_copy[TIKU_NET_VAULT_KEY_MAX + 1u];
    int rc;

    if (idx < 0 || (slots[idx].desc.caps & TIKU_NET_CAP_WIFI_VAULT) == 0u ||
        slots[idx].desc.wifi_vault_unlock == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    if (is_transitioning() || (active_idx >= 0 && active_idx != idx)) {
        return TIKU_VFS_EBUSY;
    }
    if (slots[idx].desc.wifi_is_up != NULL &&
        slots[idx].desc.wifi_is_up(slots[idx].desc.ctx)) {
        return TIKU_VFS_EBUSY;
    }
    if (passphrase == NULL || len < TIKU_NET_VAULT_KEY_MIN ||
        len > TIKU_NET_VAULT_KEY_MAX) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(key_copy, passphrase, len);
    key_copy[len] = '\0';

    rc = slots[idx].desc.wifi_vault_unlock(slots[idx].desc.ctx, key_copy, len);
    tiku_net_mgr_wipe_secret(key_copy, sizeof key_copy);
    if (rc != TIKU_VFS_OK) {
        /* Reflect actual radio state if unlock failed after power-up. */
        if (slots[idx].desc.wifi_is_up != NULL &&
            slots[idx].desc.wifi_is_up(slots[idx].desc.ctx)) {
            (void)slots[idx].desc.stop(slots[idx].desc.ctx);
        }
        set_error("vault unlock failed");
    } else {
        int is_ap = (slots[idx].desc.wifi_is_ap != NULL &&
                     slots[idx].desc.wifi_is_ap(slots[idx].desc.ctx));
        active_idx = idx;
        link_gen++;
        dhcp_started_for_gen = 0u;
        dhcp_started_gen = 0u;
        lease_tracking = 0u;
        wifi_ap_active = is_ap ? 1u : 0u;
        apply_dns_config(&slots[idx].committed);
        if (is_ap) {
            if (slots[idx].desc.wifi_ap_poll != NULL) {
                slots[idx].desc.wifi_ap_poll(slots[idx].desc.ctx);
            }
            mgr_state = TIKU_NET_STATE_READY;
        } else {
            mgr_state = TIKU_NET_STATE_JOINING;
        }
        set_error("");
    }
    bump_snapshot();
    return rc;
}

int
tiku_net_mgr_slip_set_active(uint8_t on)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_SLIP);

    if (idx < 0) {
        return TIKU_VFS_ENOTSUP;
    }
    if (on) {
        return tiku_net_mgr_activate(slots[idx].id);
    }
    /* A SLIP disable must never tear down another active transport (e.g. Wi-Fi). */
    if (active_idx == idx) {
        return tiku_net_mgr_activate("none");
    }
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_slip_stats(tiku_net_slip_stats_t *out)
{
    int idx = tiku_net_mgr_find_kind(TIKU_NET_KIND_SLIP);

    if (idx < 0 || out == NULL) {
        return TIKU_VFS_ENOTSUP;
    }
    memset(out, 0, sizeof *out);
    if (slots[idx].desc.slip_stats != NULL) {
        slots[idx].desc.slip_stats(slots[idx].desc.ctx, out);
    }
    out->active = (active_idx == idx && !is_transitioning()) ? 1u : 0u;
    return TIKU_VFS_OK;
}

int
tiku_net_mgr_ntp_sync(void)
{
    int rc;

    if (active_idx < 0 || mgr_state != TIKU_NET_STATE_READY) {
        return TIKU_VFS_ENOTSUP;
    }
    rc = tiku_net_ntp_sync(link_gen);
    if (rc == TIKU_VFS_OK) {
        bump_snapshot();
    }
    return rc;
}

/*---------------------------------------------------------------------------*/
/* PERIODIC POLLING AND PROCESS                                              */
/*---------------------------------------------------------------------------*/

void
tiku_net_mgr_poll(void)
{
    tiku_clock_time_t now = tiku_clock_time();

    /* 1. Drive pending asynchronous stop of the previous transport. */
    if (mgr_state == TIKU_NET_STATE_STOPPING && active_idx >= 0) {
        mgr_slot_t *old = &slots[active_idx];
        int stopped = (old->desc.is_stopped == NULL)
                      ? 1
                      : old->desc.is_stopped(old->desc.ctx);
        if (stopped) {
            int next = pending_target_idx;
            uint8_t dis = pending_disable;
            active_idx = -1;
            pending_target_idx = -1;
            pending_disable = 0u;
            (void)finish_activate(dis ? -1 : next);
        } else if ((int32_t)(now - stop_deadline) >= 0) {
            /* Timeout: keep stack offline and report which owner stalled. */
            snprintf(mgr_last_error, sizeof mgr_last_error,
                     "stop timeout: %s", old->id);
            active_idx = -1;
            pending_target_idx = -1;
            pending_disable = 0u;
            mgr_state = TIKU_NET_STATE_FAILED;
            tiku_kits_net_ipv4_set_link(NULL);
            bump_snapshot();
        }
        return;
    }

    if (active_idx < 0 || (unsigned)active_idx >= slot_count) {
        return;
    }

    {
        mgr_slot_t *s = &slots[active_idx];

        /* 2. Detect Wi-Fi scan completion and bump scan_generation. */
        if (s->desc.kind == TIKU_NET_KIND_WIFI &&
            s->desc.wifi_scan_busy != NULL) {
            int busy = s->desc.wifi_scan_busy(s->desc.ctx);
            if (wifi_scan_was_busy && !busy) {
                wifi_scan_was_busy = 0u;
                wifi_scan_gen++;
                bump_snapshot();
            } else if (busy) {
                wifi_scan_was_busy = 1u;
            }
        }

        /* 2a. Reflect external radio power-down (e.g. shell wifi down). */
        if (s->desc.kind == TIKU_NET_KIND_WIFI &&
            s->desc.wifi_is_up != NULL &&
            !s->desc.wifi_is_up(s->desc.ctx)) {
            link_gen++;
            stop_dhcp(0);
            tiku_net_ntp_abort();
            if (s->desc.wifi_ap_stop_service != NULL) {
                s->desc.wifi_ap_stop_service(s->desc.ctx);
            }
            wifi_ap_active = 0u;
            clear_effective_ip();
            tiku_kits_net_ipv4_set_link(NULL);
            active_idx = -1;
            mgr_state = TIKU_NET_STATE_OFFLINE;
            bump_snapshot();
            return;
        }

        /* 2b. Track Wi-Fi AP mode (e.g. shell AP start or vault AP restore)
         * and clean return to station mode. */
        if (s->desc.kind == TIKU_NET_KIND_WIFI &&
            s->desc.wifi_is_ap != NULL) {
            int ap_now = s->desc.wifi_is_ap(s->desc.ctx);
            if (ap_now) {
                if (!wifi_ap_active) {
                    stop_dhcp(0);
                    link_gen++;
                    wifi_ap_active = 1u;
                    mgr_state = TIKU_NET_STATE_READY;
                    set_error("");
                    bump_snapshot();
                }
                if (s->desc.wifi_ap_poll != NULL) {
                    s->desc.wifi_ap_poll(s->desc.ctx);
                }
                return;
            }
            if (wifi_ap_active) {
                wifi_ap_active = 0u;
                link_gen++;
                if (s->desc.wifi_ap_stop_service != NULL) {
                    s->desc.wifi_ap_stop_service(s->desc.ctx);
                }
                if (s->desc.reset_adapter != NULL) {
                    s->desc.reset_adapter(s->desc.ctx);
                }
                clear_effective_ip();
                mgr_state = TIKU_NET_STATE_IDLE;
                set_error("");
                bump_snapshot();
            }
        }

        /* 3. Track L2 link transitions (e.g. Wi-Fi joining -> joined / lost). */
        if (s->desc.link_ready != NULL) {
            int ready = s->desc.link_ready(s->desc.ctx);
            int wstate = (s->desc.wifi_link_state != NULL)
                         ? s->desc.wifi_link_state(s->desc.ctx)
                         : -1;

            if (!ready) {
                if (mgr_state == TIKU_NET_STATE_READY ||
                    mgr_state == TIKU_NET_STATE_ACQUIRING) {
                    /* Link dropped: tear down IP/DHCP cleanly. */
                    link_gen++;
                    stop_dhcp(0);
                    if (s->desc.reset_adapter != NULL) {
                        s->desc.reset_adapter(s->desc.ctx);
                    }
                    clear_effective_ip();
                    mgr_state = (wstate == TIKU_WIRELESS_LINK_FAILED)
                                ? TIKU_NET_STATE_FAILED
                                : TIKU_NET_STATE_IDLE;
                    if (wstate == TIKU_WIRELESS_LINK_FAILED) {
                        set_error("association failed");
                    }
                    bump_snapshot();
                } else if (mgr_state == TIKU_NET_STATE_JOINING &&
                           wstate == TIKU_WIRELESS_LINK_FAILED) {
                    mgr_state = TIKU_NET_STATE_FAILED;
                    set_error("association failed");
                    bump_snapshot();
                }
            } else if (s->committed.mode == TIKU_NET_MODE_STATIC) {
                if (mgr_state != TIKU_NET_STATE_READY) {
                    tiku_kits_net_ipv4_set_addr(s->committed.address);
                    tiku_kits_net_ipv4_set_netmask(s->committed.netmask);
                    tiku_kits_net_ipv4_set_gateway(s->committed.gateway);
                    apply_dns_config(&s->committed);
                    mgr_state = TIKU_NET_STATE_READY;
                    set_error("");
                    bump_snapshot();
                }
            }
        }

        /* 4. Drive DHCP discovery, renewal (T1), rebinding (T2) and expiry. */
#if defined(TIKU_KITS_NET_DHCP_ENABLE) && TIKU_KITS_NET_DHCP_ENABLE
        if (s->committed.mode == TIKU_NET_MODE_DHCP &&
            (s->desc.caps & TIKU_NET_CAP_DHCP) != 0u &&
            (s->desc.link_ready == NULL || s->desc.link_ready(s->desc.ctx))) {
            tiku_kits_net_dhcp_state_t ds = tiku_kits_net_dhcp_get_state();

            if (!dhcp_started_for_gen || dhcp_started_gen != link_gen) {
                uint8_t mac[6];
                memset(mac, 0, sizeof mac);
                if (s->desc.get_hwaddr != NULL) {
                    (void)s->desc.get_hwaddr(s->desc.ctx, mac);
                }
                tiku_kits_net_udp_init();
                tiku_kits_net_dhcp_init();
                if (tiku_kits_net_dhcp_start(mac) == TIKU_KITS_NET_OK) {
                    dhcp_started_for_gen = 1u;
                    dhcp_started_gen = link_gen;
                    dhcp_last_poll = now;
                    mgr_state = TIKU_NET_STATE_ACQUIRING;
                    set_error("");
                    bump_snapshot();
                } else {
                    mgr_state = TIKU_NET_STATE_FAILED;
                    set_error("dhcp start failed");
                    bump_snapshot();
                }
                ds = tiku_kits_net_dhcp_get_state();
            }

            if ((ds == TIKU_KITS_NET_DHCP_STATE_DISCOVER_SENT ||
                 ds == TIKU_KITS_NET_DHCP_STATE_REQUESTING ||
                 ds == TIKU_KITS_NET_DHCP_STATE_RENEWING ||
                 ds == TIKU_KITS_NET_DHCP_STATE_REBINDING) &&
                (tiku_clock_time_t)(now - dhcp_last_poll) >= TIKU_CLOCK_SECOND) {
                tiku_kits_net_dhcp_evt_t evt;
                dhcp_last_poll = now;
                evt = tiku_kits_net_dhcp_poll();
                ds = tiku_kits_net_dhcp_get_state();

                if (evt == TIKU_KITS_NET_DHCP_EVT_ACK &&
                    ds == TIKU_KITS_NET_DHCP_STATE_BOUND) {
                    const tiku_kits_net_dhcp_lease_t *l =
                        tiku_kits_net_dhcp_get_lease();
                    lease_bound_sec = (uint32_t)tiku_clock_seconds();
                    lease_duration_sec = (l != NULL && l->lease_sec != 0u)
                                         ? l->lease_sec : 60u;
                    lease_tracking = 1u;
                    lease_t1_sent = 0u;
                    lease_t2_sent = 0u;
                    apply_dns_config(&s->committed);
                    mgr_state = TIKU_NET_STATE_READY;
                    set_error("");
                    bump_snapshot();
                } else if (evt == TIKU_KITS_NET_DHCP_EVT_NAK) {
                    lease_tracking = 0u;
                    clear_effective_ip();
                    mgr_state = TIKU_NET_STATE_FAILED;
                    set_error("dhcp nak");
                    bump_snapshot();
                } else if (evt == TIKU_KITS_NET_DHCP_EVT_TIMEOUT &&
                           ds == TIKU_KITS_NET_DHCP_STATE_ERROR) {
                    lease_tracking = 0u;
                    clear_effective_ip();
                    mgr_state = TIKU_NET_STATE_FAILED;
                    set_error("dhcp timeout");
                    bump_snapshot();
                }
            }

            if (lease_tracking &&
                (ds == TIKU_KITS_NET_DHCP_STATE_BOUND ||
                 ds == TIKU_KITS_NET_DHCP_STATE_RENEWING ||
                 ds == TIKU_KITS_NET_DHCP_STATE_REBINDING)) {
                uint32_t elapsed =
                    (uint32_t)tiku_clock_seconds() - lease_bound_sec;
                uint32_t t1 = lease_duration_sec / 2u;
                uint32_t t2 = (lease_duration_sec * 7u) / 8u;

                if (elapsed >= lease_duration_sec) {
                    /* Lease expired: strip IP, routes, and dependent ops. */
                    stop_dhcp(0);
                    clear_effective_ip();
                    mgr_state = TIKU_NET_STATE_FAILED;
                    set_error("dhcp lease expired");
                    bump_snapshot();
                } else if (elapsed >= t2 && !lease_t2_sent) {
                    if (tiku_kits_net_dhcp_rebind() == TIKU_KITS_NET_OK) {
                        lease_t2_sent = 1u;
                        dhcp_last_poll = now;
                        bump_snapshot();
                    }
                } else if (elapsed >= t1 && !lease_t1_sent &&
                           ds == TIKU_KITS_NET_DHCP_STATE_BOUND) {
                    if (tiku_kits_net_dhcp_renew() == TIKU_KITS_NET_OK) {
                        lease_t1_sent = 1u;
                        dhcp_last_poll = now;
                        bump_snapshot();
                    }
                }
            }
        }
#endif
    }

    /* 5. Advance asynchronous SNTP sync bound to current link_gen. */
    if (tiku_net_ntp_poll(link_gen)) {
        bump_snapshot();
    }
}

#ifndef TIKU_NET_MGR_HOST_NO_PROCESS
static struct tiku_timer mgr_timer;
TIKU_PROCESS(tiku_net_mgr_process, "net_mgr");

TIKU_PROCESS_THREAD(tiku_net_mgr_process, ev, data)
{
    (void)data;

    TIKU_PROCESS_BEGIN();
    for (;;) {
        tiku_timer_set_event(&mgr_timer, TIKU_CLOCK_SECOND / 8u);
        TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_TIMER);
        tiku_net_mgr_poll();
    }
    TIKU_PROCESS_END();
}

void
tiku_net_mgr_start_process(void)
{
    (void)tiku_process_register("net_mgr", &tiku_net_mgr_process);
    if (!tiku_net_mgr_process.is_running) {
        tiku_process_start(&tiku_net_mgr_process, NULL);
    }
}

void
tiku_net_boot_prepare(void)
{
    tiku_net_vfs_profile_t prof;

    memset(&prof, 0, sizeof prof);
    tiku_net_mgr_init();
#if !defined(TIKU_NET_SLIP_DISABLE) || !TIKU_NET_SLIP_DISABLE
    (void)tiku_net_mgr_prepare("slip");
    prof.has_slip = 1u;
#endif
#if (defined(TIKU_DRV_WIFI_ESP_ENABLE) && TIKU_DRV_WIFI_ESP_ENABLE) || \
    (defined(TIKU_DRV_WIFI_CYW43_ENABLE) && TIKU_DRV_WIFI_CYW43_ENABLE) || \
    (defined(TIKU_DRV_WIFI_IPC_ENABLE) && TIKU_DRV_WIFI_IPC_ENABLE) || \
    (defined(TIKU_DRV_WIFI_HOSTED_ENABLE) && TIKU_DRV_WIFI_HOSTED_ENABLE)
    (void)tiku_net_mgr_prepare("wifi");
#if (defined(TIKU_ESP_PROFILE_ENABLE) && TIKU_ESP_PROFILE_ENABLE) || \
    (defined(TIKU_P4X_WIFI_VAULT_ENABLE) && TIKU_P4X_WIFI_VAULT_ENABLE)
    prof.has_wifi_vault = 1u;
#endif
#endif
    tiku_net_vfs_set_profile(&prof);
}

void
tiku_net_boot_start(void)
{
#if !defined(TIKU_NET_SLIP_DISABLE) || !TIKU_NET_SLIP_DISABLE
    (void)tiku_net_slip_register();
#endif
#if NET_MGR_HAS_WIFI_ADAPTER
    (void)tiku_net_wifi_register();
#endif
    (void)tiku_process_register("net", &tiku_kits_net_process);
    if (!tiku_kits_net_process.is_running) {
        tiku_process_start(&tiku_kits_net_process, NULL);
    }
    tiku_net_mgr_start_process();
}
#else
void
tiku_net_mgr_start_process(void)
{
}

void
tiku_net_boot_prepare(void)
{
}

void
tiku_net_boot_start(void)
{
}
#endif
