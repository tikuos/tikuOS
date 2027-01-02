/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_calls.c - the compute service as a table.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_compute_calls.h"

const tiku_compute_calls_t tiku_compute_calls = {
    .provider_name = tiku_compute_provider_name,
    .dot_s8 = tiku_compute_dot_s8,
    .dot_s16 = tiku_compute_dot_s16,
    .add_s32 = tiku_compute_add_s32,
    .matvec_s8 = tiku_compute_matvec_s8,
    .add_u8 = tiku_compute_add_u8,
    .mul_u8 = tiku_compute_mul_u8,
    .scale_u8 = tiku_compute_scale_u8,
    .scale_add_u8 = tiku_compute_scale_add_u8,
    .affine_u8 = tiku_compute_affine_u8,
    .lut_u8 = tiku_compute_lut_u8,
    .sum_u8 = tiku_compute_sum_u8,
    .dot_u8 = tiku_compute_dot_u8
};
