/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_window.c - window geometry and gathering for image operators.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_nn_window.h"
#include "tiku_nn_check.h"

size_t tiku_nn_shape_size(tiku_nn_shape_t s)
{
    uint64_t n;
    if (!s.height || !s.width || !s.channels || s.height > 65535 ||
        s.width > 65535 || s.channels > 65535) { return 0; }
    n = (uint64_t)s.height * s.width * s.channels;
    return n > SIZE_MAX || n > UINT32_MAX ? 0 : (size_t)n;
}

tiku_nn_shape_t tiku_nn_window_shape(tiku_nn_shape_t in,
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

tiku_nn_part_t tiku_nn_inside(int32_t start, int32_t step, uint32_t n, uint32_t size)
{
    tiku_nn_part_t p = {0, 0};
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

tiku_nn_part_t tiku_nn_whole(uint32_t pad, uint32_t stride, uint32_t cells,
                             uint32_t dilation, uint32_t n, uint32_t size)
{
    const uint32_t reach = (cells - 1U) * dilation + 1U;
    const tiku_nn_part_t none = {0, 0};
    return size < reach ? none :
           tiku_nn_inside(-(int32_t)pad, (int32_t)stride, n, size - reach + 1U);
}

void tiku_nn_gather(int run, tiku_nn_shape_t image, const tiku_nn_window_t *w,
                    int8_t padding, const int8_t *input, uint32_t y, uint32_t x,
                    uint32_t count, int8_t *patches)
{
    const size_t channels = image.channels, line = image.width * channels;
    const size_t segment = w->width * channels, patch = w->height * segment;
    const int32_t top = (int32_t)(y * w->stride_h) - (int32_t)w->pad_top;
    const int32_t left = (int32_t)(x * w->stride_w) - (int32_t)w->pad_left;
    const int32_t down = (int32_t)w->dilation_h, across = (int32_t)w->dilation_w;
    const tiku_nn_part_t rows = tiku_nn_inside(top, down, w->height, image.height);
    const size_t below = (size_t)down * line;
    /* The first image row in the windows, when there is one. */
    const int8_t *from = rows.first == rows.end ? input :
                         input + (size_t)(top + (int32_t)rows.first * down) * line;
    tiku_nn_part_t whole = {0, 0};
    uint32_t i, k;

    if (across == 1 && image.width >= w->width) {
        /* The windows whose rows are runs of the input. */
        whole = tiku_nn_inside(left, (int32_t)w->stride_w, count, image.width - w->width + 1U);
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
        tiku_nn_part_t cells;
        uint32_t cell = 1;
        if (i >= whole.first && i < whole.end) {
            continue;
        }
        cells = tiku_nn_inside(at, across, w->width, image.width);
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
