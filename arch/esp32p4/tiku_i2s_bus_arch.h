/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2s_bus_arch.h - I2S0 as the bus to a board codec: the clocks its
 * two directions share, and playback.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32P4_I2S_BUS_ARCH_H_
#define TIKU_ESP32P4_I2S_BUS_ARCH_H_
#include <stdint.h>

#define TIKU_P4_I2S_OK           0
#define TIKU_P4_I2S_ERR_PARAM   -1   /**< a rate off the range, or no source */
#define TIKU_P4_I2S_ERR_STATE   -2   /**< playback is already running */
#define TIKU_P4_I2S_ERR_BUSY    -3   /**< the bus runs at another rate, or a
                                          pad or the interrupt is taken */
#define TIKU_P4_I2S_ERR_NOMEM   -4   /**< no SRAM for the playback ring */

#define TIKU_P4_I2S_RATE_MIN  8000u
#define TIKU_P4_I2S_RATE_MAX 48000u

/** Playback's DMA ring: buffers, and mono samples in each. */
#define TIKU_P4_I2S_TX_BUFS     16u
#define TIKU_P4_I2S_TX_SAMPLES 256u

/** @brief Puts the next @p n mono samples into @p out; called from the DMA
 *         interrupt.  @p fault is 1 after a DMA error, which ends playback:
 *         @p out is then NULL and @p n 0. */
typedef void (*tiku_p4_i2s_source_t)(int16_t *out, unsigned n, int fault);

/**
 * @brief Take a share of the bus at @p rate_hz.
 *
 * The first share claims the MCLK, BCLK and WS pads and starts the clocks:
 * MCLK at 256 times the rate, two 16-bit Philips slots, silence on the data
 * line.  A later share succeeds only at the rate the bus runs at.
 * @return TIKU_P4_I2S_OK, or a negative TIKU_P4_I2S_ERR_* with nothing taken
 */
int tiku_p4_i2s_bus_open(uint32_t rate_hz);

/** @brief Give one share back; the last stops the clocks and restores the
 *         pads.  Without a share it does nothing. */
void tiku_p4_i2s_bus_close(void);

/** @brief The rate the bus runs at, 0 while it is stopped. */
uint32_t tiku_p4_i2s_bus_rate(void);

/**
 * @brief Take a share of the bus and play what @p source supplies, in both
 *        slots.  A sample is heard TIKU_P4_I2S_TX_BUFS buffers after the
 *        source supplied it.
 * @return TIKU_P4_I2S_OK, or a negative TIKU_P4_I2S_ERR_* with nothing held
 */
int tiku_p4_i2s_tx_start(uint32_t rate_hz, tiku_p4_i2s_source_t source);

/** @brief Switch the board's speaker amplifier while playback runs; the
 *         amplifier is off from tiku_p4_i2s_tx_start() until this turns it
 *         on. */
void tiku_p4_i2s_amplifier(int on);

/** @brief End playback, free its ring and give back its share of the bus; a
 *         repeat does nothing. */
void tiku_p4_i2s_tx_stop(void);
#endif
