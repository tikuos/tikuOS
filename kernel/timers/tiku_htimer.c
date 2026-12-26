/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_htimer.c - Hardware timer abstraction implementation
 *
 * Single-shot hardware timer with ISR-context callbacks.
 * Only one htimer can be pending at a time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include <tiku.h>
#include "tiku_htimer.h"
#include <hal/tiku_cpu.h>
#include <stddef.h>
#include <stdint.h>

/*---------------------------------------------------------------------------*/
/* MODULE STATE                                                              */
/*---------------------------------------------------------------------------*/

/** The one pending htimer, or NULL */
static struct tiku_htimer *pending = NULL;

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/

void tiku_htimer_init(void) {
  pending = NULL;
  tiku_htimer_arch_init();
  HTIMER_PRINTF("htimer: initialized\n");
}

/*---------------------------------------------------------------------------*/

int tiku_htimer_set(struct tiku_htimer *ht, tiku_htimer_clock_t time,
                    tiku_htimer_callback_t func, void *ptr) {
  tiku_htimer_clock_t now;
  long diff;

  if (ht == NULL || func == NULL) {
    HTIMER_PRINTF("htimer: ERR_INVALID (ht=0x%x func=0x%x)\n",
                   (unsigned int)(uintptr_t)ht,
                   (unsigned int)(uintptr_t)func);
    return TIKU_HTIMER_ERR_INVALID;
  }

  /* Masked from the guard check until the new compare is programmed: the
   * compare of the timer this one replaces does not run the new callback,
   * and no interrupt uses up the time the guard found. */
  tiku_atomic_enter();
  /* Guard: reject if too close to now (or wrapped past half-range) */
  now = TIKU_HTIMER_NOW();
  diff = TIKU_HTIMER_CLOCK_DIFF(time, now);
  if (diff < (long)TIKU_HTIMER_GUARD_TIME) {
    tiku_atomic_exit();
    HTIMER_PRINTF("htimer: ERR_TIME (time=%u now=%u diff=%d)\n", time, now,
                  (int)diff);
    return TIKU_HTIMER_ERR_TIME;
  }

  ht->time = time;
  ht->func = func;
  ht->ptr = ptr;

  pending = ht;
  tiku_htimer_arch_schedule(time);
  tiku_atomic_exit();

  HTIMER_PRINTF("htimer: scheduled for %u\n", time);
  return TIKU_HTIMER_OK;
}

/*---------------------------------------------------------------------------*/

int tiku_htimer_set_no_guard(struct tiku_htimer *ht, tiku_htimer_clock_t time,
                             tiku_htimer_callback_t func, void *ptr) {
  if (ht == NULL || func == NULL) {
    return TIKU_HTIMER_ERR_INVALID;
  }

  ht->time = time;
  ht->func = func;
  ht->ptr = ptr;

  pending = ht;
  tiku_htimer_arch_schedule(time);

  return TIKU_HTIMER_OK;
}

/*---------------------------------------------------------------------------*/

int tiku_htimer_cancel(void) {
  if (pending == NULL) {
    return TIKU_HTIMER_ERR_NONE;
  }

  HTIMER_PRINTF("htimer: cancelled (was %u)\n", pending->time);
  pending = NULL;

  return TIKU_HTIMER_OK;
}

/*---------------------------------------------------------------------------*/

int tiku_htimer_is_scheduled(void) { return (pending != NULL); }

/*---------------------------------------------------------------------------*/

void tiku_htimer_run_next(void) {
  struct tiku_htimer *t;

  if (pending == NULL) {
    return;
  }

  /* Grab and clear before callback (callback may reschedule) */
  t = pending;
  pending = NULL;

  HTIMER_PRINTF("htimer: firing at %u\n", t->time);

  /* Execute in ISR context.
   * If the callback reschedules via tiku_htimer_set(), that function
   * already programs the hardware — no second arm needed here.
   */
  t->func(t, t->ptr);
}

/*---------------------------------------------------------------------------*/
