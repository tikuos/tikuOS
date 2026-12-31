/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_softmax.h - the shares of int8 scores, in integers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_SOFTMAX_H_
#define TIKU_NN_SOFTMAX_H_
#include "tiku_nn_dense.h"

/** @brief The scores' scale times 2^26 as multiplier * 2^left_shift / 2^31. */
typedef struct {
    int32_t multiplier;            /**< nonnegative */
    int32_t left_shift;            /**< 0..31 */
} tiku_nn_softmax_t;

/** @brief The most scores of a row. */
#define TIKU_NN_SOFTMAX_DEPTH 4095U

/** @brief Whether a scale is in range. */
int tiku_nn_softmax_valid(const tiku_nn_softmax_t *model);

/**
 * @brief exp(score) over the sum of them, for each row of @p depth scores.
 *
 * The output has a scale of 1/256 and a zero point of -128, so -128 is 0.
 * @param output  rows * depth values; may be @p input, and overlaps it in no
 *                other way.
 * @return Dense status; an error leaves the output unchanged.
 */
tiku_nn_status_t tiku_nn_softmax_s8(const tiku_nn_softmax_t *model,
                                    const int8_t *input, int8_t *output,
                                    size_t rows, size_t depth);
#endif
