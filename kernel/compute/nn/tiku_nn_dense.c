/*
 * Tiku Operating System v0.06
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

tiku_nn_status_t tiku_nn_dense_check(const tiku_nn_dense_t *m,
    const int8_t *input, int8_t *output, void *scratch, size_t scratch_bytes)
{
    tiku_nn_status_t status;
    if (!tiku_nn_span(m, sizeof(*m), _Alignof(tiku_nn_dense_t)) ||
        m->inputs == 0 || m->outputs == 0 || m->stride < m->inputs ||
        (m->quant_count != 1 && m->quant_count != m->outputs) ||
        m->input_zero_point < -128 || m->input_zero_point > 127 ||
        m->output_zero_point < -128 || m->output_zero_point > 127 ||
        m->activation_min < -128 || m->activation_max > 127 ||
        m->activation_min > m->activation_max) {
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
    layer = (tiku_compute_layer_s8_t){
        .weights = m->weights, .stride = m->stride, .inputs = m->inputs,
        .bias = m->bias, .input_offset = -m->input_zero_point,
        .multiplier = m->multiplier, .shift = m->shift,
        .each = m->quant_count != 1, .output_offset = m->output_zero_point,
        .min = m->activation_min, .max = m->activation_max
    };
    done = tiku_compute_layer_s8(tiku_compute_rows_begin(), &layer, input, staged,
                                 0, m->outputs);
    if (done != m->outputs) {
        return refused(m, done);
    }
    memcpy(output, staged, m->outputs);
    return TIKU_NN_OK;
}
