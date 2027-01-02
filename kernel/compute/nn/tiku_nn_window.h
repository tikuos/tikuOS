/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_window.h - what the image operators share about their windows.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_WINDOW_H_
#define TIKU_NN_WINDOW_H_
#include "tiku_nn_conv.h"
#include <kernel/compute/tiku_compute_row.h>

/** @brief Output geometry of a window over an image, zero fields when it does
 *         not fit or a field is out of range. */
tiku_nn_shape_t tiku_nn_window_shape(tiku_nn_shape_t in,
    const tiku_nn_window_t *w, uint32_t channels);

/** @brief A part of an axis: from first up to end. */
typedef struct { uint32_t first, end; } tiku_nn_part_t;

/** @brief Which of @p n places, @p step apart from @p start, are in 0 to @p size. */
tiku_nn_part_t tiku_nn_inside(int32_t start, int32_t step, uint32_t n, uint32_t size);

/** @brief Which of @p n windows along an axis of @p size have all their @p cells
 *         inside it. */
tiku_nn_part_t tiku_nn_whole(uint32_t pad, uint32_t stride, uint32_t cells,
                             uint32_t dilation, uint32_t n, uint32_t size);

/**
 * @brief Copy @p count windows of an image, side by side in output row @p y from
 *        column @p x, into @p patches; cells outside the image hold @p padding.
 * @param run  From tiku_compute_rows_begin().
 */
void tiku_nn_gather(int run, tiku_nn_shape_t image, const tiku_nn_window_t *w,
                    int8_t padding, const int8_t *input, uint32_t y, uint32_t x,
                    uint32_t count, int8_t *patches);

/**
 * @brief The constant of a prepared output, the sum for inputs of zero.
 * @param sum        The sum of its weights.
 * @param magnitude  The sum of them without their signs.
 * @param high       The largest sum its scale takes, or negative.
 * @return TIKU_NN_ERR_PARAM for a scale out of range, TIKU_NN_ERR_RANGE when some
 *         input makes a sum that does not fit.
 */
tiku_nn_status_t tiku_nn_constant(int64_t bias, int64_t sum, uint64_t magnitude,
                                  int32_t zero_point, int32_t high,
                                  int32_t *constant);
#endif
