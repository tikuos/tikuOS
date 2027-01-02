/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_check.h - shared tensor buffer validation.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_NN_CHECK_H_
#define TIKU_NN_CHECK_H_
#include "tiku_nn_conv.h"

/* Inlined at -Os too, where a call takes longer than the tests in it. */
#define NN_INLINE static inline __attribute__((always_inline))

/** @brief Check a nonempty address span; the alignment is a power of two. */
NN_INLINE int tiku_nn_span(const void *p, uint64_t n, uintptr_t alignment)
{
    uintptr_t a = (uintptr_t)p;
    return p != NULL && (a & (alignment - 1U)) == 0 && n != 0 && n <= SIZE_MAX &&
           n <= UINTPTR_MAX - a;
}

/** @brief Test overlap of validated spans. */
NN_INLINE int tiku_nn_overlap(const void *a, size_t an, const void *b, size_t bn)
{
    return (uintptr_t)a < (uintptr_t)b + bn && (uintptr_t)b < (uintptr_t)a + an;
}

/** @brief Protect a readable span from the two validated write spans. */
NN_INLINE tiku_nn_status_t tiku_nn_protect(const void *p, uint64_t n,
    uintptr_t align, void *out, size_t on, void *work, size_t wn)
{
    if (!tiku_nn_span(p,n,align)) { return TIKU_NN_ERR_PARAM; }
    if (tiku_nn_overlap(p,(size_t)n,out,on) || tiku_nn_overlap(p,(size_t)n,work,wn)) {
        return TIKU_NN_ERR_OVERLAP;
    }
    return TIKU_NN_OK;
}

/** @brief Protect @p weights bytes of weights, the scales and the bias of a layer
 *         after shape validation. */
NN_INLINE tiku_nn_status_t tiku_nn_protect_layer(const tiku_nn_dense_t *m,
    uint64_t weights, void *out, size_t on, void *work, size_t wn)
{
    tiku_nn_status_t rc;
#define READABLE(p,n,a) do { rc = tiku_nn_protect(p,n,a,out,on,work,wn); if (rc) { return rc; } } while (0)
    READABLE(m->weights,weights,1);
    READABLE(m->multiplier,(uint64_t)m->quant_count * sizeof(int32_t),_Alignof(int32_t));
    READABLE(m->shift,m->quant_count,1);
    if (m->bias != NULL) {
        READABLE(m->bias,(uint64_t)m->outputs * sizeof(int32_t),_Alignof(int32_t));
    }
#undef READABLE
    return TIKU_NN_OK;
}

/** @brief Protect dense parameters: a row of weights for each output. */
NN_INLINE tiku_nn_status_t tiku_nn_protect_rows(const tiku_nn_dense_t *m,
    void *out, size_t on, void *work, size_t wn)
{
    return tiku_nn_protect_layer(m,(uint64_t)(m->outputs-1U) * m->stride + m->inputs,
                                 out,on,work,wn);
}

/** @brief Protect depthwise parameters: a row of weights for each cell. */
NN_INLINE tiku_nn_status_t tiku_nn_protect_cells(const tiku_nn_dense_t *m,
    void *out, size_t on, void *work, size_t wn)
{
    return tiku_nn_protect_layer(m,(uint64_t)(m->inputs-1U) * m->stride + m->outputs,
                                 out,on,work,wn);
}
#endif
