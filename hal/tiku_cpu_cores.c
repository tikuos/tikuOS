/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_cores.c - atomic sections on a build with more than one core.
 *
 * A section masks the calling core's interrupts and holds the one lock
 * between the cores, swapped by atomic built-ins (AMOSWAP, LDAEX/STREX).
 * A pause holds the other cores still at their switch or lock wait.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <hal/tiku_cpu.h>
#include <hal/tiku_cpu_cores.h>

#if TIKU_CPU_CORES > 1

/** @brief 1 while a core holds the lock between the cores. */
static uint32_t s_lock;

/** @brief Each core's atomic-section depth. */
static unsigned s_nesting[TIKU_CPU_CORES];

/** @brief Each core's interrupt state at its outermost entry. */
static uint32_t s_saved[TIKU_CPU_CORES];

/** @brief 1 while core 0 holds the other cores still. */
static uint32_t s_pause;

/** @brief Core 0's pause depth. */
static unsigned s_pause_depth;

/** @brief Each additional core: 1 while it holds still for a pause. */
static uint8_t s_held[TIKU_CPU_CORES];

/** @brief On additional core @p core: wait out a pause, if one is asked. */
static void hold(uint8_t core)
{
    if (!__atomic_load_n(&s_pause, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&s_held[core], 1u, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_pause, __ATOMIC_ACQUIRE) != 0u) {
    }
    __atomic_store_n(&s_held[core], 0u, __ATOMIC_RELEASE);
}

/** @brief Spin until core @p core holds the lock; an additional core holds
 *         still meanwhile if core 0, which may hold the lock, pauses it. */
static void lock_take(uint8_t core)
{
    while (__atomic_exchange_n(&s_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        while (__atomic_load_n(&s_lock, __ATOMIC_RELAXED) != 0u) {
            if (core != 0u) {
                hold(core);
            }
        }
    }
}

/** @brief Give the lock up; what the holder wrote is seen by the next. */
static void lock_give(void)
{
    __atomic_store_n(&s_lock, 0u, __ATOMIC_RELEASE);
}

void tiku_atomic_enter(void)
{
    uint32_t state = tiku_cpu_core_irq_save();
    uint8_t core = tiku_cpu_core_id();

    if (s_nesting[core]++ == 0u) {
        s_saved[core] = state;
        lock_take(core);
    }
}

void tiku_atomic_exit(void)
{
    uint8_t core = tiku_cpu_core_id();

    if (s_nesting[core] == 0u) {
        tiku_cpu_core_fatal("unbalanced atomic exit");
    }
    if (--s_nesting[core] == 0u) {
        lock_give();
        tiku_cpu_core_irq_restore(s_saved[core]);
    }
}

void tiku_atomic_idle(tiku_cpu_idle_enter_t enter)
{
    uint8_t core = tiku_cpu_core_id();
    uint32_t saved = s_saved[core];

    if (s_nesting[core] != 1u) {
        tiku_cpu_core_fatal("idle inside a nested atomic section");
    }
    /* @p enter runs outside the section: one it opens takes the lock. */
    s_nesting[core] = 0u;
    lock_give();
    enter();
    lock_take(core);
    s_nesting[core] = 1u;
    s_saved[core] = saved;
}

void tiku_cpu_cores_pause(void)
{
    uint8_t c;

    if (tiku_cpu_core_id() != 0u) {
        tiku_cpu_core_fatal("pause off core 0");
    }
    if (s_pause_depth++ != 0u) {
        return;
    }
    __atomic_store_n(&s_pause, 1u, __ATOMIC_RELEASE);
    for (c = 1u; c < TIKU_CPU_CORES; c++) {
        tiku_cpu_core_signal(c);
        while (!__atomic_load_n(&s_held[c], __ATOMIC_ACQUIRE) &&
               !tiku_cpu_core_quiet(c)) {
        }
    }
}

void tiku_cpu_cores_resume(void)
{
    uint8_t c;

    if (s_pause_depth == 0u) {
        tiku_cpu_core_fatal("unbalanced pause resume");
    }
    if (--s_pause_depth != 0u) {
        return;
    }
    __atomic_store_n(&s_pause, 0u, __ATOMIC_RELEASE);
    /* A pause that follows sees no hold left from this one. */
    for (c = 1u; c < TIKU_CPU_CORES; c++) {
        while (__atomic_load_n(&s_held[c], __ATOMIC_ACQUIRE) != 0u) {
        }
    }
}

void tiku_cpu_core_hold(void)
{
    uint8_t core = tiku_cpu_core_id();

    if (core != 0u) {
        hold(core);
    }
}

#endif /* TIKU_CPU_CORES > 1 */
