/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_conv.c - staged convolution and pooling over NHWC int8 images.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_nn_conv.h"
#include "tiku_nn_check.h"
#include "tiku_nn_window.h"
#include <string.h>

tiku_nn_shape_t tiku_nn_conv2d_shape(const tiku_nn_conv2d_t *m)
{
    tiku_nn_shape_t none = {0,0,0};
    uint64_t patch;
    if (!tiku_nn_span(m,sizeof(*m),_Alignof(tiku_nn_conv2d_t))) { return none; }
    tiku_nn_shape_t result = tiku_nn_window_shape(m->input,&m->window,m->rows.outputs);
    if (!result.height) { return none; }
    patch = (uint64_t)m->window.height * m->window.width * m->input.channels;
    if (patch != m->rows.inputs || m->rows.stride < patch ||
        (m->rows.quant_count != 1 && m->rows.quant_count != m->rows.outputs)) { return none; }
    return result;
}

tiku_nn_shape_t tiku_nn_pool2d_shape(const tiku_nn_pool2d_t *m)
{
    tiku_nn_shape_t none = {0,0,0};
    if (!tiku_nn_span(m,sizeof(*m),_Alignof(tiku_nn_pool2d_t)) ||
        (m->kind != TIKU_NN_POOL_MAX && m->kind != TIKU_NN_POOL_AVERAGE) ||
        m->zero_point < -128 || m->zero_point > 127 ||
        m->activation_min < -128 || m->activation_max > 127 ||
        m->activation_min > m->activation_max) { return none; }
    return tiku_nn_window_shape(m->input,&m->window,m->input.channels);
}

size_t tiku_nn_conv2d_scratch_size(const tiku_nn_conv2d_t *m)
{
    size_t out = tiku_nn_shape_size(tiku_nn_conv2d_shape(m));
    uint64_t need;
    if (!out) { return 0; }
    need = (uint64_t)out + m->rows.inputs + m->rows.outputs;
    return need > SIZE_MAX ? 0 : (size_t)need;
}

/** @brief Validate capacities and write/read disjointness before tensor execution. */
static tiku_nn_status_t buffers(const void *m, size_t mn, uintptr_t ma,
    const int8_t *in, size_t supplied, size_t in_size, int8_t *out, size_t cap,
    size_t out_size, void *work, size_t bytes, size_t need)
{
    tiku_nn_status_t rc;
    if (!out_size || supplied != in_size || cap < out_size) { return TIKU_NN_ERR_PARAM; }
    if (!work || bytes < need) { return TIKU_NN_ERR_SCRATCH; }
    if (!tiku_nn_span(out,out_size,1) || !tiku_nn_span(work,need,1)) { return TIKU_NN_ERR_PARAM; }
    if (tiku_nn_overlap(out,out_size,work,need)) { return TIKU_NN_ERR_OVERLAP; }
    rc = tiku_nn_protect(m,mn,ma,out,out_size,work,need);
    return rc ? rc : tiku_nn_protect(in,in_size,1,out,out_size,work,need);
}

tiku_nn_status_t tiku_nn_conv2d_prepare(tiku_nn_conv2d_ready_t *ready,
    const tiku_nn_conv2d_t *m, int32_t *constants, size_t count)
{
    const tiku_nn_shape_t shape = tiku_nn_conv2d_shape(m);
    const uint64_t bytes = (uint64_t)count * sizeof(*constants);
    tiku_nn_dense_ready_t rows;
    tiku_nn_status_t rc;
    if (!shape.height || !tiku_nn_span(constants,bytes,_Alignof(int32_t)) ||
        !tiku_nn_span(ready,sizeof(*ready),_Alignof(tiku_nn_conv2d_ready_t))) { return TIKU_NN_ERR_PARAM; }
    if (tiku_nn_overlap(constants,(size_t)bytes,ready,sizeof(*ready))) { return TIKU_NN_ERR_OVERLAP; }
    rc = tiku_nn_protect(m,sizeof(*m),_Alignof(tiku_nn_conv2d_t),constants,(size_t)bytes,ready,sizeof(*ready));
    if (rc) { return rc; }
    rc = tiku_nn_protect_rows(&m->rows,constants,(size_t)bytes,ready,sizeof(*ready));
    if (rc) { return rc; }
    rc = tiku_nn_dense_prepare(&rows,&m->rows,constants,count);
    if (rc) { return rc; }
    ready->rows = rows;
    ready->input = m->input;
    ready->output = shape;
    ready->window = m->window;
    ready->padding = (int8_t)m->rows.input_zero_point;
    return TIKU_NN_OK;
}

/** @brief Whether every window is one run of the input, with nothing to copy. */
static int direct(const tiku_nn_conv2d_ready_t *r)
{
    const tiku_nn_window_t *w = &r->window;
    return w->height == 1 && (w->width == 1 || w->dilation_w == 1) &&
           !w->pad_top && !w->pad_bottom && !w->pad_left && !w->pad_right;
}

size_t tiku_nn_conv2d_run_scratch_size(const tiku_nn_conv2d_ready_t *ready)
{
    return direct(ready) ? 0 : ready->rows.rows.inputs;
}

tiku_nn_status_t tiku_nn_conv2d_run(const tiku_nn_conv2d_ready_t *r,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes)
{
    const tiku_compute_layer_s8_t *rows;
    size_t n, need, scales;
    uint32_t y, x, some, channels, windows;
    int8_t *patches = scratch;
    int run;
    if (!tiku_nn_span(r,sizeof(*r),_Alignof(tiku_nn_conv2d_ready_t))) { return TIKU_NN_ERR_PARAM; }
    rows = &r->rows.rows;
    channels = r->output.channels;
    n = tiku_nn_shape_size(r->output);
    need = tiku_nn_conv2d_run_scratch_size(r);
    scales = rows->each ? channels : 1U;
    if (input_bytes != tiku_nn_shape_size(r->input) || output_capacity < n ||
        !tiku_nn_span(output,n,1)) { return TIKU_NN_ERR_PARAM; }
    windows = r->output.width;
    if (need) {
        if (!scratch || scratch_bytes < need) { return TIKU_NN_ERR_SCRATCH; }
        /* As many windows of an output row at a time as the scratch holds. */
        if (scratch_bytes / need < windows) { windows = (uint32_t)(scratch_bytes / need); }
        need *= windows;
        if (!tiku_nn_span(scratch,need,1)) { return TIKU_NN_ERR_PARAM; }
        if (tiku_nn_overlap(output,n,scratch,need)) { return TIKU_NN_ERR_OVERLAP; }
    } else {
        patches = output;               /* nothing else is written */
    }
#define READ(p,b) do { tiku_nn_status_t rc = tiku_nn_protect(p,b,1,output,n,patches,need ? need : n); \
        if (rc) { return rc; } } while (0)
    READ(r,sizeof(*r));
    READ(input,input_bytes);
    READ(rows->weights,(uint64_t)(channels - 1U) * rows->stride + rows->inputs);
    READ(rows->bias,(uint64_t)channels * sizeof(int32_t));
    READ(rows->multiplier,(uint64_t)scales * sizeof(int32_t));
    READ(rows->shift,scales);
#undef READ
    run = tiku_compute_rows_begin();
    if (!need) {
        const size_t line = (size_t)r->window.stride_h * r->input.width * r->input.channels;
        const size_t step = (size_t)r->window.stride_w * r->input.channels;
        uint32_t lines = r->output.height, width = r->output.width;
        if (width * step == line) {     /* the rows follow one another */
            width *= lines;
            lines = 1;
        }
        for (y = 0; y < lines; ++y) {
            tiku_compute_layer_inputs_s8(run,rows,input + y * line,step,width,
                output + (size_t)y * width * channels,channels);
        }
        return TIKU_NN_OK;
    }
    for (y = 0; y < r->output.height; ++y) {
        for (x = 0; x < r->output.width; x += some) {
            some = r->output.width - x;
            some = some < windows ? some : windows;
            tiku_nn_gather(run,r->input,&r->window,r->padding,input,y,x,some,patches);
            tiku_compute_layer_inputs_s8(run,rows,patches,rows->inputs,some,
                output,channels);
            output += (size_t)some * channels;
        }
    }
    return TIKU_NN_OK;
}

tiku_nn_status_t tiku_nn_conv2d_s8(const tiku_nn_conv2d_t *m,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes)
{
    tiku_nn_shape_t shape = tiku_nn_conv2d_shape(m);
    size_t n = tiku_nn_shape_size(shape), need = tiku_nn_conv2d_scratch_size(m);
    uint32_t y,x;
    tiku_nn_status_t rc;
    if (!n || !need) { return TIKU_NN_ERR_PARAM; }
    rc = buffers(m,sizeof(*m),_Alignof(tiku_nn_conv2d_t),input,input_bytes,
        tiku_nn_shape_size(m->input),output,output_capacity,n,scratch,scratch_bytes,need);
    if (rc) { return rc; }
    rc = tiku_nn_protect_rows(&m->rows,output,n,scratch,need);
    if (rc) { return rc; }
    int8_t *staged = scratch, *patch = staged + n;
    size_t skip = -(uintptr_t)scratch & (_Alignof(int32_t) - 1U);
    size_t constants = skip + m->rows.outputs * sizeof(int32_t);
    if (need >= constants + m->rows.inputs) {
        /* Prepared in the scratch, unless some image could overflow a sum. */
        tiku_nn_conv2d_ready_t ready;
        rc = tiku_nn_conv2d_prepare(&ready,m,(int32_t *)(void *)(staged + skip),m->rows.outputs);
        if (rc == TIKU_NN_OK) {
            return tiku_nn_conv2d_run(&ready,input,input_bytes,output,output_capacity,
                                      staged + constants,need - constants);
        }
        if (rc != TIKU_NN_ERR_RANGE) { return rc; }
    }
    for (y = 0; y < shape.height; ++y) {
        for (x = 0; x < shape.width; ++x) {
            tiku_nn_gather(tiku_compute_rows_begin(),m->input,&m->window,
                (int8_t)m->rows.input_zero_point,input,y,x,1,patch);
            rc = tiku_nn_dense_s8(&m->rows,patch,
                staged + ((size_t)y * shape.width + x) * shape.channels,
                patch + m->rows.inputs,m->rows.outputs);
            if (rc) { return rc; }
        }
    }
    memcpy(output,staged,n);
    return TIKU_NN_OK;
}

tiku_nn_status_t tiku_nn_pool2d_s8(const tiku_nn_pool2d_t *m,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity)
{
    const tiku_nn_shape_t shape = tiku_nn_pool2d_shape(m);
    const size_t n = tiku_nn_shape_size(shape);
    const tiku_nn_window_t *w;
    size_t channels, line;
    int32_t down, across;
    tiku_nn_part_t whole;
    uint32_t y, x, some;
    tiku_nn_status_t rc;
    int run;
    if (!n || input_bytes != tiku_nn_shape_size(m->input) || output_capacity < n ||
        !tiku_nn_span(output,n,1)) { return TIKU_NN_ERR_PARAM; }
    rc = tiku_nn_protect(m,sizeof(*m),_Alignof(tiku_nn_pool2d_t),output,n,output,n);
    if (!rc) { rc = tiku_nn_protect(input,input_bytes,1,output,n,output,n); }
    if (rc) { return rc; }
    w = &m->window;
    channels = m->input.channels;
    line = m->input.width * channels;
    down = (int32_t)w->dilation_h;
    across = (int32_t)w->dilation_w;
#define ROWS(y) tiku_nn_inside((int32_t)((y) * w->stride_h) - (int32_t)w->pad_top, down, w->height, m->input.height)
#define CELLS(x) tiku_nn_inside((int32_t)((x) * w->stride_w) - (int32_t)w->pad_left, across, w->width, m->input.width)
    /* Every window has a sample when every row and every column of them has. */
    for (y = 0; y < shape.height; ++y) {
        const tiku_nn_part_t part = ROWS(y);
        if (part.first == part.end) { return TIKU_NN_ERR_PARAM; }
    }
    for (x = 0; x < shape.width; ++x) {
        const tiku_nn_part_t part = CELLS(x);
        if (part.first == part.end) { return TIKU_NN_ERR_PARAM; }
    }
    whole = tiku_nn_whole(w->pad_left, w->stride_w, w->width, w->dilation_w,
                          shape.width, m->input.width);
    run = tiku_compute_rows_begin();
    for (y = 0; y < shape.height; ++y) {
        const tiku_nn_part_t rows = ROWS(y);
        const int32_t top = (int32_t)(y * w->stride_h) - (int32_t)w->pad_top;
        const int8_t *from = input + (size_t)(top + (int32_t)rows.first * down) * line;
        for (x = 0; x < shape.width; x += some) {
            /* The windows with all their columns inside go in one call. */
            const tiku_nn_part_t part = CELLS(x);
            const int32_t left = (int32_t)(x * w->stride_w) - (int32_t)w->pad_left;
            const tiku_compute_cells_t cells = {
                .rows = rows.end - rows.first, .cells = part.end - part.first,
                .down = (size_t)down * line, .across = (size_t)across * channels,
                .channels = m->input.channels,
                .min = (int8_t)m->activation_min, .max = (int8_t)m->activation_max
            };
            const int8_t *first = from + (size_t)(left + (int32_t)part.first * across) * channels;
            some = x == whole.first && whole.end != whole.first ? whole.end - x : 1U;
            if (m->kind == TIKU_NN_POOL_AVERAGE) {
                tiku_compute_cells_mean_s8(run, &cells, first, w->stride_w * channels, some, output);
            } else {
                tiku_compute_cells_max_s8(run, &cells, first, w->stride_w * channels, some, output);
            }
            output += (size_t)some * channels;
        }
    }
#undef ROWS
#undef CELLS
    return TIKU_NN_OK;
}
