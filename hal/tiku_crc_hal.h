/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crc_hal.h - CRC-32 in the port's code.
 *
 * TIKU_CRC32_UNIT: the port has the call below, on a CRC module (MSP430FR5994,
 * FR6989) or on a vector unit (Apollo510).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRC_HAL_H_
#define TIKU_CRC_HAL_H_

#include <stddef.h>
#include <stdint.h>

#ifndef TIKU_CRC32_UNIT
#define TIKU_CRC32_UNIT 0
#endif

/**
 * @brief Continue a CRC-32 over @p len bytes at any address:
 *        tiku_nvm_crc32_update() (kernel/memory/tiku_nvm_mirror.h).
 *
 * A CRC module works on one sum at a time, so no call comes from an interrupt
 * handler.
 */
uint32_t tiku_crc32_arch_update(uint32_t crc, const void *data, size_t len);

#endif /* TIKU_CRC_HAL_H_ */
