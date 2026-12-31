/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_blend.h - unsigned byte arithmetic: blends, table lookup and sums.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_BLEND_H_
#define TIKU_COMPUTE_BLEND_H_
#include "tiku_compute.h"

/* A byte stands for 0 to 1 in steps of 1/255, as a blender takes it: products
 * are floor(x * y / 255) and sums stop at 255.  In the elementwise calls dst
 * may equal an input exactly and overlaps none in part; errors leave it
 * unchanged. */

/** @brief dst[i] = min(x[i] + y[i], 255). */
tiku_compute_status_t tiku_compute_add_u8(const uint8_t *x, const uint8_t *y,
                                          uint8_t *dst, uint32_t n);

/** @brief dst[i] = floor(x[i] * y[i] / 255). */
tiku_compute_status_t tiku_compute_mul_u8(const uint8_t *x, const uint8_t *y,
                                          uint8_t *dst, uint32_t n);

/** @brief dst[i] = floor(x[i] * scale / 255). */
tiku_compute_status_t tiku_compute_scale_u8(const uint8_t *x, uint8_t scale,
                                            uint8_t *dst, uint32_t n);

/** @brief dst[i] = min(floor(x[i] * scale / 255) + y[i], 255). */
tiku_compute_status_t tiku_compute_scale_add_u8(const uint8_t *x, uint8_t scale,
                                                const uint8_t *y, uint8_t *dst,
                                                uint32_t n);

/** @brief dst[i] = min(floor(x[i] * scale / 255) + offset, 255). */
tiku_compute_status_t tiku_compute_affine_u8(const uint8_t *x, uint8_t scale,
                                             uint8_t offset, uint8_t *dst,
                                             uint32_t n);

/** @brief dst[i] = table[x[i]]; the table has 256 entries outside dst. */
tiku_compute_status_t tiku_compute_lut_u8(const uint8_t *x,
                                          const uint8_t *table, uint8_t *dst,
                                          uint32_t n);

/** @brief The exact sum of x; result is aligned and outside x. */
tiku_compute_status_t tiku_compute_sum_u8(const uint8_t *x, uint32_t n,
                                          uint64_t *result);

/** @brief The exact sum of x[i] * y[i]; result as for the sum. */
tiku_compute_status_t tiku_compute_dot_u8(const uint8_t *x, const uint8_t *y,
                                          uint32_t n, uint64_t *result);

#endif
