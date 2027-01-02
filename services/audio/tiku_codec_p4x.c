/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_codec_p4x.c - Counts the P4X codec's users on the I2C bus.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_codec_p4x.h"
#include <interfaces/bus/tiku_i2c_bus.h>

static unsigned holds;
static int owns_bus;

int tiku_codec_p4x_hold(void)
{
    if (holds == 0 && !tiku_i2c_get_config()) {
        const tiku_i2c_config_t config = {TIKU_I2C_SPEED_FAST};
        if (tiku_i2c_init(&config)) return -1;
        owns_bus = 1;
    }
    holds++;
    return 0;
}

void tiku_codec_p4x_drop(void)
{
    if (holds == 0 || --holds != 0) return;
    if (owns_bus) tiku_i2c_close();
    owns_bus = 0;
}
