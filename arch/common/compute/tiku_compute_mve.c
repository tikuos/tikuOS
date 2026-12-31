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
#include <stddef.h>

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

/** @brief The most weights whose sum an int32 holds, in whole vectors. */
#define EXTENT_BLOCK 16777216U

int64_t tiku_compute_impl_extent_s8(const int8_t *w, uint32_t n,
                                    uint64_t *magnitude, int8_t *least)
{
    int8x16_t low = vdupq_n_s8(INT8_MAX);
    int64_t sum = 0;
    uint64_t size = 0;

    while (n != 0U) {
        const uint32_t block = n < EXTENT_BLOCK ? n : EXTENT_BLOCK;
        int32_t some = 0;
        uint32_t all = 0;
        int32_t left;

        for (left = (int32_t)block; left > 0; left -= 16) {
            mve_pred16_t p = vctp8q((uint32_t)left);
            int8x16_t v = vldrbq_z_s8(w, p);
            w += 16;
            some = vaddvaq_p_s8(some, v, p);
            low = vminq_m_s8(low, low, v, p);
            /* The magnitude of -128 is 128 as an unsigned byte. */
            all = vaddvaq_p_u8(all, vreinterpretq_u8_s8(vabsq_s8(v)), p);
        }
        n -= block;
        sum += some;
        size += all;
    }
    *magnitude = size;
    *least = vminvq_s8(INT8_MAX, low);
    return sum;
}

/** @brief The most products of a weight and an input less its zero point, up to
 *         32,640 each, that an int32 accumulator holds, in whole vectors. */
#define ROW_S8_BLOCK 65792U

/** @brief Four sums as the lanes of a vector. */
static inline int32x4_t lanes(int32_t a, int32_t b, int32_t c, int32_t d)
{
#if defined(__arm__)
    /* The intrinsics for this go through the stack. */
    int32x4_t v;
    __asm__("vmov %q0[2], %q0[0], %1, %3\n\tvmov %q0[3], %q0[1], %2, %4"
            : "=&w" (v) : "r" (a), "r" (b), "r" (c), "r" (d));
    return v;
#else
    return vcreateq_s32((uint32_t)a | (uint64_t)(uint32_t)b << 32,
                        (uint32_t)c | (uint64_t)(uint32_t)d << 32);
#endif
}

/**
 * @brief The sums of w[i] * (x[i] + first + second) of @p rows rows, 1 or 4, of
 *        at most ROW_S8_BLOCK elements, a lane each; @p least takes the smallest
 *        weight.
 *
 * Both parts of the offset are int8, so each is one more product with the same
 * accumulator; @p parts says how many are not zero.  Constant arguments make
 * each use a loop of its own.
 */
static inline __attribute__((always_inline)) int32x4_t
row_sums(const int8_t *const w[4], uint32_t rows, const int8_t *x, int8_t first,
         int8_t second, int parts, uint32_t n, int8_t *least)
{
    const int8_t *a = w[0], *b = w[1], *c = w[2], *d = w[3];
    const int8x16_t one = vdupq_n_s8(first), two = vdupq_n_s8(second);
    int8x16_t low = vdupq_n_s8(INT8_MAX);
    int32_t sum_a = 0, sum_b = 0, sum_c = 0, sum_d = 0;
    int32_t left;

#define ROW(row, sum) do {                                              \
    int8x16_t v = vldrbq_z_s8(row, p);                                  \
    row += 16;                                                          \
    sum = vmladavaq_p_s8(sum, v, in, p);                                \
    low = vminq_m_s8(low, low, v, p);                                   \
    sum = vmladavaq_p_s8(sum, v, one, p);                               \
    if (parts > 1) {                                                    \
        sum = vmladavaq_p_s8(sum, v, two, p);                           \
    }                                                                   \
} while (0)
    for (left = (int32_t)n; left > 0; left -= 16) {
        mve_pred16_t p = vctp8q((uint32_t)left);
        int8x16_t in = vldrbq_z_s8(x, p);
        x += 16;
        ROW(a, sum_a);
        if (rows == 4U) {
            ROW(b, sum_b);
            ROW(c, sum_c);
            ROW(d, sum_d);
        }
    }
#undef ROW
    *least = vminvq_s8(INT8_MAX, low);
    return lanes(sum_a, sum_b, sum_c, sum_d);
}

/** @brief Four values scaled: @p left is a shift of 0 or more, @p right one of
 *         0 or less.  VQRDMULH rounds ties up; taking one from a negative value
 *         first makes VRSHL's ties go away from zero. */
static inline int32x4_t scale(int32x4_t v, int32x4_t multiplier,
                              int32x4_t left, int32x4_t right)
{
    v = vqrdmulhq_s32(vshlq_s32(v, left), multiplier);
    v = vqaddq_s32(v, vshrq_n_s32(vandq_s32(v, right), 31));
    return vrshlq_s32(v, right);
}

/** @brief The sums of w[i] * x[i] of four rows, a lane each, modulo 2^32;
 *         @p n is not 0. */
static inline __attribute__((always_inline)) int32x4_t
row_products(const int8_t *a, const int8_t *b, const int8_t *c, const int8_t *d,
             const int8_t *x, uint32_t n)
{
    int32_t sum_a = 0, sum_b = 0, sum_c = 0, sum_d = 0;
    int32_t left = (int32_t)n;

    do {
        mve_pred16_t p = vctp8q((uint32_t)left);
        int8x16_t in = vldrbq_z_s8(x, p);
        x += 16;
        sum_a = vmladavaq_p_s8(sum_a, vldrbq_z_s8(a, p), in, p);
        a += 16;
        sum_b = vmladavaq_p_s8(sum_b, vldrbq_z_s8(b, p), in, p);
        b += 16;
        sum_c = vmladavaq_p_s8(sum_c, vldrbq_z_s8(c, p), in, p);
        c += 16;
        sum_d = vmladavaq_p_s8(sum_d, vldrbq_z_s8(d, p), in, p);
        d += 16;
        left -= 16;
    } while (left > 0);
    return lanes(sum_a, sum_b, sum_c, sum_d);
}

void tiku_compute_impl_copy_s8(int8_t *to, size_t to_step, const int8_t *from,
                               size_t from_step, uint32_t n, uint32_t count)
{
    for (; count != 0U; --count) {
        const int8_t *in = from;
        int8_t *out = to;
        int32_t left;

        for (left = (int32_t)n; left > 0; left -= 16) {
            mve_pred16_t p = vctp8q((uint32_t)left);
            vstrbq_p_s8(out, vldrbq_z_s8(in, p), p);
            in += 16;
            out += 16;
        }
        to += to_step;
        from += from_step;
    }
}

void tiku_compute_impl_fill_s8(int8_t *to, size_t to_step, int8_t value,
                               uint32_t n, uint32_t count)
{
    const int8x16_t values = vdupq_n_s8(value);

    for (; count != 0U; --count) {
        int8_t *out = to;
        int32_t left;

        for (left = (int32_t)n; left > 0; left -= 16) {
            vstrbq_p_s8(out, values, vctp8q((uint32_t)left));
            out += 16;
        }
        to += to_step;
    }
}

void tiku_compute_impl_cells_max_s8(const tiku_compute_cells_t *k,
                                    const int8_t *from, size_t step,
                                    uint32_t count, int8_t *out)
{
    const int8x16_t low = vdupq_n_s8(k->min), high = vdupq_n_s8(k->max);

    for (; count != 0U; --count) {
        const int8_t *window = from;
        int8_t *to = out;
        int32_t left;

        for (left = (int32_t)k->channels; left > 0; left -= 16) {
            const mve_pred16_t p = vctp8q((uint32_t)left);
            const int8_t *row = window;
            int8x16_t v = low;
            uint32_t y, x;

            for (y = k->rows; y != 0U; --y) {
                const int8_t *cell = row;
                for (x = k->cells; x != 0U; --x) {
                    v = vmaxq_s8(v, vldrbq_z_s8(cell, p));
                    cell += k->across;
                }
                row += k->down;
            }
            vstrbq_p_s8(to, vminq_s8(v, high), p);
            window += 16;
            to += 16;
        }
        from += step;
        out += k->channels;
    }
}

/** @brief The most cells whose sum an int16 holds. */
#define MEAN_CELLS 256U

void tiku_compute_impl_cells_mean_s8(const tiku_compute_cells_t *k,
                                     const int8_t *from, size_t step,
                                     uint32_t count, int8_t *out)
{
    const uint32_t all = k->rows * k->cells;
    const int16x8_t low = vdupq_n_s16(k->min), high = vdupq_n_s16(k->max);
    uint32_t bits = 0U;
    uint16_t inverse;

    if (k->rows > MEAN_CELLS || k->cells > MEAN_CELLS || all > MEAN_CELLS) {
        tiku_compute_ref_cells_mean_s8(k, from, step, count, out);
        return;
    }
    while (all >> (bits + 1U) != 0U) {
        bits++;
    }
    /* A magnitude m is at most 128.5 * all.  With 2^bits the largest power of
     * two up to all, and inverse = 65536 * 2^bits / all rounded up, m * inverse
     * / 65536 / 2^bits rounds down to m / all exactly.  A power of two divides
     * by its shift alone, for which the inverse would not fit. */
    inverse = (all & (all - 1U)) != 0U ? (uint16_t)((65536U << bits) / all + 1U) : 0U;
    for (; count != 0U; --count) {
        const int8_t *window = from;
        int8_t *to = out;
        int32_t left;

        for (left = (int32_t)k->channels; left > 0; left -= 8) {
            const mve_pred16_t p = vctp16q((uint32_t)left);
            const int8_t *row = window;
            int16x8_t sum = vdupq_n_s16(0), sign;
            uint16x8_t size;
            uint32_t y, x;

            for (y = k->rows; y != 0U; --y) {
                const int8_t *cell = row;
                for (x = k->cells; x != 0U; --x) {
                    sum = vaddq_s16(sum, vldrbq_z_s16(cell, p));
                    cell += k->across;
                }
                row += k->down;
            }
            sign = vshrq_n_s16(sum, 15);
            size = vaddq_n_u16(vreinterpretq_u16_s16(vabsq_s16(sum)),
                               (uint16_t)(all / 2U));
            if (inverse != 0U) {
                size = vmulhq_u16(size, vdupq_n_u16(inverse));
            }
            size = vshlq_u16(size, vdupq_n_s16((int16_t)-(int32_t)bits));
            sum = vsubq_s16(veorq_s16(vreinterpretq_s16_u16(size), sign), sign);
            vstrbq_p_s16(to, vminq_s16(vmaxq_s16(sum, low), high), p);
            window += 8;
            to += 8;
        }
        from += step;
        out += k->channels;
    }
}

/** @brief Rows @p r to @p end of a ready layer for each input: four rows a
 *         pass, and the last pass repeats its first row to fill itself.  The
 *         outputs of two inputs are @p width bytes apart.  A constant @p count
 *         of 1 makes a loop of its own. */
static inline __attribute__((always_inline)) void
ready_rows(const tiku_compute_layer_s8_t *layer, const int8_t *x, size_t step,
           uint32_t count, int8_t *out, size_t width, uint32_t r, uint32_t end)
{
    const uint32_t n = layer->inputs;
    const size_t stride = layer->stride;
    const int each = layer->each;
    const int32_t *bias = layer->bias + r;
    const int32_t *multipliers = layer->multiplier + r;
    const int8_t *shifts = layer->shift + r;
    const int8_t *a = layer->weights + r * stride;
    const int32_t offset = layer->output_offset;
    const int32x4_t low = vdupq_n_s32(layer->min), high = vdupq_n_s32(layer->max);
    const int32x4_t zero = vdupq_n_s32(0);
    int32x4_t multiplier = vdupq_n_s32(layer->multiplier[0]);
    int32x4_t shift = vdupq_n_s32(layer->shift[0]);
    int32_t rows;

    tiku_compute_note(TIKU_COMPUTE_DOT_S8, (end - r) * n * count, 0);
    out += r;
    for (rows = (int32_t)(end - r); rows > 0; rows -= 4) {
        const mve_pred16_t p = vctp32q((uint32_t)rows);
        const int8_t *b = rows > 1 ? a + stride : a;
        const int8_t *c = rows > 2 ? b + stride : a;
        const int8_t *d = rows > 3 ? c + stride : a;
        const int32x4_t constants = vldrwq_z_s32(bias, p);
        const int8_t *in = x;
        int8_t *to = out;
        int32x4_t left, right;
        uint32_t i;

        if (each) {
            multiplier = vldrwq_z_s32(multipliers, p);
            shift = vldrbq_z_s32(shifts, p);
            multipliers += 4;
            shifts += 4;
        }
        left = vmaxq_s32(shift, zero);
        right = vminq_s32(shift, zero);
        for (i = count; i != 0U; --i) {
            int32x4_t v = vaddq_s32(row_products(a, b, c, d, in, n), constants);

            v = scale(v, multiplier, left, right);
            v = vminq_s32(vmaxq_s32(vqaddq_n_s32(v, offset), low), high);
            vstrbq_p_s32(to, v, p);
            in += step;
            to += width;
        }
        out += 4;
        bias += 4;
        a = d + stride;
    }
}

void tiku_compute_impl_layer_inputs_s8(const tiku_compute_layer_s8_t *layer,
                                       const int8_t *x, size_t step,
                                       uint32_t count, int8_t *out,
                                       uint32_t rows)
{
    ready_rows(layer, x, step, count, out, rows, 0U, rows);
}

/* Four rows a pass, which reads the input once for all of them; the last rows
 * repeat one of theirs to fill the pass, and a single one has a loop of its
 * own.  A group with a weight of -128, a multiplier or a shift out of range, or
 * a sum that may not fit goes through the scalar rows, which find the row. */
uint32_t tiku_compute_impl_layer_s8(const tiku_compute_layer_s8_t *layer,
                                    const int8_t *x, int8_t *out, uint32_t r,
                                    uint32_t end)
{
    /* 128, the offset of a zero point of -128, is the one that takes two. */
    const int8_t first = (int8_t)(layer->input_offset > INT8_MAX ? INT8_MAX :
                                  layer->input_offset);
    const int8_t second = (int8_t)(layer->input_offset - first);
    const uint32_t n = layer->inputs;
    const int32x4_t zero = vdupq_n_s32(0);
    int32x4_t multiplier = vdupq_n_s32(layer->multiplier[0]);
    int32x4_t shift = vdupq_n_s32(layer->shift[0]);

    if (layer->ready) {
        ready_rows(layer, x, 0U, 1U, out, 0U, r, end);
        return end;
    }
    if (n > ROW_S8_BLOCK || (!layer->each && tiku_compute_layer_largest(
                                 layer->multiplier[0], layer->shift[0]) < 0)) {
        return tiku_compute_layer_rows(1, layer, x, out, r, end);
    }
    for (; r < end; r += 4U) {
        const uint32_t count = end - r < 4U ? end - r : 4U;
        const mve_pred16_t p = vctp32q(count);
        const int8_t *w[4];
        int32x4_t v, up, high;
        mve_pred16_t odd;
        int8_t least;

        w[0] = layer->weights + (size_t)r * layer->stride;
        w[1] = count > 1U ? w[0] + layer->stride : w[0];
        w[2] = count > 2U ? w[1] + layer->stride : w[0];
        w[3] = count > 3U ? w[2] + layer->stride : w[0];
        if (count > 1U) {
            v = second == 0 ? row_sums(w, 4U, x, first, second, 1, n, &least) :
                              row_sums(w, 4U, x, first, second, 2, n, &least);
        } else {
            v = second == 0 ? row_sums(w, 1U, x, first, second, 1, n, &least) :
                              row_sums(w, 1U, x, first, second, 2, n, &least);
        }
        if (layer->bias != NULL) {
            v = vqaddq_s32(v, vldrwq_z_s32(layer->bias + r, p));
        }
        odd = 0;
        if (layer->each) {
            multiplier = vldrwq_z_s32(layer->multiplier + r, p);
            shift = vldrbq_z_s32(layer->shift + r, p);
            odd = vcmpltq_n_s32(multiplier, 0) | vcmpltq_n_s32(shift, -31);
        }
        up = vmaxq_s32(shift, zero);
        high = vshlq_s32(vdupq_n_s32(INT32_MAX), vnegq_s32(up));
        /* At a bound the sum may have saturated.  A shift above 30 leaves no
         * sum between the bounds. */
        odd |= vcmpgeq_s32(v, high) | vcmpleq_s32(v, vmvnq_s32(high));
        if (least == INT8_MIN || (odd & p) != 0U) {
            const uint32_t done = tiku_compute_layer_rows(1, layer, x, out, r,
                                                          r + count);
            if (done != r + count) {
                return done;
            }
            continue;
        }
        tiku_compute_note(TIKU_COMPUTE_DOT_S8, count * n, 0);
        v = scale(v, multiplier, up, vminq_s32(shift, zero));
        v = vmaxq_s32(vqaddq_n_s32(v, layer->output_offset), vdupq_n_s32(layer->min));
        vstrbq_p_s32(out + r, vminq_s32(v, vdupq_n_s32(layer->max)), p);
    }
    return end;
}

/** @brief scale() for shifts all below 0. */
static inline int32x4_t scale_right(int32x4_t v, int32x4_t multiplier,
                                    int32x4_t shift)
{
    v = vqrdmulhq_s32(v, multiplier);
    v = vqaddq_s32(v, vshrq_n_s32(v, 31));
    return vrshlq_s32(v, shift);
}

/** @brief Scale @p n sums as the outputs of a ready layer from output @p at.
 *         Constant @p each and @p right_only make loops of their own. */
static inline __attribute__((always_inline)) void
scale_part(const tiku_compute_layer_s8_t *layer, int each, int right_only,
           uint32_t at, const int32_t *sums, uint32_t n, int8_t *out)
{
    const int32_t *bias = layer->bias + at;
    const int32_t *multipliers = layer->multiplier + (each ? at : 0U);
    const int8_t *shifts = layer->shift + (each ? at : 0U);
    const int32_t offset = layer->output_offset;
    const int32x4_t low = vdupq_n_s32(layer->min), high = vdupq_n_s32(layer->max);
    const int32x4_t zero = vdupq_n_s32(0);
    int32x4_t multiplier = vdupq_n_s32(*multipliers);
    int32x4_t shift = vdupq_n_s32(*shifts);
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 4) {
        const mve_pred16_t p = vctp32q((uint32_t)left);
        int32x4_t v = vldrwq_z_s32(sums, p), constants = vldrwq_z_s32(bias, p);

        sums += 4;
        bias += 4;
        v = vaddq_s32(v, constants);
        if (each) {
            multiplier = vldrwq_z_s32(multipliers, p);
            shift = vldrbq_z_s32(shifts, p);
            multipliers += 4;
            shifts += 4;
        }
        v = right_only ? scale_right(v, multiplier, shift) :
            scale(v, multiplier, vmaxq_s32(shift, zero), vminq_s32(shift, zero));
        v = vminq_s32(vmaxq_s32(vqaddq_n_s32(v, offset), low), high);
        vstrbq_p_s32(out, v, p);
        out += 4;
    }
}

static void scale_sums(const tiku_compute_layer_s8_t *layer, uint32_t at,
                       const int32_t *sums, uint32_t n, int8_t *out)
{
    if (layer->each && layer->right) {
        scale_part(layer, 1, 1, at, sums, n, out);
    } else if (layer->each) {
        scale_part(layer, 1, 0, at, sums, n, out);
    } else {
        scale_part(layer, 0, layer->right, at, sums, n, out);
    }
}

/** @brief Sums of eight channels: the even ones and the odd ones. */
typedef struct { int32x4_t even, odd; } sums8_t;

/** @brief Eight bytes as int16, all of them or those of @p p. */
static inline int16x8_t load8(const int8_t *from, int all, mve_pred16_t p)
{
    return all ? vldrbq_s16(from) : vldrbq_z_s16(from, p);
}

/* Two products of a channel fit an int16, a third may not: they are added two at
 * a time and then to int32 lanes.  An addition takes half the time after a load
 * or a product, so the last two are widened while the next ones are formed. */
/** @brief The sums of a window's products for eight channels, or with @p one for
 *         eight outputs of one channel.  Constant @p one and @p all make code of
 *         their own, constant @p rows and @p cells code without a loop. */
static inline __attribute__((always_inline)) sums8_t
window8(size_t across, size_t down, uint32_t rows, uint32_t cells,
        const int8_t *row, const int8_t *w, size_t stride, int one, int all,
        mve_pred16_t p)
{
    int32x4_t even = vdupq_n_s32(0), odd = even, half;
    int16x8_t last = vdupq_n_s16(0), a, b, c;
    uint32_t y, x;

#pragma GCC unroll 3
    for (y = 0U; y < rows; ++y) {
        const int8_t *cell = row;
        for (x = cells; x > 1U; x -= 2U) {
            a = load8(w, all, p);
            w += stride;
            half = vmovlbq_s16(last);
            if (one) {
                a = vmulq_n_s16(a, *cell);
                cell += across;
                even = vaddq_s32(even, half);
                b = load8(w, all, p);
                w += stride;
                half = vmovltq_s16(last);
                last = vmlaq_n_s16(a, b, *cell);
                odd = vaddq_s32(odd, half);
            } else {
                b = load8(cell, all, p);
                cell += across;
                even = vaddq_s32(even, half);
                a = vmulq_s16(a, b);
                half = vmovltq_s16(last);
                b = load8(w, all, p);
                w += stride;
                odd = vaddq_s32(odd, half);
                c = load8(cell, all, p);
                b = vmulq_s16(b, c);
                last = vaddq_s16(a, b);
            }
            cell += across;
        }
        if (x != 0U) {
            a = load8(w, all, p);
            w += stride;
            half = vmovlbq_s16(last);
            if (one) {
                a = vmulq_n_s16(a, *cell);
            } else {
                b = load8(cell, all, p);
                a = vmulq_s16(a, b);
            }
            even = vaddq_s32(even, half);
            half = vmovltq_s16(last);
            last = a;
            odd = vaddq_s32(odd, half);
        }
        row += down;
    }
    return (sums8_t){vaddq_s32(even, vmovlbq_s16(last)),
                     vaddq_s32(odd, vmovltq_s16(last))};
}

/** @brief The sums of @p n channels of a window, or of @p n outputs of one
 *         channel, eight at a time and in their order. */
static inline __attribute__((always_inline)) void
window_sums(const tiku_compute_cells_t *k, uint32_t rows, uint32_t cells,
            const int8_t *from, const int8_t *w, size_t stride, int one, uint32_t n,
            int32_t *sums)
{
    const size_t across = k->across, down = k->down;
    uint32_t blocks;
    int32x4x2_t pair;
    sums8_t s;

    for (blocks = n / 8U; blocks != 0U; --blocks) {
        s = window8(across, down, rows, cells, from, w, stride, one, 1, 0);
        pair.val[0] = s.even;
        pair.val[1] = s.odd;
        vst2q_s32(sums, pair);
        sums += 8;
        w += 8;
        from += one ? 0 : 8;
    }
    if (n % 8U != 0U) {
        s = window8(across, down, k->rows, k->cells, from, w, stride, one, 0,
                    vctp16q(n % 8U));
        pair.val[0] = s.even;
        pair.val[1] = s.odd;
        vst2q_s32(sums, pair);
    }
}

/** @brief The sums held between the products and the scaling. */
#define CELL_SUMS 64U

void tiku_compute_impl_layer_cells_s8(const tiku_compute_layer_s8_t *layer,
                                      const tiku_compute_cells_t *k,
                                      uint32_t times, const int8_t *from,
                                      size_t step, uint32_t count, int8_t *out)
{
    const uint32_t outputs = k->channels * times;
    /* A part is some channels, or some outputs of one channel. */
    const uint32_t part = times == 1U ? outputs : times;
    int32_t sums[CELL_SUMS];

    tiku_compute_note(TIKU_COMPUTE_DOT_S8, outputs * layer->inputs * count, 0);
    for (; count != 0U; --count) {
        const int8_t *channel = from;
        uint32_t done = 0U, begin = 0U, at;

        for (at = 0U; at < outputs; at += done) {
            const int8_t *w = layer->weights + at;

            if (at - begin == part) {           /* the next channel */
                begin = at;
                channel++;
            }
            done = begin + part - at;
            done = done < CELL_SUMS ? done : CELL_SUMS;
            if (times != 1U) {
                window_sums(k, k->rows, k->cells, channel, w, layer->stride, 1,
                            done, sums);
            } else if (k->rows == 3U && k->cells == 3U) {
                window_sums(k, 3U, 3U, from + at, w, layer->stride, 0, done, sums);
            } else {
                window_sums(k, k->rows, k->cells, from + at, w, layer->stride, 0,
                            done, sums);
            }
            scale_sums(layer, at, sums, done, out + at);
        }
        from += step;
        out += outputs;
    }
}

/** @brief @p v scaled as an operand of tiku_compute_sums_s8(). */
static inline int32x4_t operand(int32x4_t v, int32_t multiplier, int32x4_t shift)
{
    v = vqrdmulhq_n_s32(v, multiplier);
    v = vqaddq_s32(v, vshrq_n_s32(vandq_s32(v, shift), 31));
    return vrshlq_s32(v, shift);
}

void tiku_compute_impl_sums_s8(const tiku_compute_sum_t *how, const int8_t *a,
                               const int8_t *b, int8_t *out, uint32_t n)
{
    const int32x4_t shift_a = vdupq_n_s32(how->a.shift);
    const int32x4_t shift_b = vdupq_n_s32(how->b.shift);
    const int32x4_t shift = vdupq_n_s32(how->shift);
    const int32x4_t low = vdupq_n_s32(how->min), high = vdupq_n_s32(how->max);
    const int32_t offset_a = how->a.offset, offset_b = how->b.offset;
    const int32_t scale_a = how->a.multiplier, scale_b = how->b.multiplier;
    const int32_t multiplier = how->multiplier, offset = how->output_offset;
    const int32_t up = how->left;
    int32_t left;

    for (left = (int32_t)n; left > 0; left -= 4) {
        const mve_pred16_t p = vctp32q((uint32_t)left);
        int32x4_t x = vldrbq_z_s32(a, p), y = vldrbq_z_s32(b, p);

        a += 4;
        b += 4;
        x = vshlq_r_s32(vaddq_n_s32(x, offset_a), up);
        y = vshlq_r_s32(vaddq_n_s32(y, offset_b), up);
        x = vaddq_s32(operand(x, scale_a, shift_a), operand(y, scale_b, shift_b));
        x = vaddq_n_s32(operand(x, multiplier, shift), offset);
        vstrbq_p_s32(out, vminq_s32(vmaxq_s32(x, low), high), p);
        out += 4;
    }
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
