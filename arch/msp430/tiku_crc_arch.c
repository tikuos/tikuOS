/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crc_arch.c - CRC-32 on the MSP430's CRC32 module (SLAU367P, 16).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <msp430.h>
#include <hal/tiku_crc_hal.h>

/** @brief Two bytes at an even address of any buffer. */
typedef uint16_t __attribute__((may_alias)) pair_t;

uint32_t tiku_crc32_arch_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = data;
    size_t words;

    /* CRC-32 has the first bit of a byte last, which is the order of the
     * module's data register and of its reversed result.  That result is
     * also where a sum goes on from; its word 1 is the low half. */
    CRC32RESRW1 = (uint16_t)crc;
    CRC32RESRW0 = (uint16_t)(crc >> 16);
    if (((uintptr_t)p & 1u) != 0u && len != 0u) {
        CRC32DIW0_L = *p++;
        len--;
    }
    for (words = len / 2u; words != 0u; words--) {
        CRC32DIW0 = *(const pair_t *)(const void *)p;
        p += 2;
    }
    if ((len & 1u) != 0u) {
        CRC32DIW0_L = *p;
    }
    return (uint32_t)CRC32RESRW0 << 16 | CRC32RESRW1;
}
