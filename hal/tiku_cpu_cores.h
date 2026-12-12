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
 * worker threads only (kernel/threads/tiku_thread.h places them).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CPU_CORES_H_
#define TIKU_CPU_CORES_H_

#include <stdint.h>

/**
 * @brief Main cores built in: core 0 and the additional cores after it.
 *
 * With 1 the calls below are inline constants and no multi-core code is
 * built; a port that defines more implements the four calls.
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
 * @brief Stop additional core @p core, which is in its idle loop.
 * @note Core 0, kernel thread only; tiku_cpu_core_start() releases it again.
 */
void tiku_cpu_core_stop(uint8_t core);

#else

/** @brief Index of the calling core: always 0 on a one-core build. */
static inline uint8_t tiku_cpu_core_id(void) { return 0u; }

#endif

#endif /* TIKU_CPU_CORES_H_ */
