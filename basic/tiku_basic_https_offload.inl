/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_basic_https_offload.inl - the HTTPS handshake's crypto on a worker.
 *
 * Included by tiku_basic_https.inl after basic_https_pump() and the
 * BASIC_HTTPS_DEADLINE() and BASIC_HTTPS_EXPIRED() macros it uses.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Heavy-crypto offload onto a worker thread.
 *
 * With worker threads available, io.offload runs the handshake's public-key
 * operations (ECDHE, CertVerify, chain verify) on one dedicated worker while
 * the drive loop pumps the net and dispatches the other processes.  With
 * threads off, or TIKU_BASIC_HTTPS_OFFLOAD 0, io.offload is NULL and they run
 * inline on the shell thread: nothing pumps the net meanwhile, so the peer
 * can reset the connection, and no kernel timer or rule runs.
 */
#ifndef TIKU_BASIC_HTTPS_OFFLOAD
#  if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#    define TIKU_BASIC_HTTPS_OFFLOAD 1
#  else
#    define TIKU_BASIC_HTTPS_OFFLOAD 0
#  endif
#endif

#if TIKU_BASIC_HTTPS_OFFLOAD
#include <kernel/threads/tiku_thread.h>
#include <kernel/process/tiku_process.h>
#include <hal/tiku_cpu.h>

/* One dedicated crypto worker.  8 KB carries the cert-chain DER parse + the
 * RSA/ECDSA verify call chain; the bignums live in the primitives' own static
 * scratch, not on this stack. */
TIKU_THREAD(basic_crypto_worker, 8192);

static int  (* volatile basic_crypto_fn)(void *);
static void *  volatile basic_crypto_arg;
static volatile int      basic_crypto_rc;
static volatile uint8_t  basic_crypto_busy;   /* crypto in flight */

/** @brief Worker entry: run the queued crypto closure and keep its result. */
static void basic_crypto_worker_body(void *arg)
{
    (void)arg;
    basic_crypto_rc = basic_crypto_fn(basic_crypto_arg);
}

/**
 * @brief io.offload: run @p fn on the crypto worker while the kernel runs.
 *
 * Like the scheduler's idle branch, the loop pumps the net, dispatches every
 * ready process except this one (so a queued shell event cannot re-enter this
 * command) and yields the CPU to the worker until an event wakes it.
 *
 * @note @p fn is a crypto closure over connect()'s stack.  If the worker cannot
 *       start, @p fn runs inline.  tiku_current_process, which call_process()
 *       clears as it fans out, is restored on return.
 * @note At the deadline the step fails, after a join of the worker: it cannot
 *       be cancelled and runs @p fn over that stack.
 */
static int basic_https_offload(int (*fn)(void *), void *arg)
{
    struct tiku_process *owner = tiku_current_process;
    tiku_clock_time_t dl;

    if (basic_crypto_busy) {         /* worker taken; the kit's locks */
        return fn(arg);              /* keep the two calls apart      */
    }
    basic_crypto_fn  = fn;
    basic_crypto_arg = arg;
    basic_crypto_rc  = -1;           /* failure until the worker stores fn's */
    basic_crypto_busy = 1;

    if (tiku_thread_start(&basic_crypto_worker,
                          basic_crypto_worker_body, 0) != 0) {
        basic_crypto_busy = 0;
        return fn(arg);              /* worker unavailable: inline */
    }

    dl = BASIC_HTTPS_DEADLINE();
    while (basic_crypto_worker.state != TIKU_THREAD_DONE) {
        basic_https_pump();                          /* net + WDT stay alive */
#if (TIKU_IPC_ENABLE + 0)
        while (tiku_sched_run_once_except(owner)) { }
#else
        while (tiku_process_run_except(owner)) { }   /* others' timers/rules */
#endif
        tiku_atomic_enter();
        if (!tiku_process_queue_dispatchable_except(owner) &&
            tiku_thread_worker_ready()) {
            tiku_thread_kernel_block();               /* CPU -> the crypto */
        }
        tiku_atomic_exit();
        if (BASIC_HTTPS_EXPIRED(dl)) {                /* give up at deadline */
            (void)tiku_thread_join(&basic_crypto_worker);
            basic_crypto_rc = -1;
            break;
        }
    }

    tiku_current_process = owner;    /* the drain cleared it */
    basic_crypto_busy = 0;
    return basic_crypto_rc;
}
#endif /* TIKU_BASIC_HTTPS_OFFLOAD */
