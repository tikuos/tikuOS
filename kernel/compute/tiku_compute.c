/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute.c - buffer validation and shared arithmetic entry points.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_compute_dot.h"
#include "tiku_compute_vector.h"
#include "tiku_compute_matrix.h"
#include "tiku_compute_row.h"
#include "tiku_compute_internal.h"
#include <stddef.h>

/* The checks fold to a few compares once inlined with their constants, which
 * -Os does not do by itself: smaller than the calls, and 150 cycles less a
 * dot product on a Cortex-M55. */
#define CHECK_INLINE static inline __attribute__((always_inline))

static volatile uint8_t s_mode;                /* tiku_compute_mode_t */
static uint32_t s_calls[2];                    /* by reference C, by vectors */

int tiku_compute_rows_begin(void)
{
    int vector = s_mode == TIKU_COMPUTE_MODE_AUTO &&
                 TIKU_COMPUTE_NATIVE != TIKU_COMPUTE_PROVIDER_REFERENCE;

#if defined(__MSP430__)
    s_calls[vector]++;                         /* no threads on this port */
#else
    (void)__atomic_fetch_add(&s_calls[vector], 1U, __ATOMIC_RELAXED);
#endif
    if (vector) {
        tiku_compute_impl_begin();
    }
    return vector;
}

/** @brief Reduce validated byte operands on the chosen provider. */
static int64_t dot_s8(const int8_t *a, const int8_t *b, uint32_t n,
                      tiku_compute_op_t op, int vector)
{
    if (vector) {
        return tiku_compute_impl_dot_s8(a, b, n, op);
    }
    tiku_compute_note(op, 0, n);
    return tiku_compute_ref_dot_s8(a, b, n);
}

int64_t tiku_compute_row_dot_s8(int run, const int8_t *a, const int8_t *b,
                                uint32_t n)
{
    return dot_s8(a, b, n, TIKU_COMPUTE_DOT_S8, run);
}

/** @brief Check natural alignment, and that @p n elements of @p size bytes fit
 *         in a byte count and below the top of the address range. */
CHECK_INLINE tiku_compute_status_t span(const void *ptr, uint64_t n,
                                         uintptr_t size, uintptr_t alignment)
{
    uintptr_t base = (uintptr_t)ptr;
    uintptr_t room = UINTPTR_MAX - base;

    if (n == 0) {
        return TIKU_COMPUTE_OK;
    }
    if (ptr == NULL || base % alignment != 0) {
        return TIKU_COMPUTE_ERR_PARAM;
    }
#if SIZE_MAX < UINTPTR_MAX
    room = room > SIZE_MAX ? SIZE_MAX : room;
#endif
    return n > room / size ? TIKU_COMPUTE_ERR_RANGE : TIKU_COMPUTE_OK;
}

/** @brief Test overlap of two validated, nonempty byte spans. */
CHECK_INLINE int overlap(const void *a, uintptr_t an, const void *b,
                          uintptr_t bn)
{
    uintptr_t ap = (uintptr_t)a;
    uintptr_t bp = (uintptr_t)b;
    return ap < bp + bn && bp < ap + an;
}

/** @brief Validate a reduction and its disjoint result before publication. */
CHECK_INLINE tiku_compute_status_t dot_spans(const void *a, const void *b,
                                              uint32_t n, uintptr_t size,
                                              int64_t *result)
{
    tiku_compute_status_t status = span(result, 1, sizeof(*result),
                                        _Alignof(int64_t));
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    status = span(a, n, size, size);
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    status = span(b, n, size, size);
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    if (n != 0 && (overlap(a, n * size, result, sizeof(*result)) ||
                   overlap(b, n * size, result, sizeof(*result)))) {
        return TIKU_COMPUTE_ERR_OVERLAP;
    }
    return TIKU_COMPUTE_OK;
}

tiku_compute_mode_t tiku_compute_mode(void)
{
    return (tiku_compute_mode_t)s_mode;
}

void tiku_compute_mode_set(tiku_compute_mode_t mode)
{
    s_mode = (uint8_t)mode;
}

void tiku_compute_stats(tiku_compute_stats_t *out)
{
    out->reference = s_calls[0];
    out->vector = s_calls[1];
}

const char *tiku_compute_provider_name(void)
{
    switch (TIKU_COMPUTE_NATIVE) {
    case TIKU_COMPUTE_PROVIDER_MVE:
        return "helium";
    case TIKU_COMPUTE_PROVIDER_P4:
        return "pie";
    default:
        return "reference";
    }
}

tiku_compute_provider_t tiku_compute_provider(tiku_compute_op_t op)
{
    switch (op) {
    case TIKU_COMPUTE_DOT_S8:
    case TIKU_COMPUTE_DOT_S16:
    case TIKU_COMPUTE_ADD_S32:
    case TIKU_COMPUTE_MATVEC_S8:
        return s_mode == TIKU_COMPUTE_MODE_AUTO ?
            TIKU_COMPUTE_NATIVE : TIKU_COMPUTE_PROVIDER_REFERENCE;
    default:
        return TIKU_COMPUTE_PROVIDER_UNKNOWN;
    }
}

tiku_compute_status_t tiku_compute_dot_s8(const int8_t *a, const int8_t *b,
                                         uint32_t n, int64_t *result)
{
    tiku_compute_status_t status = dot_spans(a, b, n, sizeof(*a), result);
    if (status == TIKU_COMPUTE_OK) {
        *result = dot_s8(a, b, n, TIKU_COMPUTE_DOT_S8,
                         tiku_compute_rows_begin());
    }
    return status;
}

tiku_compute_status_t tiku_compute_dot_s16(const int16_t *a, const int16_t *b,
                                          uint32_t n, int64_t *result)
{
    tiku_compute_status_t status = dot_spans(a, b, n, sizeof(*a), result);
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    if (tiku_compute_rows_begin()) {
        *result = tiku_compute_impl_dot_s16(a, b, n, TIKU_COMPUTE_DOT_S16);
    } else {
        tiku_compute_note(TIKU_COMPUTE_DOT_S16, 0, n);
        *result = tiku_compute_ref_dot_s16(a, b, n);
    }
    return TIKU_COMPUTE_OK;
}

tiku_compute_status_t tiku_compute_add_s32(const int32_t *a, const int32_t *b,
                                          int32_t *dst, uint32_t n)
{
    uintptr_t bytes = n * (uintptr_t)sizeof(*a);
    tiku_compute_status_t status = span(a, n, sizeof(*a), _Alignof(int32_t));
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    status = span(b, n, sizeof(*b), _Alignof(int32_t));
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    status = span(dst, n, sizeof(*dst), _Alignof(int32_t));
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    if (n != 0 && ((dst != a && overlap(a, bytes, dst, bytes)) ||
                   (dst != b && overlap(b, bytes, dst, bytes)))) {
        return TIKU_COMPUTE_ERR_OVERLAP;
    }
    if (tiku_compute_rows_begin()) {
        tiku_compute_impl_add_s32(a, b, dst, n);
    } else {
        tiku_compute_note(TIKU_COMPUTE_ADD_S32, 0, n);
        tiku_compute_ref_add_s32(a, b, dst, n);
    }
    return TIKU_COMPUTE_OK;
}

tiku_compute_status_t tiku_compute_matvec_s8(const int8_t *matrix,
                                            const int8_t *vector,
                                            uint32_t rows, uint32_t cols,
                                            uint32_t stride, int64_t *out)
{
    uint64_t extent;
    uint32_t r;
    int run;
    tiku_compute_status_t status;
    if (rows == 0) {
        return TIKU_COMPUTE_OK;
    }
    status = span(out, rows, sizeof(*out), _Alignof(int64_t));
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    if (cols == 0) {
        for (r = 0; r < rows; ++r) {
            out[r] = 0;
        }
        return TIKU_COMPUTE_OK;
    }
    if (stride < cols) {
        return TIKU_COMPUTE_ERR_PARAM;
    }
    extent = (uint64_t)(rows - 1U) * stride + cols;
    status = span(matrix, extent, 1, 1);
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    status = span(vector, cols, 1, 1);
    if (status != TIKU_COMPUTE_OK) {
        return status;
    }
    if (overlap(matrix, (uintptr_t)extent, out, rows * sizeof(*out)) ||
        overlap(vector, cols, out, rows * sizeof(*out))) {
        return TIKU_COMPUTE_ERR_OVERLAP;
    }
    run = tiku_compute_rows_begin();
    for (r = 0; r < rows; ++r) {
        out[r] = dot_s8(matrix + (size_t)r * stride, vector, cols,
                        TIKU_COMPUTE_MATVEC_S8, run);
    }
    return TIKU_COMPUTE_OK;
}

#if TIKU_COMPUTE_TRACE
static tiku_compute_trace_t counters[4];
static int trace_enabled = 1;

void tiku_compute_note(tiku_compute_op_t op, uint32_t vector, uint32_t scalar)
{
    if (trace_enabled && (unsigned int)op < 4U) {
        counters[op].vector_elements += vector;
        counters[op].scalar_elements += scalar;
    }
}

void tiku_compute_trace_enable(int enabled)
{
    trace_enabled = enabled != 0;
}

void tiku_compute_trace_reset(void)
{
    unsigned int i;
    for (i = 0; i < 4U; ++i) {
        counters[i].vector_elements = 0;
        counters[i].scalar_elements = 0;
    }
}

tiku_compute_trace_t tiku_compute_trace(tiku_compute_op_t op)
{
    tiku_compute_trace_t empty = {0, 0};
    return (unsigned int)op < 4U ? counters[op] : empty;
}
#endif
