/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nn_softmax.c - softmax with the arithmetic of TensorFlow Lite Micro.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_nn_softmax.h"
#include "tiku_nn_check.h"

/* Fixed point: Qm.n has m integer bits, n fraction bits and a sign.  A score's
 * distance from the largest is Q5.26, its exponential Q0.31, their sum Q12.19. */

/** @brief a * b / 2^31 to nearest, ties up. */
static int32_t high(int32_t a, int32_t b)
{
    const int64_t p = (int64_t)a * b + (INT64_C(1) << 30);
    const int64_t q = p >= 0 ? p / (INT64_C(1) << 31) :
                      -((-p + (INT64_C(1) << 31) - 1) / (INT64_C(1) << 31));
    return q > INT32_MAX ? INT32_MAX : (int32_t)q;
}

/** @brief @p v / 2^bits to nearest, ties away from zero; @p bits is above 0. */
static int32_t down(int32_t v, int32_t bits)
{
    const int64_t half = INT64_C(1) << (bits - 1);
    const int64_t m = ((v < 0 ? -(int64_t)v : v) + half) / (half * 2);
    return (int32_t)(v < 0 ? -m : m);
}

/** @brief @p v * 2^bits, bounded. */
static int32_t up(int32_t v, int32_t bits)
{
    const int64_t p = (int64_t)v * (INT64_C(1) << bits);
    return p > INT32_MAX ? INT32_MAX : p < INT32_MIN ? INT32_MIN : (int32_t)p;
}

/** @brief exp(@p v) in Q0.31 for @p v in Q5.26, 0 or below. */
static int32_t exponential(int32_t v)
{
    /* exp(-1/4), exp(-1/2), exp(-1) and so on to exp(-16). */
    static const int32_t powers[] = {1672461947, 1302514674, 790015084, 290630308,
                                     39332535, 720401, 242};
    static const int32_t eighth = 1895147668;       /* exp(-1/8) */
    static const int32_t third = 715827883;
    const uint32_t quarter = UINT32_C(1) << 24;
    const uint32_t part = (0U - (uint32_t)v) % quarter;
    const uint32_t steps = (0U - (uint32_t)v) / quarter;
    /* v is a step less a rest from 1/4 to just above 0, or a whole quarter. */
    const uint32_t rest = part == 0U ? quarter : part;
    const uint32_t whole = part == 0U ? steps - 1U : steps;
    int32_t x, x2, result;
    unsigned int i;
    if (v == 0) {
        return INT32_MAX;
    }
    /* exp(-1/8) * exp(x) for x from -1/8 to 1/8, by four terms. */
    x = (INT32_C(1) << 28) - (int32_t)(rest * 32U);
    x2 = high(x, x);
    result = down(high(down(high(x2, x2), 2) + high(x2, x), third) + x2, 1);
    result = eighth + high(eighth, x + result);
    for (i = 0; i < sizeof(powers) / sizeof(powers[0]); ++i) {
        if ((whole >> i & 1U) != 0U) {
            result = high(result, powers[i]);
        }
    }
    return result;
}

/** @brief 1 / (1 + @p v) in Q0.31 for @p v in Q0.31, by three Newton steps. */
static int32_t reciprocal(int32_t v)
{
    const int32_t half = (int32_t)(((int64_t)v + INT32_MAX + 1) / 2);
    int32_t x = 1515870810 + high(half, -1010580540);       /* 48/17 - 32/17 h */
    int i;
    for (i = 0; i < 3; ++i) {
        x += up(high(x, (INT32_C(1) << 29) - high(half, x)), 2);
    }
    return up(x, 1);
}

/** @brief The exponential of a score @p distance below the largest. */
static int32_t weight(const tiku_nn_softmax_t *m, int32_t distance)
{
    const int64_t v = distance * (INT64_C(1) << m->left_shift);
    return exponential(high((int32_t)v, m->multiplier));
}

/** @brief One row of scores. */
static void row(const tiku_nn_softmax_t *m, const int8_t *in, int8_t *out, size_t n)
{
    /* A score further down than 31 units counts for nothing, and with fewer the
     * shift to the left stays inside an int32_t. */
    const int32_t far = -(int32_t)((UINT32_C(31) << 26) >> m->left_shift);
    int32_t largest = INT8_MIN, sum = 0, scale, bits = 35;
    uint32_t unit;
    size_t i;
    for (i = 0; i < n; ++i) {
        largest = in[i] > largest ? in[i] : largest;
    }
    for (i = 0; i < n; ++i) {
        if (in[i] - largest >= far) {
            sum += down(weight(m, in[i] - largest), 12);
        }
    }
    /* The sum as 2^k * (1 + v), whose reciprocal scales every weight. */
    for (unit = (uint32_t)sum; unit < UINT32_C(1) << 31; unit <<= 1) {
        --bits;
    }
    scale = reciprocal((int32_t)(unit - (UINT32_C(1) << 31)));
    for (i = 0; i < n; ++i) {
        int32_t v = INT8_MIN;
        if (in[i] - largest >= far) {
            v += down(high(scale, weight(m, in[i] - largest)), bits);
        }
        out[i] = (int8_t)(v > INT8_MAX ? INT8_MAX : v);
    }
}

int tiku_nn_softmax_valid(const tiku_nn_softmax_t *m)
{
    return tiku_nn_span(m, sizeof(*m), _Alignof(tiku_nn_softmax_t)) &&
           m->multiplier >= 0 && m->left_shift >= 0 && m->left_shift <= 31;
}

tiku_nn_status_t tiku_nn_softmax_s8(const tiku_nn_softmax_t *m,
                                    const int8_t *input, int8_t *output,
                                    size_t rows, size_t depth)
{
    const uint64_t n = (uint64_t)rows * depth;
    if (!tiku_nn_softmax_valid(m) || depth > TIKU_NN_SOFTMAX_DEPTH ||
        !tiku_nn_span(input, n, 1) || !tiku_nn_span(output, n, 1)) {
        return TIKU_NN_ERR_PARAM;
    }
    if (tiku_nn_overlap(m, sizeof(*m), output, (size_t)n) ||
        (input != output && tiku_nn_overlap(input, (size_t)n, output, (size_t)n))) {
        return TIKU_NN_ERR_OVERLAP;
    }
    for (; rows != 0; --rows) {
        row(m, input, output, depth);
        input += depth;
        output += depth;
    }
    return TIKU_NN_OK;
}
