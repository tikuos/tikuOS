/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_dense.h - quantized int8 dense inference.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_DENSE_H_
#define TIKU_NN_DENSE_H_
#include <kernel/compute/tiku_compute_row.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Status of an int8 operator; errors preserve the output buffer. */
typedef enum {
    TIKU_NN_OK = 0,
    TIKU_NN_ERR_PARAM = -1,
    TIKU_NN_ERR_RANGE = -2,
    TIKU_NN_ERR_OVERLAP = -3,
    TIKU_NN_ERR_SCRATCH = -4
} tiku_nn_status_t;

/** @brief Dense dimensions, symmetric weights and integer quantization metadata. */
typedef struct {
    uint32_t inputs;
    uint32_t outputs;
    uint32_t stride;               /**< weight row stride in bytes */
    const int8_t *weights;         /**< values in -127..127 */
    const int32_t *bias;           /**< one per output, or null for zero */
    const int32_t *multiplier;     /**< nonnegative Q31 multipliers */
    const int8_t *shift;           /**< exponents in -31..30 */
    uint32_t quant_count;          /**< 1, or outputs for per-channel scaling */
    int32_t input_zero_point;      /**< -128..127 */
    int32_t output_zero_point;     /**< -128..127 */
    int32_t activation_min;        /**< -128..127 */
    int32_t activation_max;        /**< activation_min..127 */
} tiku_nn_dense_t;

/** @brief Return output staging bytes, or zero for null/unaligned metadata. */
size_t tiku_nn_dense_scratch_size(const tiku_nn_dense_t *model);

/**
 * @brief The checks tiku_nn_dense_s8() starts with: metadata, spans, overlap
 *        and scratch, without the weights' and the scales' values.
 */
tiku_nn_status_t tiku_nn_dense_check(const tiku_nn_dense_t *model,
    const int8_t *input, int8_t *output, void *scratch, size_t scratch_bytes);

/**
 * @brief Evaluate one dense layer with double rounding.
 * @note Scratch holds outputs bytes, aligned to one byte, and is disjoint from
 *       metadata, inputs and output. Output is disjoint from readable operands.
 * @note Complete and left-shifted accumulators must fit int32 before scaling.
 * @return Status; scratch may change on error, output does not.
 */
tiku_nn_status_t tiku_nn_dense_s8(
    const tiku_nn_dense_t *model, const int8_t *input, int8_t *output,
    void *scratch, size_t scratch_bytes);

/** @brief A dense layer whose values are checked, for tiku_nn_dense_run(). */
typedef struct {
    tiku_compute_layer_s8_t rows;
    uint32_t outputs;
} tiku_nn_dense_ready_t;

/**
 * @brief Check a dense layer's values once and fold its input zero point into
 *        one constant for each output.
 * @param ready      Set on success; it points at the model's weights and scales
 *                   and at @p constants, which must not change while it is used.
 * @param constants  One int32_t for each output.
 * @param count      Elements in @p constants.
 * @return TIKU_NN_ERR_RANGE when some input could make a sum that does not fit an
 *         int32_t: tiku_nn_dense_s8() takes such a layer and checks each sum.
 */
tiku_nn_status_t tiku_nn_dense_prepare(tiku_nn_dense_ready_t *ready,
    const tiku_nn_dense_t *model, int32_t *constants, size_t count);

/**
 * @brief Evaluate a prepared layer: the outputs of tiku_nn_dense_s8(), without
 *        scratch.
 * @return TIKU_NN_ERR_PARAM for a null pointer, TIKU_NN_ERR_OVERLAP for an
 *         output over the input or anything the layer reads; it is unchanged.
 */
tiku_nn_status_t tiku_nn_dense_run(const tiku_nn_dense_ready_t *ready,
                                   const int8_t *input, int8_t *output);
#endif
