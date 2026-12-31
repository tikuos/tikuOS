/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute.h - shared arithmetic status and provider identification.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_H_
#define TIKU_COMPUTE_H_

#include <stdint.h>

/** @brief Compute call results; errors leave output unchanged. */
typedef enum {
    TIKU_COMPUTE_OK = 0,
    TIKU_COMPUTE_ERR_PARAM = -1,
    TIKU_COMPUTE_ERR_RANGE = -2,
    TIKU_COMPUTE_ERR_OVERLAP = -3
} tiku_compute_status_t;

/** @brief Operations identified by the provider query. */
typedef enum {
    TIKU_COMPUTE_DOT_S8 = 0,
    TIKU_COMPUTE_DOT_S16,
    TIKU_COMPUTE_ADD_S32,
    TIKU_COMPUTE_MATVEC_S8,
    TIKU_COMPUTE_DOT_U8,
    TIKU_COMPUTE_SUM_U8,
    TIKU_COMPUTE_ADD_U8,
    TIKU_COMPUTE_MUL_U8,
    TIKU_COMPUTE_SCALE_U8,
    TIKU_COMPUTE_SCALE_ADD_U8,
    TIKU_COMPUTE_AFFINE_U8,
    TIKU_COMPUTE_LUT_U8,
    TIKU_COMPUTE_OPS            /**< how many there are */
} tiku_compute_op_t;

/** @brief What runs an operation, or an unknown operation. */
typedef enum {
    TIKU_COMPUTE_PROVIDER_UNKNOWN = -1,
    TIKU_COMPUTE_PROVIDER_REFERENCE = 0,
    TIKU_COMPUTE_PROVIDER_P4 = 1,
    TIKU_COMPUTE_PROVIDER_MVE = 2
} tiku_compute_provider_t;

/** @brief Which provider the calls use. */
typedef enum {
    TIKU_COMPUTE_MODE_AUTO = 0,     /**< the vector provider, if one is built */
    TIKU_COMPUTE_MODE_REFERENCE     /**< reference C */
} tiku_compute_mode_t;

/** @brief Calls that did arithmetic since boot, by the provider that ran. */
typedef struct {
    uint32_t vector;
    uint32_t reference;
} tiku_compute_stats_t;

/** @brief The provider that runs an operation in the present mode. */
tiku_compute_provider_t tiku_compute_provider(tiku_compute_op_t op);

/** @brief What TIKU_COMPUTE_MODE_AUTO uses: "helium", "pie" or "reference". */
const char *tiku_compute_provider_name(void);

/** @brief The mode; TIKU_COMPUTE_MODE_AUTO after boot. */
tiku_compute_mode_t tiku_compute_mode(void);

/** @brief Set the mode for every later call; a call in progress keeps the
 *         provider it started with. */
void tiku_compute_mode_set(tiku_compute_mode_t mode);

/** @brief Copy the call counts, which wrap at 2^32, to @p out. */
void tiku_compute_stats(tiku_compute_stats_t *out);

#if TIKU_COMPUTE_TRACE
/** @brief Test-only per-operation element counts; not atomic. */
typedef struct {
    uint64_t vector_elements;
    uint64_t scalar_elements;
} tiku_compute_trace_t;
/** @brief Clear test counters when no compute caller is running. */
void tiku_compute_trace_reset(void);
/** @brief Enable or pause counters when no compute caller is running. */
void tiku_compute_trace_enable(int enabled);
/** @brief Read test counters; unknown operations return zero counts. */
tiku_compute_trace_t tiku_compute_trace(tiku_compute_op_t op);
#endif
#endif
