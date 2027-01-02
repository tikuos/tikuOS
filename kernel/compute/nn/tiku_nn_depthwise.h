/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_depthwise.h - quantized convolution of each channel by itself.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_DEPTHWISE_H_
#define TIKU_NN_DEPTHWISE_H_
#include "tiku_nn_conv.h"

/* rows.inputs is the window's height times its width, and rows.outputs a multiple
 * of the input's channels: output o reads channel o / (outputs / channels).  The
 * weights of a cell lie together, weights[cell * stride + o], with a stride of at
 * least the outputs. */
/** @brief A depthwise convolution: every output channel has a window of weights
 *         over one input channel. */
typedef struct {
    tiku_nn_shape_t input;
    tiku_nn_window_t window;
    tiku_nn_dense_t rows;
} tiku_nn_depthwise_t;

/** @brief A depthwise convolution whose values are checked. */
typedef struct {
    tiku_compute_layer_s8_t rows;
    tiku_nn_shape_t input, output;
    tiku_nn_window_t window;
    int8_t padding;             /**< the input zero point */
} tiku_nn_depthwise_ready_t;

/** @brief Return the output shape; zero fields denote invalid geometry. */
tiku_nn_shape_t tiku_nn_depthwise_shape(const tiku_nn_depthwise_t *model);

/**
 * @brief Check a depthwise convolution's values once.
 * @param ready      Set on success; it points at the weights, the scales and
 *                   @p constants, which must not change while it is used.
 * @param constants  One int32_t for each output channel.
 * @param count      Elements in @p constants.
 * @return Dense status; TIKU_NN_ERR_RANGE when some image could make a sum that
 *         does not fit an int32_t.
 */
tiku_nn_status_t tiku_nn_depthwise_prepare(tiku_nn_depthwise_ready_t *ready,
    const tiku_nn_depthwise_t *model, int32_t *constants, size_t count);

/** @brief The least scratch of tiku_nn_depthwise_run(): one window, or 0 without
 *         padding. */
size_t tiku_nn_depthwise_run_scratch_size(const tiku_nn_depthwise_ready_t *ready);

/**
 * @brief Convolve one image; pad samples equal the input zero point.
 * @param scratch  Null where tiku_nn_depthwise_run_scratch_size() is 0.  Room for
 *                 more windows makes the padded edges faster.
 * @return Dense status; an error leaves output and scratch unchanged.
 */
tiku_nn_status_t tiku_nn_depthwise_run(const tiku_nn_depthwise_ready_t *ready,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes);

/** @brief The scratch of tiku_nn_depthwise_s8(); zero is invalid. */
size_t tiku_nn_depthwise_scratch_size(const tiku_nn_depthwise_t *model);

/**
 * @brief Prepare a depthwise convolution in the scratch and run it once.
 * @return Dense status, TIKU_NN_ERR_RANGE as tiku_nn_depthwise_prepare(); errors
 *         preserve output, but scratch may change.
 */
tiku_nn_status_t tiku_nn_depthwise_s8(const tiku_nn_depthwise_t *model,
    const int8_t *input, size_t input_bytes, int8_t *output, size_t output_capacity,
    void *scratch, size_t scratch_bytes);
#endif
