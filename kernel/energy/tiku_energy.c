#include "tiku_energy.h"
#include <kernel/process/tiku_process.h>
#include <stddef.h>

struct energy_waiter {
    struct tiku_process *proc;
    uint16_t min_mv;
};

// Current source is null until set
static tiku_energy_source_t energy_source;
static struct energy_waiter waiters[TIKU_ENERGY_MAX_WAITERS];

void tiku_energy_set_source(tiku_energy_source_t source)
{
    energy_source = source;
}

uint16_t tiku_energy_mv(void)
{
    if (energy_source == NULL) {
        return TIKU_ENERGY_MV_UNKNOWN;
    }
    return energy_source();
}

void tiku_energy_wait_register(struct tiku_process *proc, uint16_t min_mv)
{
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc == proc) {
            waiters[i].min_mv = min_mv;
            return;
        }
    }
    // Otherwise claim the first free slot
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc == NULL) {
            waiters[i].proc = proc;
            waiters[i].min_mv = min_mv;
            return;
        }
    }
}

void tiku_energy_wait_unregister(struct tiku_process *proc)
{
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc == proc) {
            waiters[i].proc = NULL;
            waiters[i].min_mv = 0;
            return;
        }
    }
}

void tiku_energy_watcher_poll(void)
{
    int any = 0;
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc != NULL) { 
            any = 1; 
            break; 
        }
    }
    if (!any) return;

    uint16_t current_mv = tiku_energy_mv();

    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        if (waiters[i].proc != NULL && waiters[i].proc->is_running && current_mv >= waiters[i].min_mv) { 
            tiku_process_poll(waiters[i].proc);
        }
    }
}

void tiku_energy_watcher_reset(void)
{
    for (int i = 0; i < TIKU_ENERGY_MAX_WAITERS; i++) {
        waiters[i].proc = NULL;
        waiters[i].min_mv = 0;
    }
}