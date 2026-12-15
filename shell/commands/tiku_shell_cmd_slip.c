/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_slip.c - "slip" command: toggle SLIP/IP on the console line.
 *
 * Registers the IPv4 channel on the console: a frame whose first byte has the
 * IPv4 version nibble (0x4N) goes whole to the IP stack, and text between
 * frames still reaches the shell's line editor.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_cmd_slip.h"
#include <shell/tiku_shell.h>                 /* SHELL_PRINTF */
#include <tikukits/net/tiku_kits_net.h>              /* TIKU_KITS_NET_MTU */
#include <tikukits/net/slip/tiku_kits_net_slip.h>    /* slip_init, slip_link */
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>    /* get/set_link, input */
#include <services/console/tiku_console.h>
#if (TIKU_NET_MGR_ENABLE + 0)
#include <services/net/tiku_net_mgr.h>
#endif

static uint8_t slip_on;       /* the console's IPv4 channel is registered */
static uint8_t link_ready;    /* 1 after the first enable: an IP link is set */
static uint8_t slip_frame_buf[TIKU_KITS_NET_MTU];

/** @brief One IP packet from the console's channel, into the stack. */
static void
slip_frame(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;
    tiku_kits_net_ipv4_input(buf, (uint16_t)len);
}

uint8_t
tiku_shell_cmd_slip_active(void)
{
#if (TIKU_NET_MGR_ENABLE + 0)
    tiku_net_slip_stats_t s;
    return (tiku_net_mgr_slip_stats(&s) == 0 && s.active) ? 1u : 0u;
#else
    return slip_on;
#endif
}

void
tiku_shell_cmd_slip_enable(void)
{
#if (TIKU_NET_MGR_ENABLE + 0)
    /* Managed builds keep link selection exclusively inside tiku_net_mgr. */
    return;
#else
    if (!link_ready) {
        /* Install SLIP as the IP link only when no link is set.  On a WiFi
         * board `wifi up` installs the WiFi link first, and it must stay:
         * ping, ntp and dns call this function there too, and their
         * replies arrive from the radio callback. */
        if (tiku_kits_net_ipv4_get_link() == (const tiku_kits_net_link_t *)0) {
            tiku_kits_net_slip_init();
            tiku_kits_net_ipv4_set_link(&tiku_kits_net_slip_link);
            /* The address is left as it is: the build-time default, or one
             * set through /sys/net/ipv4/address before SLIP was enabled. */
        }
        link_ready = 1;
    }
    slip_on = tiku_console_add_channel(0x40u, 0xF0u, 1u, slip_frame,
                (void *)0, slip_frame_buf, sizeof slip_frame_buf) >= 0;
#endif
}

void
tiku_shell_cmd_slip(uint8_t argc, const char *argv[])
{
    uint8_t want;
    uint8_t active = tiku_shell_cmd_slip_active();

    if (argc >= 2 && argv[1][0] == 'o' && argv[1][1] == 'n') {
        want = 1u;                          /* "slip on"  -> enable */
    } else if (argc >= 2 && argv[1][0] == 'o' && argv[1][1] == 'f') {
        want = 0u;                          /* "slip off" -> disable */
    } else {
        want = active ? 0u : 1u;            /* "slip"     -> toggle */
    }

#if (TIKU_NET_MGR_ENABLE + 0)
    if (tiku_net_mgr_slip_set_active(want) != 0) {
        SHELL_PRINTF("SLIP: %s failed\n", want ? "enable" : "disable");
        return;
    }
    if (want) {
        SHELL_PRINTF("SLIP on. The console line carries SLIP/IP and text.\n");
    } else {
        SHELL_PRINTF("SLIP off.\n");
    }
    (void)slip_on; (void)link_ready; (void)slip_frame_buf; (void)slip_frame;
#else
    if (want) {
        tiku_shell_cmd_slip_enable();
        if (!slip_on) {
            SHELL_PRINTF("SLIP: console channel table is full\n");
            return;
        }
        SHELL_PRINTF("SLIP on. The console line carries SLIP/IP and text;"
                     " drive it with the slmux host tool ('ping <ip>' works"
                     " too).\n");
    } else {
        tiku_console_remove_channel(0x40u, 0xF0u);
        slip_on = 0;
        SHELL_PRINTF("SLIP off -- text only on the console line.\n");
    }
#endif
}
