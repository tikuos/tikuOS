/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_depthwise.c - depthwise convolution over NHWC int8 images.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_nn_depthwise.h"
#include "tiku_nn_check.h"
#include "tiku_nn_window.h"

tiku_nn_shape_t tiku_nn_depthwise_shape(const tiku_nn_depthwise_t *m)
{
    const tiku_nn_shape_t none = {0, 0, 0};
    const tiku_nn_dense_t *r;
    tiku_nn_shape_t shape;
    if (!tiku_nn_span(m, sizeof(*m), _Alignof(tiku_nn_depthwise_t))) {
        return none;
    }
    r = &m->rows;
    shape = tiku_nn_window_shape(m->input, &m->window, r->outputs);
    if (!shape.height || (uint64_t)m->window.height * m->window.width != r->inputs ||
        r->outputs % m->input.channels != 0 || r->stride < r->outputs ||
        (r->quant_count != 1 && r->quant_count != r->outputs) ||
        r->input_zero_point < -128 || r->input_zero_point > 127 ||
        r->output_zero_point < -128 || r->output_zero_point > 127 ||
        r->activation_min < -128 || r->activation_max > 127 ||
        r->activation_min > r->activation_max) {
        return none;
    }
    return shape;
}

/** @brief The constant of output @p o, with its weights and its scale checked. */
static tiku_nn_status_t prepare_output(const tiku_nn_dense_t *m, uint32_t o,
                                       int32_t *constant)
{
    const uint32_t q = m->quant_count == 1 ? 0 : o;
    const int8_t *w = m->weights + o;
    int64_t sum = 0;
    uint64_t magnitude = 0;
    uint32_t i;
    for (i = m->inputs; i != 0; --i) {
        if (*w == INT8_MIN) {
            return TIKU_NN_ERR_PARAM;
        }
        sum += *w;
        magnitude += (uint32_t)(*w < 0 ? -*w : *w);
        w += m->stride;
    }
    return tiku_nn_constant(m->bias != NULL ? m->bias[o] : 0, sum, magnitude,
                            m->input_zero_point,
                            tiku_compute_layer_largest(m->multiplier[q], m->shift[q]),
                            constant);
}

/** @brief Whether each of @p count shifts is below 0. */
static int to_right(const int8_t *shift, uint32_t count)
{
    while (count != 0 && *shift < 0) {
        ++shift;
        --count;
    }
    return count == 0;
}

tiku_nn_status_t tiku_nn_depthwise_prepare(tiku_nn_depthwise_ready_t *ready,
    const tiku_nn_depthwise_t *m, int32_t *constants, size_t count)
{
    const tiku_nn_shape_t shape = tiku_nn_depthwise_shape(m);
    const uint64_t bytes = (uint64_t)count * sizeof(*constants);
    const size_t n = (size_t)bytes, rn = sizeof(*ready);
    const tiku_nn_dense_t *r;
    tiku_nn_status_t rc;
    uint32_t o;
    if (!shape.height || (uint64_t)count < shape.channels ||
        !tiku_nn_span(constants, bytes, _Alignof(int32_t)) ||
        !tiku_nn_span(ready, rn, _Alignof(tiku_nn_depthwise_ready_t))) {
        return TIKU_NN_ERR_PARAM;
    }
    if (tiku_nn_overlap(constants, n, ready, rn)) {
        return TIKU_NN_ERR_OVERLAP;
    }
    r = &m->rows;
    rc = tiku_nn_protect(m, sizeof(*m), _Alignof(tiku_nn_depthwise_t), constants, n,
                         ready, rn);
    if (!rc) { rc = tiku_nn_protect_cells(r, constants, n, ready, rn); }
    if (rc) { return rc; }
    for (o = 0; o < r->outputs; ++o) {
        rc = prepare_output(r, o, &constants[o]);
        if (rc) { return rc; }
    }
    ready->rows = (tiku_compute_layer_s8_t){
        .weights = r->weights, .stride = r->stride, .inputs = r->inputs,
        .bias = constants, .multiplier = r->multiplier, .shift = r->shift,
        .each = r->quant_count != 1, .output_offset = r->output_zero_point,
        .min = r->activation_min, .max = r->activation_max, .ready = 1,
        .right = to_right(r->shift, r->quant_count)
    };
    ready->input = m->input;
    ready->output = shape;
    ready->window = m->window;
    ready->padding = (int8_t)r->input_zero_point;
    return TIKU_NN_OK;
}

size_t tiku_nn_depthwise_run_scratch_size(const tiku_nn_depthwise_ready_t *r)
{
    const tiku_nn_window_t *w = &r->window;
    return w->pad_top || w->pad_bottom || w->pad_left || w->pad_right ?
           (size_t)r->rows.inputs * r->input.channels : 0;
}

tiku_nn_status_t tiku_nn_depthwise_run(const tiku_nn_depthwise_ready_t *r,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes)
{
    const tiku_compute_layer_s8_t *rows;
    const tiku_nn_window_t *w;
    tiku_compute_cells_t image, gathered;
    tiku_nn_part_t lines, columns;
    size_t n, need, patch, line, step;
    uint32_t y, x, some, times, windows, channels;
    int8_t *patches = scratch;
    int run;
    if (!tiku_nn_span(r, sizeof(*r), _Alignof(tiku_nn_depthwise_ready_t))) {
        return TIKU_NN_ERR_PARAM;
    }
    rows = &r->rows;
    w = &r->window;
    channels = r->output.channels;
    times = channels / r->input.channels;
    n = tiku_nn_shape_size(r->output);
    need = tiku_nn_depthwise_run_scratch_size(r);
    if (input_bytes != tiku_nn_shape_size(r->input) || output_capacity < n ||
        !tiku_nn_span(output, n, 1)) {
        return TIKU_NN_ERR_PARAM;
    }
    windows = r->output.width;
    if (need) {
        if (!scratch || scratch_bytes < need) {
            return TIKU_NN_ERR_SCRATCH;
        }
        if (scratch_bytes / need < windows) {
            windows = (uint32_t)(scratch_bytes / need);
        }
        need *= windows;
        if (!tiku_nn_span(scratch, need, 1)) {
            return TIKU_NN_ERR_PARAM;
        }
        if (tiku_nn_overlap(output, n, scratch, need)) {
            return TIKU_NN_ERR_OVERLAP;
        }
    } else {
        patches = output;               /* nothing else is written */
        need = n;
    }
#define READ(p, b) do { tiku_nn_status_t rc = tiku_nn_protect(p, b, 1, output, n, \
        patches, need); if (rc) { return rc; } } while (0)
    READ(r, sizeof(*r));
    READ(input, input_bytes);
    READ(rows->weights, (uint64_t)(rows->inputs - 1U) * rows->stride + channels);
    READ(rows->bias, (uint64_t)channels * sizeof(int32_t));
    READ(rows->multiplier, (rows->each ? (uint64_t)channels : 1U) * sizeof(int32_t));
    READ(rows->shift, rows->each ? channels : 1U);
#undef READ
    line = (size_t)r->input.width * r->input.channels;
    step = (size_t)w->stride_w * r->input.channels;
    patch = (size_t)rows->inputs * r->input.channels;
    image = (tiku_compute_cells_t){
        .rows = w->height, .cells = w->width, .down = w->dilation_h * line,
        .across = (size_t)w->dilation_w * r->input.channels,
        .channels = r->input.channels
    };
    gathered = (tiku_compute_cells_t){
        .rows = w->height, .cells = w->width,
        .down = (size_t)w->width * r->input.channels, .across = r->input.channels,
        .channels = r->input.channels
    };
    /* The windows wholly inside the image, which are read in place. */
    lines = tiku_nn_whole(w->pad_top, w->stride_h, w->height, w->dilation_h,
                          r->output.height, r->input.height);
    columns = tiku_nn_whole(w->pad_left, w->stride_w, w->width, w->dilation_w,
                            r->output.width, r->input.width);
    run = tiku_compute_rows_begin();
    for (y = 0; y < r->output.height; ++y) {
        const tiku_nn_part_t none = {0, 0};
        const tiku_nn_part_t whole = y >= lines.first && y < lines.end ? columns : none;
        for (x = 0; x < r->output.width; x += some) {
            if (x == whole.first && whole.first != whole.end) {
                some = whole.end - x;
                tiku_compute_layer_cells_s8(run, rows, &image, times,
                    input + (size_t)(y * w->stride_h - w->pad_top) * line +
                    (size_t)(x * w->stride_w - w->pad_left) * r->input.channels,
                    step, some, output);
            } else {
                some = (x < whole.first ? whole.first : r->output.width) - x;
                some = some < windows ? some : windows;
                tiku_nn_gather(run, r->input, w, r->padding, input, y, x, some, patches);
                tiku_compute_layer_cells_s8(run, rows, &gathered, times, patches,
                                            patch, some, output);
            }
            output += (size_t)some * channels;
        }
    }
    return TIKU_NN_OK;
}

size_t tiku_nn_depthwise_scratch_size(const tiku_nn_depthwise_t *m)
{
    const tiku_nn_shape_t shape = tiku_nn_depthwise_shape(m);
    uint64_t need;
    if (!shape.height) {
        return 0;
    }
    /* The constants from an aligned byte on, then the scratch of a run. */
    need = _Alignof(int32_t) - 1U + (uint64_t)shape.channels * sizeof(int32_t) +
           (uint64_t)m->rows.inputs * m->input.channels;
    return need > SIZE_MAX ? 0 : (size_t)need;
}

tiku_nn_status_t tiku_nn_depthwise_s8(const tiku_nn_depthwise_t *m,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes)
{
    const size_t need = tiku_nn_depthwise_scratch_size(m);
    const size_t skip = -(uintptr_t)scratch & (_Alignof(int32_t) - 1U);
    tiku_nn_depthwise_ready_t ready;
    int32_t *constants;
    size_t used;
    tiku_nn_status_t rc;
    if (!need || output_capacity < tiku_nn_shape_size(tiku_nn_depthwise_shape(m)) ||
        !tiku_nn_span(output, output_capacity, 1)) {
        return TIKU_NN_ERR_PARAM;
    }
    if (!scratch || scratch_bytes < need) {
        return TIKU_NN_ERR_SCRATCH;
    }
    /* Before the constants are written: they must not lie over the input. */
    rc = tiku_nn_protect(input, input_bytes, 1, scratch, scratch_bytes, output,
                         output_capacity);
    if (rc) { return rc; }
    if (tiku_nn_overlap(scratch, need, output, output_capacity)) {
        return TIKU_NN_ERR_OVERLAP;
    }
    constants = (int32_t *)(void *)((int8_t *)scratch + skip);
    rc = tiku_nn_depthwise_prepare(&ready, m, constants, m->rows.outputs);
    if (rc) { return rc; }
    used = skip + m->rows.outputs * sizeof(int32_t);
    return tiku_nn_depthwise_run(&ready, input, input_bytes, output, output_capacity,
                                 (int8_t *)scratch + used, scratch_bytes - used);
}
