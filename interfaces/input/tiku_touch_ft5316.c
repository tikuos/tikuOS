/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 * tiku_touch_ft5316.c - FT5316 contacts over the I2C input interface.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_touch.h"
#include <interfaces/bus/tiku_i2c_bus.h>

#define FT5316_ADDR    0x38U
#define FT5316_FRAME   0x00U
#define FT5316_STATUS  0x02U
#define FT5316_FIRST   0x03U
#define FT5316_VENDOR  0xA8U
#define FT5316_POINTS  5U
#define FT5316_STRIDE  6U

/** @brief Read a register span in one repeated-start transaction. */
static int read_registers(uint8_t address, uint8_t *data, uint16_t count)
{
    return tiku_i2c_write_read(FT5316_ADDR, &address, 1, data, count);
}

int tiku_touch_probe(void)
{
    uint8_t vendor;
    return read_registers(FT5316_VENDOR, &vendor, 1);
}

int tiku_touch_poll(tiku_touch_report_t *report)
{
    uint8_t data[FT5316_FIRST + FT5316_POINTS * FT5316_STRIDE];
    unsigned seen = 0U;

    if (!report) {
        return TIKU_I2C_ERR_PARAM;
    }
    *report = (tiku_touch_report_t){0};
    int rc = read_registers(FT5316_FRAME, data, sizeof data);
    if (rc != TIKU_I2C_OK) {
        report->cancel = 1;
        return rc;
    }

    unsigned count = data[FT5316_STATUS] & 15U;
    if (count > FT5316_POINTS) {
        report->cancel = 1;
        return TIKU_I2C_ERR_PARAM;
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *point = &data[FT5316_FIRST + i * FT5316_STRIDE];
        unsigned event = point[0] >> 6;
        unsigned id = point[2] >> 4;
        if (event == 1U) {
            continue;
        }
        if (event == 3U || (seen & (1U << id))) {
            report->count = 0;
            report->cancel = 1;
            return TIKU_I2C_ERR_PARAM;
        }
        seen |= 1U << id;
        report->contacts[report->count++] = (tiku_touch_contact_t){
            (uint16_t)(((point[0] & 15U) << 8) | point[1]),
            (uint16_t)(((point[2] & 15U) << 8) | point[3]),
            (uint8_t)id
        };
    }
    report->fresh = 1;
    return TIKU_I2C_OK;
}
