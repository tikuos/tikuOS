/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread_arch.c - Ambiq worker-thread switcher shim.
 *
 * Apollo510 and Apollo4 Lite/Plus share the generic Cortex-M switcher.  Their
 * vector tables name PendSV (slot 14) as the weak tiku_ambiq_pendsv_handler;
 * including the shared body here defines that handler strongly.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_cpu_freq_boot_arch.h"

#define TIKU_THREAD_ARCH_PENDSV  tiku_ambiq_pendsv_handler
#define TIKU_THREAD_ARCH_CUSTOM_CYCLES 1      /* cycles below */

/** @brief Nothing to start: each read starts the counter when it is off. */
static void thread_cycles_init(void) { }

uint32_t tiku_thread_arch_cycles(void);

/** @brief Free-running CPU cycle counter (per-thread accounting). */
uint32_t tiku_thread_arch_cycles(void)
{
    return tiku_ambiq_cycles();
}

#include "kernel/threads/tiku_thread_cortexm.inl"
