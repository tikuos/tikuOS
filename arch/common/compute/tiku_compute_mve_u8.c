/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_mve_u8.c - unsigned byte arithmetic on MVE.
 *
 * Empty when the compiler's target has no integer MVE.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <kernel/compute/tiku_compute_internal.h>
#if defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1)
#include <arm_mve.h>

/* A loop of byte lanes runs its last, partial vector under a predicate, as in
 * tiku_compute_mve.c.  A length fits an int32_t: the Armv8-M memory map has
 * no 2 GB of memory in one piece. */

/** @brief floor(v / 255) of eight products of two bytes: (v + 1 + v / 256) /
 *         256, whose sum stays at or below 65,280. */
static inline uint16x8_t div255(uint16x8_t v)
{
    v = vaddq_u16(vaddq_u16(v, vshrq_n_u16(v, 8)), vdupq_n_u16(1));
    return vshrq_n_u16(v, 8);
}

/** @brief floor(a * b / 255) of each byte, even and odd lanes in turn. */
static inline uint8x16_t mul255(uint8x16_t a, uint8x16_t b)
{
    uint8x16_t even = vreinterpretq_u8_u16(div255(vmullbq_int_u8(a, b)));

    return vmovntq_u16(even, div255(vmulltq_int_u8(a, b)));
}

void tiku_compute_impl_add_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                              uint32_t n)
{
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 16) {
        mve_pred16_t p = vctp8q((uint32_t)left);
        vstrbq_p_u8(dst, vqaddq_u8(vldrbq_z_u8(x, p), vldrbq_z_u8(y, p)), p);
        x += 16;
        y += 16;
        dst += 16;
    }
}

/* The calls that multiply take whole vectors without a predicate and the rest
 * in one step of its own.  GCC 15.2 makes a predicated loop a DLSTP.8 one,
 * where the byte predicate reaches the widening multiply and drops the upper
 * half of the last product of an odd length. */

void tiku_compute_impl_mul_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                              uint32_t n)
{
    for (; n >= 16U; n -= 16U) {
        vst1q_u8(dst, mul255(vld1q_u8(x), vld1q_u8(y)));
        x += 16;
        y += 16;
        dst += 16;
    }
    if (n != 0U) {
        mve_pred16_t p = vctp8q(n);
        vstrbq_p_u8(dst, mul255(vldrbq_z_u8(x, p), vldrbq_z_u8(y, p)), p);
    }
}

void tiku_compute_impl_scale_add_u8(const uint8_t *x, uint8_t scale,
                                    const uint8_t *y, uint8_t *dst, uint32_t n)
{
    uint8x16_t factor = vdupq_n_u8(scale);

    for (; n >= 16U; n -= 16U) {
        vst1q_u8(dst, vqaddq_u8(mul255(vld1q_u8(x), factor), vld1q_u8(y)));
        x += 16;
        y += 16;
        dst += 16;
    }
    if (n != 0U) {
        mve_pred16_t p = vctp8q(n);
        vstrbq_p_u8(dst, vqaddq_u8(mul255(vldrbq_z_u8(x, p), factor),
                                   vldrbq_z_u8(y, p)), p);
    }
}

void tiku_compute_impl_affine_u8(const uint8_t *x, uint8_t scale, uint8_t offset,
                                 uint8_t *dst, uint32_t n)
{
    uint8x16_t factor = vdupq_n_u8(scale);
    uint8x16_t base = vdupq_n_u8(offset);

    for (; n >= 16U; n -= 16U) {
        vst1q_u8(dst, vqaddq_u8(mul255(vld1q_u8(x), factor), base));
        x += 16;
        dst += 16;
    }
    if (n != 0U) {
        mve_pred16_t p = vctp8q(n);
        vstrbq_p_u8(dst, vqaddq_u8(mul255(vldrbq_z_u8(x, p), factor), base), p);
    }
}

void tiku_compute_impl_lut_u8(const uint8_t *x, const uint8_t *table,
                              uint8_t *dst, uint32_t n)
{
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 16) {
        mve_pred16_t p = vctp8q((uint32_t)left);
        vstrbq_p_u8(dst, vldrbq_gather_offset_z_u8(table, vldrbq_z_u8(x, p), p),
                    p);
        x += 16;
        dst += 16;
    }
}

/** @brief The most bytes, and products of two, whose sum a uint32_t holds, in
 *         whole vectors. */
#define SUM_U8_BLOCK 16843008U
#define DOT_U8_BLOCK 66048U

/** @brief Sum at most SUM_U8_BLOCK bytes. */
static inline uint32_t sum_block(const uint8_t *x, uint32_t n)
{
    uint32_t sum = 0;
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 16) {
        mve_pred16_t p = vctp8q((uint32_t)left);
        sum = vaddvaq_p_u8(sum, vldrbq_z_u8(x, p), p);
        x += 16;
    }
    return sum;
}

/** @brief Sum at most DOT_U8_BLOCK products. */
static inline uint32_t dot_block(const uint8_t *x, const uint8_t *y, uint32_t n)
{
    uint32_t sum = 0;
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 16) {
        mve_pred16_t p = vctp8q((uint32_t)left);
        sum = vmladavaq_p_u8(sum, vldrbq_z_u8(x, p), vldrbq_z_u8(y, p), p);
        x += 16;
        y += 16;
    }
    return sum;
}

uint64_t tiku_compute_impl_sum_u8(const uint8_t *x, uint32_t n)
{
    uint64_t sum = 0;

    while (n > SUM_U8_BLOCK) {
        sum += sum_block(x, SUM_U8_BLOCK);
        x += SUM_U8_BLOCK;
        n -= SUM_U8_BLOCK;
    }
    return sum + sum_block(x, n);
}

uint64_t tiku_compute_impl_dot_u8(const uint8_t *x, const uint8_t *y, uint32_t n)
{
    uint64_t sum = 0;

    while (n > DOT_U8_BLOCK) {
        sum += dot_block(x, y, DOT_U8_BLOCK);
        x += DOT_U8_BLOCK;
        y += DOT_U8_BLOCK;
        n -= DOT_U8_BLOCK;
    }
    return sum + dot_block(x, y, n);
}
#endif
