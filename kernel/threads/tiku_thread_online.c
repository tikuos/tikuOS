/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread_online.c - the online core count, kept across boots.
 *
 * A save commits the count and its complement through a persist cell; the
 * boot takes the count back only when both agree.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <kernel/threads/tiku_thread.h>
#include <kernel/memory/tiku_mem.h>

#if TIKU_CPU_CORES > 1

static TIKU_DURABLE struct {
    uint32_t n;
    uint32_t inverse;
} saved_online;
TIKU_PERSIST_CELL(saved_online_cell, saved_online, 0x434F5245UL, NULL, 0);

void tiku_thread_online_boot(void)
{
    if (tiku_persist_cell_valid(&saved_online_cell) &&
        saved_online.inverse == ~saved_online.n &&
        saved_online.n >= 1u && saved_online.n <= TIKU_CPU_CORES) {
        (void)tiku_thread_cores_set_online((uint8_t)saved_online.n);
    }
}

int tiku_thread_online_save(uint8_t n)
{
    uint32_t value[2];

    if (tiku_thread_cores_set_online(n) != 0) {
        return -1;
    }
    value[0] = n;
    value[1] = ~value[0];
    return tiku_persist_cell_commit_status(&saved_online_cell, value,
                                           sizeof value) == TIKU_MEM_OK
               ? 0 : -1;
}

#endif /* TIKU_CPU_CORES > 1 */
