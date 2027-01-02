/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_row.h - unchecked rows, for operators that check a tensor once.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_ROW_H_
#define TIKU_COMPUTE_ROW_H_
#include "tiku_compute.h"
#include <stddef.h>

/**
 * @brief Choose the provider for a run of rows and count the run as one call.
 * @return What each row call of the run takes as @p run.
 * @note For rows computed without a wait between them: after a sleep the next
 *       rows are as exact but may start slower.
 */
int tiku_compute_rows_begin(void);

/**
 * @brief The exact sum of @p n int8 products, without argument checks.
 * @param run  From tiku_compute_rows_begin().
 * @note The caller has checked that both rows are readable for @p n elements.
 */
int64_t tiku_compute_row_dot_s8(int run, const int8_t *a, const int8_t *b,
                                uint32_t n);

/**
 * @brief The sum of a row of weights.
 * @param run        From tiku_compute_rows_begin().
 * @param magnitude  Set to the sum of the weights without their signs.
 * @param least      Set to the smallest weight, 127 for an empty row.
 */
int64_t tiku_compute_row_extent_s8(int run, const int8_t *w, uint32_t n,
                                   uint64_t *magnitude, int8_t *least);

/** @brief The rows of a fully connected int8 layer. */
typedef struct {
    const int8_t *weights;      /**< one row for each output */
    uint32_t stride;            /**< elements from one row to the next */
    uint32_t inputs;            /**< elements of a row that count */
    const int32_t *bias;        /**< one for each row, or NULL for zeros */
    int32_t input_offset;       /**< -127 to 128: the inputs' zero point, negated */
    const int32_t *multiplier;  /**< for each row, or one for all */
    const int8_t *shift;        /**< a power of two, as the multiplier */
    int each;                   /**< 1: a multiplier and a shift for each row */
    int32_t output_offset;      /**< -128 to 127, added after scaling */
    int32_t min;                /**< the outputs' bounds, inside int8 */
    int32_t max;
    int ready;                  /**< 1: the bias holds the offset's part,
                                 *   input_offset is 0 and inputs is not; no
                                 *   row can be refused */
    int right;                  /**< for tiku_compute_layer_cells_s8(), 1: every
                                 *   shift is below 0; 0 is correct for any */
} tiku_compute_layer_s8_t;

/**
 * @brief Compute out[r] for the rows of a layer from @p r up to @p end.
 *
 * sum = bias + the sum of weight * (x + input_offset).  An output is sum * 2^shift
 * for a positive shift, * multiplier / 2^31 to nearest with ties up, * 2^shift for
 * a negative one with ties away from zero, + output_offset, bounded.
 * @return @p end, or the first row that has a weight of -128, a multiplier below
 *         0, a shift outside -31 to 30, or a sum that, shifted left too, does not
 *         fit an int32_t.  Outputs from that row on hold any value.
 * @note The caller has checked every span, and the other fields' ranges.  For a
 *       ready layer it has also checked the weights and the scales, and that no
 *       x makes a sum that does not fit; its rows are not checked again.
 */
uint32_t tiku_compute_layer_s8(int run, const tiku_compute_layer_s8_t *layer,
                               const int8_t *x, int8_t *out, uint32_t r,
                               uint32_t end);

/**
 * @brief The outputs of a ready layer for several inputs.
 *
 * Input i starts at @p x + i * @p step, and its outputs at @p out + i * @p rows.
 * @param rows   The layer's rows, one for each output of an input.
 * @param count  Inputs; they may overlap one another, and not the outputs.
 */
void tiku_compute_layer_inputs_s8(int run, const tiku_compute_layer_s8_t *layer,
                                  const int8_t *x, size_t step, uint32_t count,
                                  int8_t *out, uint32_t rows);

/**
 * @brief Copy @p count runs of @p n bytes, from one to the next @p to_step
 *        bytes in @p to and @p from_step bytes in @p from.
 */
void tiku_compute_runs_copy_s8(int run, int8_t *to, size_t to_step,
                               const int8_t *from, size_t from_step, uint32_t n,
                               uint32_t count);

/** @brief Set @p count runs of @p n bytes, @p to_step bytes apart, to @p value. */
void tiku_compute_runs_fill_s8(int run, int8_t *to, size_t to_step, int8_t value,
                               uint32_t n, uint32_t count);

/** @brief The cells of a pooling window, each one byte for every channel. */
typedef struct {
    uint32_t rows, cells;       /**< rows, and cells of a row; neither is 0 */
    size_t down, across;        /**< bytes from a row, and a cell, to the next */
    uint32_t channels;
    int8_t min, max;            /**< the outputs' bounds */
} tiku_compute_cells_t;

/**
 * @brief The largest value of each channel over the cells of @p count windows.
 *
 * Window i starts at @p from + i * @p step, and its outputs at @p out + i *
 * channels.
 */
void tiku_compute_cells_max_s8(int run, const tiku_compute_cells_t *cells,
                               const int8_t *from, size_t step, uint32_t count,
                               int8_t *out);

/** @brief As tiku_compute_cells_max_s8(), the mean to nearest with ties away
 *         from zero. */
void tiku_compute_cells_mean_s8(int run, const tiku_compute_cells_t *cells,
                                const int8_t *from, size_t step, uint32_t count,
                                int8_t *out);

/**
 * @brief A ready layer whose outputs each take one channel: output o of a window
 *        is the sum over its cells of the cell's byte o / @p times by weight
 *        cell * stride + o, scaled as a layer's output.
 * @param layer  inputs is the cells of a window.
 * @param cells  The windows; @p layer has the outputs' bounds.
 * @param times  Outputs for each channel.
 * @param from   Window i starts at @p from + i * @p step, and its outputs at
 *               @p out + i * channels * @p times.
 */
void tiku_compute_layer_cells_s8(int run, const tiku_compute_layer_s8_t *layer,
                                 const tiku_compute_cells_t *cells, uint32_t times,
                                 const int8_t *from, size_t step, uint32_t count,
                                 int8_t *out);

/** @brief A value's scale: a multiplier in units of 2^-31 and a power of two from
 *         -31 to 0. */
typedef struct {
    int32_t offset;             /**< added to the value first, -127 to 128 */
    int32_t multiplier;         /**< not negative */
    int32_t shift;
} tiku_compute_operand_t;

/** @brief How the bytes of two tensors add up. */
typedef struct {
    tiku_compute_operand_t a, b;
    int32_t left;               /**< a power of two for both first, 0 to 22 */
    int32_t multiplier, shift;  /**< the scale of the sum, as an operand's */
    int32_t output_offset;      /**< -128 to 127, added after scaling */
    int32_t min, max;           /**< the outputs' bounds, inside int8 */
} tiku_compute_sum_t;

/**
 * @brief Add @p n bytes of two tensors: each byte plus its offset, times 2^left,
 *        scaled; their sum scaled, plus the output offset, bounded.
 *
 * A scaling is that of a layer's output.  No sum leaves an int32_t.
 * @param out  May be @p a or @p b, and overlaps them in no other way.
 */
void tiku_compute_sums_s8(int run, const tiku_compute_sum_t *how, const int8_t *a,
                          const int8_t *b, int8_t *out, uint32_t n);

/** @brief The largest sum that fits an int32_t after a layer's @p shift, or -1
 *         for a multiplier or a shift out of range. */
int32_t tiku_compute_layer_largest(int32_t multiplier, int8_t shift);

#endif
