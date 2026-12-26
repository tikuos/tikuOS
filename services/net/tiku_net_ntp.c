/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_ntp.c - shared asynchronous SNTP service implementation.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_net_ntp.h"
#include <tiku.h>
#include <kernel/vfs/tiku_vfs.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/cpu/tiku_rtc.h>
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>
#include <tikukits/net/ipv4/tiku_kits_net_udp.h>
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
#include <tikukits/net/ipv4/tiku_kits_net_dns.h>
#endif
#if (defined(TIKU_KIT_TIME_ENABLE) && TIKU_KIT_TIME_ENABLE) || \
    (defined(TIKU_KITS_TIME_NTP_ENABLE) && TIKU_KITS_TIME_NTP_ENABLE)
#define TIKU_NET_HAS_SNTP 1
#include <tikukits/time/ntp/tiku_kits_time_ntp.h>
#else
#define TIKU_NET_HAS_SNTP 0
#endif
#include <stdio.h>
#include <string.h>

#ifndef TIKU_NET_NTP_DEFAULT_SERVER
#define TIKU_NET_NTP_DEFAULT_SERVER "216.239.35.0"
#endif

#define NTP_POLL_TICKS    ((tiku_clock_time_t)TIKU_CLOCK_SECOND)
#define NTP_DEADLINE_TICKS ((tiku_clock_time_t)(12u * TIKU_CLOCK_SECOND))

static tiku_net_ntp_state_t ntp_state;
static char ntp_server[TIKU_NET_NTP_SERVER_MAX + 1u] = TIKU_NET_NTP_DEFAULT_SERVER;
static uint32_t ntp_last_sync_utc;
static char ntp_last_error[48];
#if TIKU_NET_HAS_SNTP
static uint32_t ntp_link_gen;
static uint8_t ntp_resolved_ip[4];
static tiku_clock_time_t ntp_t0;
static tiku_clock_time_t ntp_last_poll;

/** @brief Parse a dotted-quad IPv4 host address; returns 1 on success. */
static int
parse_ipv4(const char *s, uint8_t out[4])
{
    unsigned i;

    for (i = 0u; i < 4u; i++) {
        unsigned v = 0u;
        unsigned digits = 0u;

        while (*s >= '0' && *s <= '9') {
            if (++digits > 3u) {
                return 0;
            }
            v = v * 10u + (unsigned)(*s - '0');
            s++;
        }
        if (digits == 0u || v > 255u) {
            return 0;
        }
        out[i] = (uint8_t)v;
        if (i < 3u) {
            if (*s != '.') {
                return 0;
            }
            s++;
        }
    }
    return (*s == '\0' && out[0] != 0u && out[0] != 127u && out[0] < 224u)
           ? 1 : 0;
}

/** @brief Set the last-error text; NULL clears it. */
static void
set_error(const char *msg)
{
    snprintf(ntp_last_error, sizeof ntp_last_error, "%s", msg ? msg : "");
}
#endif

/*---------------------------------------------------------------------------*/
/* SERVER AND SYNCHRONISATION                                                */
/*---------------------------------------------------------------------------*/

void
tiku_net_ntp_init(void)
{
    tiku_net_ntp_abort();
    ntp_state = TIKU_NET_NTP_IDLE;
    snprintf(ntp_server, sizeof ntp_server, "%s", TIKU_NET_NTP_DEFAULT_SERVER);
    ntp_last_sync_utc = 0u;
    ntp_last_error[0] = '\0';
}

int
tiku_net_ntp_set_server(const char *server, size_t len)
{
    size_t i;

    if (server == NULL || len == 0u || len > TIKU_NET_NTP_SERVER_MAX) {
        return TIKU_VFS_EINVAL;
    }
    if (ntp_state == TIKU_NET_NTP_RESOLVING ||
        ntp_state == TIKU_NET_NTP_QUERYING) {
        return TIKU_VFS_EBUSY;
    }
    for (i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)server[i];
        if (c <= 32u || c >= 127u || c == '/') {
            return TIKU_VFS_EINVAL;
        }
    }
    memcpy(ntp_server, server, len);
    ntp_server[len] = '\0';
    return TIKU_VFS_OK;
}

#if TIKU_NET_HAS_SNTP
/** @brief Send the SNTP request to ntp_resolved_ip and start its deadline.
 *  @return TIKU_VFS_OK, or TIKU_VFS_EIO with the state ERROR */
static int
begin_sntp_query(void)
{
    tiku_kits_time_ntp_init();
    if (tiku_kits_time_ntp_request(ntp_resolved_ip) != TIKU_KITS_TIME_OK) {
        ntp_state = TIKU_NET_NTP_ERROR;
        set_error("sntp send failed");
        return TIKU_VFS_EIO;
    }
    ntp_state = TIKU_NET_NTP_QUERYING;
    ntp_t0 = tiku_clock_time();
    ntp_last_poll = ntp_t0;
    ntp_last_error[0] = '\0';
    return TIKU_VFS_OK;
}
#endif

int
tiku_net_ntp_sync(uint32_t link_gen)
{
#if TIKU_NET_HAS_SNTP
    if (ntp_state == TIKU_NET_NTP_RESOLVING ||
        ntp_state == TIKU_NET_NTP_QUERYING) {
        return TIKU_VFS_EBUSY;
    }
    if (tiku_kits_net_ipv4_get_link() == NULL) {
        set_error("offline");
        return TIKU_VFS_ENOTSUP;
    }
    ntp_link_gen = link_gen;
    ntp_last_error[0] = '\0';
    tiku_kits_net_udp_init();

    if (parse_ipv4(ntp_server, ntp_resolved_ip)) {
        return begin_sntp_query();
    }

#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    if (tiku_kits_net_dns_get_state() == TIKU_KITS_NET_DNS_STATE_SENT) {
        return TIKU_VFS_EBUSY;
    }
    {
        uint8_t dns_srv[4];
        tiku_kits_net_dns_default_server(dns_srv);
        tiku_kits_net_dns_init();
        if (tiku_kits_net_dns_set_server(dns_srv) != TIKU_KITS_NET_OK ||
            tiku_kits_net_dns_resolve(ntp_server) != TIKU_KITS_NET_OK) {
            ntp_state = TIKU_NET_NTP_ERROR;
            set_error("dns start failed");
            return TIKU_VFS_EIO;
        }
        if (tiku_kits_net_dns_get_state() == TIKU_KITS_NET_DNS_STATE_DONE) {
            if (tiku_kits_net_dns_get_addr(ntp_resolved_ip) == TIKU_KITS_NET_OK) {
                return begin_sntp_query();
            }
            ntp_state = TIKU_NET_NTP_ERROR;
            set_error("dns address error");
            return TIKU_VFS_EIO;
        }
        ntp_state = TIKU_NET_NTP_RESOLVING;
        ntp_t0 = tiku_clock_time();
        ntp_last_poll = ntp_t0;
        return TIKU_VFS_OK;
    }
#else
    ntp_state = TIKU_NET_NTP_ERROR;
    set_error("dns unavailable");
    return TIKU_VFS_ENOTSUP;
#endif
#else
    (void)link_gen;
    return TIKU_VFS_ENOTSUP;
#endif
}

void
tiku_net_ntp_abort(void)
{
#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    if (ntp_state == TIKU_NET_NTP_RESOLVING) {
        (void)tiku_kits_net_dns_abort();
    }
#endif
#if TIKU_NET_HAS_SNTP
    if (ntp_state == TIKU_NET_NTP_QUERYING) {
        (void)tiku_kits_time_ntp_abort();
    }
#endif
    if (ntp_state == TIKU_NET_NTP_RESOLVING ||
        ntp_state == TIKU_NET_NTP_QUERYING) {
        ntp_state = (ntp_last_sync_utc != 0u) ? TIKU_NET_NTP_SYNCED
                                              : TIKU_NET_NTP_IDLE;
    }
}

int
tiku_net_ntp_poll(uint32_t current_link_gen)
{
#if TIKU_NET_HAS_SNTP
    tiku_clock_time_t now;

    if (ntp_state != TIKU_NET_NTP_RESOLVING &&
        ntp_state != TIKU_NET_NTP_QUERYING) {
        return 0;
    }
    if (current_link_gen != ntp_link_gen ||
        tiku_kits_net_ipv4_get_link() == NULL) {
        tiku_net_ntp_abort();
        ntp_state = TIKU_NET_NTP_ERROR;
        set_error("link changed");
        return 1;
    }

    now = tiku_clock_time();
    if ((tiku_clock_time_t)(now - ntp_t0) >= NTP_DEADLINE_TICKS) {
        tiku_net_ntp_abort();
        ntp_state = TIKU_NET_NTP_ERROR;
        set_error("timeout");
        return 1;
    }

#if defined(TIKU_KITS_NET_DNS_ENABLE) && TIKU_KITS_NET_DNS_ENABLE
    if (ntp_state == TIKU_NET_NTP_RESOLVING) {
        tiku_kits_net_dns_state_t ds = tiku_kits_net_dns_get_state();

        if (ds == TIKU_KITS_NET_DNS_STATE_SENT &&
            (tiku_clock_time_t)(now - ntp_last_poll) >= NTP_POLL_TICKS) {
            ntp_last_poll = now;
            (void)tiku_kits_net_dns_poll();
            ds = tiku_kits_net_dns_get_state();
        }
        if (ds == TIKU_KITS_NET_DNS_STATE_DONE) {
            if (tiku_kits_net_dns_get_addr(ntp_resolved_ip) == TIKU_KITS_NET_OK) {
                (void)begin_sntp_query();
            } else {
                ntp_state = TIKU_NET_NTP_ERROR;
                set_error("dns address error");
            }
            return 1;
        }
        if (ds == TIKU_KITS_NET_DNS_STATE_ERROR ||
            ds == TIKU_KITS_NET_DNS_STATE_IDLE) {
            ntp_state = TIKU_NET_NTP_ERROR;
            set_error("dns failed");
            return 1;
        }
        return 0;
    }
#endif

    if (ntp_state == TIKU_NET_NTP_QUERYING) {
        tiku_kits_time_ntp_state_t ns = tiku_kits_time_ntp_get_state();

        if (ns == TIKU_KITS_TIME_NTP_STATE_SENT &&
            (tiku_clock_time_t)(now - ntp_last_poll) >= NTP_POLL_TICKS) {
            ntp_last_poll = now;
            (void)tiku_kits_time_ntp_poll();
            ns = tiku_kits_time_ntp_get_state();
        }
        if (ns == TIKU_KITS_TIME_NTP_STATE_DONE) {
            tiku_kits_time_unix_t t;
            if (tiku_kits_time_ntp_get_time(&t) == TIKU_KITS_TIME_OK &&
                t != 0u) {
                if (tiku_rtc_set_seconds_status(t) == 0) {
                    ntp_last_sync_utc = t;
                    ntp_state = TIKU_NET_NTP_SYNCED;
                    ntp_last_error[0] = '\0';
                } else {
                    ntp_state = TIKU_NET_NTP_ERROR;
                    set_error("rtc commit failed");
                }
            } else {
                ntp_state = TIKU_NET_NTP_ERROR;
                set_error("invalid sntp time");
            }
            return 1;
        }
        if (ns == TIKU_KITS_TIME_NTP_STATE_ERROR ||
            ns == TIKU_KITS_TIME_NTP_STATE_IDLE) {
            ntp_state = TIKU_NET_NTP_ERROR;
            set_error("sntp failed");
            return 1;
        }
    }
    return 0;
#else
    (void)current_link_gen;
    return 0;
#endif
}

void
tiku_net_ntp_status(tiku_net_ntp_status_t *out)
{
    if (out == NULL) {
        return;
    }
    out->state = ntp_state;
    memcpy(out->server, ntp_server, sizeof out->server);
    out->last_sync_utc = ntp_last_sync_utc;
    memcpy(out->last_error, ntp_last_error, sizeof out->last_error);
}

const char *
tiku_net_ntp_state_name(tiku_net_ntp_state_t state)
{
    static const char *const names[] = {
        "idle", "resolving", "querying", "synced", "error"
    };
    unsigned idx = (unsigned)state;

    return (idx < sizeof names / sizeof names[0]) ? names[idx] : "unknown";
}
