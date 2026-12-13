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
 * between the cores; each core keeps its own nesting count and saved state.
 * The lock word is swapped by atomic built-ins (AMOSWAP, LDAEX/STREX).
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

/** @brief Spin until the calling core holds the lock. */
static void lock_take(void)
{
    while (__atomic_exchange_n(&s_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        while (__atomic_load_n(&s_lock, __ATOMIC_RELAXED) != 0u) {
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
        lock_take();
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
    if (s_nesting[tiku_cpu_core_id()] != 1u) {
        tiku_cpu_core_fatal("idle inside a nested atomic section");
    }
    lock_give();
    enter();
    lock_take();
}

#endif /* TIKU_CPU_CORES > 1 */
