/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_codec_p4x.h - The P4X codec's I2C bus, shared by the microphone and
 * speaker bindings.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_CODEC_P4X_H_
#define TIKU_CODEC_P4X_H_

/** @brief Hold the I2C bus open for the codec, opening it when no driver
 *         has; 0 on success. */
int tiku_codec_p4x_hold(void);

/** @brief Give one hold back; the last closes a bus the first opened. */
void tiku_codec_p4x_drop(void);

#endif
