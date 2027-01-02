/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_internal.h - arithmetic providers for validated buffers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_COMPUTE_INTERNAL_H_
#define TIKU_COMPUTE_INTERNAL_H_
#include "tiku_compute.h"
#include "tiku_compute_row.h"

/** @brief Sum n byte products; callers provide valid buffers. */
int64_t tiku_compute_ref_dot_s8(const int8_t *a, const int8_t *b, uint32_t n);
/** @brief Sum n int16 products; callers provide valid aligned buffers. */
int64_t tiku_compute_ref_dot_s16(const int16_t *a, const int16_t *b, uint32_t n);
/** @brief Saturating addition over validated, disjoint or exactly aliased spans. */
void tiku_compute_ref_add_s32(const int32_t *a, const int32_t *b,
                             int32_t *dst, uint32_t n);

/** @brief The sum of w[i] * (x[i] + offset); @p least takes a smaller weight. */
int64_t tiku_compute_ref_row_s8(const int8_t *w, const int8_t *x,
                                int32_t offset, uint32_t n, int8_t *least);
/** @brief tiku_compute_row_extent_s8() in C. */
int64_t tiku_compute_ref_extent_s8(const int8_t *w, uint32_t n,
                                   uint64_t *magnitude, int8_t *least);
/* The run calls of tiku_compute_row.h in C. */
void tiku_compute_ref_copy_s8(int8_t *to, size_t to_step, const int8_t *from,
                              size_t from_step, uint32_t n, uint32_t count);
void tiku_compute_ref_fill_s8(int8_t *to, size_t to_step, int8_t value,
                              uint32_t n, uint32_t count);
/* The cell calls of tiku_compute_row.h in C. */
void tiku_compute_ref_cells_max_s8(const tiku_compute_cells_t *cells,
                                   const int8_t *from, size_t step,
                                   uint32_t count, int8_t *out);
void tiku_compute_ref_cells_mean_s8(const tiku_compute_cells_t *cells,
                                    const int8_t *from, size_t step,
                                    uint32_t count, int8_t *out);
/** @brief tiku_compute_layer_cells_s8() in C. */
void tiku_compute_ref_layer_cells_s8(const tiku_compute_layer_s8_t *layer,
                                     const tiku_compute_cells_t *cells,
                                     uint32_t times, const int8_t *from,
                                     size_t step, uint32_t count, int8_t *out);
/** @brief tiku_compute_sums_s8() in C. */
void tiku_compute_ref_sums_s8(const tiku_compute_sum_t *how, const int8_t *a,
                              const int8_t *b, int8_t *out, uint32_t n);
/** @brief @p value by a multiplier and a shift, rounded as a layer's output. */
int32_t tiku_compute_ref_scale(int32_t value, int32_t multiplier, int8_t shift);
/** @brief tiku_compute_layer_s8() one row at a time. */
uint32_t tiku_compute_layer_rows(int run, const tiku_compute_layer_s8_t *layer,
                                 const int8_t *x, int8_t *out, uint32_t r,
                                 uint32_t end);

/** @brief Choose @p native or reference C by the mode, count the run and ready
 *         the provider; @return 1 for @p native. */
int tiku_compute_run_begin(tiku_compute_provider_t native);

/* Unsigned bytes, as tiku_compute_blend.h defines them, over validated spans. */
void tiku_compute_ref_add_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                             uint32_t n);
void tiku_compute_ref_mul_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                             uint32_t n);
void tiku_compute_ref_scale_add_u8(const uint8_t *x, uint8_t scale,
                                   const uint8_t *y, uint8_t *dst, uint32_t n);
void tiku_compute_ref_affine_u8(const uint8_t *x, uint8_t scale, uint8_t offset,
                                uint8_t *dst, uint32_t n);
void tiku_compute_ref_lut_u8(const uint8_t *x, const uint8_t *table,
                             uint8_t *dst, uint32_t n);
uint64_t tiku_compute_ref_sum_u8(const uint8_t *x, uint32_t n);
uint64_t tiku_compute_ref_dot_u8(const uint8_t *x, const uint8_t *y, uint32_t n);

/* The provider auto mode uses: the ESP32-P4's by its silicon revision, Helium
 * where the build or the compiler's target has it, reference C without either. */
#if TIKU_COMPUTE_P4_REV
#define TIKU_COMPUTE_NATIVE TIKU_COMPUTE_PROVIDER_P4
#elif TIKU_COMPUTE_MVE || (defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1))
#define TIKU_COMPUTE_NATIVE TIKU_COMPUTE_PROVIDER_MVE
#define TIKU_COMPUTE_NATIVE_MVE 1
#else
#define TIKU_COMPUTE_NATIVE TIKU_COMPUTE_PROVIDER_REFERENCE
#define tiku_compute_impl_dot_s8(a, b, n, op)  tiku_compute_ref_dot_s8(a, b, n)
#define tiku_compute_impl_dot_s16(a, b, n, op) tiku_compute_ref_dot_s16(a, b, n)
#define tiku_compute_impl_add_s32(a, b, out, n) \
    tiku_compute_ref_add_s32(a, b, out, n)
#endif

#if TIKU_COMPUTE_NATIVE_MVE
/** @brief Ready the vector unit for a run of calls; called once per run. */
void tiku_compute_impl_begin(void);
void tiku_compute_impl_add_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                              uint32_t n);
void tiku_compute_impl_mul_u8(const uint8_t *x, const uint8_t *y, uint8_t *dst,
                              uint32_t n);
void tiku_compute_impl_scale_add_u8(const uint8_t *x, uint8_t scale,
                                    const uint8_t *y, uint8_t *dst, uint32_t n);
void tiku_compute_impl_affine_u8(const uint8_t *x, uint8_t scale, uint8_t offset,
                                 uint8_t *dst, uint32_t n);
void tiku_compute_impl_lut_u8(const uint8_t *x, const uint8_t *table,
                              uint8_t *dst, uint32_t n);
int64_t tiku_compute_impl_extent_s8(const int8_t *w, uint32_t n,
                                    uint64_t *magnitude, int8_t *least);
uint32_t tiku_compute_impl_layer_s8(const tiku_compute_layer_s8_t *layer,
                                    const int8_t *x, int8_t *out, uint32_t r,
                                    uint32_t end);
void tiku_compute_impl_layer_inputs_s8(const tiku_compute_layer_s8_t *layer,
                                       const int8_t *x, size_t step,
                                       uint32_t count, int8_t *out,
                                       uint32_t rows);
void tiku_compute_impl_copy_s8(int8_t *to, size_t to_step, const int8_t *from,
                               size_t from_step, uint32_t n, uint32_t count);
void tiku_compute_impl_fill_s8(int8_t *to, size_t to_step, int8_t value,
                               uint32_t n, uint32_t count);
void tiku_compute_impl_cells_max_s8(const tiku_compute_cells_t *cells,
                                    const int8_t *from, size_t step,
                                    uint32_t count, int8_t *out);
void tiku_compute_impl_cells_mean_s8(const tiku_compute_cells_t *cells,
                                     const int8_t *from, size_t step,
                                     uint32_t count, int8_t *out);
void tiku_compute_impl_layer_cells_s8(const tiku_compute_layer_s8_t *layer,
                                      const tiku_compute_cells_t *cells,
                                      uint32_t times, const int8_t *from,
                                      size_t step, uint32_t count, int8_t *out);
void tiku_compute_impl_sums_s8(const tiku_compute_sum_t *how, const int8_t *a,
                               const int8_t *b, int8_t *out, uint32_t n);
uint64_t tiku_compute_impl_sum_u8(const uint8_t *x, uint32_t n);
uint64_t tiku_compute_impl_dot_u8(const uint8_t *x, const uint8_t *y, uint32_t n);
#define TIKU_COMPUTE_NATIVE_HELIUM TIKU_COMPUTE_PROVIDER_MVE
#else
/* The ESP32-P4's provider has the signed calls only. */
#define tiku_compute_impl_begin() ((void)0)
#define TIKU_COMPUTE_NATIVE_HELIUM TIKU_COMPUTE_PROVIDER_REFERENCE
#define tiku_compute_impl_extent_s8    tiku_compute_ref_extent_s8
#define tiku_compute_impl_copy_s8      tiku_compute_ref_copy_s8
#define tiku_compute_impl_fill_s8      tiku_compute_ref_fill_s8
#define tiku_compute_impl_cells_max_s8  tiku_compute_ref_cells_max_s8
#define tiku_compute_impl_cells_mean_s8 tiku_compute_ref_cells_mean_s8
#define tiku_compute_impl_layer_cells_s8 tiku_compute_ref_layer_cells_s8
#define tiku_compute_impl_sums_s8      tiku_compute_ref_sums_s8
#define tiku_compute_impl_add_u8       tiku_compute_ref_add_u8
#define tiku_compute_impl_mul_u8       tiku_compute_ref_mul_u8
#define tiku_compute_impl_scale_add_u8 tiku_compute_ref_scale_add_u8
#define tiku_compute_impl_affine_u8    tiku_compute_ref_affine_u8
#define tiku_compute_impl_lut_u8       tiku_compute_ref_lut_u8
#define tiku_compute_impl_sum_u8       tiku_compute_ref_sum_u8
#define tiku_compute_impl_dot_u8       tiku_compute_ref_dot_u8
#endif

#if TIKU_COMPUTE_TRACE
/** @brief Record vector and scalar elements; test counters require serialized calls. */
void tiku_compute_note(tiku_compute_op_t op, uint32_t vector, uint32_t scalar);
#else
#define tiku_compute_note(op, vector, scalar) ((void)(op))
#endif

#ifndef tiku_compute_impl_dot_s8
/** @brief Reduce validated byte operands using the selected ISA provider. */
int64_t tiku_compute_impl_dot_s8(const int8_t *a, const int8_t *b, uint32_t n,
                                tiku_compute_op_t op);
/** @brief Reduce validated int16 operands using the selected ISA provider. */
int64_t tiku_compute_impl_dot_s16(const int16_t *a, const int16_t *b, uint32_t n,
                                 tiku_compute_op_t op);
/** @brief Add validated int32 operands using the selected ISA provider. */
void tiku_compute_impl_add_s32(const int32_t *a, const int32_t *b,
                              int32_t *out, uint32_t n);
#endif
#endif
