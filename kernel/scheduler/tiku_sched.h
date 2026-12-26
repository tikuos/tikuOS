/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sched.h - scheduler interface.
 *
 * Coordinates process dispatch, timer expiration and low-power idle.  The main
 * loop lives here: boot calls tiku_sched_init(), and main.c ends in
 * tiku_sched_loop().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_SCHED_H_
#define TIKU_SCHED_H_

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "../process/tiku_process.h"
#include "../timers/tiku_timer.h"

/*---------------------------------------------------------------------------*/
/* CONSTANTS AND MACROS                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Scheduler is running normally */
#define TIKU_SCHED_RUNNING      0

/** @brief Scheduler has been asked to stop */
#define TIKU_SCHED_STOPPED      1

/*---------------------------------------------------------------------------*/
/* TYPE DEFINITIONS                                                          */
/*---------------------------------------------------------------------------*/

/**
 * @typedef tiku_sched_idle_hook_t
 * @brief Optional hook called when the scheduler has no pending work.
 *
 * Called when no event is queued, no timer is due and no worker thread is
 * ready; after tiku_sched_set_idle_tick_wakes(0), also no timer may be armed
 * nor reclaim work pending.  It returns, and the scheduler re-checks for work.
 *
 * @note The scheduler calls it inside an atomic section, interrupts masked.
 * @note Immediate IPC readiness also prevents idle when IPC is enabled.
 */
typedef void (*tiku_sched_idle_hook_t)(void);

/*---------------------------------------------------------------------------*/
/* FUNCTION PROTOTYPES                                                       */
/*---------------------------------------------------------------------------*/

/**
 * @brief Initialize the scheduler and all managed subsystems
 *
 * Initializes the process system, the hardware timer and the software timer
 * subsystem, and makes the port's TIKU_CPU_IDLE_LIGHT entry, if it has one,
 * the idle hook.
 *
 * @note Call once at startup, after clock init.
 */
void tiku_sched_init(void);

/**
 * @brief Start a process through the scheduler
 *
 * Calls tiku_process_start() after a SCHED_PRINTF trace.
 *
 * @param p    Process to start
 * @param data Data passed with the INIT event
 */
void tiku_sched_start(struct tiku_process *p, tiku_event_data_t data);

/**
 * @brief Run one scheduler iteration
 *
 * Runs enabled memory-reclaim and bounded IPC progress, then the workers'
 * queued calls into the kernel (tiku_thread_call_service()), then dispatches
 * one event from the process event queue (tiku_process_run()).
 *
 * @return 1 if a worker's call ran or an event was dequeued, a stale one
 *         dropped included; 0 if neither
 */
uint8_t tiku_sched_run_once(void);

#if TIKU_IPC_ENABLE
/**
 * @brief Service reclaim/IPC, dispatch others and restore the caller context.
 *
 * The excluded process is not reentered. Workers' queued calls into the
 * kernel run first (tiku_process_run_except()). Reclaim keeps its current-process
 * guard. IPC rejects recursive pumping while a backend is being serviced.
 */
uint8_t tiku_sched_run_once_except(const struct tiku_process *skip);
#else
#define tiku_sched_run_once_except(skip) tiku_process_run_except(skip)
#endif

/**
 * @brief Run the main scheduler loop until tiku_sched_stop().
 *
 * Starts the autostart processes (with TIKU_AUTOSTART_ENABLE), enables
 * interrupts and arms the hang detector, then dispatches events; when none is
 * pending it hands the CPU to a ready worker thread or calls the idle hook.
 */
void tiku_sched_loop(void);

/**
 * @brief Stop the scheduler loop
 *
 * Sets a flag that causes tiku_sched_loop() to return on its next
 * iteration.
 */
void tiku_sched_stop(void);

/**
 * @brief Check if there is pending work.
 *
 * Non-zero when the event queue is non-empty, a software timer is due, or a
 * worker's call into the kernel is queued.  A timer armed for a future
 * deadline is not pending work: the tick ISR wakes the CPU when it arrives.
 *
 * @return 1 when there is work, 0 otherwise
 */
uint8_t tiku_sched_has_pending(void);

/**
 * @brief Register an idle hook
 *
 * The scheduler calls it when it idles, as tiku_sched_idle_hook_t states;
 * typically it enters a platform-specific low-power mode.
 *
 * @param hook Function to call when idle (NULL to clear)
 * @note tiku_sched_init() replaces a hook set before it with the port's
 *       TIKU_CPU_IDLE_LIGHT entry.
 */
void tiku_sched_set_idle_hook(tiku_sched_idle_hook_t hook);

/**
 * @brief Get the idle hook the scheduler calls.
 *
 * @return The hook, whoever installed it, or NULL when none is set
 */
tiku_sched_idle_hook_t tiku_sched_get_idle_hook(void);

/**
 * @brief Declare whether the current idle mode is woken by the tick.
 *
 * Non-zero (the default) lets the scheduler idle while timers are armed, since
 * the tick wakes the CPU.  Zero for a mode whose wake sources exclude the tick,
 * where sleeping would miss the deadline forever.
 *
 * @param wakes Non-zero if the tick wakes the registered idle mode
 */
void tiku_sched_set_idle_tick_wakes(uint8_t wakes);

/**
 * @brief Return the number of times the scheduler entered idle, modulo
 *        65536.
 */
uint16_t tiku_sched_idle_count(void);

/**
 * @brief The tick hook: poll the timer process when a timer exists, and wake
 *        the kernel thread.
 *
 * The arch tick ISRs call it, but for MSP430's and ESP32-C6's, which poll the
 * timer process directly.  Another ISR with work for a process posts it an
 * event.
 *
 * @note Tick ISR context.
 */
void tiku_sched_notify(void);

#endif /* TIKU_SCHED_H_ */
