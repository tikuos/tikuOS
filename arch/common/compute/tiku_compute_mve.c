/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_mve.c - signed reductions and saturating addition on MVE.
 *
 * Empty when the compiler's target has no integer MVE.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <kernel/compute/tiku_compute_internal.h>
#if defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1)
#include <arm_mve.h>

#if defined(PLATFORM_AMBIQ)
#include <arch/ambiq/tiku_cpu_freq_boot_arch.h>
#endif

/* Each loop runs its last, partial vector under a predicate, which neither
 * reads nor writes the lanes past the end.  The compiler turns the loops into
 * tail-predicated hardware loops at -O2. */

void tiku_compute_impl_begin(void)
{
#if defined(PLATFORM_AMBIQ)
    tiku_ambiq_vector_hold();
#endif
}

/** @brief The most int8 products an int32 accumulator holds, in whole vectors. */
#define DOT_S8_BLOCK 131056U

/** @brief Sum at most DOT_S8_BLOCK int8 products. */
static inline int32_t dot_s8_block(const int8_t *a, const int8_t *b, uint32_t n)
{
    int32_t sum = 0;
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 16) {
        mve_pred16_t p = vctp8q((uint32_t)left);
        sum = vmladavaq_p_s8(sum, vldrbq_z_s8(a, p), vldrbq_z_s8(b, p), p);
        a += 16;
        b += 16;
    }
    return sum;
}

int64_t tiku_compute_impl_dot_s8(const int8_t *a, const int8_t *b, uint32_t n,
                                tiku_compute_op_t op)
{
    int64_t sum = 0;

    tiku_compute_note(op, n, 0);
    while (n > DOT_S8_BLOCK) {
        sum += dot_s8_block(a, b, DOT_S8_BLOCK);
        a += DOT_S8_BLOCK;
        b += DOT_S8_BLOCK;
        n -= DOT_S8_BLOCK;
    }
    return sum + dot_s8_block(a, b, n);
}

int64_t tiku_compute_impl_dot_s16(const int16_t *a, const int16_t *b, uint32_t n,
                                 tiku_compute_op_t op)
{
    int64_t sum = 0;
    int32_t left;

    tiku_compute_note(op, n, 0);
    /* An int16 span has fewer than 2^31 elements on a 32-bit target. */
    for (left = (int32_t)n; left > 0; left -= 8) {
        mve_pred16_t p = vctp16q((uint32_t)left);
        sum = vmlaldavaq_p_s16(sum, vldrhq_z_s16(a, p), vldrhq_z_s16(b, p), p);
        a += 8;
        b += 8;
    }
    return sum;
}

void tiku_compute_impl_add_s32(const int32_t *a, const int32_t *b,
                              int32_t *out, uint32_t n)
{
    int32_t left;

    tiku_compute_note(TIKU_COMPUTE_ADD_S32, n, 0);
    for (left = (int32_t)n; left > 0; left -= 4) {
        mve_pred16_t p = vctp32q((uint32_t)left);
        vstrwq_p_s32(out, vqaddq_s32(vldrwq_z_s32(a, p), vldrwq_z_s32(b, p)), p);
        a += 4;
        b += 4;
        out += 4;
    }
}
#endif
