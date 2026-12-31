/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_compute_power.c - timed windows of the compute service, for a meter.
 *
 * Windows are timed on the STIMER.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku.h"
#include "tiku_compute_power.h"
#include "tiku_power_ambiq.h"        /* STIMER timebase                      */
#include "tiku_timer_arch.h"         /* and its rate                         */
#include "tiku_cpu_freq_boot_arch.h" /* tiku_ambiq_cycles()                  */
#include <kernel/compute/tiku_compute_blend.h>
#include <kernel/compute/tiku_compute_dot.h>
#include <kernel/compute/tiku_compute_matrix.h>
#include <kernel/compute/tiku_compute_vector.h>
#include <kernel/cpu/tiku_hang.h>    /* check-in while a window runs         */
#include <kernel/timers/tiku_timer.h>

/** @brief Sleep before the first window, long enough to close a debugger. */
#define CPW_LEAD (5u * TIKU_CLOCK_SECOND)
#define CPW_GAP  (TIKU_CLOCK_SECOND / 5u)

static tiku_cpw_window_t s_window[2u * TIKU_CPW_CASES];
static uint8_t s_count, s_at, s_running;
static uint32_t s_ms;
static struct tiku_timer s_timer;

/** @brief Two operands and an output; the bytes of b are the lookup table. */
typedef struct {
    int64_t a[TIKU_CPW_BYTES / 8u];
    int64_t b[TIKU_CPW_BYTES / 8u];
    int64_t out[TIKU_CPW_BYTES / 8u];
} cpw_buffers_t;

static cpw_buffers_t s_dtcm;
static cpw_buffers_t s_ssram __attribute__((section(".ssram"), aligned(32)));

TIKU_PROCESS(tiku_compute_power_proc, "compute-power");

/** @brief Bytes of one element of @p op's operands; 0 for an unknown one. */
static uint32_t element_bytes(tiku_compute_op_t op)
{
    switch (op) {
    case TIKU_COMPUTE_DOT_S16:
        return 2u;
    case TIKU_COMPUTE_ADD_S32:
        return 4u;
    default:
        return op < TIKU_COMPUTE_OPS ? 1u : 0u;
    }
}

int tiku_compute_power_add(tiku_compute_op_t op, uint32_t n, uint32_t rows,
                           int ssram)
{
    uint32_t size = element_bytes(op);
    unsigned mode;

    if (s_running || s_count >= 2u * TIKU_CPW_CASES || size == 0u ||
        n == 0u || n > TIKU_CPW_BYTES / size || rows == 0u ||
        (op != TIKU_COMPUTE_MATVEC_S8 && rows != 1u) ||
        rows > TIKU_CPW_ROWS || rows * n > TIKU_CPW_BYTES / size) {
        return -1;
    }
    for (mode = 0u; mode < 2u; mode++) {
        s_window[s_count++] = (tiku_cpw_window_t){
            .op = op, .n = n, .rows = rows, .ssram = ssram != 0,
            .mode = mode == 0u ? TIKU_COMPUTE_MODE_AUTO
                               : TIKU_COMPUTE_MODE_REFERENCE
        };
    }
    return 0;
}

int tiku_compute_power_clear(void)
{
    if (s_running) {
        return -1;
    }
    s_count = 0u;
    return 0;
}

int tiku_compute_power_start(uint32_t ms)
{
    if (s_running || s_count == 0u || ms == 0u) {
        return -1;
    }
    s_ms = ms;
    s_running = 1u;
    tiku_process_start(&tiku_compute_power_proc, NULL);
    return (int)s_count;
}

int tiku_compute_power_running(void)
{
    return s_running;
}

const tiku_cpw_window_t *tiku_compute_power_window(unsigned i)
{
    return i < s_count ? &s_window[i] : NULL;
}

/** @brief The operands and output of @p w. */
static cpw_buffers_t *buffers(const tiku_cpw_window_t *w)
{
    return w->ssram ? &s_ssram : &s_dtcm;
}

/** @brief The same operand bytes for every window, and a clear output. */
static void prime(cpw_buffers_t *m)
{
    uint8_t *a = (uint8_t *)m->a, *b = (uint8_t *)m->b;
    uint32_t i;

    for (i = 0u; i < TIKU_CPW_BYTES; i++) {
        a[i] = (uint8_t)(i * 7u + 1u);
        b[i] = (uint8_t)(i * 13u + 5u);
    }
    for (i = 0u; i < TIKU_CPW_BYTES / 8u; i++) {
        m->out[i] = 0;
    }
}

/** @brief Run @p w's operation once; its status, and no output on an error. */
static tiku_compute_status_t pass(const tiku_cpw_window_t *w, cpw_buffers_t *m)
{
    const uint8_t *a = (const uint8_t *)m->a, *b = (const uint8_t *)m->b;
    uint8_t *out = (uint8_t *)m->out;
    uint32_t n = w->n;

    switch (w->op) {
    case TIKU_COMPUTE_DOT_S8:
        return tiku_compute_dot_s8((int8_t *)m->a, (int8_t *)m->b, n, m->out);
    case TIKU_COMPUTE_DOT_S16:
        return tiku_compute_dot_s16((int16_t *)m->a, (int16_t *)m->b, n,
                                    m->out);
    case TIKU_COMPUTE_ADD_S32:
        return tiku_compute_add_s32((int32_t *)m->a, (int32_t *)m->b,
                                    (int32_t *)m->out, n);
    case TIKU_COMPUTE_MATVEC_S8:
        return tiku_compute_matvec_s8((int8_t *)m->a, (int8_t *)m->b, w->rows,
                                      n, n, m->out);
    case TIKU_COMPUTE_DOT_U8:
        return tiku_compute_dot_u8(a, b, n, (uint64_t *)m->out);
    case TIKU_COMPUTE_SUM_U8:
        return tiku_compute_sum_u8(a, n, (uint64_t *)m->out);
    case TIKU_COMPUTE_ADD_U8:
        return tiku_compute_add_u8(a, b, out, n);
    case TIKU_COMPUTE_MUL_U8:
        return tiku_compute_mul_u8(a, b, out, n);
    case TIKU_COMPUTE_SCALE_U8:
        return tiku_compute_scale_u8(a, 0x60u, out, n);
    case TIKU_COMPUTE_SCALE_ADD_U8:
        return tiku_compute_scale_add_u8(a, 0x60u, b, out, n);
    case TIKU_COMPUTE_AFFINE_U8:
        return tiku_compute_affine_u8(a, 0x60u, 0x21u, out, n);
    case TIKU_COMPUTE_LUT_U8:
        return tiku_compute_lut_u8(a, b, out, n);
    default:
        return TIKU_COMPUTE_ERR_PARAM;
    }
}

/** @brief A sum over the output words, rotated between words. */
static uint32_t fingerprint(const cpw_buffers_t *m)
{
    const uint32_t *o = (const uint32_t *)(const void *)m->out;
    uint32_t f = 0u, i;

    for (i = 0u; i < TIKU_CPW_BYTES / 4u; i++) {
        f = ((f << 5) | (f >> 27)) + o[i];
    }
    return f;
}

/** @brief Repeat @p w's operation until the window's time is up. */
static void run_window(tiku_cpw_window_t *w)
{
    uint32_t target = (uint32_t)(((uint64_t)s_ms *
                                  tiku_ambiq_stimer_rate_hz()) / 1000u);
    /* Short work runs several times between two reads of the time, which
     * take about 2 us. */
    uint32_t batch = 1u + TIKU_CPW_BYTES / (16u * w->n * w->rows);
    cpw_buffers_t *m = buffers(w);
    uint32_t t0, c0, spent, k;

    prime(m);
    tiku_compute_mode_set(w->mode);
    w->passes = 0u;
    c0 = tiku_ambiq_cycles();
    t0 = tiku_ambiq_stimer_now();
    do {
        for (k = 0u; k < batch; k++) {
            if (pass(w, m) != TIKU_COMPUTE_OK) {
                w->passes = 0u;
                return;
            }
        }
        w->passes += batch;
        tiku_hang_checkin();
        spent = tiku_ambiq_stimer_now() - t0;
    } while (spent < target);
    w->cycles = tiku_ambiq_cycles() - c0;
    w->us = tiku_ambiq_stimer_us(spent);
    w->fingerprint = fingerprint(m);
}

TIKU_PROCESS_THREAD(tiku_compute_power_proc, ev, data)
{
    static tiku_compute_mode_t mode;

    (void)data;
    TIKU_PROCESS_BEGIN();
    mode = tiku_compute_mode();
    tiku_timer_set_event(&s_timer, (tiku_clock_time_t)CPW_LEAD);
    TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_TIMER);
    for (s_at = 0u; s_at < s_count; s_at++) {
        run_window(&s_window[s_at]);
        tiku_timer_set_event(&s_timer, (tiku_clock_time_t)CPW_GAP);
        TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_TIMER);
    }
    tiku_compute_mode_set(mode);
    s_running = 0u;
    TIKU_PROCESS_END();
}
