/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_ps.c - "ps" command implementation
 *
 * Walks the process registry by pid and prints each process's state, SRAM
 * and NVM use and name, then the event-queue fill.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_shell_cmd_ps.h"
#if TIKU_PROCESS_RESOURCES_ENABLE
#include <kernel/process/tiku_process_resources.h>
#endif
#include <shell/tiku_shell.h>     /* SHELL_PRINTF via tiku_shell_io.h */
#include <kernel/memory/tiku_nvm_map.h>  /* TIKU_DEVICE_NVM_LABEL */
#include <kernel/process/tiku_process.h>

/*---------------------------------------------------------------------------*/
/* COMMAND IMPLEMENTATION                                                    */
/*---------------------------------------------------------------------------*/

void
tiku_shell_cmd_ps(uint8_t argc, const char *argv[])
{
    struct tiku_process *p;
    uint8_t i;

    (void)argc;
    (void)argv;

#if TIKU_PROCESS_IMAGE_ENABLE
    tiku_process_image_bytes_t other = tiku_process_image.total;
    SHELL_PRINTF("PID STATE     SRAM(img) PSRAM(img) Flash(img) PSRAM(res) Wakes Name\n");
#elif TIKU_PROCESS_RESOURCES_ENABLE
    SHELL_PRINTF("PID  STATE       SRAM   %-4s  PSRAM(res)  NAME\n", TIKU_DEVICE_NVM_LABEL);
#else
    SHELL_PRINTF("PID  STATE     SRAM  %-4s  NAME\n", TIKU_DEVICE_NVM_LABEL);
    SHELL_PRINTF("---  --------  ----  ----  ---------------\n");
#endif

    for (i = 0; i < TIKU_PROCESS_MAX; i++) {
        p = tiku_process_get((int8_t)i);
        if (p == NULL) {
            continue;
        }
#if TIKU_PROCESS_IMAGE_ENABLE
        const tiku_process_image_bytes_t *bytes = tiku_process_image_bytes(p);
        SHELL_PRINTF("%3u %-8s", i, tiku_process_state_str(p->state));
        if (bytes) {
            SHELL_PRINTF(" %9lu %10lu %10lu", (unsigned long)bytes->sram,
                         (unsigned long)bytes->psram, (unsigned long)bytes->flash);
            other.sram -= bytes->sram;
            other.psram -= bytes->psram;
            other.flash -= bytes->flash;
        } else {
            SHELL_PRINTF(" %9s %10s %10s", "-", "-", "-");
        }
        if (p->resources)
            SHELL_PRINTF(" %10lu", (unsigned long)tiku_process_psram_reserved(p));
        else
            SHELL_PRINTF(" %10s", "-");
        SHELL_PRINTF(" %5u", (unsigned)p->wake_count);
#else
        SHELL_PRINTF("%3u  %-8s %6lu %6lu",
                   i,
                   tiku_process_state_str(p->state),
                   (unsigned long)tiku_process_sram_used(p),
                   (unsigned long)tiku_process_fram_used(p));
#if TIKU_PROCESS_RESOURCES_ENABLE
        SHELL_PRINTF("  %10lu", (unsigned long)tiku_process_psram_reserved(p));
#endif
#endif
        SHELL_PRINTF("  %s\n", p->name ? p->name : "(null)");
    }

#if TIKU_PROCESS_IMAGE_ENABLE
    SHELL_PRINTF("Shared/other %9lu %10lu %10lu\n", (unsigned long)other.sram,
                 (unsigned long)other.psram, (unsigned long)other.flash);
    SHELL_PRINTF("Image total  %9lu %10lu %10lu\n",
                 (unsigned long)tiku_process_image.total.sram,
                 (unsigned long)tiku_process_image.total.psram,
                 (unsigned long)tiku_process_image.total.flash);
    SHELL_PRINTF("Bytes: img=linked footprint, res=arena capacity, -=unreported\n");
#else
    SHELL_PRINTF("---\n");
#endif
    SHELL_PRINTF("%u process(es) registered\n", tiku_process_count());
    SHELL_PRINTF("Event queue: %u/%u\n",
                tiku_process_queue_length(), TIKU_QUEUE_SIZE);
}
