/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_cores.h - the identical main cores a port gives to worker threads.
 *
 * Core 0 runs the kernel thread and every interrupt; an additional core runs
 * worker threads only (kernel/threads/tiku_thread.h places them).  Atomic
 * sections there take one lock between the cores (hal/tiku_cpu_cores.c).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CPU_CORES_H_
#define TIKU_CPU_CORES_H_

#include <stdint.h>
#include <hal/tiku_cpu.h>                  /* tiku_cpu_idle_enter_t */

/**
 * @brief Main cores built in: core 0 and the additional cores after it.
 *
 * With 1 the calls below are inline and no multi-core code is built; a port
 * that defines more implements the eight tiku_cpu_core_ calls declared for
 * it (not hold) and builds hal/tiku_cpu_cores.c.
 */
#ifndef TIKU_CPU_CORES
#define TIKU_CPU_CORES 1
#endif

#if TIKU_CPU_CORES > 1

/** @brief Index of the calling core; 0 is the kernel core. */
uint8_t tiku_cpu_core_id(void);

/**
 * @brief Raise @p core's worker-switch interrupt; on the calling core this is
 *        tiku_thread_arch_pend().
 * @note Callable from an ISR and with interrupts masked.
 */
void tiku_cpu_core_signal(uint8_t core);

/**
 * @brief Release additional core @p core into its idle loop.
 *
 * The loop waits for interrupts with only the core's worker-switch interrupt
 * enabled, and that interrupt calls tiku_thread_switch() on the core.
 *
 * @return 0 once the core runs its idle loop, -1 if it cannot be started
 * @note Core 0, kernel thread only.
 */
int tiku_cpu_core_start(uint8_t core);

/**
 * @brief Stop additional core @p core, which runs no worker.
 *
 * Returns once the core is stopped in its idle loop, outside any atomic
 * section; a switch it is taking finishes first.
 *
 * @note Core 0, kernel thread only; tiku_cpu_core_start() releases it again.
 */
void tiku_cpu_core_stop(uint8_t core);

/**
 * @brief Mask the calling core's interrupts.
 * @return The state tiku_cpu_core_irq_restore() puts back
 * @note The port's half of the atomic section in hal/tiku_cpu_cores.c.
 */
uint32_t tiku_cpu_core_irq_save(void);

/** @brief Put back the interrupt state tiku_cpu_core_irq_save() returned. */
void tiku_cpu_core_irq_restore(uint32_t state);

/** @brief Report @p reason and halt the calling core; does not return. */
void tiku_cpu_core_fatal(const char *reason) __attribute__((noreturn));

/**
 * @brief 1 while additional core @p core runs nothing a pause must hold:
 *        never started, or stopped in its idle loop.
 */
int tiku_cpu_core_quiet(uint8_t core);

/**
 * @brief Hold every other running core still until tiku_cpu_cores_resume(),
 *        for work that needs the chip to itself: flash writes, cache, memory
 *        map and clock changes, sleep.  Pauses nest.
 *
 * A held core waits with its interrupts masked in code that touches only
 * internal RAM, at its next switch or while it waits for the lock.
 *
 * @note Core 0; inside an atomic section or not.
 */
void tiku_cpu_cores_pause(void);

/** @brief End the pause tiku_cpu_cores_pause() began; the held cores go on. */
void tiku_cpu_cores_resume(void);

/**
 * @brief On an additional core: hold still while core 0 pauses the cores.
 * @note The kernel's switch calls it first, interrupts masked and the lock
 *       not held; on core 0 it returns at once.
 */
void tiku_cpu_core_hold(void);

/**
 * @brief Run idle entry @p enter with the lock between the cores given up.
 *
 * Interrupts stay masked, so @p enter returns at the calling core's next
 * pending interrupt, a signal from another core included; an atomic section
 * it opens takes the lock.  The lock is taken again before this returns.
 *
 * @note Inside exactly one tiku_atomic_enter() of the calling core.
 */
void tiku_atomic_idle(tiku_cpu_idle_enter_t enter);

#else

/** @brief Index of the calling core: always 0 on a one-core build. */
static inline uint8_t tiku_cpu_core_id(void) { return 0u; }

/** @brief Run idle entry @p enter inside the caller's atomic section. */
static inline void tiku_atomic_idle(tiku_cpu_idle_enter_t enter) { enter(); }

/** @brief One core: nothing to pause. */
static inline void tiku_cpu_cores_pause(void) { }

/** @brief One core: nothing to resume. */
static inline void tiku_cpu_cores_resume(void) { }

#endif

#endif /* TIKU_CPU_CORES_H_ */
