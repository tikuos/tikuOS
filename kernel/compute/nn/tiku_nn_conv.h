/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_conv.h - quantized NHWC convolution and pooling contracts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_CONV_H_
#define TIKU_NN_CONV_H_
#include "tiku_nn_dense.h"

/** @brief One image, with contiguous channels inside width inside height. */
typedef struct { uint32_t height, width, channels; } tiku_nn_shape_t;

/** @brief Spatial window; dimensions, strides, dilation and pads are at most 65535. */
typedef struct {
    uint32_t height, width, stride_h, stride_w, dilation_h, dilation_w;
    uint32_t pad_top, pad_bottom, pad_left, pad_right;
} tiku_nn_window_t;

/** @brief OHWI filters use dense rows of kernel height times width times channels. */
typedef struct {
    tiku_nn_shape_t input;
    tiku_nn_window_t window;
    tiku_nn_dense_t rows;
} tiku_nn_conv2d_t;

/** @brief Max or average over valid input cells; padding is excluded. */
typedef enum { TIKU_NN_POOL_MAX = 0, TIKU_NN_POOL_AVERAGE = 1 } tiku_nn_pool_kind_t;

/** @brief Pooling preserves scale and zero point; averages round ties away from zero. */
typedef struct {
    tiku_nn_shape_t input;
    tiku_nn_window_t window;
    tiku_nn_pool_kind_t kind;
    int32_t zero_point, activation_min, activation_max;
} tiku_nn_pool2d_t;

/** @brief Return image bytes, or zero for zero dimensions, dimensions over 65535 or overflow. */
size_t tiku_nn_shape_size(tiku_nn_shape_t shape);
/** @brief Return convolution output shape; zero fields denote invalid geometry. */
tiku_nn_shape_t tiku_nn_conv2d_shape(const tiku_nn_conv2d_t *model);
/** @brief Return pooling output shape; zero fields denote invalid geometry. */
tiku_nn_shape_t tiku_nn_pool2d_shape(const tiku_nn_pool2d_t *model);
/** @brief Return byte-aligned staging, patch and dense scratch bytes; zero is invalid. */
size_t tiku_nn_conv2d_scratch_size(const tiku_nn_conv2d_t *model);
/** @brief Return byte-aligned output staging bytes; zero is invalid. */
size_t tiku_nn_pool2d_scratch_size(const tiku_nn_pool2d_t *model);
/**
 * @brief Convolve one image; pad samples equal the input zero point.
 * @note Input, model and parameter spans are disjoint from output and scratch.
 * @return Dense status; errors preserve output, but scratch may change.
 */
tiku_nn_status_t tiku_nn_conv2d_s8(const tiku_nn_conv2d_t *model,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes);

/** @brief A convolution whose values are checked, for tiku_nn_conv2d_run(). */
typedef struct {
    tiku_nn_dense_ready_t rows;
    tiku_nn_shape_t input, output;
    tiku_nn_window_t window;
    int8_t padding;             /**< the input zero point */
} tiku_nn_conv2d_ready_t;

/**
 * @brief Check a convolution's values once, as tiku_nn_dense_prepare() does.
 * @param ready      Set on success; it points at the filters, the scales and
 *                   @p constants, which must not change while it is used.
 * @param constants  One int32_t for each output channel.
 * @param count      Elements in @p constants.
 * @return TIKU_NN_ERR_RANGE when some image could make a sum that does not fit an
 *         int32_t: tiku_nn_conv2d_s8() takes such a convolution.
 */
tiku_nn_status_t tiku_nn_conv2d_prepare(tiku_nn_conv2d_ready_t *ready,
    const tiku_nn_conv2d_t *model, int32_t *constants, size_t count);

/**
 * @brief The least scratch of tiku_nn_conv2d_run(): one window, or 0 when every
 *        window is one run of the input.
 */
size_t tiku_nn_conv2d_run_scratch_size(const tiku_nn_conv2d_ready_t *ready);

/**
 * @brief Convolve one image: the outputs of tiku_nn_conv2d_s8().
 * @param scratch  Null where tiku_nn_conv2d_run_scratch_size() is 0.  Room for
 *                 more windows, up to a row of outputs, makes the call faster.
 * @return Dense status; an error leaves output and scratch unchanged.
 */
tiku_nn_status_t tiku_nn_conv2d_run(const tiku_nn_conv2d_ready_t *ready,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes);

/**
 * @brief Pool one image; an output window with no input samples is invalid.
 * @note Model and input are disjoint from output and scratch; writes cannot overlap.
 * @return Dense status; errors preserve output, but scratch may change.
 */
tiku_nn_status_t tiku_nn_pool2d_s8(const tiku_nn_pool2d_t *model,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes);
#endif
