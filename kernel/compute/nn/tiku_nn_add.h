/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_add.h - the sum of two int8 tensors of different scales.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_ADD_H_
#define TIKU_NN_ADD_H_
#include "tiku_nn_dense.h"

/** @brief The scale of one input: its zero point, a multiplier in units of 2^-31
 *         and a power of two from -31 to 0. */
typedef struct {
    int32_t zero_point;            /**< -128..127 */
    int32_t multiplier;            /**< nonnegative */
    int32_t shift;
} tiku_nn_add_input_t;

/** @brief Both inputs are brought to a common scale with left_shift more bits,
 *         added, and the sum is scaled to the output's. */
typedef struct {
    tiku_nn_add_input_t a, b;
    int32_t left_shift;            /**< 0..22; TensorFlow Lite uses 20 */
    int32_t multiplier, shift;     /**< of the sum, as an input's */
    int32_t output_zero_point;     /**< -128..127 */
    int32_t activation_min;        /**< -128..127 */
    int32_t activation_max;        /**< activation_min..127 */
} tiku_nn_add_t;

/** @brief Whether a sum's scales, zero points and bounds are in range. */
int tiku_nn_add_valid(const tiku_nn_add_t *model);

/**
 * @brief Add @p count values of two tensors with double rounding.
 * @param output  May be @p a or @p b itself; it overlaps nothing else.
 * @return Dense status; an error leaves the output unchanged.
 */
tiku_nn_status_t tiku_nn_add_s8(const tiku_nn_add_t *model, const int8_t *a,
                                const int8_t *b, int8_t *output, size_t count);
#endif
