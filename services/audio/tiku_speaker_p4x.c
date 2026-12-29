/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_speaker_p4x.c - P4X speaker service binding for I2S0, the ES8311 and
 * the board's amplifier.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_speaker.h"
#include "tiku_codec_p4x.h"
#include <arch/esp32p4/tiku_i2s_bus_arch.h>
#include <drivers/audio/es8311/tiku_drv_audio_es8311.h>

int tiku_speaker_arch_open(uint32_t hz)
{
    if (tiku_codec_p4x_hold() != 0) return -1;
    if (tiku_p4_i2s_tx_start(hz, tiku_speaker_next) == TIKU_P4_I2S_OK) {
        if (tiku_drv_audio_es8311_dac_open(hz) == 0) {
            tiku_p4_i2s_amplifier(1);
            return 0;
        }
        tiku_p4_i2s_tx_stop();
    }
    tiku_codec_p4x_drop();
    return -1;
}

/* 1 percent is half a decibel: 100 is full scale, 1 is 49.5 dB below it. */
int tiku_speaker_arch_volume(int percent)
{
    return tiku_drv_audio_es8311_volume(percent > 0 ? percent - 100
                                                    : TIKU_DRV_AUDIO_ES8311_MUTE);
}

void tiku_speaker_arch_close(void)
{
    tiku_p4_i2s_amplifier(0);
    (void)tiku_drv_audio_es8311_dac_close();
    tiku_p4_i2s_tx_stop();
    tiku_codec_p4x_drop();
}
