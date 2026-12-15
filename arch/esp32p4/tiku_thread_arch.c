/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread_arch.c - Software-interrupt switching and newlib state.
 *
 * Worker switches run from line 2, core n's raised by "from CPU" source
 * 79 + n; each worker, core interrupt path and idle loop has its own newlib
 * struct _reent.  Registers: ESP-IDF 4d59230, P4 hw_ver1 HP_SYSTEM, interrupt.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_thread_arch.h"
#include "tiku_irq_arch.h"
#include "tiku_esp32p4_regs.h"
#include "tiku_timer_arch.h"
#include <kernel/threads/tiku_thread.h>
#include <hal/tiku_cpu_cores.h>
#include <reent.h>
#include <string.h>

#define P4_SWITCH_REQUEST 0x500e5010u
#define P4_SWITCH_SOURCE 79u

extern char __global_pointer$;
extern uint32_t *tiku_thread_switch(uint32_t *frame);
static struct _reent workers[TIKU_THREADS_MAX], interrupt_reent;
static struct _reent *kernel_reent;
static uint8_t reent_ready[TIKU_THREADS_MAX];
#if TIKU_CPU_CORES > 1
/* Core c > 0 at index c - 1: its selected state, its interrupt state and its
 * idle loop's state.  Core 0 selects through _impure_ptr. */
static struct _reent *other_now[TIKU_CPU_CORES - 1];
static struct _reent other_interrupt[TIKU_CPU_CORES - 1];
static struct _reent other_idle[TIKU_CPU_CORES - 1];
#endif

#if defined(TIKU_BOARD_ESP32_P4X_FUNCTION_EV_BOARD)
/* Each core's foreground worker admissible pre-trap SP range, including
 * frame space above its canary. A zero upper bound selects the kernel stack. */
uintptr_t tiku_p4_worker_sp_bounds[TIKU_CPU_CORES][2];
#endif

/** @brief Acknowledge the software request before choosing a resume frame. */
static uint32_t *switch_context(uint32_t *frame)
{
#if TIKU_CPU_CORES > 1
    uint32_t request = TIKU_P4_CORE_REQUEST(tiku_cpu_core_id());
    if (__atomic_load_n(&tiku_p4_halt_request, __ATOMIC_ACQUIRE)) {
        for (;;) __asm__ volatile("wfi");          /* CPU1 has faulted */
    }
    TIKU_P4_REG_WRITE(request, 0);
    (void)TIKU_P4_REG_READ(request);
#else
    TIKU_P4_REG_WRITE(P4_SWITCH_REQUEST, 0);
    (void)TIKU_P4_REG_READ(P4_SWITCH_REQUEST);
#endif
    uint32_t *resume = tiku_thread_switch(frame);
#if defined(TIKU_BOARD_ESP32_P4X_FUNCTION_EV_BOARD)
    uint8_t core = tiku_cpu_core_id();
    tiku_thread_t *worker = tiku_thread_self();
    if (worker) {
        uintptr_t base = (uintptr_t)worker->stack_base;
        tiku_p4_worker_sp_bounds[core][0] = base + sizeof(uint32_t) + TIKU_P4_FRAME_SIZE;
        tiku_p4_worker_sp_bounds[core][1] = base + worker->stack_size;
    } else {
        tiku_p4_worker_sp_bounds[core][1] = 0;
    }
#endif
    return resume;
}

void tiku_thread_arch_boot(void)
{
    uint32_t state = TIKU_P4_IRQ_SAVE();
    TIKU_P4_REG_WRITE(P4_SWITCH_REQUEST, 0);
    if (tiku_p4_irq_attach_switch(2, P4_SWITCH_SOURCE, switch_context) != 0 ||
        tiku_p4_irq_enable(2, 1) != 0) tiku_p4_fatal("worker IRQ ownership");
    kernel_reent = _impure_ptr;
    _REENT_INIT_PTR(&interrupt_reent);
    TIKU_P4_IRQ_RESTORE(state);
}

#if TIKU_CPU_CORES > 1
void tiku_thread_arch_pend(void)
{
    tiku_cpu_core_signal(tiku_cpu_core_id());
}

void tiku_cpu_core_signal(uint8_t core)
{
    TIKU_P4_REG_WRITE(TIKU_P4_CORE_REQUEST(core), 1);
    (void)TIKU_P4_REG_READ(TIKU_P4_CORE_REQUEST(core));
}

int tiku_p4_switch_core_init(void)
{
    uint8_t core = tiku_cpu_core_id();

    if (core == 0u || core >= TIKU_CPU_CORES) return -1;
    _REENT_INIT_PTR(&other_interrupt[core - 1u]);
    _REENT_INIT_PTR(&other_idle[core - 1u]);
    other_now[core - 1u] = &other_idle[core - 1u];
    TIKU_P4_REG_WRITE(TIKU_P4_CORE_REQUEST(core), 0);
    return tiku_p4_irq_core_init(2, P4_SWITCH_SOURCE + core);
}
#else
void tiku_thread_arch_pend(void)
{
    TIKU_P4_REG_WRITE(P4_SWITCH_REQUEST, 1);
    (void)TIKU_P4_REG_READ(P4_SWITCH_REQUEST);
}
#endif

uint32_t tiku_thread_arch_cycles(void)
{
    uint32_t value;
    __asm__ volatile("csrr %0, mcycle" : "=r"(value));
    return value;
}

uint32_t *tiku_thread_arch_frame_init(uint32_t *top, void (*entry)(void *),
                                      void *argument, void (*exit_fn)(void))
{
    uintptr_t aligned = (uintptr_t)top & ~(uintptr_t)15u;
    uint32_t *frame = (uint32_t *)(aligned - TIKU_P4_FRAME_SIZE);
    unsigned i;
    for (i = 0; i < TIKU_P4_FRAME_SIZE / 4; i++) frame[i] = 0;
    frame[1] = (uint32_t)(uintptr_t)exit_fn;
    frame[2] = (uint32_t)aligned;
    frame[3] = (uint32_t)(uintptr_t)&__global_pointer$;
    frame[10] = (uint32_t)(uintptr_t)argument;
    frame[TIKU_P4_FRAME_PC / 4] = (uint32_t)(uintptr_t)entry;
    frame[TIKU_P4_FRAME_STATUS / 4] = (3u << 11) | (1u << 7) |
                                      TIKU_P4_MSTATUS_FS_INITIAL;
    frame[TIKU_P4_FRAME_CAUSE / 4] = (1u << 31) | (3u << 28) | (1u << 27);
    frame[TIKU_P4_FRAME_PIE_STATE / 4] = 1u;        /* the PIE on, initial */
#if TIKU_P4_HWLOOP_ENABLE
    frame[TIKU_P4_FRAME_HWLOOP_STATE / 4] = 1u;
#endif
    return frame;
}

void tiku_p4_reent_init(uint8_t slot)
{
    if (slot >= TIKU_THREADS_MAX) tiku_p4_fatal("worker reentrancy slot");
    if (reent_ready[slot]) _reclaim_reent(&workers[slot]);
    _REENT_INIT_PTR(&workers[slot]);
    reent_ready[slot] = 1;
}

#if TIKU_CPU_CORES > 1
void tiku_p4_reent_enter(void)
{
    uint8_t core = tiku_cpu_core_id();

    if (core != 0u) other_now[core - 1u] = &other_interrupt[core - 1u];
    else if (kernel_reent != NULL) _impure_ptr = &interrupt_reent;
}

void tiku_p4_reent_leave(void)
{
    uint8_t core = tiku_cpu_core_id();
    tiku_thread_t *thread = tiku_thread_self();

    if (core != 0u) {
        other_now[core - 1u] = thread == NULL ? &other_idle[core - 1u]
                                              : &workers[thread->slot];
    } else if (kernel_reent != NULL) {
        _impure_ptr = thread == NULL ? kernel_reent : &workers[thread->slot];
    }
}

/** @brief Return the newlib state the calling core selected. */
struct _reent *__getreent(void)
{
    uint8_t core = tiku_cpu_core_id();

    return core == 0u ? _impure_ptr : other_now[core - 1u];
}
#else
void tiku_p4_reent_enter(void)
{
    if (kernel_reent != NULL) _impure_ptr = &interrupt_reent;
}

void tiku_p4_reent_leave(void)
{
    tiku_thread_t *thread;
    if (kernel_reent == NULL) return;
    thread = tiku_thread_self();
    _impure_ptr = thread == NULL ? kernel_reent : &workers[thread->slot];
}

/** @brief Return the newlib state selected at trap entry or exit. */
struct _reent *__getreent(void) { return _impure_ptr; }
#endif
