/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_psram_arch.h - CPU0 octal PSRAM and cache ownership.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32S31_PSRAM_ARCH_H_
#define TIKU_ESP32S31_PSRAM_ARCH_H_
#include <stdint.h>
#define TIKU_S31_PSRAM_BASE 0x50000000u
#define TIKU_S31_PSRAM_BYTES 0x01000000u
#define TIKU_S31_PSRAM_LINE 64u
/** @brief Initialize 16 MiB AP PSRAM at the selected 20/40/80 MHz; return zero on success.
 * @note CPU0 boot, interrupts masked, HP1 parked, no DMA or previous PSRAM
 * users. Owns PMA entry 0 and the PSRAM supply/controller; 40/80 MHz also
 * configure CPLL before other PLL users start. Writes the first
 * 64 bytes before publishing capacity. Repeated successful calls do nothing.
 */
int tiku_s31_psram_init(void);
#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
/** @brief Program PMA entry 0 on an additional core to match CPU0's PSRAM window.
 *  @return Zero when PSRAM is inactive or entry 0 reads back, else -1. */
int tiku_s31_psram_core_init(void);
#endif
/** @brief Return mapped bytes, or zero if initialization failed. */
uint32_t tiku_s31_psram_size(void);
/** @brief Return the last initialization stage, 0..5; 5 means initialization completed. */
unsigned tiku_s31_psram_stage(void);
/** @brief At 200 MHz, the read tuning chosen at init: the DQS phase in bits
 *  17:16, the first passing delay setting in 15:8 and the number passing in
 *  a row in 7:0; 0 at other rates or before init. */
uint32_t tiku_s31_psram_tuning(void);
/**
 * @brief Write back owned 64-byte lines; optionally invalidate them afterward.
 * @note Nonempty aligned span within mapped PSRAM, foreground CPU0 context.
 * The caller excludes DMA and other users of the span. Returns zero on success.
 * A timeout marks the backend unavailable; reset before further PSRAM use.
 */
int tiku_s31_psram_sync(void *address, uint32_t length, uint8_t invalidate);
/**
 * @brief Publish initialized PSRAM code to CPU0 instruction fetch.
 * The span follows the bounds, alignment, ownership and context requirements
 * of tiku_s31_psram_sync(). The caller enables the instruction bus and
 * sets executable permissions before calling the published code.
 * @return Zero on success, -1 if either cache operation fails.
 */
int tiku_s31_psram_publish_code(void *address, uint32_t length);
/**
 * @brief Discard owned cache lines around a complete DMA overwrite; return zero on success.
 * @note The span obeys sync's alignment, bounds and context rules. The caller
 * excludes CPU writes throughout DMA ownership. Discard before DMA only
 * when the transfer overwrites the complete span; invalidate after completion.
 * Dirty CPU data in the span is discarded.
 */
int tiku_s31_psram_invalidate(void *address, uint32_t length);
#ifdef TIKU_S31_PSRAM_TEST
/**
 * @brief Read 64 physical bytes into aligned SRAM without cache writeback.
 * @note Qualification only: no concurrent PSRAM or DMA access. Byte offset
 * must be 64-byte aligned. Returns zero on success, -1 on invalid input or timeout.
 */
int tiku_s31_psram_read_physical(uint32_t offset, uint32_t data[16]);
#endif
#endif
