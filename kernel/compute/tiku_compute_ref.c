/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_ref.c - portable arithmetic on validated buffers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_compute_internal.h"

int64_t tiku_compute_ref_dot_s8(const int8_t *a, const int8_t *b, uint32_t n)
{
    int64_t sum = 0;
    uint32_t i;
    for (i = 0; i < n; ++i) {
        sum += (int64_t)a[i] * b[i];
    }
    return sum;
}

int64_t tiku_compute_ref_dot_s16(const int16_t *a, const int16_t *b, uint32_t n)
{
    int64_t sum = 0;
    uint32_t i;
    for (i = 0; i < n; ++i) {
        sum += (int64_t)a[i] * b[i];
    }
    return sum;
}

void tiku_compute_ref_add_s32(const int32_t *a, const int32_t *b,
                             int32_t *dst, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        int64_t sum = (int64_t)a[i] + b[i];
        dst[i] = sum > INT32_MAX ? INT32_MAX :
                 sum < INT32_MIN ? INT32_MIN : (int32_t)sum;
    }
}

/** @brief The smaller of @p v and 255. */
static uint8_t cap(uint32_t v)
{
    return (uint8_t)(v > 255U ? 255U : v);
}

void tiku_compute_ref_add_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                             uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        dst[i] = cap((uint32_t)x[i] + y[i]);
    }
}

void tiku_compute_ref_mul_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                             uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        dst[i] = (uint8_t)((uint32_t)x[i] * y[i] / 255U);
    }
}

void tiku_compute_ref_scale_add_u8(const uint8_t *x, uint8_t scale,
                                   const uint8_t *y, uint8_t *dst, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        dst[i] = cap((uint32_t)x[i] * scale / 255U + y[i]);
    }
}

void tiku_compute_ref_affine_u8(const uint8_t *x, uint8_t scale, uint8_t offset,
                                uint8_t *dst, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        dst[i] = cap((uint32_t)x[i] * scale / 255U + offset);
    }
}

void tiku_compute_ref_lut_u8(const uint8_t *x, const uint8_t *table,
                             uint8_t *dst, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        dst[i] = table[x[i]];
    }
}

uint64_t tiku_compute_ref_sum_u8(const uint8_t *x, uint32_t n)
{
    uint64_t sum = 0;
    uint32_t i;
    for (i = 0; i < n; ++i) {
        sum += x[i];
    }
    return sum;
}

uint64_t tiku_compute_ref_dot_u8(const uint8_t *x, const uint8_t *y, uint32_t n)
{
    uint64_t sum = 0;
    uint32_t i;
    for (i = 0; i < n; ++i) {
        sum += (uint32_t)x[i] * y[i];
    }
    return sum;
}
