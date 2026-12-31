/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_power.h - timed windows of the compute service, for a meter.
 *
 * Each queued case runs in two windows, one per mode of the service, with the
 * core asleep between windows.  A current meter on the board's supply sees one
 * plateau a window; the results give the passes and the time to divide by.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_POWER_H_
#define TIKU_COMPUTE_POWER_H_

#include <stdint.h>
#include <kernel/compute/tiku_compute.h>

/** @brief Cases the queue holds, and the elements of the largest operand. */
#define TIKU_CPW_CASES  12u
#define TIKU_CPW_BYTES  16384u
#define TIKU_CPW_ROWS   64u

/** @brief One window's work and what it counted. */
typedef struct {
    tiku_compute_op_t op;
    tiku_compute_mode_t mode;
    uint32_t n;             /**< elements, or columns of a matrix */
    uint32_t rows;          /**< 1 except for a matrix */
    uint8_t ssram;          /**< operands in shared SRAM, not in the core's own */
    uint32_t passes;        /**< calls in the window; 0 before it ran */
    uint32_t us;            /**< the window's length on the STIMER */
    uint32_t cycles;        /**< core cycles in the window */
    uint32_t fingerprint;   /**< of the last pass's output */
} tiku_cpw_window_t;

/**
 * @brief Queue @p op on @p n elements, @p rows rows for a matrix, in tightly
 *        coupled memory or, with @p ssram, in the shared SRAM the GPU reaches.
 * @return 0, or -1 while windows run, when the queue is full, or for an
 *         operand that does not fit TIKU_CPW_BYTES or TIKU_CPW_ROWS
 */
int tiku_compute_power_add(tiku_compute_op_t op, uint32_t n, uint32_t rows,
                           int ssram);

/** @brief Empty the queue; -1 while windows run. */
int tiku_compute_power_clear(void);

/**
 * @brief Start the queue: 5 s asleep, then each window for @p ms and 200 ms
 *        asleep after it.  The service's mode is put back at the end.
 * @return the number of windows, or -1 while windows run, for an empty queue
 *         or for @p ms of 0
 */
int tiku_compute_power_start(uint32_t ms);

/** @brief 1 while the windows run. */
int tiku_compute_power_running(void);

/** @brief Window @p i of the queue, or NULL past the last. */
const tiku_cpw_window_t *tiku_compute_power_window(unsigned i);

#endif /* TIKU_COMPUTE_POWER_H_ */
