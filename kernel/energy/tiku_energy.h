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

/*---------------------------------------------------------------------------*/
/* CONSTANTS                                                                 */
/*---------------------------------------------------------------------------*/

/** @brief What tiku_energy_mv() returns with no source set: the highest
 *         reading, so no process pauses. */
#define TIKU_ENERGY_MV_UNKNOWN  0xFFFFu

/** @brief Clock ticks between voltage readings while a process is paused: a
 *         constant of 1 or more, which the build checks. */
#ifndef TIKU_ENERGY_CHECK_TICKS
#define TIKU_ENERGY_CHECK_TICKS TIKU_CLOCK_SECOND
#endif

/** @brief Processes that can be critical at one time. */
#define TIKU_ENERGY_MAX_CRITICAL 8

/*---------------------------------------------------------------------------*/
/* VOLTAGE SOURCE                                                            */
/*---------------------------------------------------------------------------*/

/** @brief Returns the supply voltage in mV. */
typedef uint16_t (*tiku_energy_source_t)(void);

/**
 * @brief Set the function that reads the supply voltage.
 * @param source  The reader, or NULL for none
 */
void tiku_energy_set_source(tiku_energy_source_t source);

/**
 * @brief Read the supply voltage.
 * @return The source's reading in mV; TIKU_ENERGY_MV_UNKNOWN with none set
 */
uint16_t tiku_energy_mv(void);

/*---------------------------------------------------------------------------*/
/* WAITING                                                                   */
/*---------------------------------------------------------------------------*/

/**
 * @brief Inside a process: when the voltage is below @p pause_mv, wait until
 *        it reaches @p resume_mv.
 *
 * The voltage is read each TIKU_ENERGY_CHECK_TICKS and at each event the
 * process receives.  The timer behind the readings keeps the CPU out of an
 * idle mode the tick does not wake.
 */
#define TIKU_PROCESS_WAIT_ENERGY(pause_mv, resume_mv)                        \
    do {                                                                     \
        if (!tiku_energy_is_critical(TIKU_PROCESS_CURRENT()) &&              \
            tiku_energy_mv() < (pause_mv)) {                                 \
            tiku_energy_wait_register(TIKU_PROCESS_CURRENT(), (resume_mv));  \
            TIKU_PROCESS_WAIT_EVENT_UNTIL(                                   \
                tiku_energy_wait_over(TIKU_PROCESS_CURRENT(), (resume_mv))); \
        }                                                                    \
    } while (0)

/**
 * @brief Register @p proc as paused until the voltage reaches @p min_mv.
 *
 * The timer polls the process once a reading reaches @p min_mv.  A NULL or
 * critical @p proc is ignored.
 */
void tiku_energy_wait_register(struct tiku_process *proc, uint16_t min_mv);

/** @brief End @p proc's wait; the readings stop when no other process waits. */
void tiku_energy_wait_unregister(struct tiku_process *proc);

/**
 * @brief Read the voltage and end @p proc's wait if it reached @p min_mv.
 *
 * @return 1 when the wait is over or @p proc is critical, 0 when it goes on
 */
uint8_t tiku_energy_wait_over(struct tiku_process *proc, uint16_t min_mv);

/** @brief Read the voltage once and poll the paused processes that may
 *         resume. */
void tiku_energy_watcher_poll(void);

/** @brief End the wait of each process on the process list and stop the
 *         readings; for host tests. */
void tiku_energy_watcher_reset(void);

/*---------------------------------------------------------------------------*/
/* CRITICAL PROCESSES                                                        */
/*---------------------------------------------------------------------------*/

/**
 * @brief Make @p proc critical: it does not pause for a low voltage.
 *
 * A process paused in TIKU_PROCESS_WAIT_ENERGY() is polled, and resumes.
 *
 * @return 1 when @p proc is critical, 0 for NULL or a full table
 */
uint8_t tiku_energy_critical_register(struct tiku_process *proc);

/**
 * @brief Make @p proc no longer critical.
 *
 * @note An exit leaves the process critical: call this before it exits.
 */
void tiku_energy_critical_unregister(struct tiku_process *proc);

/**
 * @brief Whether @p proc is critical.
 * @return 1 when it is, 0 when it is not or @p proc is NULL
 */
uint8_t tiku_energy_is_critical(const struct tiku_process *proc);

/** @brief Make no process critical; for host tests. */
void tiku_energy_critical_reset(void);

#endif /* TIKU_ENERGY_H_ */
