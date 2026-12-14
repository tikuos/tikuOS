/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread_arch.c - RA8P1 worker-thread switcher and per-slot newlib state.
 *
 * The Cortex-M85 uses the generic Cortex-M switcher with a switch wrapper that
 * selects each worker slot's newlib struct _reent across PendSV switches.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_thread_arch.h"
#include <kernel/threads/tiku_thread.h>
#include <reent.h>
#include <string.h>

static struct _reent ra8p1_workers[TIKU_THREADS_MAX];
static struct _reent *ra8p1_kernel_reent;
static uint8_t ra8p1_reent_ready[TIKU_THREADS_MAX];

extern uint32_t *tiku_thread_switch(uint32_t *old_sp);

/** @brief Record the boot C-library state before the first worker switch. */
static void ra8p1_reent_boot(void)
{
    ra8p1_kernel_reent = _impure_ptr;
}

void tiku_ra8p1_reent_init(uint8_t slot)
{
    if (slot >= TIKU_THREADS_MAX) {
        return;
    }
    if (ra8p1_reent_ready[slot]) {
        _reclaim_reent(&ra8p1_workers[slot]);
    }
    _REENT_INIT_PTR(&ra8p1_workers[slot]);
    ra8p1_reent_ready[slot] = 1;
}

/** @brief Run the portable switch and point _impure_ptr at the resumed context. */
uint32_t *tiku_ra8p1_thread_switch(uint32_t *old_sp)
{
    uint32_t *next_sp = tiku_thread_switch(old_sp);

    if (ra8p1_kernel_reent != NULL) {
        tiku_thread_t *worker = tiku_thread_self();
        _impure_ptr = (worker != NULL) ? &ra8p1_workers[worker->slot]
                                       : ra8p1_kernel_reent;
    }
    return next_sp;
}

#define TIKU_THREAD_ARCH_PENDSV    tiku_ra8p1_pendsv_handler
#define TIKU_THREAD_ARCH_BOOT_HOOK ra8p1_reent_boot
#define TIKU_THREAD_ARCH_SWITCH    tiku_ra8p1_thread_switch
#include "kernel/threads/tiku_thread_cortexm.inl"
