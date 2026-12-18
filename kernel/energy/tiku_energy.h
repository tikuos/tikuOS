/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Joshua Mathew, Anthony Fabian, Ethan Downey
 *
 * tiku_energy.h - energy based waiting for processes.
 *
 * A process pauses while the supply voltage is low and resumes once it
 * recovers. A process registered as critical does not pause.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ENERGY_H_
#define TIKU_ENERGY_H_

#include <stdint.h>

struct tiku_process;
/* Returned when no source is set, so nothing pauses  */
#define TIKU_ENERGY_MV_UNKNOWN  0xFFFFu

/* Maximum number of tasks that can wait on energy simultaneously. This is a fixed size array, so it should be kept small. */
#define TIKU_ENERGY_MAX_WAITERS 8

/* Maximum number of tasks that can be labeled Critical and will never be paused. */
#define TIKU_ENERGY_MAX_CRITICAL 8

/* Use inside a process, pause if voltage < pause_mv, then stay paused until
voltage >= resume_mv. Paused processes only re check when they get an event */
#define TIKU_PROCESS_WAIT_ENERGY(pause_mv, resume_mv)                        \
    do {                                                                     \
        if (!tiku_energy_is_critical(TIKU_PROCESS_CURRENT()) &&              \
            tiku_energy_mv() < (pause_mv)) {                                 \
            tiku_energy_wait_register(TIKU_PROCESS_CURRENT(), (resume_mv));  \
            TIKU_PROCESS_WAIT_EVENT_UNTIL(                                   \
                tiku_energy_is_critical(TIKU_PROCESS_CURRENT()) ||           \
                tiku_energy_mv() >= (resume_mv));                            \
            tiku_energy_wait_unregister(TIKU_PROCESS_CURRENT());             \
        }                                                                    \
    } while (0)                                 

/* Function returning the supply voltage in mV. */
typedef uint16_t (*tiku_energy_source_t)(void);

/* Set the voltage source (ADC, fake, ...) */
void tiku_energy_set_source(tiku_energy_source_t source);

/* Current voltage in mV */
uint16_t tiku_energy_mv(void);

/* Register a paused process waiting for at least min_mv  */
void tiku_energy_wait_register(struct tiku_process *proc, uint16_t min_mv);

void tiku_energy_wait_unregister(struct tiku_process *proc);

/* Check current voltage and wake any paused processes whose threshold is met.  */
void tiku_energy_watcher_poll(void);

/* Clear all registered waiters (useful for host tests) */
void tiku_energy_watcher_reset(void);

/* Register a process as critical: it will never be paused for low energy. Returns 1 if successful, 0 if not. */
uint8_t tiku_energy_critical_register(struct tiku_process *proc);

/* Unregister a process as critical */
/* ** Callers should unregister before exiting ** */
void tiku_energy_critical_unregister(struct tiku_process *proc);

/* Check if a process is critical. returns 1 if critical, returns 0 if not */
uint8_t tiku_energy_is_critical(const struct tiku_process *proc);

/* Clear all critically registered processes (useful for host tests) */
void tiku_energy_critical_reset(void);

#endif
