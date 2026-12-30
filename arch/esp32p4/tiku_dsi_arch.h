/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_dsi_arch.h - Revision 3 MIPI DSI host in two-lane video mode.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_P4_DSI_ARCH_H_
#define TIKU_P4_DSI_ARCH_H_
#include <stdint.h>

/** @brief Power and lock the two D-PHY lanes at 900 Mbit/s, using XTAL40.
 * @return Zero on success, a negative value on regulator or link timeout.
 */
int tiku_p4_dsi_init(void);
/** @brief Send a DCS short write on virtual channel zero in command mode.
 * @param parameter A byte or -1 for a command with no payload.
 */
int tiku_p4_dsi_command(uint8_t command, int parameter);
/** @brief Read a DCS register while scanout DMA is idle. Preserve the host mode. */
int tiku_p4_dsi_read(uint8_t command, uint8_t *value);
/** @brief Start the host color bars using 1024 by 600 EK79007 video timing. */
int tiku_p4_dsi_pattern(void);
/** @brief Return one for a 64-byte aligned DMA-reachable full framebuffer. */
int tiku_p4_dsi_valid_frame(const uint16_t *pixels);
/** @brief Start continuous RGB565 scanout. CPU0 owns the display channel. */
int tiku_p4_dsi_start(const uint16_t *pixels);
/** @brief Queue a cache-clean, disjoint frame: the channel reads it from the
 *         next frame start, or the one after while the last two of a frame's
 *         eight blocks run. */
int tiku_p4_dsi_queue(const uint16_t *pixels);
/** @brief Return the bridge's latched FIFO underrun indication. */
int tiku_p4_dsi_underrun(void);
/** @brief Return one once the channel reads the frame, zero while it reads
 *         another, negative on fault. */
int tiku_p4_dsi_showing(const uint16_t *pixels);
/** @brief Have @p shown called from the display channel's interrupt when it
 *         finds that the channel reads the queued frame; NULL ends the calls. */
void tiku_p4_dsi_notify(void (*shown)(void));
/** @brief Disable DPI and abort the display channel. */
void tiku_p4_dsi_stop(void);

/** @brief Report bridge or host payload underrun (bit 0) and bridge VSYNC (bit 1).
 * @note Foreground observer with exclusive access. Returns the frames the
 * channel has read to their end and its latched error in the supplied outputs.
 */
uint32_t tiku_p4_dsi_events(uint32_t *transfers, int *error);
#endif
