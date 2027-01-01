/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_calls.h - the compute service as a table, for code that is
 * linked apart from the firmware.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_CALLS_H_
#define TIKU_COMPUTE_CALLS_H_

#include "tiku_compute_blend.h"
#include "tiku_compute_dot.h"
#include "tiku_compute_matrix.h"
#include "tiku_compute_vector.h"

/**
 * @brief The service's calls, each tiku_compute_<name>().
 *
 * A module built against this layout runs on later firmware: a call is added
 * at the end, and with it TIKU_MODULE_ABI rises (basic/tiku_basic_module.h).
 */
typedef struct {
    const char *(*provider_name)(void);
    tiku_compute_status_t (*dot_s8)(const int8_t *a, const int8_t *b,
                                    uint32_t n, int64_t *result);
    tiku_compute_status_t (*dot_s16)(const int16_t *a, const int16_t *b,
                                     uint32_t n, int64_t *result);
    tiku_compute_status_t (*add_s32)(const int32_t *a, const int32_t *b,
                                     int32_t *dst, uint32_t n);
    tiku_compute_status_t (*matvec_s8)(const int8_t *matrix,
                                       const int8_t *vector, uint32_t rows,
                                       uint32_t cols, uint32_t stride,
                                       int64_t *out);
    tiku_compute_status_t (*add_u8)(const uint8_t *x, const uint8_t *y,
                                    uint8_t *dst, uint32_t n);
    tiku_compute_status_t (*mul_u8)(const uint8_t *x, const uint8_t *y,
                                    uint8_t *dst, uint32_t n);
    tiku_compute_status_t (*scale_u8)(const uint8_t *x, uint8_t scale,
                                      uint8_t *dst, uint32_t n);
    tiku_compute_status_t (*scale_add_u8)(const uint8_t *x, uint8_t scale,
                                          const uint8_t *y, uint8_t *dst,
                                          uint32_t n);
    tiku_compute_status_t (*affine_u8)(const uint8_t *x, uint8_t scale,
                                       uint8_t offset, uint8_t *dst,
                                       uint32_t n);
    tiku_compute_status_t (*lut_u8)(const uint8_t *x, const uint8_t *table,
                                    uint8_t *dst, uint32_t n);
    tiku_compute_status_t (*sum_u8)(const uint8_t *x, uint32_t n,
                                    uint64_t *result);
    tiku_compute_status_t (*dot_u8)(const uint8_t *x, const uint8_t *y,
                                    uint32_t n, uint64_t *result);
} tiku_compute_calls_t;

/** @brief The firmware's own calls. */
extern const tiku_compute_calls_t tiku_compute_calls;

#endif
