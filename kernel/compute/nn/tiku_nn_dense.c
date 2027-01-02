/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_dense.c - validated dense inference with staged publication.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_nn_dense.h"
#include "tiku_nn_check.h"
#include "tiku_nn_window.h"
#include <kernel/compute/tiku_compute_row.h>
#include <string.h>

/** @brief What stopped the service at row @p r: its scale or a weight of -128,
 *         else a sum that does not fit an int32_t. */
static tiku_nn_status_t refused(const tiku_nn_dense_t *m, uint32_t r)
{
    const uint32_t q = m->quant_count == 1 ? 0 : r;
    const int8_t *weights = m->weights + (size_t)r * m->stride;
    uint32_t i;
    if (tiku_compute_layer_largest(m->multiplier[q], m->shift[q]) < 0) {
        return TIKU_NN_ERR_PARAM;
    }
    for (i = 0; i < m->inputs; ++i) {
        if (weights[i] == INT8_MIN) {
            return TIKU_NN_ERR_PARAM;
        }
    }
    return TIKU_NN_ERR_RANGE;
}

size_t tiku_nn_dense_scratch_size(const tiku_nn_dense_t *model)
{
    if (!tiku_nn_span(model, sizeof(*model), _Alignof(tiku_nn_dense_t))) {
        return 0;
    }
#if SIZE_MAX < UINT32_MAX
    if (model->outputs > SIZE_MAX) {
        return 0;
    }
#endif
    return (size_t)model->outputs;
}

/** @brief Check a layer's dimensions, zero points and activation bounds. */
NN_INLINE int shaped(const tiku_nn_dense_t *m)
{
    return tiku_nn_span(m, sizeof(*m), _Alignof(tiku_nn_dense_t)) &&
           m->inputs != 0 && m->outputs != 0 && m->stride >= m->inputs &&
           (m->quant_count == 1 || m->quant_count == m->outputs) &&
           m->input_zero_point >= -128 && m->input_zero_point <= 127 &&
           m->output_zero_point >= -128 && m->output_zero_point <= 127 &&
           m->activation_min >= -128 && m->activation_max <= 127 &&
           m->activation_min <= m->activation_max;
}

/** @brief Describe a layer's rows: prepared, with a constant for each, or with
 *         the bias and the input offset. */
NN_INLINE void describe(tiku_compute_layer_s8_t *rows, const tiku_nn_dense_t *m,
                        const int32_t *constants)
{
    rows->weights = m->weights;
    rows->stride = m->stride;
    rows->inputs = m->inputs;
    rows->bias = constants != NULL ? constants : m->bias;
    rows->input_offset = constants != NULL ? 0 : -m->input_zero_point;
    rows->multiplier = m->multiplier;
    rows->shift = m->shift;
    rows->each = m->quant_count != 1;
    rows->output_offset = m->output_zero_point;
    rows->min = m->activation_min;
    rows->max = m->activation_max;
    rows->ready = constants != NULL;
    rows->right = 0;
}

tiku_nn_status_t tiku_nn_dense_check(const tiku_nn_dense_t *m,
    const int8_t *input, int8_t *output, void *scratch, size_t scratch_bytes)
{
    tiku_nn_status_t status;
    if (!shaped(m)) {
        return TIKU_NN_ERR_PARAM;
    }
    if (scratch == NULL || (uint64_t)scratch_bytes < m->outputs) {
        return TIKU_NN_ERR_SCRATCH;
    }
    if (!tiku_nn_span(output, m->outputs, 1) || !tiku_nn_span(scratch, m->outputs, 1)) {
        return TIKU_NN_ERR_PARAM;
    }
    if (tiku_nn_overlap(output, m->outputs, scratch, m->outputs)) {
        return TIKU_NN_ERR_OVERLAP;
    }
    status = tiku_nn_protect(m, sizeof(*m), _Alignof(tiku_nn_dense_t), output,
                             m->outputs, scratch, m->outputs);
    if (status == TIKU_NN_OK) {
        status = tiku_nn_protect(input, m->inputs, 1, output, m->outputs, scratch,
                                 m->outputs);
    }
    if (status == TIKU_NN_OK) {
        status = tiku_nn_protect_rows(m, output, m->outputs, scratch, m->outputs);
    }
    return status;
}

tiku_nn_status_t tiku_nn_dense_s8(const tiku_nn_dense_t *m,
    const int8_t *input, int8_t *output, void *scratch, size_t scratch_bytes)
{
    int8_t *staged = scratch;
    tiku_compute_layer_s8_t layer;
    uint32_t done;
    tiku_nn_status_t status = tiku_nn_dense_check(m, input, output, scratch,
                                                  scratch_bytes);
    if (status != TIKU_NN_OK) {
        return status;
    }
    describe(&layer, m, NULL);
    done = tiku_compute_layer_s8(tiku_compute_rows_begin(), &layer, input, staged,
                                 0, m->outputs);
    if (done != m->outputs) {
        return refused(m, done);
    }
    memcpy(output, staged, m->outputs);
    return TIKU_NN_OK;
}

tiku_nn_status_t tiku_nn_constant(int64_t bias, int64_t sum, uint64_t magnitude,
                                  int32_t zero_point, int32_t high,
                                  int32_t *constant)
{
    /* How far an input lies above and below its zero point, at most. */
    const int32_t above = INT8_MAX - zero_point;
    const int32_t below = zero_point - INT8_MIN;
    const int64_t positive = ((int64_t)magnitude + sum) / 2;
    const int64_t negative = (int64_t)magnitude - positive;
    if (high < 0) {
        return TIKU_NN_ERR_PARAM;
    }
    if (bias + positive * above + negative * below > high ||
        bias - positive * below - negative * above < -(int64_t)high - 1) {
        return TIKU_NN_ERR_RANGE;
    }
    *constant = (int32_t)(bias - zero_point * sum);
    return TIKU_NN_OK;
}

/**
 * @brief Check row @p r for every input and give its constant, the sum for an
 *        input of zeros.
 */
static tiku_nn_status_t prepare_row(int run, const tiku_nn_dense_t *m, uint32_t r,
                                    int32_t *constant)
{
    const int8_t *weights = m->weights + (size_t)r * m->stride;
    const uint32_t q = m->quant_count == 1 ? 0 : r;
    uint64_t magnitude;
    int8_t least;
    const int64_t sum = tiku_compute_row_extent_s8(run, weights, m->inputs,
                                                   &magnitude, &least);
    return least == INT8_MIN ? TIKU_NN_ERR_PARAM :
           tiku_nn_constant(m->bias != NULL ? m->bias[r] : 0, sum, magnitude,
                            m->input_zero_point,
                            tiku_compute_layer_largest(m->multiplier[q], m->shift[q]),
                            constant);
}

tiku_nn_status_t tiku_nn_dense_prepare(tiku_nn_dense_ready_t *ready,
    const tiku_nn_dense_t *m, int32_t *constants, size_t count)
{
    const uint64_t bytes = (uint64_t)count * sizeof(*constants);
    tiku_nn_status_t status;
    uint32_t r;
    int run;
    if (!shaped(m) || (uint64_t)count < m->outputs ||
        !tiku_nn_span(constants, bytes, _Alignof(int32_t)) ||
        !tiku_nn_span(ready, sizeof(*ready), _Alignof(tiku_nn_dense_ready_t))) {
        return TIKU_NN_ERR_PARAM;
    }
    if (tiku_nn_overlap(constants, (size_t)bytes, ready, sizeof(*ready))) {
        return TIKU_NN_ERR_OVERLAP;
    }
    status = tiku_nn_protect(m, sizeof(*m), _Alignof(tiku_nn_dense_t), constants,
                             (size_t)bytes, ready, sizeof(*ready));
    if (status == TIKU_NN_OK) {
        status = tiku_nn_protect_rows(m, constants, (size_t)bytes, ready,
                                      sizeof(*ready));
    }
    run = tiku_compute_rows_begin();
    for (r = 0; status == TIKU_NN_OK && r < m->outputs; ++r) {
        status = prepare_row(run, m, r, &constants[r]);
    }
    if (status == TIKU_NN_OK) {
        describe(&ready->rows, m, constants);
        ready->outputs = m->outputs;
    }
    return status;
}

tiku_nn_status_t tiku_nn_dense_run(const tiku_nn_dense_ready_t *ready,
                                   const int8_t *input, int8_t *output)
{
    const tiku_compute_layer_s8_t *rows;
    size_t n, scales;
    if (!tiku_nn_span(ready, sizeof(*ready), _Alignof(tiku_nn_dense_ready_t))) {
        return TIKU_NN_ERR_PARAM;
    }
    rows = &ready->rows;
    n = ready->outputs;
    scales = rows->each ? n : 1U;
    if (!tiku_nn_span(output, n, 1) || !tiku_nn_span(input, rows->inputs, 1)) {
        return TIKU_NN_ERR_PARAM;
    }
    if (tiku_nn_overlap(input, rows->inputs, output, n) ||
        tiku_nn_overlap(ready, sizeof(*ready), output, n) ||
        tiku_nn_overlap(rows->weights, (n - 1U) * rows->stride + rows->inputs,
                        output, n) ||
        tiku_nn_overlap(rows->bias, n * sizeof(int32_t), output, n) ||
        tiku_nn_overlap(rows->multiplier, scales * sizeof(int32_t), output, n) ||
        tiku_nn_overlap(rows->shift, scales, output, n)) {
        return TIKU_NN_ERR_OVERLAP;
    }
    (void)tiku_compute_layer_s8(tiku_compute_rows_begin(), rows, input, output, 0,
                                ready->outputs);
    return TIKU_NN_OK;
}
