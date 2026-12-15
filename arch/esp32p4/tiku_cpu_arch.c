/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_arch.c - Atomic sections and shallow idle on the P4.
 *
 * Atomic sections nest, restore the outermost state and halt on an unbalanced
 * exit (hal/tiku_cpu_cores.c's on two cores).  The light to deepest idle modes
 * execute WFI, which the tick or htimer ends; the USB PHY stays powered.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stddef.h>
#include <hal/tiku_cpu.h>
#include <hal/tiku_cpu_cores.h>
#include <hal/tiku_wake_hal.h>
#include "tiku_irq_arch.h"
#include "tiku_timer_arch.h"
#include "tiku_systimer_arch.h"
#include "tiku_sleep_arch.h"

#if TIKU_CPU_CORES > 1
/* Atomic sections are hal/tiku_cpu_cores.c's; these are its port calls. */
uint32_t tiku_cpu_core_irq_save(void) { return TIKU_P4_IRQ_SAVE(); }
void tiku_cpu_core_irq_restore(uint32_t state) { TIKU_P4_IRQ_RESTORE(state); }
void tiku_cpu_core_fatal(const char *reason) { tiku_p4_fatal(reason); }
#else
static unsigned nesting;
static uint32_t outer_state;

void tiku_atomic_enter(void)
{
    uint32_t state = TIKU_P4_IRQ_SAVE();
    if (nesting++ == 0) outer_state = state;
}

void tiku_atomic_exit(void)
{
    if (nesting == 0) tiku_p4_fatal("unbalanced atomic exit");
    if (--nesting == 0) TIKU_P4_IRQ_RESTORE(outer_state);
}
#endif

void tiku_cpu_irq_enable(void) { TIKU_P4_IRQ_RESTORE(8u); }
void tiku_cpu_irq_disable(void) { (void)TIKU_P4_IRQ_SAVE(); }

/** @brief Wait for a timer interrupt without disabling the USB PHY. */
static void idle(void)
{
    __asm__ volatile("wfi" ::: "memory");
}

tiku_cpu_idle_enter_t tiku_cpu_idle_hook(tiku_cpu_idle_mode_t mode)
{
    switch (mode) {
    case TIKU_CPU_IDLE_LIGHT:
        return idle;
    case TIKU_CPU_IDLE_DEEP:
    case TIKU_CPU_IDLE_DEEPEST:
#if defined(TIKU_P4_FIRMWARE)
        /* PMU light sleep until the next timer deadline. */
        return tiku_p4_light_idle;
#else
        return idle;                    /* the RAM test image has no sleep */
#endif
    case TIKU_CPU_IDLE_OFF:
    default:
        return NULL;
    }
}

int tiku_cpu_idle_mode_wakes_on_tick(tiku_cpu_idle_mode_t mode)
{
    return tiku_cpu_idle_hook(mode) != NULL;
}

unsigned int tiku_cpu_idle_mode_wakes(tiku_cpu_idle_mode_t mode)
{
    return tiku_cpu_idle_hook(mode) ? TIKU_WAKE_SYSTICK | TIKU_WAKE_HTIMER : 0;
}

const char *tiku_cpu_idle_mode_name(tiku_cpu_idle_mode_t mode)
{
    tiku_cpu_idle_enter_t hook = tiku_cpu_idle_hook(mode);

    if (hook == NULL) {
        return "off";
    }
    return hook == idle ? "WFI" : "light sleep";
}

const char *tiku_cpu_idle_mode_desc(tiku_cpu_idle_mode_t mode)
{
    tiku_cpu_idle_enter_t hook = tiku_cpu_idle_hook(mode);

    if (hook == NULL) {
        return "off (busy-wait)";
    }
    return hook == idle ? "WFI (timer wake; USB powered)"
                        : "light sleep to the next timer deadline";
}
