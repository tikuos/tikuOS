/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_ble_arch.c - Bluetooth HCI client over the shared P4X SDIO owner.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hosted_ble_arch.h"
#include "tiku_hosted_sdio_arch.h"

static uint8_t  ble_open;
static uint8_t  ble_ready;
static uint32_t ble_gen;

static int ble_valid(void)
{
    return ble_open && ble_ready &&
           ble_gen == tiku_p4_hosted_sdio_generation() &&
           tiku_p4_hosted_sdio_ready();
}

int tiku_p4_hosted_ble_open(void)
{
    if (ble_open) {
        return -1;
    }
    if (tiku_p4_hosted_sdio_acquire(TIKU_P4_HOSTED_CLIENT_BLE) != 0) {
        return -1;
    }
    ble_gen = tiku_p4_hosted_sdio_generation();
    ble_open = 1u;
    ble_ready = 0u;
    return 0;
}

void tiku_p4_hosted_ble_close(void)
{
    if (!ble_open) {
        return;
    }
    ble_open = 0u;
    ble_ready = 0u;
    tiku_p4_hosted_sdio_release(TIKU_P4_HOSTED_CLIENT_BLE);
}

int tiku_p4_hosted_ble_prepare(void)
{
    tiku_p4_hosted_info_t info;
    int rc;

    if (!ble_open) {
        return -1;
    }
    if (ble_gen != tiku_p4_hosted_sdio_generation()) {
        ble_ready = 0u;
        return -1;
    }
    if (ble_ready) {
        return 1;
    }
    rc = tiku_p4_hosted_sdio_prepare();
    if (rc <= 0) {
        return rc;
    }
    tiku_p4_hosted_sdio_info(&info);
    if (!info.valid || !info.has_hci) {
        return -1;
    }
    ble_ready = 1u;
    return 1;
}

static int send_hci(const uint8_t *p, uint16_t n)
{
    int rc;

    if (!ble_valid() || !p || n < 2u) {
        return -1;
    }
    rc = tiku_p4_hosted_sdio_send(TIKU_P4_HOSTED_IF_HCI, 0u, 0u, p, n);
    if (rc == TIKU_P4_HOSTED_ERR_IO) {
        ble_ready = 0u;
    }
    return rc == TIKU_P4_HOSTED_OK ? 0 : -1;
}

static int recv_hci(uint8_t *out, uint16_t capacity)
{
    if (!ble_valid() || !out) {
        return -1;
    }
    if (tiku_p4_hosted_sdio_poll() < 0) {
        ble_ready = 0u;
        return -1;
    }
    return tiku_p4_hosted_sdio_recv_hci(out, capacity);
}

static int ready(void)
{
    return ble_valid();
}

static const char *version(void)
{
    return "ESP32-C6 ESP-Hosted SDIO";
}

const tiku_bt_transport_t tiku_p4_hosted_ble_transport = {
    .send = send_hci,
    .recv = recv_hci,
    .is_ready = ready,
    .version = version
};
