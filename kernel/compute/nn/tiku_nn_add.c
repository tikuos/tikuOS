/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_add.c - elementwise addition of quantized tensors.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_nn_add.h"
#include "tiku_nn_check.h"

/** @brief Check a multiplier and a power of two that is not positive. */
static int scaled(int32_t multiplier, int32_t shift)
{
    return multiplier >= 0 && shift >= -31 && shift <= 0;
}

int tiku_nn_add_valid(const tiku_nn_add_t *m)
{
    return tiku_nn_span(m, sizeof(*m), _Alignof(tiku_nn_add_t)) &&
           m->a.zero_point >= -128 && m->a.zero_point <= 127 &&
           m->b.zero_point >= -128 && m->b.zero_point <= 127 &&
           scaled(m->a.multiplier, m->a.shift) &&
           scaled(m->b.multiplier, m->b.shift) && scaled(m->multiplier, m->shift) &&
           m->left_shift >= 0 && m->left_shift <= 22 &&
           m->output_zero_point >= -128 && m->output_zero_point <= 127 &&
           m->activation_min >= -128 && m->activation_max <= 127 &&
           m->activation_min <= m->activation_max;
}

tiku_nn_status_t tiku_nn_add_s8(const tiku_nn_add_t *m, const int8_t *a,
                                const int8_t *b, int8_t *output, size_t count)
{
    tiku_compute_sum_t how;
    if (!tiku_nn_add_valid(m) || !tiku_nn_span(output, count, 1) ||
        !tiku_nn_span(a, count, 1) || !tiku_nn_span(b, count, 1)) {
        return TIKU_NN_ERR_PARAM;
    }
#if SIZE_MAX > UINT32_MAX
    if (count > UINT32_MAX) {
        return TIKU_NN_ERR_PARAM;
    }
#endif
    if (tiku_nn_overlap(m, sizeof(*m), output, count) ||
        (a != output && tiku_nn_overlap(a, count, output, count)) ||
        (b != output && tiku_nn_overlap(b, count, output, count))) {
        return TIKU_NN_ERR_OVERLAP;
    }
    how = (tiku_compute_sum_t){
        .a = {-m->a.zero_point, m->a.multiplier, m->a.shift},
        .b = {-m->b.zero_point, m->b.multiplier, m->b.shift},
        .left = m->left_shift, .multiplier = m->multiplier, .shift = m->shift,
        .output_offset = m->output_zero_point,
        .min = m->activation_min, .max = m->activation_max
    };
    tiku_compute_sums_s8(tiku_compute_rows_begin(), &how, a, b, output,
                         (uint32_t)count);
    return TIKU_NN_OK;
}
