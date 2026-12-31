/*
 * Tiku Operating System v0.06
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

#endif
