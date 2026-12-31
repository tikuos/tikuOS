/*
 * Tiku Operating System v0.06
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
#include <string.h>

size_t tiku_nn_shape_size(tiku_nn_shape_t s)
{
    uint64_t n;
    if (!s.height || !s.width || !s.channels || s.height > 65535 ||
        s.width > 65535 || s.channels > 65535) { return 0; }
    n = (uint64_t)s.height * s.width * s.channels;
    return n > SIZE_MAX || n > UINT32_MAX ? 0 : (size_t)n;
}

/** @brief Compute output geometry with bounded positive window fields. */
static tiku_nn_shape_t window_shape(tiku_nn_shape_t in,
    const tiku_nn_window_t *w, uint32_t channels)
{
    tiku_nn_shape_t none = {0,0,0}, result;
    uint32_t fields[] = {w->height,w->width,w->stride_h,w->stride_w,w->dilation_h,
        w->dilation_w,w->pad_top,w->pad_bottom,w->pad_left,w->pad_right};
    unsigned i;
    uint64_t h, width, kh, kw;
    if (!tiku_nn_shape_size(in)) { return none; }
    for (i = 0; i < 10; ++i) {
        if (fields[i] > 65535 || (i < 6 && !fields[i])) { return none; }
    }
    h = (uint64_t)in.height + w->pad_top + w->pad_bottom;
    width = (uint64_t)in.width + w->pad_left + w->pad_right;
    kh = (uint64_t)(w->height-1U) * w->dilation_h + 1U;
    kw = (uint64_t)(w->width-1U) * w->dilation_w + 1U;
    if (h < kh || width < kw) { return none; }
    result = (tiku_nn_shape_t){(uint32_t)((h-kh)/w->stride_h+1U),
        (uint32_t)((width-kw)/w->stride_w+1U),channels};
    return tiku_nn_shape_size(result) ? result : none;
}

tiku_nn_shape_t tiku_nn_conv2d_shape(const tiku_nn_conv2d_t *m)
{
    tiku_nn_shape_t none = {0,0,0};
    uint64_t patch;
    if (!tiku_nn_span(m,sizeof(*m),_Alignof(tiku_nn_conv2d_t))) { return none; }
    tiku_nn_shape_t result = window_shape(m->input,&m->window,m->rows.outputs);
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
    return window_shape(m->input,&m->window,m->input.channels);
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

/** @brief The part of a window's axis inside the image. */
typedef struct { uint32_t first, end; } nn_part_t;

/** @brief Which of @p n cells, @p step apart from @p start, are in 0 to @p size. */
static nn_part_t inside(int32_t start, int32_t step, uint32_t n, uint32_t size)
{
    nn_part_t p = {0, 0};
    if (start < 0) {
        p.first = (uint32_t)((step - 1 - start) / step);
    }
    if (start < (int32_t)size) {
        p.end = (uint32_t)(((int32_t)size - 1 - start) / step) + 1U;
    }
    p.first = p.first < n ? p.first : n;
    p.end = p.end < n ? p.end : n;
    p.end = p.end > p.first ? p.end : p.first;
    return p;
}

/**
 * @brief Copy @p count windows of an image, side by side in output row @p y from
 *        column @p x, into @p patches; cells outside the image hold @p padding.
 */
static void gather(int run, tiku_nn_shape_t image, const tiku_nn_window_t *w,
                   int8_t padding, const int8_t *input, uint32_t y, uint32_t x,
                   uint32_t count, int8_t *patches)
{
    const size_t channels = image.channels, line = image.width * channels;
    const size_t segment = w->width * channels, patch = w->height * segment;
    const int32_t top = (int32_t)(y * w->stride_h) - (int32_t)w->pad_top;
    const int32_t left = (int32_t)(x * w->stride_w) - (int32_t)w->pad_left;
    const int32_t down = (int32_t)w->dilation_h, across = (int32_t)w->dilation_w;
    const nn_part_t rows = inside(top, down, w->height, image.height);
    const size_t below = (size_t)down * line;
    /* The first image row in the windows, when there is one. */
    const int8_t *from = rows.first == rows.end ? input :
                         input + (size_t)(top + (int32_t)rows.first * down) * line;
    nn_part_t whole = {0, 0};
    uint32_t i, k;

    if (across == 1 && image.width >= w->width) {
        /* The windows whose rows are runs of the input. */
        whole = inside(left, (int32_t)w->stride_w, count, image.width - w->width + 1U);
    }
    if (whole.first != whole.end) {
        const uint32_t n = whole.end - whole.first;
        const int32_t at = left + (int32_t)(whole.first * w->stride_w);
        int8_t *to = patches + whole.first * patch;
        if (rows.first != 0) {
            tiku_compute_runs_fill_s8(run, to, patch, padding,
                                      (uint32_t)(rows.first * segment), n);
        }
        for (k = rows.first; k < rows.end; ++k) {
            tiku_compute_runs_copy_s8(run, to + k * segment, patch,
                from + (k - rows.first) * below + (size_t)at * channels,
                w->stride_w * channels, (uint32_t)segment, n);
        }
        if (rows.end != w->height) {
            tiku_compute_runs_fill_s8(run, to + rows.end * segment, patch, padding,
                (uint32_t)((w->height - rows.end) * segment), n);
        }
    }
    for (i = 0; i < count; ++i) {
        const int32_t at = left + (int32_t)(i * w->stride_w);
        int8_t *to = patches + i * patch;
        nn_part_t cells;
        uint32_t cell = 1;
        if (i >= whole.first && i < whole.end) {
            continue;
        }
        cells = inside(at, across, w->width, image.width);
        tiku_compute_runs_fill_s8(run, to, patch, padding, (uint32_t)patch, 1);
        /* Neighbouring cells are one run, others one each. */
        if (across == 1) {
            cell = cells.end - cells.first;
        }
        for (k = cells.first; k < cells.end; k += cell) {
            tiku_compute_runs_copy_s8(run, to + rows.first * segment + k * channels, segment,
                from + (size_t)(at + (int32_t)k * across) * channels, below,
                (uint32_t)(cell * channels), rows.end - rows.first);
        }
    }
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
            gather(run,r->input,&r->window,r->padding,input,y,x,some,patches);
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
            gather(tiku_compute_rows_begin(),m->input,&m->window,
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
    int32_t down, across, reach;
    nn_part_t whole = {0, 0};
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
#define ROWS(y) inside((int32_t)((y) * w->stride_h) - (int32_t)w->pad_top, down, w->height, m->input.height)
#define CELLS(x) inside((int32_t)((x) * w->stride_w) - (int32_t)w->pad_left, across, w->width, m->input.width)
    /* Every window has a sample when every row and every column of them has. */
    for (y = 0; y < shape.height; ++y) {
        const nn_part_t part = ROWS(y);
        if (part.first == part.end) { return TIKU_NN_ERR_PARAM; }
    }
    for (x = 0; x < shape.width; ++x) {
        const nn_part_t part = CELLS(x);
        if (part.first == part.end) { return TIKU_NN_ERR_PARAM; }
    }
    reach = (int32_t)(w->width - 1U) * across + 1;
    if ((int32_t)m->input.width >= reach) {
        whole = inside(-(int32_t)w->pad_left, (int32_t)w->stride_w, shape.width,
                       m->input.width - (uint32_t)reach + 1U);
    }
    run = tiku_compute_rows_begin();
    for (y = 0; y < shape.height; ++y) {
        const nn_part_t rows = ROWS(y);
        const int32_t top = (int32_t)(y * w->stride_h) - (int32_t)w->pad_top;
        const int8_t *from = input + (size_t)(top + (int32_t)rows.first * down) * line;
        for (x = 0; x < shape.width; x += some) {
            /* The windows with all their columns inside go in one call. */
            const nn_part_t part = CELLS(x);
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
