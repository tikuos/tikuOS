/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_boot_s31_net.h - IPv4 over the ESP32-S31's own Wi-Fi radio.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_BOOT_S31_NET_H_
#define TIKU_BOOT_S31_NET_H_

/**
 * @brief Start IPv4 over the S31's Wi-Fi radio from a process.
 *
 * A joined station then takes a DHCP lease and an active access point serves
 * leases at 192.168.4.1; each change of role resets the Wi-Fi link first.
 *
 * @param init_driver Nonzero to call tiku_drv_wifi_esp.init() first; zero
 *                    when the driver registry has initialised it.
 */
void tiku_boot_s31_net_start(int init_driver);

#endif
