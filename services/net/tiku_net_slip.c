/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_net_slip.c - managed SLIP transport implementation.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_net_slip.h"
#include <kernel/vfs/tiku_vfs.h>
#include <services/console/tiku_console.h>
#include <tikukits/net/tiku_kits_net.h>
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>
#include <string.h>

#ifndef TIKU_BOARD_UART_BAUD
#define TIKU_BOARD_UART_BAUD 115200UL
#endif

static uint8_t slip_rx_buf[TIKU_KITS_NET_MTU];
static uint8_t slip_attached;
static uint32_t slip_baud = (uint32_t)TIKU_BOARD_UART_BAUD;
static uint32_t slip_tx_pkts;
static uint32_t slip_rx_pkts;
static uint32_t slip_rx_err;
static uint32_t slip_tx_drops;
static tiku_net_slip_tx_fn slip_tx_hook;

/*---------------------------------------------------------------------------*/
/* THE IPV4 LINK                                                             */
/*---------------------------------------------------------------------------*/

/** @brief Console 0x40 channel callback: deliver complete IPv4 datagram. */
static void
slip_rx_frame(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;

    if (!slip_attached) {
        return;
    }
    if (len < TIKU_KITS_NET_IPV4_HDR_LEN || len > TIKU_KITS_NET_MTU) {
        slip_rx_err++;
        return;
    }
    slip_rx_pkts++;
    tiku_kits_net_ipv4_input(buf, (uint16_t)len);
}

/** @brief The link's send: one datagram through the TX hook, or as a console
 *         frame when none is set.
 *  @return TIKU_KITS_NET_OK; or an error, counted in tx_drops: _NOLINK while
 *          stopped, _PARAM for no bytes, _OVERFLOW when it was not taken */
static int8_t
managed_slip_send(const uint8_t *pkt, uint16_t len)
{
    int rc;

    if (!slip_attached) {
        slip_tx_drops++;
        return TIKU_KITS_NET_ERR_NOLINK;
    }
    if (pkt == NULL || len == 0u) {
        slip_tx_drops++;
        return TIKU_KITS_NET_ERR_PARAM;
    }
    if (slip_tx_hook != NULL) {
        rc = slip_tx_hook(pkt, len);
    } else {
        /* Pass first octet (e.g. 0x45) as marker and remaining bytes as body
         * so 0x45 appears on the wire once via the single console transmitter. */
        rc = tiku_console_send_frame(pkt[0], NULL, 0u,
                                     pkt + 1, (size_t)(len - 1u));
        if (rc == 0) {
            tiku_console_flush();
        }
    }
    if (rc != 0) {
        slip_tx_drops++;
        return TIKU_KITS_NET_ERR_OVERFLOW;
    }
    slip_tx_pkts++;
    return TIKU_KITS_NET_OK;
}

/** @brief The link's receive poll: 0, as slip_rx_frame() gets the datagrams. */
static uint8_t
managed_slip_poll_rx(uint8_t *buf, uint16_t buf_size, uint16_t *pos)
{
    /* Console channel owns serial RX exclusively; never poll UART directly. */
    (void)buf;
    (void)buf_size;
    (void)pos;
    return 0u;
}

static const tiku_kits_net_link_t managed_slip_link = {
    .send    = managed_slip_send,
    .poll_rx = managed_slip_poll_rx,
    .name    = "SLIP"
};

/*---------------------------------------------------------------------------*/
/* TRANSPORT OPERATIONS                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Take the console channel of frames that begin with 0x4x, IPv4's
 *         version, and make SLIP the IPv4 link.
 *  @return TIKU_VFS_OK, or TIKU_VFS_E2BIG without a free channel */
static int
slip_start(void *ctx, uint32_t link_gen)
{
    (void)ctx;
    (void)link_gen;

    if (!slip_attached) {
        if (tiku_console_add_channel(0x40u, 0xF0u, 1u, slip_rx_frame, NULL,
                                     slip_rx_buf, sizeof slip_rx_buf) < 0) {
            return TIKU_VFS_E2BIG;
        }
        slip_attached = 1u;
    }
    tiku_kits_net_ipv4_set_link(&managed_slip_link);
    return TIKU_VFS_OK;
}

/** @brief Give the console channel back; complete on return. */
static int
slip_stop(void *ctx)
{
    (void)ctx;

    if (slip_attached) {
        tiku_console_remove_channel(0x40u, 0xF0u);
        slip_attached = 0u;
    }
    return TIKU_VFS_OK;
}

/** @brief 1 while the console channel is held, which is all SLIP needs. */
static int
slip_link_ready(void *ctx)
{
    (void)ctx;
    return slip_attached ? 1 : 0;
}

/** @brief Copy the baud rate and the counters into @p out. */
static void
slip_get_stats(void *ctx, tiku_net_slip_stats_t *out)
{
    (void)ctx;

    out->active = slip_attached;
    out->baud = slip_baud;
    out->tx_pkts = slip_tx_pkts;
    out->rx_pkts = slip_rx_pkts;
    out->rx_err = slip_rx_err;
    out->tx_drops = slip_tx_drops;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

void
tiku_net_slip_set_tx(tiku_net_slip_tx_fn tx_fn)
{
    slip_tx_hook = tx_fn;
}

void
tiku_net_slip_set_baud(uint32_t baud)
{
    if (baud > 0u) {
        slip_baud = baud;
    }
}

void
tiku_net_slip_reset(void)
{
    if (slip_attached) {
        tiku_console_remove_channel(0x40u, 0xF0u);
        slip_attached = 0u;
    }
    slip_tx_pkts = 0u;
    slip_rx_pkts = 0u;
    slip_rx_err = 0u;
    slip_tx_drops = 0u;
    slip_tx_hook = NULL;
    slip_baud = (uint32_t)TIKU_BOARD_UART_BAUD;
}

int
tiku_net_slip_register(void)
{
    static const uint8_t default_addr[4] = TIKU_KITS_NET_IP_ADDR;
    tiku_net_transport_t desc;

    memset(&desc, 0, sizeof desc);
    desc.id = "slip";
    desc.kind = TIKU_NET_KIND_SLIP;
    desc.caps = TIKU_NET_CAP_STATIC | TIKU_NET_CAP_LINK_COUNTERS;
    desc.default_cfg.mode = TIKU_NET_MODE_STATIC;
    memcpy(desc.default_cfg.address, default_addr, 4u);
    desc.default_cfg.netmask[0] = 255u;
    desc.default_cfg.netmask[1] = 255u;
    desc.default_cfg.netmask[2] = 255u;
    desc.default_cfg.netmask[3] = 0u;
    desc.start = slip_start;
    desc.stop = slip_stop;
    desc.link_ready = slip_link_ready;
    desc.slip_stats = slip_get_stats;

    return tiku_net_mgr_register(&desc);
}
