/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_power_policy.c - the idle mode the scheduler enters, chosen by name.
 *
 * A choice that keeps console input is saved and taken again at boot.  The
 * scheduler calls policy_idle(), which checks the wake sources again before
 * each sleep because a driver can disarm one.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_power_policy.h"
#include <kernel/memory/tiku_mem.h>
#include <kernel/scheduler/tiku_sched.h>
#include <hal/tiku_wake_hal.h>
#include <string.h>

/*---------------------------------------------------------------------------*/
/* STATE                                                                     */
/*---------------------------------------------------------------------------*/

/** The mode policy_idle() enters while it is the scheduler's hook. */
static tiku_cpu_idle_mode_t selected = TIKU_CPU_IDLE_LIGHT;

/* The mode saved for the next boot beside its complement: a save torn
 * between the two words leaves a pair that does not match, which the boot
 * ignores.  The cell stores its gate last. */
static TIKU_DURABLE struct {
    uint32_t mode;
    uint32_t inverse;
} saved_policy;
TIKU_PERSIST_CELL(saved_policy_cell, saved_policy, 0x504F4C31UL, NULL, 0);

/** Policy names, indexed by tiku_cpu_idle_mode_t. */
static const char *const mode_tokens[] = { "off", "light", "deep", "deepest" };

#define MODE_COUNT  (sizeof(mode_tokens) / sizeof(mode_tokens[0]))

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief 1 when the saved pair is whole and names a mode. */
static int
saved_valid(void)
{
    return tiku_persist_cell_valid(&saved_policy_cell) &&
           saved_policy.inverse == ~saved_policy.mode &&
           saved_policy.mode < MODE_COUNT;
}

/** @brief Save @p mode for the next boot, unless it is saved already. */
static void
policy_save(tiku_cpu_idle_mode_t mode)
{
    uint32_t value[2];

    if (saved_valid() && saved_policy.mode == (uint32_t)mode) {
        return;
    }
    value[0] = (uint32_t)mode;
    value[1] = ~value[0];
    (void)tiku_persist_cell_commit_status(&saved_policy_cell, value,
                                          sizeof value);
}

/**
 * @brief Is a source that wakes @p mode armed?  Always true for off.
 */
static int
wake_armed(tiku_cpu_idle_mode_t mode)
{
    tiku_wake_sources_t wake;

    if (mode == TIKU_CPU_IDLE_OFF) {
        return 1;
    }
    tiku_wake_arch_query(&wake);
    return (wake.sources & tiku_cpu_idle_mode_wakes(mode)) != 0u;
}

/**
 * @brief The scheduler's idle hook while a policy mode is set.
 *
 * Enters the chosen mode, or light sleep, which every source wakes, when no
 * source that wakes the chosen mode is still armed.
 */
static void
policy_idle(void)
{
    tiku_cpu_idle_mode_t mode = selected;

    if (!wake_armed(mode)) {
        mode = TIKU_CPU_IDLE_LIGHT;
    }
    tiku_cpu_idle_hook(mode)();
}

/*---------------------------------------------------------------------------*/
/* QUERIES                                                                   */
/*---------------------------------------------------------------------------*/

int
tiku_power_policy_supported(tiku_cpu_idle_mode_t mode)
{
    tiku_cpu_idle_enter_t hook;

    if ((unsigned)mode >= MODE_COUNT) {
        return 0;
    }
    if (mode == TIKU_CPU_IDLE_OFF) {
        return 1;
    }
    hook = tiku_cpu_idle_hook(mode);
    if (hook == NULL) {
        return 0;
    }
    if (mode == TIKU_CPU_IDLE_LIGHT) {
        return 1;
    }
    if (hook == tiku_cpu_idle_hook(TIKU_CPU_IDLE_LIGHT)) {
        return 0;
    }
    return mode != TIKU_CPU_IDLE_DEEPEST ||
           hook != tiku_cpu_idle_hook(TIKU_CPU_IDLE_DEEP);
}

int
tiku_power_policy_loses_console(tiku_cpu_idle_mode_t mode)
{
    return mode != TIKU_CPU_IDLE_OFF &&
           (tiku_cpu_idle_mode_wakes(mode) & TIKU_WAKE_UART_RX) == 0u;
}

int
tiku_power_policy_get(void)
{
    tiku_sched_idle_hook_t hook = tiku_sched_get_idle_hook();
    unsigned mode;

    if (hook == policy_idle) {
        return (int)selected;
    }
    if (hook == NULL) {
        return TIKU_CPU_IDLE_OFF;
    }
    for (mode = TIKU_CPU_IDLE_LIGHT; mode < MODE_COUNT; mode++) {
        if (hook == tiku_cpu_idle_hook((tiku_cpu_idle_mode_t)mode)) {
            return (int)mode;
        }
    }
    return TIKU_POWER_CUSTOM;
}

const char *
tiku_power_policy_token(int mode)
{
    if (mode < 0 || (unsigned)mode >= MODE_COUNT) {
        return "custom";
    }
    return mode_tokens[mode];
}

int
tiku_power_policy_parse(const char *token)
{
    unsigned mode;

    if (token == NULL) {
        return -1;
    }
    for (mode = 0; mode < MODE_COUNT; mode++) {
        if (strcmp(token, mode_tokens[mode]) == 0) {
            return (int)mode;
        }
    }
    return -1;
}

const char *
tiku_power_policy_mode_name(void)
{
    int mode = tiku_power_policy_get();

    if (mode == TIKU_POWER_CUSTOM) {
        return "custom";
    }
    return tiku_cpu_idle_mode_name((tiku_cpu_idle_mode_t)mode);
}

/*---------------------------------------------------------------------------*/
/* SETTER                                                                    */
/*---------------------------------------------------------------------------*/

int
tiku_power_policy_set(tiku_cpu_idle_mode_t mode, uint8_t allow_console_loss)
{
    if ((unsigned)mode >= MODE_COUNT) {
        return TIKU_POWER_INVALID;
    }
    if (!tiku_power_policy_supported(mode)) {
        return TIKU_POWER_UNSUPPORTED;
    }
    if (tiku_power_policy_loses_console(mode) && !allow_console_loss) {
        return TIKU_POWER_ACK_REQUIRED;
    }
    if (!wake_armed(mode)) {
        return TIKU_POWER_NO_WAKE;
    }

    selected = mode;
    /* A mode the tick cannot end keeps the scheduler awake while a timer is
     * armed, or the timer's deadline would pass unseen. */
    tiku_sched_set_idle_tick_wakes(
        (uint8_t)tiku_cpu_idle_mode_wakes_on_tick(mode));
    tiku_sched_set_idle_hook(mode == TIKU_CPU_IDLE_OFF ? NULL : policy_idle);
    if (!tiku_power_policy_loses_console(mode)) {
        policy_save(mode);
    }
    return TIKU_POWER_OK;
}

void
tiku_power_policy_boot(void)
{
    if (saved_valid()) {
        (void)tiku_power_policy_set((tiku_cpu_idle_mode_t)saved_policy.mode,
                                    0u);
    }
}
