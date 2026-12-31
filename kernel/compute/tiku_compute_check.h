/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_check.h - buffer checks shared by the public calls.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_CHECK_H_
#define TIKU_COMPUTE_CHECK_H_
#include "tiku_compute.h"
#include <stddef.h>

/* The checks fold to a few compares once inlined with their constants, which
 * -Os does not do by itself: smaller than the calls, and 150 cycles less a
 * dot product on a Cortex-M55. */
#define CHECK_INLINE static inline __attribute__((always_inline))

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

#endif
