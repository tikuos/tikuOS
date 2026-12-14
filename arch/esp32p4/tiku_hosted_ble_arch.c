/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_ble_arch.c - Bluetooth HCI over ESP-Hosted on the P4X SDIO bus.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_sdio_select_arch.h"
#include "tiku_hosted_ble_arch.h"
#include "tiku_sdmmc_arch.h"
#include "tiku_systimer_arch.h"
#include "tiku_esp32p4_regs.h"
#include <string.h>

enum { HEADER = 12, STAGE = 512, PACKET_END = 0x1f800, COUNT_MASK = 0xfffff };
enum { DOWN, RESET_LOW, BOOT, SELECT, INIT, ONLINE, FAILED };
static struct {
    unsigned phase;
    uint8_t step;
    uint32_t rca, start, due, consumed, credits_used;
    uint16_t sequence, length, filled, target, cursor, available;
    uint32_t batch_left;
} radio;
static uint8_t rx[2048];
static uint8_t dma_rx[STAGE] __attribute__((aligned(64)));
static uint8_t tx[STAGE] __attribute__((aligned(64)));

/** @brief Read a counter that the peer may advance between byte accesses. */
static int counter(unsigned reg, uint32_t mask, uint32_t *out)
{
    uint32_t prev = 0;
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        uint32_t value = 0;
        for (unsigned i = 0; i < 4; i++) {
            uint8_t b;
            if (tiku_p4_sdmmc_byte(0, 1, reg + i, &b))
                return -1;
            value |= (uint32_t)b << (i * 8);
        }
        value &= mask;
        if (attempt && value == prev) {
            *out = value;
            return 1;
        }
        prev = value;
    }
    return 0;
}

/** @brief Complete one FIFO transfer under the system timer deadline. */
static int transfer(int writing, uint8_t *buffer, unsigned length, unsigned remaining)
{
    int rc = tiku_p4_sdmmc_start(writing, 1, PACKET_END - remaining, 1, buffer, length, STAGE);
    if (rc)
        return -1;
    uint64_t start, now;
    if (!tiku_p4_systimer_read(&start)) {
        for (unsigned spins = 0; spins < 100000; spins++) {
            rc = tiku_p4_sdmmc_poll();
            if (rc == TIKU_IPC_OK)
                return 0;
            if (rc != TIKU_IPC_AGAIN || tiku_p4_systimer_read(&now) ||
                ((now - start) & TIKU_P4_SYSTIMER_MASK) > 160000)
                break;
        }
    }
    tiku_p4_sdmmc_abort();
    return -1;
}

/** @brief Refill the DMA stage from the C6 byte counter's current batch. */
static int refill(void)
{
    if (!radio.batch_left) {
        uint32_t offered;
        int rc = counter(0x60, COUNT_MASK, &offered);
        if (rc <= 0)
            return rc;
        radio.batch_left = (offered - radio.consumed) & COUNT_MASK;
        if (!radio.batch_left)
            return 0;
        if (radio.batch_left > PACKET_END)
            return -1;
    }
    unsigned n = radio.batch_left > STAGE ? STAGE : radio.batch_left;
    if (transfer(0, dma_rx, n, radio.batch_left))
        return -1;
    radio.batch_left -= n;
    radio.consumed = (radio.consumed + n) & COUNT_MASK;
    radio.cursor = 0;
    radio.available = n;
    return 1;
}

/** @brief Assemble one ESP-Hosted frame across DMA boundaries. */
static int receive_frame(void)
{
    if (!radio.target)
        radio.target = HEADER;
    while (radio.filled < radio.target) {
        if (radio.cursor == radio.available) {
            int rc = refill();
            if (rc <= 0)
                return rc;
        }
        unsigned n = radio.target - radio.filled;
        if (n > (unsigned)(radio.available - radio.cursor))
            n = radio.available - radio.cursor;
        memcpy(rx + radio.filled, dma_rx + radio.cursor, n);
        radio.cursor += n;
        radio.filled += n;
        if (radio.target == HEADER && radio.filled == HEADER) {
            unsigned len = rx[2] | ((unsigned)rx[3] << 8);
            if (rx[4] != HEADER || rx[5] || len > sizeof rx - HEADER ||
                len > radio.available - radio.cursor + radio.batch_left)
                return -1;
            radio.target = HEADER + len;
        }
    }
    radio.length = radio.filled;
    radio.filled = radio.target = 0;
    return 1;
}

/** @brief Recognize the C6 initialization TLVs and its Bluetooth SDIO capability. */
static int has_hci(const uint8_t *p, unsigned n)
{
    if (n < 2 || p[0] != 0x22 || p[1] != n - 2)
        return 0;
    int c6 = 0, hci = 0;
    for (unsigned i = 2; i < n;) {
        if (n - i < 2 || p[i + 1] > n - i - 2)
            return 0;
        unsigned len = p[i + 1];
        if (len == 1 && p[i] == 0x12)
            c6 = p[i + 2] == 13;
        if (len == 1 && p[i] == 0x11)
            hci = (p[i + 2] & 0x0c) == 0x0c;
        i += 2 + len;
    }
    return c6 && hci;
}

int tiku_p4_hosted_ble_open(void)
{
    if (radio.phase != DOWN)
        return -1;
    int rc = tiku_p4_sdmmc_open();
    if (rc) {
        if (rc != TIKU_IPC_BUSY)
            tiku_p4_sdmmc_close();
        return -1;
    }
    memset(&radio, 0, sizeof radio);
    radio.start = tiku_p4_systimer_ticks();
    radio.due = radio.start + 4;
    tiku_p4_sdmmc_peer_enable(0);
    radio.phase = RESET_LOW;
    return 0;
}

void tiku_p4_hosted_ble_close(void)
{
    if (radio.phase != DOWN && tiku_p4_sdmmc_close() == TIKU_IPC_OK)
        radio.phase = DOWN;
}

int tiku_p4_hosted_ble_prepare(void)
{
    uint32_t now = tiku_p4_systimer_ticks();
    if (radio.phase == ONLINE)
        return 1;
    if (radio.phase == FAILED || radio.phase == DOWN)
        return -1;
    if (now - radio.start >= 4 * 128)
        goto fault;
    if (radio.phase == RESET_LOW || radio.phase == BOOT) {
        if ((int32_t)(now - radio.due) < 0)
            return 0;
        if (radio.phase == RESET_LOW) {
            tiku_p4_sdmmc_peer_enable(1);
            radio.due = now + 128;
            radio.phase = BOOT;
            return 0;
        }
        radio.step = 1;
        radio.phase = SELECT;
    }
    if (radio.phase == SELECT) {
        if ((int32_t)(now - radio.due) < 0)
            return 0;
        radio.due = now + 1;
        int rc = tiku_p4_sdmmc_select(&radio.step, &radio.rca);
        if (rc == TIKU_IPC_AGAIN)
            return 0;
        if (rc != TIKU_IPC_OK)
            goto fault;
        uint8_t value = 3;
        if (tiku_p4_sdmmc_byte(1, 0, 4, &value))
            goto fault;
        value = 1;
        if (tiku_p4_sdmmc_byte(1, 1, 0x8c, &value))
            goto fault;
        radio.phase = INIT;
    }
    int rc = receive_frame();
    if (!rc)
        return 0;
    if (rc < 0 || radio.length < HEADER || (rx[0] & 15) != 5)
        goto fault;
    unsigned offset = rx[4] | (rx[5] << 8), len = rx[2] | (rx[3] << 8);
    if (offset != HEADER || len > radio.length - offset || !has_hci(rx + offset, len))
        goto fault;
    radio.phase = ONLINE;
    return 1;
fault:
    radio.phase = FAILED;
    return -1;
}

/** @brief Encode one H4 packet in a host-to-C6 transport frame. */
static int send_hci(const uint8_t *p, uint16_t n)
{
    uint32_t credits;
    if (radio.phase != ONLINE || !p || n < 2 || n - 1u > STAGE - HEADER)
        return -1;
    if (counter(0x44, 0x0fff0000, &credits) != 1 ||
        !(((credits >> 16) - radio.credits_used) & 0x0fff))
        return -1;
    unsigned size = n - 1;
    memset(tx, 0, HEADER);
    tx[0] = 4;
    tx[2] = size;
    tx[3] = size >> 8;
    tx[4] = HEADER;
    tx[8] = radio.sequence;
    tx[9] = radio.sequence >> 8;
    tx[11] = p[0];
    memcpy(tx + HEADER, p + 1, size);
    if (transfer(1, tx, HEADER + size, HEADER + size)) {
        radio.phase = FAILED;
        return -1;
    }
    radio.sequence++;
    radio.credits_used++;
    return 0;
}

/** @brief Deliver one H4 packet, consuming control-plane frames separately. */
static int recv_hci(uint8_t *out, uint16_t capacity)
{
    if (radio.phase != ONLINE || !out)
        return -1;
    int rc = receive_frame();
    if (rc < 0)
        goto fault;
    if (!rc || (rx[0] & 15) != 4)
        return 0;
    unsigned len = radio.length - HEADER;
    if (len > capacity)
        return -1;
    memcpy(out, rx + HEADER, len);
    return len;
fault:
    radio.phase = FAILED;
    return -1;
}

static int ready(void)
{
    return radio.phase == ONLINE;
}
static const char *version(void)
{
    return "ESP32-C6 ESP-Hosted SDIO";
}
const tiku_bt_transport_t tiku_p4_hosted_ble_transport = {
    .send = send_hci, .recv = recv_hci, .is_ready = ready, .version = version};
