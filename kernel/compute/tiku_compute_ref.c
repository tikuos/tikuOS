/*
 * Tiku Operating System v0.07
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

int64_t tiku_compute_ref_row_s8(const int8_t *w, const int8_t *x,
                                int32_t offset, uint32_t n, int8_t *least)
{
    int64_t sum = 0;
    int8_t low = *least;
    uint32_t i;
    for (i = 0; i < n; ++i) {
        sum += w[i] * (x[i] + offset);
        low = w[i] < low ? w[i] : low;
    }
    *least = low;
    return sum;
}

int64_t tiku_compute_ref_extent_s8(const int8_t *w, uint32_t n,
                                   uint64_t *magnitude, int8_t *least)
{
    int64_t sum = 0;
    int64_t size = 0;
    int8_t low = INT8_MAX;
    while (n != 0) {
        /* 32-bit sums for a block, wide ones between blocks. */
        uint32_t left = n < 65536U ? n : 65536U;
        int32_t some = 0;
        int32_t all = 0;
        n -= left;
        for (; left != 0; --left) {
            const int8_t v = *w++;
            some += v;
            all += v < 0 ? -v : v;
            low = v < low ? v : low;
        }
        sum += some;
        size += all;
    }
    *magnitude = (uint64_t)size;
    *least = low;
    return sum;
}

void tiku_compute_ref_copy_s8(int8_t *to, size_t to_step, const int8_t *from,
                              size_t from_step, uint32_t n, uint32_t count)
{
    uint32_t i;
    for (; count != 0; --count) {
        for (i = 0; i < n; ++i) {
            to[i] = from[i];
        }
        to += to_step;
        from += from_step;
    }
}

void tiku_compute_ref_fill_s8(int8_t *to, size_t to_step, int8_t value,
                              uint32_t n, uint32_t count)
{
    uint32_t i;
    for (; count != 0; --count) {
        for (i = 0; i < n; ++i) {
            to[i] = value;
        }
        to += to_step;
    }
}

/** @brief @p value inside the bounds of @p k. */
static int8_t bounded(const tiku_compute_cells_t *k, int32_t value)
{
    value = value < k->min ? k->min : value;
    return (int8_t)(value > k->max ? k->max : value);
}

void tiku_compute_ref_cells_max_s8(const tiku_compute_cells_t *k,
                                   const int8_t *from, size_t step,
                                   uint32_t count, int8_t *out)
{
    uint32_t c, y, x;
    for (; count != 0; --count, from += step) {
        for (c = 0; c < k->channels; ++c) {
            const int8_t *row = from + c;
            int8_t high = INT8_MIN;
            for (y = k->rows; y != 0; --y, row += k->down) {
                const int8_t *cell = row;
                for (x = k->cells; x != 0; --x, cell += k->across) {
                    high = *cell > high ? *cell : high;
                }
            }
            *out++ = bounded(k, high);
        }
    }
}

void tiku_compute_ref_cells_mean_s8(const tiku_compute_cells_t *k,
                                    const int8_t *from, size_t step,
                                    uint32_t count, int8_t *out)
{
    /* The cells of an image fit a uint32_t; a row of them sums to an int32_t. */
    const uint32_t all = k->rows * k->cells;
    uint32_t c, y, x;
    for (; count != 0; --count, from += step) {
        for (c = 0; c < k->channels; ++c) {
            const int8_t *row = from + c;
            int64_t sum = 0;
            uint64_t size;
            int32_t mean;
            for (y = k->rows; y != 0; --y, row += k->down) {
                const int8_t *cell = row;
                int32_t some = 0;
                for (x = k->cells; x != 0; --x, cell += k->across) {
                    some += *cell;
                }
                sum += some;
            }
            size = (uint64_t)(sum < 0 ? -sum : sum) + all / 2U;
            mean = size <= UINT32_MAX ? (int32_t)((uint32_t)size / all) :
                                        (int32_t)(size / all);
            *out++ = bounded(k, sum < 0 ? -mean : mean);
        }
    }
}

int32_t tiku_compute_ref_scale(int32_t value, int32_t multiplier, int8_t shift)
{
    int64_t wide = value;
    int64_t product;
    int64_t scaled;
    if (shift > 0) {
        wide *= INT64_C(1) << shift;
    }
    product = wide * multiplier + (INT64_C(1) << 30);
    scaled = product >= 0 ? product / (INT64_C(1) << 31) :
             -((-product + (INT64_C(1) << 31) - 1) / (INT64_C(1) << 31));
    if (shift < 0) {
        unsigned int right = (unsigned int)(-(int)shift);
        int64_t magnitude = scaled < 0 ? -scaled : scaled;
        magnitude = (magnitude + (INT64_C(1) << (right - 1U))) >> right;
        scaled = scaled < 0 ? -magnitude : magnitude;
    }
    return (int32_t)scaled;
}

void tiku_compute_ref_layer_cells_s8(const tiku_compute_layer_s8_t *layer,
                                     const tiku_compute_cells_t *k,
                                     uint32_t times, const int8_t *from,
                                     size_t step, uint32_t count, int8_t *out)
{
    const uint32_t outputs = k->channels * times;
    uint32_t c, y, x;
    for (; count != 0; --count, from += step) {
        for (c = 0; c < outputs; ++c) {
            const uint32_t q = layer->each ? c : 0U;
            const int8_t *row = from + (times == 1U ? c : c / times);
            const int8_t *w = layer->weights + c;
            /* A ready layer's sum fits; the parts of it are added modulo 2^32. */
            uint32_t sum = (uint32_t)layer->bias[c];
            int32_t value;
            for (y = k->rows; y != 0; --y, row += k->down) {
                const int8_t *cell = row;
                for (x = k->cells; x != 0; --x, cell += k->across) {
                    sum += (uint32_t)(*cell * *w);
                    w += layer->stride;
                }
            }
            value = sum <= INT32_MAX ? (int32_t)sum : -(int32_t)~sum - 1;
            value = (int32_t)tiku_compute_ref_scale(value, layer->multiplier[q],
                                                    layer->shift[q]);
            /* At most 128 is added, to a value that may be an int32's bound. */
            value = value > INT32_MAX - 128 ? INT32_MAX - 128 : value;
            value = value < INT32_MIN + 128 ? INT32_MIN + 128 : value;
            value += layer->output_offset;
            value = value < layer->min ? layer->min : value;
            *out++ = (int8_t)(value > layer->max ? layer->max : value);
        }
    }
}

void tiku_compute_ref_sums_s8(const tiku_compute_sum_t *how, const int8_t *a,
                              const int8_t *b, int8_t *out, uint32_t n)
{
    const int32_t unit = (int32_t)1 << how->left;
    uint32_t i;
    for (i = 0; i < n; ++i) {
        int32_t v = tiku_compute_ref_scale((a[i] + how->a.offset) * unit,
                                           how->a.multiplier, (int8_t)how->a.shift) +
                    tiku_compute_ref_scale((b[i] + how->b.offset) * unit,
                                           how->b.multiplier, (int8_t)how->b.shift);
        v = tiku_compute_ref_scale(v, how->multiplier, (int8_t)how->shift);
        /* A sum is at most 2^31 less 2^23, so the offset fits as well. */
        v += how->output_offset;
        v = v < how->min ? how->min : v;
        out[i] = (int8_t)(v > how->max ? how->max : v);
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
