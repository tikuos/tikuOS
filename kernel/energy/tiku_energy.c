/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Joshua Mathew, Anthony Fabian, Ethan Downey
 *
 * tiku_energy.c - supply voltage source, energy waiters and critical processes.
 *
 * Two fixed size tables hold the paused processes and the critical ones.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_energy.h"
#include <kernel/process/tiku_process.h>
#include <stddef.h>

struct energy_waiter {
    struct tiku_process *proc;
    uint16_t min_mv;
};

/* Current source is null until set */
static tiku_energy_source_t energy_source;
static struct energy_waiter waiters[TIKU_ENERGY_MAX_WAITERS];
static struct tiku_process *critical_procs[TIKU_ENERGY_MAX_CRITICAL];

void tiku_energy_set_source(tiku_energy_source_t source)
{
    energy_source = source;
}

uint16_t tiku_energy_mv(void)
{
    if (energy_source == NULL) {
        return TIKU_ENERGY_MV_UNKNOWN;
    }
    return energy_source();
}

void tiku_energy_wait_register(struct tiku_process *proc, uint16_t min_mv)
{
    if (proc == NULL || tiku_energy_is_critical(proc)) {
        return;
    }
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc == proc) {
            waiters[i].min_mv = min_mv;
            return;
        }
    }
    /* Otherwise claim the first free slot */
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc == NULL) {
            waiters[i].proc = proc;
            waiters[i].min_mv = min_mv;
            return;
        }
    }
}

void tiku_energy_wait_unregister(struct tiku_process *proc)
{
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc == proc) {
            waiters[i].proc = NULL;
            waiters[i].min_mv = 0;
            return;
        }
    }
}

void tiku_energy_watcher_poll(void)
{
    int any = 0;
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc != NULL) {
            any = 1;
            break;
        }
    }
    if (!any) return;

    uint16_t current_mv = tiku_energy_mv();

    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc != NULL && waiters[i].proc->is_running && current_mv >= waiters[i].min_mv) {
            tiku_process_poll(waiters[i].proc);
        }
    }
}

void tiku_energy_watcher_reset(void)
{
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        waiters[i].proc = NULL;
        waiters[i].min_mv = 0;
    }
}


uint8_t tiku_energy_critical_register(struct tiku_process *proc)
{
    if (proc == NULL) {
        return 0;
    }

    /* check if process already in critical list */
    for (int i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++){
        if (critical_procs[i] == proc) {
            return 1;
        }
    }

    uint8_t claimed = 0;
    for (int i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++){     /* claim first free slot */
        if (critical_procs[i] == NULL) {
            critical_procs[i] = proc;
            claimed = 1;
            break;
        }
    }

    if (claimed){   /* if claim is successful, check if process is in waiting list */
        for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
            if (waiters[i].proc == proc) {
                waiters[i].proc = NULL;
                waiters[i].min_mv = 0;
                tiku_process_poll(proc);    /* if process is in waiting list, wake it up */
                return 1;
            }
        }
        return 1;
    }
    return 0;
}

void tiku_energy_critical_unregister(struct tiku_process *proc)
{
    if (proc == NULL) {
        return;
    }

    for (int i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
            if (critical_procs[i] == proc) {
                critical_procs[i] = NULL;
                return;
            }
        }
}

uint8_t tiku_energy_is_critical(const struct tiku_process *proc)
{
    if (proc == NULL) {
        return 0;
    }

    for (int i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        if (critical_procs[i] == proc) {
            return 1;
        }
    }
    return 0;
}

void tiku_energy_critical_reset(void)
{
    for (int i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        critical_procs[i] = NULL;
    }
}
