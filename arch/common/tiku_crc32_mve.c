/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crc32_mve.c - CRC-32 by carry-less products on MVE.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <hal/tiku_crc_hal.h>
#if TIKU_CRC32_UNIT
#include <arm_mve.h>

#if defined(PLATFORM_AMBIQ)
#include <arch/ambiq/tiku_cpu_freq_boot_arch.h>
#endif

/** @brief Bytes below which waking the vector unit costs more than it saves. */
#define FOLD_MIN  48u

/** @brief x^159 modulo the polynomial, bit-reversed: a product with it moves a
 *         sum 128 bits on. */
#define FOLD_128  0xae689191u

/** @brief A byte at a time, by tables of its low and its high four bits. */
static uint32_t by_bytes(uint32_t crc, const uint8_t *p, size_t len)
{
    static const uint32_t low[16] = {
        0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau,
        0x076dc419u, 0x706af48fu, 0xe963a535u, 0x9e6495a3u,
        0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u,
        0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u
    };
    static const uint32_t high[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };

    for (; len != 0u; len--) {
        crc ^= *p++;
        crc = crc >> 8 ^ low[crc & 15u] ^ high[crc >> 4 & 15u];
    }
    return crc;
}

/* The sum of 16 bytes moves on to the next 16 as the products of its eight
 * halves with the two halves of FOLD_128.  A product begins 0, 2 or 4 bytes
 * after its half did, and what passes the end of a vector (up to four bytes)
 * goes to the one behind the next, or into the running sum at the end. */
static uint32_t __attribute__((noinline)) by_vectors(uint32_t crc,
                                                     const uint8_t *p,
                                                     size_t len)
{
    uint16x8_t sum;
    uint32_t state[4], past2 = 0u, past4 = 0u;
    size_t folds;

#if defined(PLATFORM_AMBIQ)
    tiku_ambiq_vector_hold();
#endif
    folds = len / 16u - 1u;
    len %= 16u;
    sum = vreinterpretq_u16_u8(vldrbq_u8(p));
    sum = veorq_u16(sum, vreinterpretq_u16_u32(
                             vsetq_lane_u32(crc, vdupq_n_u32(0u), 0)));
    for (p += 16; folds != 0u; folds--, p += 16) {
        const uint16x8_t k0 = vdupq_n_u16((uint16_t)FOLD_128);
        const uint16x8_t k1 = vdupq_n_u16((uint16_t)(FOLD_128 >> 16));
        uint32x4_t at0 = vmullbq_poly_p16(sum, k0);
        uint32x4_t at2 = vmulltq_poly_p16(sum, k0);
        uint32x4_t at4 = vmulltq_poly_p16(sum, k1);

        at2 = veorq_u32(at2, vmullbq_poly_p16(sum, k1));
        at2 = vshlcq_u32(at2, &past2, 16);
        at4 = vshlcq_u32(at4, &past4, 32);
        at0 = veorq_u32(veorq_u32(at0, at2), at4);
        sum = veorq_u16(vreinterpretq_u16_u32(at0),
                        vreinterpretq_u16_u8(vldrbq_u8(p)));
    }
    vstrwq_u32(state, vreinterpretq_u32_u16(sum));
    past2 ^= past4;
    crc = by_bytes(0u, (const uint8_t *)state, 16u) ^ past2;
    return by_bytes(crc, p, len);
}

/* by_vectors() stands apart: it saves vector registers when it starts, which
 * wakes the unit. */
uint32_t tiku_crc32_arch_update(uint32_t crc, const void *data, size_t len)
{
    return len < FOLD_MIN ? by_bytes(crc, data, len)
                          : by_vectors(crc, data, len);
}
#endif
