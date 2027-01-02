/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Joshua Mathew, Anthony Fabian, Ethan Downey
 *
 * tiku_energy.c - supply voltage source, energy waits, critical processes.
 *
 * A paused process holds the voltage it waits for in its control block.  One
 * timer reads the source while a process is paused.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_energy.h"
#include <kernel/process/tiku_process.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/timers/tiku_timer.h>
#include <stddef.h>

/*---------------------------------------------------------------------------*/
/* PRIVATE STATE                                                             */
/*---------------------------------------------------------------------------*/

/* Reads the supply voltage; NULL until tiku_energy_set_source(). */
static tiku_energy_source_t energy_source;

/* The critical processes; a NULL entry is free. */
static struct tiku_process *critical_procs[TIKU_ENERGY_MAX_CRITICAL];

/* Reads the voltage: set by a wait, and restarted at each expiry while a
 * running process waits. */
static struct tiku_timer energy_timer;

/* The timer restarts itself from its callback: with an interval of 0 it is
 * due again at once and the timer process does not return. */
typedef char tiku_energy_interval_is_positive[
    (TIKU_ENERGY_CHECK_TICKS) >= 1 ? 1 : -1];

/*---------------------------------------------------------------------------*/
/* INTERNAL HELPERS                                                          */
/*---------------------------------------------------------------------------*/

/** @brief Whether a running process waits for the voltage. */
static uint8_t energy_waiting(void)
{
    const struct tiku_process *p;

    for (p = tiku_process_list_head; p != NULL; p = p->next) {
        if (p->is_running && p->wait_mv != 0) {
            return 1;
        }
    }
    return 0;
}

/** @brief Timer callback: check the voltage, and again an interval later
 *         while a process still waits. */
static void energy_timer_due(void *unused)
{
    (void)unused;
    tiku_energy_watcher_poll();
    if (energy_waiting()) {
        tiku_timer_restart(&energy_timer);
    }
}

/*---------------------------------------------------------------------------*/
/* VOLTAGE SOURCE                                                            */
/*---------------------------------------------------------------------------*/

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

/*---------------------------------------------------------------------------*/
/* WAITING                                                                   */
/*---------------------------------------------------------------------------*/

void tiku_energy_wait_register(struct tiku_process *proc, uint16_t min_mv)
{
    if (proc == NULL || tiku_energy_is_critical(proc)) {
        return;
    }
    /* 0 marks a process that does not wait */
    proc->wait_mv = min_mv != 0 ? min_mv : 1;

    if (tiku_timer_expired(&energy_timer)) {
        /* A process's exit cancels the timers it owns; this one belongs to
         * no process, because it serves each paused one. */
        TIKU_PROCESS_CONTEXT_BEGIN(NULL);
        tiku_timer_set_callback(&energy_timer, TIKU_ENERGY_CHECK_TICKS,
                                energy_timer_due, NULL);
        TIKU_PROCESS_CONTEXT_END(NULL);
    }
}

void tiku_energy_wait_unregister(struct tiku_process *proc)
{
    if (proc == NULL) {
        return;
    }
    proc->wait_mv = 0;
    if (!energy_waiting()) {
        tiku_timer_stop(&energy_timer);
    }
}

uint8_t tiku_energy_wait_over(struct tiku_process *proc, uint16_t min_mv)
{
    if (!tiku_energy_is_critical(proc) && tiku_energy_mv() < min_mv) {
        tiku_energy_wait_register(proc, min_mv);
        return 0;
    }
    tiku_energy_wait_unregister(proc);
    return 1;
}

void tiku_energy_watcher_poll(void)
{
    struct tiku_process *p;
    uint16_t current_mv;

    if (!energy_waiting()) {
        return;
    }
    current_mv = tiku_energy_mv();

    for (p = tiku_process_list_head; p != NULL; p = p->next) {
        if (p->is_running && p->wait_mv != 0 &&
            (current_mv >= p->wait_mv || tiku_energy_is_critical(p))) {
            tiku_process_poll(p);
        }
    }
}

void tiku_energy_watcher_reset(void)
{
    struct tiku_process *p;

    for (p = tiku_process_list_head; p != NULL; p = p->next) {
        p->wait_mv = 0;
    }
    tiku_timer_stop(&energy_timer);
}

/*---------------------------------------------------------------------------*/
/* CRITICAL PROCESSES                                                        */
/*---------------------------------------------------------------------------*/

uint8_t tiku_energy_critical_register(struct tiku_process *proc)
{
    uint8_t claimed = 0;
    int i;

    if (proc == NULL) {
        return 0;
    }

    /* Already critical */
    for (i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        if (critical_procs[i] == proc) {
            return 1;
        }
    }

    /* The first free entry */
    for (i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        if (critical_procs[i] == NULL) {
            critical_procs[i] = proc;
            claimed = 1;
            break;
        }
    }

    if (claimed) {
        if (proc->wait_mv != 0) {
            tiku_process_poll(proc);    /* paused: its wait is over */
        }
        return 1;
    }
    return 0;
}

void tiku_energy_critical_unregister(struct tiku_process *proc)
{
    int i;

    if (proc == NULL) {
        return;
    }

    for (i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        if (critical_procs[i] == proc) {
            critical_procs[i] = NULL;
            return;
        }
    }
}

uint8_t tiku_energy_is_critical(const struct tiku_process *proc)
{
    int i;

    if (proc == NULL) {
        return 0;
    }

    for (i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        if (critical_procs[i] == proc) {
            return 1;
        }
    }
    return 0;
}

void tiku_energy_critical_reset(void)
{
    int i;

    for (i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        critical_procs[i] = NULL;
    }
}
