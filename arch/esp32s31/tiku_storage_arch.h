/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_storage_arch.h - Reserved flash storage and its PSRAM read shadow.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_S31_STORAGE_ARCH_H_
#define TIKU_S31_STORAGE_ARCH_H_
#include <stddef.h>
#include <stdint.h>
#if (TIKU_S31_OWNED_FLASH + 0)
#define TIKU_S31_STORAGE_START 0x00400000u
#define TIKU_S31_MIRROR_A      0x00ff6000u
#define TIKU_S31_MIRROR_B      0x00ffa000u
#define TIKU_S31_STORAGE_END   0x00ffe000u
#define TIKU_S31_STORAGE_VADDR 0x41000000u
#else
#define TIKU_S31_STORAGE_START 0x00e40000u
#define TIKU_S31_MIRROR_A      0x00ff0000u
#define TIKU_S31_MIRROR_B      0x00ff4000u
#define TIKU_S31_STORAGE_END   0x00ff8000u
#endif
#define TIKU_S31_REGION_BYTES  (TIKU_S31_MIRROR_A - TIKU_S31_STORAGE_START)
#define TIKU_S31_MIRROR_BYTES  0x00004000u
#if (TIKU_S31_OWNED_FLASH + 0)
#define TIKU_S31_STORAGE_SHADOW (2u * TIKU_S31_MIRROR_BYTES)
/** @brief Map the assigned file store through the flash data cache. */
int tiku_s31_storage_map(void);
/** @brief Discard cached bytes after a flash update. */
int tiku_s31_storage_invalidate(size_t offset, size_t length);
#else
#define TIKU_S31_STORAGE_SHADOW (TIKU_S31_REGION_BYTES + 2u * TIKU_S31_MIRROR_BYTES)
#endif
/** @brief Require 16 MiB of flash for the reservations, raising the ROM's recorded size to
 *  the capacity the chip's JEDEC ID reports when the bootloader recorded less. */
int tiku_s31_flash_extent(void);
/** @brief Restore flash and replay interrupted sector updates before tier initialization. */
int tiku_s31_storage_init(void);
/** @brief End blank-region provisioning after the layout service establishes ownership. */
void tiku_s31_storage_seal(void);
/** @brief Read, erase or program reserved flash using aligned internal SRAM buffers. */
int tiku_s31_storage_io(unsigned operation, uint32_t address, void *buffer, size_t length);
/** @brief Return nonzero in CPU0 kernel foreground context. */
int tiku_s31_storage_context(void);
#endif
