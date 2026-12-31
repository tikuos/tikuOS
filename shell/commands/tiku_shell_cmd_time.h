/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_time.h - how long an operation of a shell command took.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_SHELL_CMD_TIME_H_
#define TIKU_SHELL_CMD_TIME_H_

#include "tiku.h"
#include <kernel/timers/tiku_clock.h>
#include <kernel/timers/tiku_htimer.h>

/**
 * @brief Hardware-timer counts, TIKU_HTIMER_SECOND a second, since the moments
 *        @p tick (tiku_clock_time()) and @p fine (TIKU_HTIMER_NOW()).
 *
 * The timer's count may turn over within one operation.  The tick is coarse
 * but says how many turns there were.
 */
static inline uint32_t tiku_cmd_since(tiku_clock_time_t tick,
                                      tiku_htimer_clock_t fine)
{
    const uint32_t turn = (uint32_t)(tiku_htimer_clock_t)~0u;
    uint32_t rough = (uint32_t)((uint64_t)(tiku_clock_time_t)
                                (tiku_clock_time() - tick) *
                                TIKU_HTIMER_SECOND / TIKU_CLOCK_SECOND);
    uint32_t part = (tiku_htimer_clock_t)(TIKU_HTIMER_NOW() - fine);

    if (turn == 0xFFFFFFFFu) {
        return part;
    }
    return part + (rough - part + turn / 2u) / (turn + 1u) * (turn + 1u);
}

#endif /* TIKU_SHELL_CMD_TIME_H_ */
