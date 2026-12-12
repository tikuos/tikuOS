/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_boot_s31_net.c - IPv4 over the ESP32-S31's own Wi-Fi radio.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <tiku.h>
#include "tiku_boot_s31_net.h"
#include <arch/esp32s31/tiku_runtime_arch.h>
#include <drivers/wifi/esp/tiku_drv_wifi_esp.h>
#include <interfaces/wireless/tiku_wireless_ap.h>
#include <tikukits/net/ipv4/tiku_kits_net_dhcp.h>
#include <tikukits/net/ipv4/tiku_kits_net_dhcps.h>
#include <tikukits/net/ipv4/tiku_kits_net_ipv4.h>
#include <tikukits/net/wifi/tiku_kits_net_wifi.h>

TIKU_PROCESS(s31_net_link, "Wi-Fi IP");
TIKU_PROCESS(s31_net_start, "Wi-Fi startup");
static struct tiku_timer link_timer, start_timer;
/* 0 no link, 1 joined station, 2 active access point; 3 before the first
 * check, so that check always installs the link. */
static unsigned link_mode = 3;
static int start_driver;

/** @brief Switch DHCP roles with the radio's station and AP state. */
TIKU_PROCESS_THREAD(s31_net_link, ev, data)
{
    (void)ev; (void)data;
    TIKU_PROCESS_BEGIN();
    for (;;) {
        tiku_timer_set_event(&link_timer, TIKU_CLOCK_SECOND / 8);
        TIKU_PROCESS_WAIT_EVENT();
        tiku_wireless_status_t station;
        tiku_wireless_ap_status_t ap;
        unsigned mode = 0;
        if (!tiku_wireless_ap_status(&ap) && ap.active) mode = 2;
        else if (!tiku_wireless_status(&station) && station.link_state == TIKU_WIRELESS_LINK_JOINED) mode = 1;
        if (mode != link_mode) {
            tiku_kits_net_dhcps_stop(); tiku_kits_net_wifi_reset();
            (void)tiku_kits_net_wifi_init();
            if (mode == 1 && !tiku_kits_net_dhcp_start(station.mac))
                tiku_process_start(&tiku_kits_net_dhcp_process, NULL);
            link_mode = mode;
        }
        if (mode == 2 && !tiku_kits_net_dhcps_start()) tiku_kits_net_dhcps_poll();
    }
    TIKU_PROCESS_END();
}

/** @brief Bring the radio and IPv4 up without holding the boot path. */
TIKU_PROCESS_THREAD(s31_net_start, ev, data)
{
    (void)ev; (void)data;
    TIKU_PROCESS_BEGIN();
    tiku_timer_set_event(&start_timer, 1);
    TIKU_PROCESS_WAIT_EVENT();
    if (start_driver && tiku_drv_wifi_esp.init()) {
        tiku_s31_puts("Wi-Fi unavailable\n");
        TIKU_PROCESS_EXIT();
    }
    tiku_process_start(&tiku_kits_net_process, NULL);
    /* The IPv4 process installs SLIP when it first runs; the Wi-Fi link
     * replaces it after that. */
    while (!tiku_kits_net_ipv4_get_link()) {
        tiku_timer_set_event(&start_timer, 1);
        TIKU_PROCESS_WAIT_EVENT();
    }
    if (tiku_kits_net_wifi_init()) tiku_s31_puts("Wi-Fi IP unavailable\n");
    else tiku_process_start(&s31_net_link, NULL);
    TIKU_PROCESS_END();
}

void tiku_boot_s31_net_start(int init_driver)
{
    start_driver = init_driver;
    tiku_process_start(&s31_net_start, NULL);
}
