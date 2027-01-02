/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread.c - preemptive worker threads: portable core.
 *
 * Policy only; the switch exception, frame layout and cycle counter live in
 * the arch backend.  Thread 0 (the kernel) has absolute priority on core 0,
 * workers round-robin what it leaves, and an additional core the free ones.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_thread.h"
#if defined(PLATFORM_ESP32C61)
#include <arch/esp32c61/tiku_crt_early.h>
#elif defined(PLATFORM_ESP32C3)
#include <arch/esp32c3/tiku_crt_early.h>
#elif defined(PLATFORM_ESP32C5)
#include <arch/esp32c5/tiku_thread_arch.h>
#elif defined(PLATFORM_ESP32P4)
#include <arch/esp32p4/tiku_thread_arch.h>
#elif defined(PLATFORM_ESP32S31)
#include <arch/esp32s31/tiku_runtime_arch.h>
#elif defined(PLATFORM_RA8P1)
#include <arch/ra8p1/tiku_thread_arch.h>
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

/** @brief The worker on each core, or NULL while core 0 runs the kernel and
 *  an additional core its idle loop.  Written only inside
 *  tiku_thread_switch(). */
static tiku_thread_t * volatile s_current[TIKU_CPU_CORES];

/** @brief Kernel thread runnable?  Cleared by kernel_block, set by
 *  kernel_wake (any event post).  volatile: ISRs write it. */
static volatile uint8_t s_kernel_ready = 1;

/** @brief Core 0's round-robin cursor: the slot of the worker picked last.  A
 *  kernel hand-off or a yield moves it one on, so the search starts after it. */
static uint8_t s_rr;

/** @brief One-time arch bring-up done (first tiku_thread_start). */
static uint8_t s_started;

/** @brief Each core's saved sp while a worker runs there: the kernel
 *  thread's on core 0, the idle loop's on an additional core. */
static uint32_t *s_home_sp[TIKU_CPU_CORES];

/** @brief Cycles each core spent outside workers; core 0's is thread 0's. */
static unsigned long long s_home_cycles[TIKU_CPU_CORES];

/** @brief Each core's cycle-counter snapshot at its last switch.  The counter
 *  is the core's own. */
static uint32_t s_tenure_start[TIKU_CPU_CORES];
#if TIKU_CPU_CORES > 1
/** @brief Cycles each core has charged to the workers it ran. */
static unsigned long long s_work_cycles[TIKU_CPU_CORES];

/** @brief The worker that exited on each additional core, from its exit until
 *  the core's first switch on another stack makes it DONE. */
static tiku_thread_t *s_leaving[TIKU_CPU_CORES];
#endif

/** @brief Stack-canary violations seen at switch time. */
static volatile uint16_t s_canary_faults;

/* Another core's switch changes the workers' states and counters, so on a
 * multi-core build the switch and every read of them outside an atomic
 * section take one; on one core they take none. */
#if TIKU_CPU_CORES > 1
#define SHARED_ENTER() tiku_atomic_enter()
#define SHARED_EXIT()  tiku_atomic_exit()
#else
#define SHARED_ENTER() ((void)0)
#define SHARED_EXIT()  ((void)0)
#endif

#if TIKU_CPU_CORES > 1
/** @brief Cores taking workers: 0 to s_online - 1, each running. */
static volatile uint8_t s_online = 1u;

/** @brief Cores the first tiku_thread_start() brings online. */
static uint8_t s_online_target = TIKU_CPU_CORES;

static int cores_apply(uint8_t n);
static tiku_thread_t *core_pick(uint8_t core, int stay);
#endif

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
 * @brief May worker @p t run on @p core?  A pinned worker runs on core 0
 *        only; a free one on an online additional core, or on core 0 while
 *        core 0 is the only core online.
 */
static int worker_fits(const tiku_thread_t *t, uint8_t core)
{
#if TIKU_CPU_CORES > 1
    if (core == 0u) {
        return t->pinned || s_online == 1u;
    }
    return !t->pinned && core < s_online;
#else
    (void)t;
    (void)core;
    return 1;
#endif
}

/**
 * @brief Signal a core that can take @p t if it is runnable: an idle online
 *        additional core, or core 0 when the caller runs elsewhere.  The
 *        calling core sees @p t at its own next switch.
 */
static void worker_offer(const tiku_thread_t *t)
{
#if TIKU_CPU_CORES > 1
    uint8_t c, self = tiku_cpu_core_id();

    if (!worker_runnable(t)) {
        return;
    }
    for (c = 0u; c < s_online; c++) {
        if (c != self && worker_fits(t, c) &&
            (c == 0u || s_current[c] == (tiku_thread_t *)0)) {
            tiku_cpu_core_signal(c);
            return;
        }
    }
#else
    (void)t;
#endif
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
            worker_offer(t);
        }
    }
}

/** @brief @p t's state, read under the lock on a multi-core build. */
static tiku_thread_state_t state_of(const tiku_thread_t *t)
{
    tiku_thread_state_t s;

    SHARED_ENTER();
    s = t->state;
    SHARED_EXIT();
    return s;
}

/**
 * @brief Make the exited worker @p t DONE and tell who waits for it: its
 *        waiter is polled, and core 0, where a join waits, is signalled.
 * @note Inside an atomic section, so a waiter either reads DONE or is polled.
 */
static void worker_done(tiku_thread_t *t)
{
    t->state = TIKU_THREAD_DONE;
    if (t->waiter != (struct tiku_process *)0) {
        tiku_process_poll(t->waiter);
        t->waiter = (struct tiku_process *)0;
    }
#if TIKU_CPU_CORES > 1
    if (tiku_cpu_core_id() != 0u) {
        tiku_cpu_core_signal(0u);
    }
#endif
}

#if TIKU_CPU_CORES > 1
/**
 * @brief Make DONE the worker that exited on the calling core @p core, once
 *        the core runs on another stack.
 * @return 1 when a worker was made DONE
 * @note Inside an atomic section.
 */
static int leaving_done(uint8_t core)
{
    tiku_thread_t *t = s_leaving[core];

    if (t == (tiku_thread_t *)0 || t == s_current[core]) {
        return 0;
    }
    s_leaving[core] = (tiku_thread_t *)0;
    worker_done(t);
    return 1;
}
#endif

/*---------------------------------------------------------------------------*/
/* THE SWITCH                                                                */
/*---------------------------------------------------------------------------*/

int tiku_thread_in_kernel(void)
{
#if TIKU_CPU_CORES > 1
    uint32_t irq = tiku_cpu_core_irq_save();    /* as tiku_thread_self() */
    int in = tiku_cpu_core_id() == 0u &&
             (!s_started || s_current[0] == (tiku_thread_t *)0);

    tiku_cpu_core_irq_restore(irq);
    return in;
#else
    return !s_started || s_current[0] == (tiku_thread_t *)0;
#endif
}

/**
 * @brief Context-switch core: park the outgoing context, pick the next one.
 *
 * Charges this core's elapsed cycles to whoever ran, saves @p old_sp and
 * checks the outgoing stack canary.  Core 0 picks the kernel if runnable;
 * else a core picks the next READY in-budget worker that fits it.
 *
 * @param old_sp  Stack pointer of the context being switched out.
 * @return The stack pointer to switch in: the worker's, else the kernel's on
 *         core 0 and the idle loop's on an additional core.
 * @note Called only from the switch exception tiku_thread_arch_pend() pends:
 *       PendSV, at the lowest priority, on Cortex-M; a software interrupt on
 *       the RISC-V ports.
 */
uint32_t *tiku_thread_switch(uint32_t *old_sp)
{
#if TIKU_CPU_CORES > 1
    /* A pause holds an additional core here; the held time is no one's. */
    uint32_t held = tiku_thread_arch_cycles();
    tiku_cpu_core_hold();
    held = tiku_thread_arch_cycles() - held;
#endif
    uint8_t core = tiku_cpu_core_id();
    uint32_t now = tiku_thread_arch_cycles();
    unsigned long long tenure = (uint32_t)(now - s_tenure_start[core]);
    tiku_thread_t *next = (tiku_thread_t *)0;
    uint8_t i;
#if TIKU_CPU_CORES > 1
    int left;                       /* a worker left at the last switch */

    if (held <= tenure) {
        tenure -= held;
    }
#endif
    SHARED_ENTER();
#if TIKU_CPU_CORES > 1
    left = leaving_done(core);
#endif
    /* Account + park the outgoing context. */
    if (s_current[core] == (tiku_thread_t *)0) {
        s_home_cycles[core] += tenure;
        s_home_sp[core] = old_sp;
    } else {
        s_current[core]->cycles += tenure;
#if TIKU_CPU_CORES > 1
        s_work_cycles[core] += tenure;
#endif
        s_current[core]->sp = old_sp;
#if TIKU_CPU_CORES > 1
        if (s_current[core] == s_leaving[core]) {
            /* It exited here and this switch may be running on its stack, so
             * it stays RUNNING: the switch signalled now runs on another
             * stack and makes it DONE. */
            tiku_cpu_core_signal(core);
        } else
#endif
        if (s_current[core]->state == TIKU_THREAD_RUNNING) {
            s_current[core]->state = TIKU_THREAD_READY;
        }
        if (s_current[core]->stack_base[0] != THREAD_CANARY) {
            s_canary_faults++;
        }
    }

    wake_due();

    /* Pick the incoming context: the next READY, in-budget worker that fits
     * this core from the round-robin cursor, which then holds its slot.  An
     * exhausted worker is skipped here, so it loses its turn until a refill
     * raises its ceiling above the cycles it has used. */
#if TIKU_CPU_CORES > 1
    if (core != 0u) {
        next = core_pick(core, left);
    } else
#endif
    if (!s_kernel_ready) {
        for (i = 0; i < TIKU_THREADS_MAX; i++) {
            uint8_t idx = (uint8_t)((s_rr + i) % TIKU_THREADS_MAX);
            if (worker_runnable(s_threads[idx]) &&
                worker_fits(s_threads[idx], core)) {
                next = s_threads[idx];
                s_rr = idx;
                break;
            }
        }
    }

    s_tenure_start[core] = tiku_thread_arch_cycles();

    if (next == (tiku_thread_t *)0) {
        /* Core 0: the kernel, by priority or as the idle-capable fallback.
         * An additional core: its idle loop. */
        s_current[core] = (tiku_thread_t *)0;
        SHARED_EXIT();
        return s_home_sp[core];
    }

    next->state = TIKU_THREAD_RUNNING;
    next->switches++;
    s_current[core] = next;
    SHARED_EXIT();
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
        (t->state != TIKU_THREAD_UNUSED && t->state != TIKU_THREAD_DONE)) {
        return -1;
    }

    if (!s_started) {
        tiku_thread_arch_boot();
        s_tenure_start[0] = tiku_thread_arch_cycles();
        s_started = 1;
#if TIKU_CPU_CORES > 1
        (void)cores_apply(s_online_target);
#endif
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
#elif defined(PLATFORM_ESP32C3)
    tiku_esp32c3_reent_init((uint8_t)slot);
#elif defined(PLATFORM_ESP32C5)
    tiku_c5_reent_init((uint8_t)slot);
#elif defined(PLATFORM_ESP32P4)
    tiku_p4_reent_init((uint8_t)slot);
#elif defined(PLATFORM_ESP32S31)
    tiku_s31_reent_init((uint8_t)slot);
#elif defined(PLATFORM_RA8P1)
    tiku_ra8p1_reent_init((uint8_t)slot);
#endif
    t->slot  = (uint8_t)slot;
    t->timed = 0;
    t->entry = entry;
    t->arg   = arg;
    t->stack_base[0] = THREAD_CANARY;
    t->sp = tiku_thread_arch_frame_init(
        t->stack_base + (t->stack_size / 4u), entry, arg, tiku_thread_exit);
    t->state = TIKU_THREAD_READY;
    worker_offer(t);

    tiku_atomic_exit();
    return 0;
}

void tiku_thread_yield(void)
{
    /* An additional core's own switch moves its turn on (core_pick()). */
    if (tiku_cpu_core_id() == 0u) {
        tiku_atomic_enter();
        s_rr = (uint8_t)((s_rr + 1u) % TIKU_THREADS_MAX);
        tiku_atomic_exit();
    }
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
#elif defined(PLATFORM_RA8P1)
    tiku_ra8p1_reent_init(worker->slot);
#else
#error "Worker libc retirement requires a port with per-slot newlib state"
#endif
    return 0;
}
#endif

void tiku_thread_exit(void)
{
    tiku_thread_t *self = tiku_thread_self();

    if (self != (tiku_thread_t *)0) {
#if TIKU_THREAD_RECLAIM_ON_EXIT
        /* The worker retains its slot and heap while the kernel runs cleanup. */
        (void)tiku_thread_call(reclaim_worker_libc, self);
#endif
        /* DONE and the waiter's poll share one section: a switch between
         * them would take this worker off the CPU for good, unpolled. */
        tiku_atomic_enter();
#if TIKU_CPU_CORES > 1
        if (tiku_cpu_core_id() != 0u) {
            /* The kernel on core 0 may reuse this stack once it reads DONE,
             * so the switch after the one that leaves the stack says so. */
            (void)leaving_done(tiku_cpu_core_id());
            s_leaving[tiku_cpu_core_id()] = self;
        } else
#endif
        worker_done(self);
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
#if TIKU_CPU_CORES > 1
    tiku_cpu_idle_enter_t wfi = tiku_cpu_idle_hook(TIKU_CPU_IDLE_LIGHT);
#endif

    if (t == (tiku_thread_t *)0 || state_of(t) == TIKU_THREAD_UNUSED) {
        return -1;
    }
    /* Kernel-context wait: repeatedly hand the CPU to the workers.
     * The tick wakes the kernel every tick (tiku_sched_notify()), so
     * this loop re-checks at tick granularity.  A worker waiting on a
     * call is served here, the calls queued during a service too: the
     * scheduler's dispatch does not run until this returns. */
    while (state_of(t) != TIKU_THREAD_DONE) {
        while (tiku_thread_call_service() != 0u) {
        }
        tiku_atomic_enter();
        if (tiku_thread_worker_ready()) {
            tiku_thread_kernel_block();
        }
#if TIKU_CPU_CORES > 1
        /* Nothing fits core 0: @p t waits, is out of budget or belongs to
         * another core.  Its exit and its calls signal core 0, and any
         * interrupt ends the idle wait. */
        else if (t->state != TIKU_THREAD_DONE && !tiku_thread_call_pending() &&
                 wfi != (tiku_cpu_idle_enter_t)0) {
            tiku_atomic_idle(wfi);
        }
#endif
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
    unsigned long long c;

    SHARED_ENTER();
    c = (t != (const tiku_thread_t *)0) ? t->cycles : s_home_cycles[0];
    SHARED_EXIT();
    return c;
}

uint16_t tiku_thread_switches(const tiku_thread_t *t)
{
    uint16_t n;

    SHARED_ENTER();
    n = (t != (const tiku_thread_t *)0) ? t->switches : 0u;
    SHARED_EXIT();
    return n;
}

int tiku_thread_worker_ready(void)
{
    uint8_t core = tiku_cpu_core_id();
    uint8_t i;

    tiku_atomic_enter();
    wake_due();
    tiku_atomic_exit();
    SHARED_ENTER();
    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        if (worker_runnable(s_threads[i]) && worker_fits(s_threads[i], core)) {
            SHARED_EXIT();
            return 1;
        }
    }
    SHARED_EXIT();
    return 0;
}

tiku_thread_t *tiku_thread_self(void)
{
#if TIKU_CPU_CORES > 1
    /* A worker preempted between the two reads could go on on another core,
     * whose entry is not the one it then reads. */
    uint32_t irq = tiku_cpu_core_irq_save();
    tiku_thread_t *self = s_current[tiku_cpu_core_id()];

    tiku_cpu_core_irq_restore(irq);
    return self;
#else
    return s_current[0];
#endif
}

extern size_t tiku_thread_arch_sample(const uint32_t *, size_t, uintptr_t *,
                                      size_t, size_t) __attribute__((weak));

size_t tiku_thread_sample(const tiku_thread_t *worker, uintptr_t *out,
                          size_t capacity, size_t scan_words)
{
    uintptr_t base, frame;
    size_t used;

    /* While the kernel is dispatching, the switcher keeps it on the CPU. */
    if (worker == NULL || out == NULL || capacity == 0 || s_current[0] != NULL ||
        !s_kernel_ready || worker->slot >= TIKU_THREADS_MAX ||
        s_threads[worker->slot] != worker || worker->state != TIKU_THREAD_READY ||
        tiku_thread_arch_sample == NULL) return 0;
#if TIKU_CPU_CORES > 1
    /* A worker another core may take has no stable frame. */
    if (tiku_cpu_core_id() != 0u || !worker_fits(worker, 0u)) return 0;
#endif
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

    SHARED_ENTER();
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
    SHARED_EXIT();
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
    return (t != (const tiku_thread_t *)0) ? state_of(t) : TIKU_THREAD_DONE;
}

int tiku_thread_is_done(const tiku_thread_t *t)
{
    /* A NULL/never-started worker reads as done so an await can't hang. */
    return (t == (const tiku_thread_t *)0) ||
           (state_of(t) == TIKU_THREAD_DONE) ||
           (state_of(t) == TIKU_THREAD_UNUSED);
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
    worker_offer(t);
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
    worker_offer(t);
    tiku_atomic_exit();
}

void tiku_thread_budget_unlimited(tiku_thread_t *t)
{
    if (t == (tiku_thread_t *)0) {
        return;
    }
    tiku_atomic_enter();
    t->budget = 0ull;
    worker_offer(t);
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
    tiku_thread_t *self = s_current[tiku_cpu_core_id()];
    tiku_clock_time_t until = (tiku_clock_time_t)(tiku_clock_time() + ticks);
    tiku_waitq_mask_t bit = (self == (tiku_thread_t *)0)
        ? (tiku_waitq_mask_t)TIKU_WAITQ_KERNEL
        : (tiku_waitq_mask_t)((tiku_waitq_mask_t)1u << self->slot);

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
                tiku_atomic_idle(wfi);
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
    q->waiters &= (tiku_waitq_mask_t)~bit;
    return ticks == 0u || TIKU_CLOCK_LT(tiku_clock_time(), until);
}

/** @brief Clear @p bits' waiters from @p q and make each runnable. */
static void waitq_release(tiku_waitq_t *q, tiku_waitq_mask_t bits)
{
    uint8_t i;

    q->waiters &= (tiku_waitq_mask_t)~bits;
    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        tiku_thread_t *t = s_threads[i];

        if ((bits & ((tiku_waitq_mask_t)1u << i)) != 0u &&
            t != (tiku_thread_t *)0 &&
            t->state == TIKU_THREAD_BLOCKED) {
            t->state = TIKU_THREAD_READY;
            worker_offer(t);
        }
    }
    if ((bits & TIKU_WAITQ_KERNEL) != 0u) {
        tiku_thread_kernel_wake();
    }
    tiku_thread_arch_pend();
}

void tiku_thread_wake_one(tiku_waitq_t *q)
{
    tiku_waitq_mask_t m, bit = 0u;
    uint8_t i;

    tiku_atomic_enter();
    m = q->waiters;
    for (i = 0; i < TIKU_THREADS_MAX && bit == 0u; i++) {
        if ((m & ((tiku_waitq_mask_t)1u << i)) != 0u) {
            bit = (tiku_waitq_mask_t)((tiku_waitq_mask_t)1u << i);
        }
    }
    if (bit == 0u) {
        bit = (tiku_waitq_mask_t)(m & TIKU_WAITQ_KERNEL);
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
/* LOCKS                                                                     */
/*---------------------------------------------------------------------------*/

/** @brief The caller's wait-queue bit.  @note Inside an atomic section. */
static tiku_waitq_mask_t self_bit(void)
{
    tiku_thread_t *self = s_current[tiku_cpu_core_id()];

    return (self == (tiku_thread_t *)0)
        ? (tiku_waitq_mask_t)TIKU_WAITQ_KERNEL
        : (tiku_waitq_mask_t)((tiku_waitq_mask_t)1u << self->slot);
}

void tiku_thread_lock(tiku_thread_lock_t *l)
{
    tiku_waitq_mask_t me;

    tiku_atomic_enter();
    me = self_bit();
    while (l->holder != 0u && l->holder != me) {
        (void)tiku_thread_wait(&l->waiters, 0u);
    }
    l->holder = me;
    l->depth++;
    tiku_atomic_exit();
}

int tiku_thread_unlock(tiku_thread_lock_t *l)
{
    int rc = -1;

    tiku_atomic_enter();
    if (l->holder != 0u && l->holder == self_bit()) {
        rc = 0;
        if (--l->depth == 0u) {
            l->holder = 0u;
            if (l->waiters.waiters != 0u) {
                waitq_release(&l->waiters, l->waiters.waiters);
            }
        }
    }
    tiku_atomic_exit();
    return rc;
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
    thread_call_t *call, *queued;
    uint8_t ran = 0u;

    /* The calls queued at entry are run.  One queued while they run waits
     * for the next service: workers on another core that call again as
     * soon as their calls return do not keep the caller here, and the
     * scheduler dispatches a process between two services. */
    tiku_atomic_enter();
    queued = s_calls;
    s_calls = (thread_call_t *)0;
    tiku_atomic_exit();
    for (;;) {
        call = queued;
        if (call == (thread_call_t *)0) {
            return ran;
        }
        queued = call->next;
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
    int pending;

    SHARED_ENTER();
    pending = s_calls != (thread_call_t *)0;
    SHARED_EXIT();
    return pending;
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
#if TIKU_CPU_CORES > 1
    tiku_atomic_enter();
    if (s_started && tiku_cpu_core_id() != 0u) {
        /* Even when ready: core 0 may be in a wait or a join that only an
         * interrupt ends. */
        s_kernel_ready = 1;
        tiku_cpu_core_signal(0u);
    } else if (s_started && !s_kernel_ready) {
        s_kernel_ready = 1;
        tiku_thread_arch_pend();
    }
    tiku_atomic_exit();
#else
    if (!s_started || s_kernel_ready) {
        return;
    }
    s_kernel_ready = 1;
    tiku_thread_arch_pend();
#endif
}

#if TIKU_CPU_CORES > 1

void tiku_thread_tick(void)
{
    uint8_t c;

    tiku_atomic_enter();
    wake_due();
    for (c = 1u; c < s_online; c++) {
        if (s_current[c] != (tiku_thread_t *)0) {
            tiku_cpu_core_signal(c);
        }
    }
    tiku_atomic_exit();
}

/*---------------------------------------------------------------------------*/
/* CORES                                                                     */
/*---------------------------------------------------------------------------*/

/**
 * @brief The worker additional core @p core runs next: the first that fits
 *        it after the worker it ran, or from slot 0 after its idle loop.
 *
 * The core runs no kernel between workers, so a switch moves its turn on; with
 * @p stay the worker it ran comes first and keeps the turn it just began.
 */
static tiku_thread_t *core_pick(uint8_t core, int stay)
{
    const tiku_thread_t *ran = s_current[core];
    uint8_t from = (ran != (const tiku_thread_t *)0)
        ? (uint8_t)(ran->slot + (stay ? 0u : 1u)) : 0u;
    uint8_t i;

    for (i = 0; i < TIKU_THREADS_MAX; i++) {
        tiku_thread_t *t = s_threads[(from + i) % TIKU_THREADS_MAX];

        if (worker_runnable(t) && worker_fits(t, core)) {
            return t;
        }
    }
    return (tiku_thread_t *)0;
}

void tiku_thread_pin_kernel(tiku_thread_t *t)
{
    if (t != (tiku_thread_t *)0) {
        t->pinned = 1u;
    }
}

uint8_t tiku_thread_cores_online(void)
{
    return s_online;
}

uint8_t tiku_thread_cores_chosen(void)
{
    return s_online_target;
}

/** @brief Does @p core run a worker, or has one that exited there yet to be
 *         made DONE by the core's next switch? */
static int core_runs_worker(uint8_t core)
{
    int runs;

    tiku_atomic_enter();
    runs = s_current[core] != (tiku_thread_t *)0 ||
           s_leaving[core] != (tiku_thread_t *)0;
    tiku_atomic_exit();
    return runs;
}

int tiku_thread_core_busy(uint8_t core)
{
    int busy;
    uint8_t i;

    if (core >= TIKU_CPU_CORES) {
        return 0;
    }
    tiku_atomic_enter();
    busy = s_current[core] != (tiku_thread_t *)0 ||
           s_leaving[core] != (tiku_thread_t *)0;
    for (i = 0; !busy && i < TIKU_THREADS_MAX; i++) {
        busy = worker_runnable(s_threads[i]) && worker_fits(s_threads[i], core);
    }
    tiku_atomic_exit();
    return busy;
}

tiku_thread_core_state_t tiku_thread_core_state(uint8_t core)
{
    tiku_thread_core_state_t state = TIKU_THREAD_CORE_OFF;

    if (core >= TIKU_CPU_CORES) {
        return state;
    }
    tiku_atomic_enter();
    if (core == 0u || core < s_online) {
        state = s_current[core] != (tiku_thread_t *)0 ? TIKU_THREAD_CORE_RUN
                                                      : TIKU_THREAD_CORE_IDLE;
    }
    tiku_atomic_exit();
    return state;
}

unsigned long long tiku_thread_core_cycles(uint8_t core)
{
    unsigned long long c = 0ull;

    if (core < TIKU_CPU_CORES) {
        tiku_atomic_enter();
        c = s_work_cycles[core];
        tiku_atomic_exit();
    }
    return c;
}

int tiku_thread_core_of(const tiku_thread_t *t)
{
    int found = -1;
    uint8_t c;

    tiku_atomic_enter();
    for (c = 0u; t != (const tiku_thread_t *)0 && c < TIKU_CPU_CORES; c++) {
        if (s_current[c] == t) {
            found = (int)c;
        }
    }
    tiku_atomic_exit();
    return found;
}

/**
 * @brief Start or stop additional cores until cores 0 to @p n - 1 are online.
 *
 * A core going offline is signalled and stopped once its switch has handed
 * its worker back and it runs its idle loop.
 *
 * @return 0, or -1 when a core does not start
 */
static int cores_apply(uint8_t n)
{
    uint8_t c, i;

    while (s_online < n) {
        c = s_online;
        if (tiku_cpu_core_start(c) != 0) {
            return -1;
        }
        tiku_atomic_enter();
        s_online = (uint8_t)(c + 1u);
        for (i = 0; i < TIKU_THREADS_MAX; i++) {
            if (worker_runnable(s_threads[i]) && worker_fits(s_threads[i], c)) {
                tiku_cpu_core_signal(c);
                break;
            }
        }
        tiku_atomic_exit();
    }
    while (s_online > n) {
        c = (uint8_t)(s_online - 1u);
        tiku_atomic_enter();
        s_online = c;
        tiku_atomic_exit();
        tiku_cpu_core_signal(c);
        while (core_runs_worker(c)) {
        }
        tiku_cpu_core_stop(c);
    }
    return 0;
}

int tiku_thread_cores_set_online(uint8_t n)
{
    if (n < 1u || n > TIKU_CPU_CORES) {
        return -1;
    }
    s_online_target = n;
    return s_started ? cores_apply(n) : 0;
}

#endif /* TIKU_CPU_CORES > 1 */
