/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread.h - opt-in preemptive worker threads (not on MSP430, STM32N6).
 *
 * Thread 0 is the cooperative kernel; workers are statically declared,
 * preemptible compute threads that run when it has nothing to dispatch or on
 * an additional core.  A worker may compute, post events and wait on a queue.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_THREAD_H_
#define TIKU_THREAD_H_

#include <stdint.h>
#include <stddef.h>
#include <hal/tiku_cpu_cores.h>

/*---------------------------------------------------------------------------*/
/* CONFIGURATION                                                             */
/*---------------------------------------------------------------------------*/

/** @brief Maximum worker threads (thread 0, the kernel, is separate). */
#ifndef TIKU_THREADS_MAX
#define TIKU_THREADS_MAX        4
#endif
#if TIKU_THREADS_MAX < 1 || TIKU_THREADS_MAX > 31
#error "TIKU_THREADS_MAX must be between 1 and 31"
#endif

/**
 * @brief Minimum worker stack size in bytes: the switch frame plus headroom.
 *
 * On Cortex-M a switch with live FP state saves 51 words (204 bytes): the
 * 26-word extended hardware frame, then r4-r11, EXC_RETURN and S16-S31.
 */
#ifndef TIKU_THREAD_STACK_MIN
#define TIKU_THREAD_STACK_MIN   512u
#endif

/*---------------------------------------------------------------------------*/
/* TYPES                                                                     */
/*---------------------------------------------------------------------------*/

struct tiku_process;

/** @brief Worker thread states. */
typedef enum {
    TIKU_THREAD_UNUSED  = 0,   /**< Slot never started                    */
    TIKU_THREAD_READY   = 1,   /**< Runnable, waiting for the CPU         */
    TIKU_THREAD_RUNNING = 2,   /**< On the CPU, or exiting                */
    TIKU_THREAD_DONE    = 3,   /**< Exited: may be joined and forgotten   */
    TIKU_THREAD_BLOCKED = 4    /**< In tiku_thread_wait(): off the CPU    */
} tiku_thread_state_t;

/**
 * @brief Thread control block.
 *
 * Statically allocated via TIKU_THREAD().  sp holds the saved stack pointer
 * while the thread is off the CPU; cycles accumulates CPU cycles across every
 * occupancy, and budget is the enforced ceiling plus one (0 = none).
 */
typedef struct tiku_thread {
    uint32_t            *sp;          /**< Saved stack pointer (off-CPU)  */
    uint32_t            *stack_base;  /**< Lowest address (canary here)   */
    size_t               stack_size;  /**< Bytes                          */
    void               (*entry)(void *);
    void                *arg;
    volatile tiku_thread_state_t state;
    const char          *name;
    unsigned long long   cycles;      /**< CPU cycles consumed (total)    */
    unsigned long long   budget;      /**< Ceiling + 1; 0 = unlimited     */
    uint16_t             switches;    /**< Times scheduled onto the CPU   */
    uint8_t              slot;        /**< Index in the scheduler's table */
    uint8_t              timed;       /**< A wait with a deadline         */
    unsigned long        wake_at;     /**< That deadline, in clock ticks  */
    struct tiku_process *waiter;      /**< Polled when the worker exits   */
#if TIKU_CPU_CORES > 1
    uint8_t              pinned;      /**< Runs on the kernel core only   */
#endif
} tiku_thread_t;

/*---------------------------------------------------------------------------*/
/* DECLARATION MACRO                                                         */
/*---------------------------------------------------------------------------*/

/**
 * @def TIKU_THREAD(name, stack_bytes)
 * @brief Statically declare a worker thread and its stack.
 *
 * The stack has @p stack_bytes / 4 words, aligned to at least eight bytes.
 * TIKU_THREAD_STACK_ATTR selects a port's stack section and stronger alignment.
 * Start the thread with tiku_thread_start(&name, entry, arg).
 */
#ifndef TIKU_THREAD_STACK_ATTR
#define TIKU_THREAD_STACK_ATTR
#endif
#define TIKU_THREAD(name, stack_bytes)                                       \
    static uint32_t name##_stack[(stack_bytes) / 4u]                         \
        __attribute__((aligned(8))) TIKU_THREAD_STACK_ATTR;                  \
    tiku_thread_t name = {                                                   \
        NULL, name##_stack, (stack_bytes), NULL, NULL,                       \
        TIKU_THREAD_UNUSED, #name, 0, 0, 0                                   \
    }

/*---------------------------------------------------------------------------*/
/* WORKER API                                                                */
/*---------------------------------------------------------------------------*/

/**
 * @brief Start a worker thread.
 *
 * The first call performs the one-time bring-up; on Cortex-M the kernel
 * context migrates from MSP to PSP on the same stack, MSP re-points at a
 * dedicated ISR stack, and PendSV drops to the lowest priority.
 *
 * @param t      Thread declared with TIKU_THREAD()
 * @param entry  Worker body; returning is equivalent to tiku_thread_exit()
 * @param arg    Passed to @p entry
 * @return 0 on success, -1 (bad args / stack too small / slots full /
 *         started and not done, a blocked worker included)
 * @note Kernel thread only.
 */
int tiku_thread_start(tiku_thread_t *t, void (*entry)(void *), void *arg);

/** @brief Voluntarily give up the CPU (worker context). */
void tiku_thread_yield(void);

/*---------------------------------------------------------------------------*/
/* CORES                                                                     */
/*---------------------------------------------------------------------------*/

/*
 * A worker is free: while an additional core is online it runs there, and
 * core 0 runs only the kernel and pinned workers.  With core 0 alone online,
 * every worker runs on it.  A worker changes core only while off the CPU.
 */

#if TIKU_CPU_CORES > 1

/**
 * @brief Keep @p t on the kernel core, for a worker that shares state with
 *        interrupt handlers under a local interrupt mask.
 * @note Before tiku_thread_start(); the pin outlasts the worker's exit.
 */
void tiku_thread_pin_kernel(tiku_thread_t *t);

/** @brief Cores taking workers now: core 0 and the online cores after it. */
uint8_t tiku_thread_cores_online(void);

/** @brief The count tiku_thread_cores_set_online() last set (all cores until
 *         then); the cores reach it once the first worker has started. */
uint8_t tiku_thread_cores_chosen(void);

/** @brief 1 while @p core runs a worker or one is ready that may run there;
 *         0 while nothing waits for it. */
int tiku_thread_core_busy(uint8_t core);

/** @brief What a core does now. */
typedef enum {
    TIKU_THREAD_CORE_OFF  = 0,   /**< Offline: stopped or never started  */
    TIKU_THREAD_CORE_IDLE = 1,   /**< Online, in its idle loop or kernel */
    TIKU_THREAD_CORE_RUN  = 2    /**< Online, running a worker           */
} tiku_thread_core_state_t;

/** @brief @p core's state; OFF for a core that does not exist. */
tiku_thread_core_state_t tiku_thread_core_state(uint8_t core);

/** @brief Cycles @p core has spent running workers, as their switches
 *         charged them. */
unsigned long long tiku_thread_core_cycles(uint8_t core);

/** @brief The core running @p t, or -1 while it is off every core. */
int tiku_thread_core_of(const tiku_thread_t *t);

/**
 * @brief Take the online count saved by tiku_thread_online_save(), if a
 *        whole one was, as the count the first worker start brings online.
 * @note At boot, before the first tiku_thread_start(); builds that keep
 *       durable data only (kernel/threads/tiku_thread_online.c).
 */
void tiku_thread_online_boot(void);

/**
 * @brief tiku_thread_cores_set_online(@p n), then keep @p n for the next boot.
 * @return 0, or -1 when the count is refused or not saved
 * @note Kernel thread only.
 */
int tiku_thread_online_save(uint8_t n);

/**
 * @brief Take cores 0 to @p n - 1 into use and stop the rest.
 *
 * Before the first tiku_thread_start() this sets how many cores it starts.
 * A core going offline has handed its worker back and stopped on return.
 *
 * @return 0, or -1 for @p n outside 1..TIKU_CPU_CORES or a core that did not
 *         start (the cores before it stay online)
 * @note Kernel thread only.
 */
int tiku_thread_cores_set_online(uint8_t n);

#else

/* One core: no pin, one core online. */
static inline void tiku_thread_pin_kernel(tiku_thread_t *t) { (void)t; }
static inline uint8_t tiku_thread_cores_online(void) { return 1u; }
static inline int tiku_thread_cores_set_online(uint8_t n)
{
    return n == 1u ? 0 : -1;
}

#endif

/**
 * @brief Terminate the calling worker. Never returns.
 * @note On ports with TIKU_THREAD_RECLAIM_ON_EXIT, the kernel releases
 *       worker-owned newlib state before joiners can observe DONE.
 */
void tiku_thread_exit(void);

/**
 * @brief Forget a finished worker: its slot empties, so its control block and
 *        stack may be freed or reused.
 * @return 0, or -1 while @p t has not finished
 * @note Forget a worker before its memory goes away.
 */
int tiku_thread_forget(tiku_thread_t *t);

/**
 * @brief Wait until @p t exits (kernel-thread context).
 *
 * Loops in the kernel thread, handing the CPU to ready workers, and
 * dispatches no events meanwhile.  TIKU_WAIT_WORKER() waits for a worker
 * without stopping the kernel.
 *
 * @return 0 when joined, -1 if @p t was never started
 */
int tiku_thread_join(tiku_thread_t *t);

/*---------------------------------------------------------------------------*/
/* WAIT QUEUES                                                               */
/*---------------------------------------------------------------------------*/

/** @brief Bitmask covering every worker slot and the kernel thread. */
#if TIKU_THREADS_MAX > 7
typedef uint32_t tiku_waitq_mask_t;
/** @brief The kernel thread's bit in tiku_waitq_t.waiters. */
#define TIKU_WAITQ_KERNEL   (1u << 31)
#else
typedef uint8_t tiku_waitq_mask_t;
/** @brief The kernel thread's bit in tiku_waitq_t.waiters. */
#define TIKU_WAITQ_KERNEL   0x80u
#endif

/**
 * @brief Who is blocked on one object: a bit per worker slot, and
 *        TIKU_WAITQ_KERNEL for the kernel thread.  Zero-initialised is empty.
 */
typedef struct {
    volatile tiku_waitq_mask_t waiters;
} tiku_waitq_t;

/**
 * @brief Block the caller on @p q until a wake, or for @p ticks (0: no limit).
 *
 * The kernel thread also returns on any event post.  A worker sleeps off the
 * CPU; the kernel hands the CPU to ready workers, else idles in the CPU's
 * wait.
 *
 * @return 0 once the deadline passed, 1 otherwise
 * @note Call inside exactly one tiku_atomic_enter(), with the condition just
 *       found false, and test it again on return.
 */
int tiku_thread_wait(tiku_waitq_t *q, unsigned long ticks);

/**
 * @brief Wake one waiter: the lowest worker slot first, then the kernel.
 *        Callable from an ISR.
 */
void tiku_thread_wake_one(tiku_waitq_t *q);

/** @brief Wake every waiter.  Callable from an ISR. */
void tiku_thread_wake_all(tiku_waitq_t *q);

/*---------------------------------------------------------------------------*/
/* LOCKS                                                                     */
/*---------------------------------------------------------------------------*/

/**
 * @brief A lock held by the kernel thread or one worker, which may take it
 *        again while holding it.  Zero-initialised is free.
 */
typedef struct {
    tiku_waitq_t waiters;             /**< Callers waiting for it */
    volatile tiku_waitq_mask_t holder;/**< Holder's wait-queue bit; 0 when free */
    uint8_t depth;                    /**< Takes the holder has not given back */
} tiku_thread_lock_t;

/**
 * @brief Take @p l, waiting while another caller holds it.
 *
 * A worker waits off the CPU.  The kernel thread waits as tiku_thread_wait()
 * does, so a preempted worker that holds @p l runs on and gives it back.
 *
 * @note Not from an ISR or inside an atomic section.  Hold @p l only over
 *       work that does not wait, and take it at most 255 times at once.
 */
void tiku_thread_lock(tiku_thread_lock_t *l);

/**
 * @brief Give back one take of @p l; the last one wakes every waiter.
 * @return 0, or -1 when the caller does not hold @p l
 */
int tiku_thread_unlock(tiku_thread_lock_t *l);

/*---------------------------------------------------------------------------*/
/* CALLS INTO THE KERNEL                                                     */
/*---------------------------------------------------------------------------*/

/**
 * @brief Run @p fn(@p arg) on the kernel thread and return its result.
 *
 * A worker's call waits while the kernel thread runs @p fn; on the kernel
 * thread @p fn runs at once.  The queue holds a call per worker at most.
 *
 * @param fn  Kernel work: it must not wait, yield or call this again from
 *            a worker's stack
 * @param arg Passed to @p fn; it stays the waiting worker's
 * @return @p fn's result; -1 for a NULL @p fn
 * @note @p fn runs with no current process from the scheduler's loop, and with
 *       the dispatched process as the current one inside a dispatch that joins
 *       a worker or calls tiku_process_run_except().
 * @note The thread API cannot stop a waiting worker, so a queued call always
 *       runs and its worker always resumes.
 */
int tiku_thread_call(int (*fn)(void *arg), void *arg);

/**
 * @brief Run the worker calls queued at entry, oldest first, and wake the
 *        workers that made them.  A call queued while they run stays for
 *        the next service.  tiku_sched_run_once() and
 *        tiku_process_run_except() call it once before each event they
 *        dispatch; tiku_thread_join() calls it until none is queued.
 * @return 1 when a call ran, 0 when none was queued
 * @note Kernel thread only.
 */
uint8_t tiku_thread_call_service(void);

/** @brief Non-zero while a worker's call waits for the kernel thread. */
int tiku_thread_call_pending(void);

/*---------------------------------------------------------------------------*/
/* INTROSPECTION                                                             */
/*---------------------------------------------------------------------------*/

/**
 * @brief Total cycles @p t has consumed on the CPU (DWT, or the port's cycle
 *        counter); NULL reads the kernel thread's share.
 */
unsigned long long tiku_thread_cycles(const tiku_thread_t *t);

/** @brief Times @p t was scheduled onto the CPU. */
uint16_t tiku_thread_switches(const tiku_thread_t *t);

/**
 * @brief Non-zero if a worker is READY, within its budget and may run on the
 *        calling core.  First makes READY every blocked worker whose wait
 *        deadline has passed.
 */
int tiku_thread_worker_ready(void);

/** @brief The worker on the CPU, or NULL in the kernel thread (an ISR sees
 *         whoever it interrupted). */
tiku_thread_t *tiku_thread_self(void);

/**
 * @brief The nearest deadline a blocked worker waits for, so a tickless idle
 *        does not sleep past it.  @return 1 with @p at set, 0 when none waits
 */
int tiku_thread_next_deadline(unsigned long *at);

/** @brief Count of stack-canary violations detected at switch time. */
uint16_t tiku_thread_canary_faults(void);

/** @brief Non-zero in kernel/boot context, zero in a worker (any context). */
int tiku_thread_in_kernel(void);

/**
 * @brief Sample a READY worker during a kernel dispatch.
 *
 * @param out Up to @p capacity addresses: PC, return address, then code
 *        candidates from the next @p scan_words stack words.
 * @return Address count, or zero if the worker or port cannot be sampled.
 */
size_t tiku_thread_sample(const tiku_thread_t *worker, uintptr_t *out,
                          size_t capacity, size_t scan_words);

/** @brief Port hook to decode a saved frame within @p bytes of stack. */
size_t tiku_thread_arch_sample(const uint32_t *frame, size_t bytes,
                               uintptr_t *out, size_t capacity, size_t scan_words);

/**
 * @brief Number of worker slots to iterate (TIKU_THREADS_MAX); an empty one
 *        reads NULL from tiku_thread_get().
 */
uint8_t tiku_thread_count(void);

/** @brief The i-th registered worker (0..count-1), or NULL. */
tiku_thread_t *tiku_thread_get(uint8_t i);

/** @brief Current state of @p t (READY / RUNNING / DONE / ...); NULL reads
 *         DONE. */
tiku_thread_state_t tiku_thread_state(const tiku_thread_t *t);

/** @brief Non-zero once @p t has finished, and for a worker never started. */
int tiku_thread_is_done(const tiku_thread_t *t);

/**
 * @brief The condition TIKU_WAIT_WORKER() tests: non-zero once @p t is done;
 *        until then @p p is the process polled when @p t exits.
 * @note One waiter per worker: the latest call names the process polled.
 */
int tiku_thread_await(tiku_thread_t *t, struct tiku_process *p);

/**
 * @brief Park the calling process until worker @p t finishes.
 *
 * Blocks only while @p t is unfinished; the worker's exit polls the process,
 * so it resumes with no other event.
 *
 * @note Only in a TIKU_PROCESS_THREAD body: it expands to PT_WAIT_UNTIL on
 *       process_pt, which a function called from the body cannot use.
 */
#define TIKU_WAIT_WORKER(t) \
    PT_WAIT_UNTIL(process_pt, tiku_thread_await((t), TIKU_THIS()))

/*---------------------------------------------------------------------------*/
/* CYCLE BUDGET                                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief Grant @p t @p cycles of CPU run-time starting now.
 *
 * Sets a cumulative ceiling at already-consumed plus @p cycles, parking the
 * worker when it is reached until a refill.  Enforcement is at switch
 * boundaries, so a worker overruns by at most one tenure.  Granting 0 parks it.
 */
void tiku_thread_budget_grant(tiku_thread_t *t, unsigned long long cycles);

/**
 * @brief Add @p cycles to @p t's ceiling (refill / periodic top-up).
 *
 * Raises the ceiling by @p cycles, which lets an exhausted worker run again
 * once the ceiling passes the cycles it has used.  Does nothing to an
 * unlimited worker (budget 0); tiku_thread_budget_grant() starts enforcement.
 */
void tiku_thread_budget_refill(tiku_thread_t *t, unsigned long long cycles);

/** @brief Clear @p t's budget: unlimited, never parked for cycles (default). */
void tiku_thread_budget_unlimited(tiku_thread_t *t);

/** @brief Cycles @p t may still run before exhaustion (~0 if unlimited). */
unsigned long long tiku_thread_budget_remaining(const tiku_thread_t *t);

/** @brief Non-zero if @p t is budgeted and has spent its allowance. */
int tiku_thread_budget_exhausted(const tiku_thread_t *t);

/*---------------------------------------------------------------------------*/
/* KERNEL HOOKS                                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief Kernel thread yields the CPU to the ready workers.
 *
 * Called with interrupts masked (the scheduler's idle branch, join, the
 * kernel's wait).  Marks thread 0 not ready, rotates the worker cursor and
 * pends the switch, which fires when the atomic section exits.
 *
 * @note The kernel thread resumes after tiku_thread_kernel_wake().
 */
void tiku_thread_kernel_block(void);

/**
 * @brief Make the kernel thread runnable again (absolute priority).
 *
 * Callable from an ISR.  Each successful post, each poll and each tick call
 * it, so any event preempts workers back to the kernel at the next unmasked
 * instant.  Does nothing before threading has started.
 * @note From an additional core it signals core 0 every time.
 */
void tiku_thread_kernel_wake(void);

#if TIKU_CPU_CORES > 1
/**
 * @brief The tick's share for the additional cores: makes due waits runnable
 *        and signals each core running a worker, whose switch charges it,
 *        enforces its budget and moves its turn on.
 * @note Core 0's tick ISR (tiku_sched_notify()).
 */
void tiku_thread_tick(void);
#else
/* One core: the kernel's wake time-slices the workers. */
static inline void tiku_thread_tick(void) { }
#endif

#endif /* TIKU_THREAD_H_ */
