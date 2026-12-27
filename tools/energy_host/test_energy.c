/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Joshua Mathew, Anthony Fabian, Ethan Downey
 *
 * test_energy.c - host tests of kernel/energy
 *
 * Runs real processes against fake voltage source. make test runs it
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <stdio.h>

#include "tiku.h"
#include <kernel/process/tiku_process.h>
#include <kernel/energy/tiku_energy.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/timers/tiku_timer.h>

/* Fake source: set fake_mv to choose the voltage */
static uint16_t fake_mv;
static uint16_t fake_source(void) { return fake_mv; }

/* On each poll: pause below 2400 mV until 2800 mV, then count a send */
static int sends;

TIKU_PROCESS(radio, "radio");

TIKU_PROCESS_THREAD(radio, ev, data)
{
    (void)data;
    TIKU_PROCESS_BEGIN();
    while (1) {
        TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_POLL);
        TIKU_PROCESS_WAIT_ENERGY(2400, 2800);
        sends++;
    }
    TIKU_PROCESS_END();
}

/* add second process to test critical and non-critical functionality */
static int sensor_reads;

TIKU_PROCESS(sensor, "sensor");

TIKU_PROCESS_THREAD(sensor, ev, data)
{
    (void)data;
    TIKU_PROCESS_BEGIN();
    while (1) {
        TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_POLL);
        TIKU_PROCESS_WAIT_ENERGY(2400, 2800);
        sensor_reads++;
    }
    TIKU_PROCESS_END();
}

/* Set the voltage, then run the radio once */
static void poke_radio_at(uint16_t mv)
{
    fake_mv = mv;
    tiku_process_poll(&radio);
    while (tiku_process_run()) {
    }
}

static void test_source(void)
{
    /* No source */
    assert(tiku_energy_mv() == TIKU_ENERGY_MV_UNKNOWN);

    tiku_energy_set_source(fake_source);
    /* Reads the fake */
    fake_mv = 2500;
    assert(tiku_energy_mv() == 2500);

    /* Source removed */
    tiku_energy_set_source(NULL);
    assert(tiku_energy_mv() == TIKU_ENERGY_MV_UNKNOWN);
    printf("source: OK\n");
}

static void test_wait_energy(void)
{
    tiku_energy_set_source(fake_source);
    tiku_process_init();
    tiku_process_start(&radio, NULL);
    while (tiku_process_run()) {
    }

    /* Enough energy - no pause */
    poke_radio_at(2900);
    assert(sends == 1);

    /* Not enough energy - pause */
    poke_radio_at(2100);
    assert(sends == 1);

    /* Still low */
    poke_radio_at(2500);
    assert(sends == 1);

    /* Enough energy - resumes */
    poke_radio_at(2900);
    assert(sends == 2);
    printf("wait_energy: OK\n");
}

static void test_two_thresholds(void)
{
    sends = 0;
    tiku_energy_watcher_reset();
    tiku_energy_critical_reset();
    tiku_energy_set_source(fake_source);
    tiku_process_init();
    tiku_process_start(&radio, NULL);
    while (tiku_process_run()) {
    }

    /* between the two, not paused */
    poke_radio_at(2500);
    assert(sends == 1);

    /* below 2400: pauses */
    poke_radio_at(2100);
    assert(sends == 1);

    fake_mv = 2500;
    tiku_energy_watcher_poll();
    while (tiku_process_run()) {
    }
    /* between the two, paused */
    assert(sends == 1);

    fake_mv = 2800;
    tiku_energy_watcher_poll();
    while (tiku_process_run()) {
    }
    /* reached 2800: resumes */
    assert(sends == 2);
    printf("two_thresholds: OK\n");
}

static void test_critical(void)
{
    sends = 0;
    sensor_reads = 0;
    tiku_energy_watcher_reset();
    tiku_energy_critical_reset();
    tiku_energy_set_source(fake_source);
    tiku_process_init();
    tiku_process_start(&radio, NULL);
    tiku_process_start(&sensor, NULL);
    while (tiku_process_run()) {
    }

    /* 1. NULL safety and baseline state */
    assert(tiku_energy_is_critical(NULL) == 0);
    assert(tiku_energy_critical_register(NULL) == 0);
    tiku_energy_critical_unregister(NULL);
    assert(tiku_energy_is_critical(&radio) == 0);

    /* 2. Registering an idle process must not trigger a false wakeup */
    assert(tiku_energy_critical_register(&radio) == 1);
    assert(tiku_energy_is_critical(&radio) == 1);
    while (tiku_process_run()) {
    }
    assert(sends == 0);

    /* Direct wait_register on a critical process must be ignored */
    tiku_energy_wait_register(&radio, 2800);
    fake_mv = 2900;
    tiku_energy_watcher_poll();
    while (tiku_process_run()) {
    }
    assert(sends == 0);

    /* 3. Low voltage: critical task runs, non-critical task pauses */
    fake_mv = 2100;
    tiku_process_poll(&radio);
    tiku_process_poll(&sensor);
    while (tiku_process_run()) {
    }
    assert(sends == 1);
    assert(sensor_reads == 0);

    /* 4. Unregistering restores normal low-voltage pausing */
    tiku_energy_critical_unregister(&radio);
    assert(tiku_energy_is_critical(&radio) == 0);
    poke_radio_at(2100);
    assert(sends == 1);

    /* 5. Mid-wait promotion wakes the paused task immediately at low voltage */
    assert(tiku_energy_critical_register(&radio) == 1);
    while (tiku_process_run()) {
    }
    assert(sends == 2);
    assert(sensor_reads == 0);

    /* 6. Voltage recovery wakes sensor without double-waking radio */
    fake_mv = 2900;
    tiku_energy_watcher_poll();
    while (tiku_process_run()) {
    }
    assert(sensor_reads == 1);
    assert(sends == 2);

    /* 7. Capacity limit (TIKU_ENERGY_MAX_CRITICAL), duplicates, and slot reuse */
    tiku_energy_critical_reset();
    struct tiku_process dummy[TIKU_ENERGY_MAX_CRITICAL + 1] = {0};

    /* Duplicate registration returns 1 and should not consume an extra slot */
    assert(tiku_energy_critical_register(&dummy[0]) == 1);
    assert(tiku_energy_critical_register(&dummy[0]) == 1);
    for (int i = 1; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        assert(tiku_energy_critical_register(&dummy[i]) == 1);
    }
    for (int i = 0; i < TIKU_ENERGY_MAX_CRITICAL; i++) {
        assert(tiku_energy_is_critical(&dummy[i]) == 1);
    }

    /* Table is full: the 9th process returns 0 and is not registered */
    assert(tiku_energy_critical_register(&dummy[TIKU_ENERGY_MAX_CRITICAL]) == 0);
    assert(tiku_energy_is_critical(&dummy[TIKU_ENERGY_MAX_CRITICAL]) == 0);

    /* Unregistering one frees a slot for the 9th process */
    tiku_energy_critical_unregister(&dummy[0]);
    assert(tiku_energy_is_critical(&dummy[0]) == 0);
    assert(tiku_energy_critical_register(&dummy[TIKU_ENERGY_MAX_CRITICAL]) == 1);
    assert(tiku_energy_is_critical(&dummy[TIKU_ENERGY_MAX_CRITICAL]) == 1);

    /* Reset clears all entries */
    tiku_energy_critical_reset();
    assert(tiku_energy_is_critical(&dummy[1]) == 0);
    assert(tiku_energy_is_critical(&dummy[TIKU_ENERGY_MAX_CRITICAL]) == 0);

    printf("critical: OK\n");
}

/* Run the scheduler until it has no work. Fails if it never goes idle */
static void run_until_idle(void)
{
    int passes = 0;

    while (tiku_sched_run_once()) {
        assert(++passes < 100);
    }
}

/* Let the time between two voltage readings pass */
extern tiku_clock_time_t host_ticks;
static void run_one_interval(void)
{
    host_ticks += TIKU_ENERGY_CHECK_TICKS;
    tiku_timer_request_poll();
    run_until_idle();
}

/* Start the radio and pause at a low voltage */
static void start_paused_radio(void)
{
    sends = 0;
    tiku_energy_watcher_reset();
    tiku_energy_critical_reset();
    tiku_energy_set_source(fake_source);
    tiku_process_init();
    tiku_timer_init();
    assert(tiku_process_register("radio", &radio) >= 0);
    fake_mv = 2100;
    run_until_idle();
    tiku_process_poll(&radio);
    run_until_idle();
    assert(sends == 0);
}

static void test_scheduler(void)
{
    /* The scheduler wakes a paused process once the voltage recovers */
    start_paused_radio();
    fake_mv = 2900;
    run_until_idle();
    assert(sends == 0);
    run_one_interval();
    assert(sends == 1);

    /* A process that exits while paused is not polled again */
    start_paused_radio();
    tiku_process_exit(&radio);
    tiku_process_start(&radio, NULL);
    fake_mv = 2900;
    run_one_interval();
    assert(sends == 0);

    /* A process stopped while paused is skipped */
    start_paused_radio();
    tiku_process_stop(radio.pid);
    fake_mv = 2900;
    run_one_interval();
    assert(sends == 0);
    printf("scheduler: OK\n");
}

int main(void)
{
    test_source();
    test_wait_energy();
    test_two_thresholds();
    test_critical();
    test_scheduler();
    printf("all energy tests passed\n");
    return 0;
}
