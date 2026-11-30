/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread.c - preemptive worker threads: portable core.
 *
 * Policy only; the switch exception, frame layout and cycle counter live in
 * the arch backend.  Thread 0 (the kernel) has absolute priority, workers
 * round-robin what it leaves, and with no runnable worker the kernel runs.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_thread.h"
#if defined(PLATFORM_ESP32C61)
#include <arch/esp32c61/tiku_crt_early.h>
#elif defined(PLATFORM_ESP32C5)
#include <arch/esp32c5/tiku_thread_arch.h>
#elif defined(PLATFORM_ESP32P4)
#include <arch/esp32p4/tiku_thread_arch.h>
#elif defined(PLATFORM_ESP32S31)
#include <arch/esp32s31/tiku_runtime_arch.h>
#endif
#include <hal/tiku_cpu.h>            /* tiku_atomic_enter/exit */
#include <kernel/timers/tiku_clock.h>  /* wait deadlines */
#include <kernel/process/tiku_process.h>  /* an exit polls its waiter */

/*---------------------------------------------------------------------------*/
/* ARCH BACKEND INTERFACE                                                    */
/*---------------------------------------------------------------------------*/

/* Each port defines these in its arch/<family>/tiku_thread_arch.c. */

/** One-time bring-up (on Cortex-M: ISR stack, MSP->PSP migration, PendSV
 *  priority, cycle counter).  Runs in kernel (thread) context. */
extern void      tiku_thread_arch_boot(void);
/** Pend the context-switch exception (callable from an ISR, idempotent). */
extern void      tiku_thread_arch_pend(void);
/** Free-running CPU cycle counter (wraps; deltas are what matter). */
extern uint32_t  tiku_thread_arch_cycles(void);
/** Build a worker's initial exception frame; returns the initial sp. */
extern uint32_t *tiku_thread_arch_frame_init(uint32_t *stack_top,
                                             void (*entry)(void *),
                                             void *arg,
                                             void (*exit_fn)(void));

/*---------------------------------------------------------------------------*/
/* MODULE STATE                                                              */
/*---------------------------------------------------------------------------*/

/** @brief Stack-canary magic stamped at every worker's stack base. */
#define THREAD_CANARY  0xC0FFEE55u

/** @brief Registered workers (slot order = round-robin order). */
static tiku_thread_t *s_threads[TIKU_THREADS_MAX];

/** @brief Currently running worker, or NULL when thread 0 (kernel)
 *  owns the CPU.  Written only inside tiku_thread_switch(). */
static tiku_thread_t * volatile s_current;

/** @brief Kernel thread runnable?  Cleared by kernel_block, set by
 *  kernel_wake (any event post).  volatile: ISRs write it. */
static volatile uint8_t s_kernel_ready = 1;

/** @brief Round-robin cursor: the slot of the worker picked last.  A kernel
 *  hand-off or a yield moves it one on, so the search starts after it. */
static uint8_t s_rr;

/** @brief One-time arch bring-up done (first tiku_thread_start). */
static uint8_t s_started;

/** @brief Kernel thread's saved sp while a worker runs. */
static uint32_t *s_kernel_sp;

/** @brief Kernel thread cycle account (thread 0's share). */
static unsigned long long s_kernel_cycles;

/** @brief Cycle-counter snapshot at the last switch (start of tenure). */
static uint32_t s_tenure_start;

/** @brief Stack-canary violations seen at switch time. */
static volatile uint16_t s_canary_faults;

/**
 * @brief Is worker @p t eligible for the CPU right now?
 *
 * READY and below its cycle ceiling, budget - 1; a budget of 0 is unlimited.
 * The switcher's pick loop and tiku_thread_worker_ready() both use it.
 */
static int worker_runnable(const tiku_thread_t *t)
{
    return t != (const tiku_thread_t *)0 &&
           t->state == TIKU_THREAD_READY &&
           (t->budget == 0ull || t->cycles < t->budget - 1ull);
}

/**
 * @brief Make runnable every worker whose wait deadline has come.  Its bit
 *        stays in the queue: that is how the wait tells a timeout.  Called
 *        from the switch and from the kernel's ready check, so a deadline is
 *        seen even while no switch happens.
 */
static void wake_due(void)
{
    uint8_t i;

    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        tiku_thread_t *t = s_threads[i];

        if (t != (tiku_thread_t *)0 && t->state == TIKU_THREAD_BLOCKED &&
            t->timed && !TIKU_CLOCK_LT(tiku_clock_time(), t->wake_at)) {
            t->state = TIKU_THREAD_READY;
        }
    }
}

/*---------------------------------------------------------------------------*/
/* THE SWITCH                                                                */
/*---------------------------------------------------------------------------*/

int tiku_thread_in_kernel(void)
{
    return !s_started || s_current == (tiku_thread_t *)0;
}

/**
 * @brief Context-switch core: park the outgoing context, pick the next one.
 *
 * Charges elapsed cycles to whoever ran, saves @p old_sp and checks the
 * outgoing stack canary.  Picks the kernel if runnable, else the next READY
 * in-budget worker from the round-robin cursor, else the kernel again.
 *
 * @param old_sp  Stack pointer of the context being switched out.
 * @return The stack pointer of the context to switch in.
 * @note Called only from the switch exception tiku_thread_arch_pend() pends:
 *       PendSV, at the lowest priority, on Cortex-M; a software interrupt on
 *       the RISC-V ports.
 */
uint32_t *tiku_thread_switch(uint32_t *old_sp)
{
    uint32_t now = tiku_thread_arch_cycles();
    unsigned long long tenure = (uint32_t)(now - s_tenure_start);
    tiku_thread_t *next = (tiku_thread_t *)0;
    uint8_t i;

    /* Account + park the outgoing context. */
    if (s_current == (tiku_thread_t *)0) {
        s_kernel_cycles += tenure;
        s_kernel_sp = old_sp;
    } else {
        s_current->cycles += tenure;
        s_current->sp = old_sp;
        if (s_current->state == TIKU_THREAD_RUNNING) {
            s_current->state = TIKU_THREAD_READY;
        }
        if (s_current->stack_base[0] != THREAD_CANARY) {
            s_canary_faults++;
        }
    }

    wake_due();

    /* Pick the incoming context: the next READY, in-budget worker from
     * the round-robin cursor, which then holds its slot.  An exhausted
     * worker is skipped here, so it loses its turn until a refill raises
     * its ceiling above the cycles it has used. */
    if (!s_kernel_ready) {
        for (i = 0; i < TIKU_THREADS_MAX; i++) {
            uint8_t idx = (uint8_t)((s_rr + i) % TIKU_THREADS_MAX);
            if (worker_runnable(s_threads[idx])) {
                next = s_threads[idx];
                s_rr = idx;
                break;
            }
        }
    }

    s_tenure_start = tiku_thread_arch_cycles();

    if (next == (tiku_thread_t *)0) {
        /* Kernel: by priority, or as the idle-capable fallback. */
        s_current = (tiku_thread_t *)0;
        return s_kernel_sp;
    }

    next->state = TIKU_THREAD_RUNNING;
    next->switches++;
    s_current = next;
    return next->sp;
}

/*---------------------------------------------------------------------------*/
/* WORKER API                                                                */
/*---------------------------------------------------------------------------*/

int tiku_thread_start(tiku_thread_t *t, void (*entry)(void *), void *arg)
{
    uint8_t i;
    int slot = -1;

    if (t == (tiku_thread_t *)0 || entry == (void (*)(void *))0 ||
        t->stack_size < TIKU_THREAD_STACK_MIN ||
        t->state == TIKU_THREAD_READY || t->state == TIKU_THREAD_RUNNING) {
        return -1;
    }

    if (!s_started) {
        tiku_thread_arch_boot();
        s_tenure_start = tiku_thread_arch_cycles();
        s_started = 1;
    }

    tiku_atomic_enter();

    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        if (s_threads[i] == t) { slot = (int)i; break; }   /* restart */
        /* A DONE occupant has given the CPU back for good: its slot
         * is reclaimable (the TCB itself stays valid for join()). */
        if (slot < 0 &&
            (s_threads[i] == (tiku_thread_t *)0 ||
             s_threads[i]->state == TIKU_THREAD_DONE)) {
            slot = (int)i;
        }
    }
    if (slot < 0) {
        tiku_atomic_exit();
        return -1;
    }
    s_threads[slot] = t;

#if defined(PLATFORM_ESP32C61)
    tiku_esp32c61_reent_init((uint8_t)slot);
#elif defined(PLATFORM_ESP32C5)
    tiku_c5_reent_init((uint8_t)slot);
#elif defined(PLATFORM_ESP32P4)
    tiku_p4_reent_init((uint8_t)slot);
#elif defined(PLATFORM_ESP32S31)
    tiku_s31_reent_init((uint8_t)slot);
#endif
    t->slot  = (uint8_t)slot;
    t->timed = 0;
    t->entry = entry;
    t->arg   = arg;
    t->stack_base[0] = THREAD_CANARY;
    t->sp = tiku_thread_arch_frame_init(
        t->stack_base + (t->stack_size / 4u), entry, arg, tiku_thread_exit);
    t->state = TIKU_THREAD_READY;

    tiku_atomic_exit();
    return 0;
}

void tiku_thread_yield(void)
{
    tiku_atomic_enter();
    s_rr = (uint8_t)((s_rr + 1u) % TIKU_THREADS_MAX);
    tiku_atomic_exit();
    tiku_thread_arch_pend();
}

#if TIKU_THREAD_RECLAIM_ON_EXIT
/** @brief Release the exiting worker's newlib state on the kernel stack. */
static int reclaim_worker_libc(void *arg)
{
    tiku_thread_t *worker = arg;
#if defined(PLATFORM_ESP32P4)
    tiku_p4_reent_init(worker->slot);
#elif defined(PLATFORM_ESP32S31)
    tiku_s31_reent_init(worker->slot);
#else
#error "Worker libc retirement requires a port with per-slot newlib state"
#endif
    return 0;
}
#endif

void tiku_thread_exit(void)
{
    tiku_thread_t *self = s_current;

    if (self != (tiku_thread_t *)0) {
#if TIKU_THREAD_RECLAIM_ON_EXIT
        /* The worker retains its slot and heap while the kernel runs cleanup. */
        (void)tiku_thread_call(reclaim_worker_libc, self);
#endif
        /* DONE and the waiter's poll share one section: a switch between
         * them would take this worker off the CPU for good, unpolled. */
        tiku_atomic_enter();
        self->state = TIKU_THREAD_DONE;
        if (self->waiter != (struct tiku_process *)0) {
            tiku_process_poll(self->waiter);
            self->waiter = (struct tiku_process *)0;
        }
        tiku_atomic_exit();
    }
    /* Give the CPU back for good; the kernel (or the next worker)
     * takes over at the pended switch.  Never returns. */
    for (;;) {
        tiku_thread_arch_pend();
    }
}

int tiku_thread_forget(tiku_thread_t *t)
{
    int rc = -1;
    uint8_t i;

    if (t == (tiku_thread_t *)0) {
        return -1;
    }
    tiku_atomic_enter();
    if (t->state == TIKU_THREAD_DONE || t->state == TIKU_THREAD_UNUSED) {
        for (i = 0; i < TIKU_THREADS_MAX; i++) {
            if (s_threads[i] == t) {
                s_threads[i] = (tiku_thread_t *)0;
            }
        }
        rc = 0;
    }
    tiku_atomic_exit();
    return rc;
}

int tiku_thread_join(tiku_thread_t *t)
{
    if (t == (tiku_thread_t *)0 || t->state == TIKU_THREAD_UNUSED) {
        return -1;
    }
    /* Kernel-context wait: repeatedly hand the CPU to the workers.
     * The tick wakes the kernel every tick (tiku_sched_notify()), so
     * this loop re-checks at tick granularity.  A worker waiting on a
     * call is served here: the scheduler's dispatch does not run until
     * this returns. */
    while (t->state != TIKU_THREAD_DONE) {
        (void)tiku_thread_call_service();
        tiku_atomic_enter();
        if (tiku_thread_worker_ready()) {
            tiku_thread_kernel_block();
        }
        tiku_atomic_exit();
        /* A pended switch fires here; the kernel resumes on wake. */
    }
    return 0;
}

/*---------------------------------------------------------------------------*/
/* INTROSPECTION                                                             */
/*---------------------------------------------------------------------------*/

unsigned long long tiku_thread_cycles(const tiku_thread_t *t)
{
    return (t != (const tiku_thread_t *)0) ? t->cycles : s_kernel_cycles;
}

uint16_t tiku_thread_switches(const tiku_thread_t *t)
{
    return (t != (const tiku_thread_t *)0) ? t->switches : 0u;
}

int tiku_thread_worker_ready(void)
{
    uint8_t i;

    tiku_atomic_enter();
    wake_due();
    tiku_atomic_exit();
    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        if (worker_runnable(s_threads[i])) {
            return 1;
        }
    }
    return 0;
}

tiku_thread_t *tiku_thread_self(void)
{
    return s_current;
}

extern size_t tiku_thread_arch_sample(const uint32_t *, size_t, uintptr_t *,
                                      size_t, size_t) __attribute__((weak));

size_t tiku_thread_sample(const tiku_thread_t *worker, uintptr_t *out,
                          size_t capacity, size_t scan_words)
{
    uintptr_t base, frame;
    size_t used;

    /* While the kernel is dispatching, the switcher keeps it on the CPU. */
    if (worker == NULL || out == NULL || capacity == 0 || s_current != NULL ||
        !s_kernel_ready || worker->slot >= TIKU_THREADS_MAX ||
        s_threads[worker->slot] != worker || worker->state != TIKU_THREAD_READY ||
        tiku_thread_arch_sample == NULL) return 0;
    base = (uintptr_t)worker->stack_base;
    frame = (uintptr_t)worker->sp;
    if (base == 0 || frame <= base || frame % sizeof(uint32_t) != 0) return 0;
    used = frame - base;
    if (used >= worker->stack_size) return 0;
    return tiku_thread_arch_sample(worker->sp, worker->stack_size - used,
                                   out, capacity, scan_words);
}

int tiku_thread_next_deadline(unsigned long *at)
{
    tiku_clock_time_t now = tiku_clock_time();
    int found = 0;
    uint8_t i;

    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        tiku_thread_t *t = s_threads[i];

        if (t != (tiku_thread_t *)0 && t->state == TIKU_THREAD_BLOCKED &&
            t->timed) {
            tiku_clock_time_t w = (tiku_clock_time_t)t->wake_at;

            if (!found || TIKU_CLOCK_LT(w, (tiku_clock_time_t)*at)) {
                *at = w;
                found = 1;
            }
        }
    }
    if (found && TIKU_CLOCK_LT((tiku_clock_time_t)*at, now)) {
        *at = now;                      /* already due: no sleep at all */
    }
    return found;
}

uint8_t tiku_thread_count(void)
{
    /* The slot capacity to iterate; tiku_thread_get() returns NULL for an
     * empty slot, so callers skip those. */
    return (uint8_t)TIKU_THREADS_MAX;
}

tiku_thread_t *tiku_thread_get(uint8_t i)
{
    return (i < (uint8_t)TIKU_THREADS_MAX) ? s_threads[i] : (tiku_thread_t *)0;
}

tiku_thread_state_t tiku_thread_state(const tiku_thread_t *t)
{
    return (t != (const tiku_thread_t *)0) ? t->state : TIKU_THREAD_DONE;
}

int tiku_thread_is_done(const tiku_thread_t *t)
{
    /* A NULL/never-started worker reads as done so an await can't hang. */
    return (t == (const tiku_thread_t *)0) || (t->state == TIKU_THREAD_DONE) ||
           (t->state == TIKU_THREAD_UNUSED);
}

int tiku_thread_await(tiku_thread_t *t, struct tiku_process *p)
{
    int done;

    /* This test-and-record and the exit's DONE-and-poll are both masked, so
     * an exit either comes first and reads as done here, or finds the
     * waiter. */
    tiku_atomic_enter();
    done = tiku_thread_is_done(t);
    if (!done) {
        t->waiter = p;
    }
    tiku_atomic_exit();
    return done;
}

/*---------------------------------------------------------------------------*/
/* CYCLE BUDGET                                                              */
/*---------------------------------------------------------------------------*/

/*
 * budget is a 64-bit field the switch reads while picking the next
 * worker, and a two-store update can tear under it, so every update
 * below runs inside the atomic section, which masks the switch
 * exception.  Only the switch writes cycles.
 */

void tiku_thread_budget_grant(tiku_thread_t *t, unsigned long long cycles)
{
    if (t == (tiku_thread_t *)0) {
        return;
    }
    tiku_atomic_enter();
    /* Stored as consumed + allowance + 1, since 0 means unlimited: a
     * never-run worker granted 0 gets a budget of 1, which parks it. */
    t->budget = t->cycles + cycles + 1ull;
    tiku_atomic_exit();
}

void tiku_thread_budget_refill(tiku_thread_t *t, unsigned long long cycles)
{
    if (t == (tiku_thread_t *)0) {
        return;
    }
    tiku_atomic_enter();
    if (t->budget != 0ull) {          /* extend only an enforced budget */
        t->budget += cycles;
    }
    tiku_atomic_exit();
}

void tiku_thread_budget_unlimited(tiku_thread_t *t)
{
    if (t == (tiku_thread_t *)0) {
        return;
    }
    tiku_atomic_enter();
    t->budget = 0ull;
    tiku_atomic_exit();
}

unsigned long long tiku_thread_budget_remaining(const tiku_thread_t *t)
{
    unsigned long long rem;
    if (t == (const tiku_thread_t *)0) {
        return ~0ull;
    }
    tiku_atomic_enter();
    rem = (t->budget == 0ull)
        ? ~0ull
        : ((t->cycles < t->budget - 1ull) ? (t->budget - 1ull - t->cycles)
                                          : 0ull);
    tiku_atomic_exit();
    return rem;
}

int tiku_thread_budget_exhausted(const tiku_thread_t *t)
{
    int ex;
    if (t == (const tiku_thread_t *)0) {
        return 0;
    }
    tiku_atomic_enter();
    ex = (t->budget != 0ull && t->cycles >= t->budget - 1ull);
    tiku_atomic_exit();
    return ex;
}

uint16_t tiku_thread_canary_faults(void)
{
    return s_canary_faults;
}

/*---------------------------------------------------------------------------*/
/* WAIT QUEUES                                                               */
/*---------------------------------------------------------------------------*/

int tiku_thread_wait(tiku_waitq_t *q, unsigned long ticks)
{
    tiku_thread_t *self = s_current;
    tiku_clock_time_t until = (tiku_clock_time_t)(tiku_clock_time() + ticks);
    uint8_t bit = (self == (tiku_thread_t *)0) ? TIKU_WAITQ_KERNEL
                                              : (uint8_t)(1u << self->slot);

    q->waiters |= bit;
    if (self != (tiku_thread_t *)0) {
        /* Off the CPU until a wake clears the bit, or the switcher sees the
         * deadline; the pended switch fires at tiku_atomic_exit() below. */
        self->timed = (uint8_t)(ticks != 0u);
        self->wake_at = until;
        self->state = TIKU_THREAD_BLOCKED;
        tiku_thread_arch_pend();
        tiku_atomic_exit();
        tiku_atomic_enter();
        self->timed = 0;
    } else {
        tiku_cpu_idle_enter_t wfi = tiku_cpu_idle_hook(TIKU_CPU_IDLE_LIGHT);

        /* The kernel has nothing else to run meanwhile: workers get the CPU
         * if any is ready, else the CPU waits for the next interrupt.  Any
         * event post brings it back for the caller to look again. */
        while ((q->waiters & bit) != 0u &&
               (ticks == 0u || TIKU_CLOCK_LT(tiku_clock_time(), until))) {
            if (tiku_thread_worker_ready()) {
                tiku_thread_kernel_block();
            } else if (wfi != (tiku_cpu_idle_enter_t)0) {
                wfi();
            }
            tiku_atomic_exit();
            tiku_atomic_enter();
            if (s_kernel_ready && (q->waiters & bit) != 0u) {
                break;                  /* an event post: let it be seen */
            }
        }
    }
    if ((q->waiters & bit) == 0u) {
        return 1;                       /* woken */
    }
    q->waiters &= (uint8_t)~bit;
    return ticks == 0u || TIKU_CLOCK_LT(tiku_clock_time(), until);
}

/** @brief Clear @p bits' waiters from @p q and make each runnable. */
static void waitq_release(tiku_waitq_t *q, uint8_t bits)
{
    uint8_t i;

    q->waiters &= (uint8_t)~bits;
    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        tiku_thread_t *t = s_threads[i];

        if ((bits & (1u << i)) != 0u && t != (tiku_thread_t *)0 &&
            t->state == TIKU_THREAD_BLOCKED) {
            t->state = TIKU_THREAD_READY;
        }
    }
    if ((bits & TIKU_WAITQ_KERNEL) != 0u) {
        tiku_thread_kernel_wake();
    }
    tiku_thread_arch_pend();
}

void tiku_thread_wake_one(tiku_waitq_t *q)
{
    uint8_t m, bit = 0u, i;

    tiku_atomic_enter();
    m = q->waiters;
    for (i = 0; i < TIKU_THREADS_MAX && bit == 0u; i++) {
        if ((m & (1u << i)) != 0u) {
            bit = (uint8_t)(1u << i);
        }
    }
    if (bit == 0u) {
        bit = (uint8_t)(m & TIKU_WAITQ_KERNEL);
    }
    if (bit != 0u) {
        waitq_release(q, bit);
    }
    tiku_atomic_exit();
}

void tiku_thread_wake_all(tiku_waitq_t *q)
{
    tiku_atomic_enter();
    if (q->waiters != 0u) {
        waitq_release(q, q->waiters);
    }
    tiku_atomic_exit();
}

/*---------------------------------------------------------------------------*/
/* CALLS INTO THE KERNEL                                                     */
/*---------------------------------------------------------------------------*/

/* A worker's call, on its own stack while it waits for the kernel. */
typedef struct thread_call {
    int (*fn)(void *arg);
    void *arg;
    int result;
    volatile uint8_t done;
    struct thread_call *next;
} thread_call_t;

static thread_call_t *s_calls;          /* queued calls, oldest first */
static tiku_waitq_t s_call_done;        /* workers whose call is queued */

int tiku_thread_call(int (*fn)(void *arg), void *arg)
{
    thread_call_t call, **tail;

    if (fn == (int (*)(void *))0) {
        return -1;
    }
    if (tiku_thread_in_kernel()) {
        return fn(arg);
    }
    call.fn = fn;
    call.arg = arg;
    call.result = 0;
    call.done = 0u;
    call.next = (thread_call_t *)0;
    tiku_atomic_enter();
    for (tail = &s_calls; *tail != (thread_call_t *)0; tail = &(*tail)->next) {
    }
    *tail = &call;
    tiku_atomic_exit();
    /* The kernel preempts at the next unmasked instant and may finish the
     * call before this worker waits; done is tested before every wait. */
    tiku_thread_kernel_wake();
    tiku_atomic_enter();
    while (!call.done) {
        (void)tiku_thread_wait(&s_call_done, 0u);
    }
    tiku_atomic_exit();
    return call.result;
}

uint8_t tiku_thread_call_service(void)
{
    thread_call_t *call;
    uint8_t ran = 0u;

    for (;;) {
        tiku_atomic_enter();
        call = s_calls;
        if (call != (thread_call_t *)0) {
            s_calls = call->next;
        }
        tiku_atomic_exit();
        if (call == (thread_call_t *)0) {
            return ran;
        }
        call->result = call->fn(call->arg);
        /* The record lives on the worker's stack: nothing touches it after
         * done is set. */
        tiku_atomic_enter();
        call->done = 1u;
        tiku_thread_wake_all(&s_call_done);
        tiku_atomic_exit();
        ran = 1u;
    }
}

int tiku_thread_call_pending(void)
{
    return s_calls != (thread_call_t *)0;
}

/*---------------------------------------------------------------------------*/
/* KERNEL HOOKS                                                              */
/*---------------------------------------------------------------------------*/

void tiku_thread_kernel_block(void)
{
    if (!s_started) {
        return;
    }
    s_kernel_ready = 0;
    s_rr = (uint8_t)((s_rr + 1u) % TIKU_THREADS_MAX);
    tiku_thread_arch_pend();
    /* Caller holds the atomic section; the switch fires at its exit
     * and the kernel resumes right there once kernel_wake runs. */
}

void tiku_thread_kernel_wake(void)
{
    if (!s_started || s_kernel_ready) {
        return;
    }
    s_kernel_ready = 1;
    tiku_thread_arch_pend();
}
