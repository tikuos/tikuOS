/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_blend.c - checks and provider choice for unsigned byte arithmetic.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_compute_blend.h"
#include "tiku_compute_check.h"
#include "tiku_compute_internal.h"

/** @brief 1 when an output of @p n bytes overlaps @p x without equalling it. */
CHECK_INLINE int partly_over(const uint8_t *x, const uint8_t *dst, uint32_t n)
{
    return x != dst && overlap(x, n, dst, n);
}

/** @brief Validate two inputs and an output of @p n bytes; pass one input
 *         twice when there is one. */
static tiku_compute_status_t map_spans(const uint8_t *x, const uint8_t *y,
                                       const uint8_t *dst, uint32_t n)
{
    tiku_compute_status_t status = span(x, n, 1, 1);
    if (status == TIKU_COMPUTE_OK) {
        status = span(y, n, 1, 1);
    }
    if (status == TIKU_COMPUTE_OK) {
        status = span(dst, n, 1, 1);
    }
    if (status == TIKU_COMPUTE_OK && n != 0 &&
        (partly_over(x, dst, n) || partly_over(y, dst, n))) {
        status = TIKU_COMPUTE_ERR_OVERLAP;
    }
    return status;
}

/** @brief Validate a sum's inputs and its disjoint result. */
static tiku_compute_status_t sum_spans(const uint8_t *x, const uint8_t *y,
                                       uint32_t n, const uint64_t *result)
{
    tiku_compute_status_t status = span(result, 1, sizeof(*result),
                                        _Alignof(uint64_t));
    if (status == TIKU_COMPUTE_OK) {
        status = span(x, n, 1, 1);
    }
    if (status == TIKU_COMPUTE_OK) {
        status = span(y, n, 1, 1);
    }
    if (status == TIKU_COMPUTE_OK && n != 0 &&
        (overlap(x, n, result, sizeof(*result)) ||
         overlap(y, n, result, sizeof(*result)))) {
        status = TIKU_COMPUTE_ERR_OVERLAP;
    }
    return status;
}

/* Run validated work on the provider the mode picks: `out` is what the call
 * assigns to, or empty.  A vector provider of these calls runs every element
 * in vectors. */
#define RUN(op, out, name, ...) do {                                    \
    if (tiku_compute_run_begin(TIKU_COMPUTE_NATIVE_HELIUM)) {               \
        tiku_compute_note(op, n, 0);                                    \
        out tiku_compute_impl_##name(__VA_ARGS__);                      \
    } else {                                                            \
        tiku_compute_note(op, 0, n);                                    \
        out tiku_compute_ref_##name(__VA_ARGS__);                       \
    }                                                                   \
} while (0)

tiku_compute_status_t tiku_compute_add_u8(const uint8_t *x, const uint8_t *y,
                                          uint8_t *dst, uint32_t n)
{
    tiku_compute_status_t status = map_spans(x, y, dst, n);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_ADD_U8, , add_u8, x, y, dst, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_mul_u8(const uint8_t *x, const uint8_t *y,
                                          uint8_t *dst, uint32_t n)
{
    tiku_compute_status_t status = map_spans(x, y, dst, n);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_MUL_U8, , mul_u8, x, y, dst, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_scale_u8(const uint8_t *x, uint8_t scale,
                                            uint8_t *dst, uint32_t n)
{
    tiku_compute_status_t status = map_spans(x, x, dst, n);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_SCALE_U8, , affine_u8, x, scale, 0, dst, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_scale_add_u8(const uint8_t *x, uint8_t scale,
                                                const uint8_t *y, uint8_t *dst,
                                                uint32_t n)
{
    tiku_compute_status_t status = map_spans(x, y, dst, n);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_SCALE_ADD_U8, , scale_add_u8, x, scale, y, dst, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_affine_u8(const uint8_t *x, uint8_t scale,
                                             uint8_t offset, uint8_t *dst,
                                             uint32_t n)
{
    tiku_compute_status_t status = map_spans(x, x, dst, n);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_AFFINE_U8, , affine_u8, x, scale, offset, dst, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_lut_u8(const uint8_t *x,
                                          const uint8_t *table, uint8_t *dst,
                                          uint32_t n)
{
    tiku_compute_status_t status = map_spans(x, x, dst, n);
    if (status == TIKU_COMPUTE_OK && n != 0) {
        status = span(table, 256, 1, 1);
        if (status == TIKU_COMPUTE_OK && overlap(table, 256, dst, n)) {
            status = TIKU_COMPUTE_ERR_OVERLAP;
        }
    }
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_LUT_U8, , lut_u8, x, table, dst, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_sum_u8(const uint8_t *x, uint32_t n,
                                          uint64_t *result)
{
    tiku_compute_status_t status = sum_spans(x, x, n, result);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_SUM_U8, *result =, sum_u8, x, n);
    }
    return status;
}

tiku_compute_status_t tiku_compute_dot_u8(const uint8_t *x, const uint8_t *y,
                                          uint32_t n, uint64_t *result)
{
    tiku_compute_status_t status = sum_spans(x, y, n, result);
    if (status == TIKU_COMPUTE_OK) {
        RUN(TIKU_COMPUTE_DOT_U8, *result =, dot_u8, x, y, n);
    }
    return status;
}
