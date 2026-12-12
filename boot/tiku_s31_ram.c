/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_s31_ram.c - S31 shell for the shell and flash-shell profiles.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <tiku.h>
#include <arch/esp32s31/tiku_runtime_arch.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/threads/tiku_thread.h>
#include <shell/tiku_shell.h>
#ifdef TIKU_S31_FLASH_BOOT
#include <arch/esp32s31/tiku_image_desc.h>
#endif

/** @brief Start the UART shell and dispatch processes on CPU0. */
int main(void)
{
    tiku_s31_runtime_init();
    tiku_uart_init();
    tiku_clock_arch_delay(150000);
    int memory_result = tiku_s31_memory_init();
    if (memory_result) {
        tiku_s31_report("memory_result", (uint32_t)memory_result);
        tiku_s31_fatal("shell memory init");
    }
    tiku_clock_init();
    tiku_sched_init();
    tiku_s31_puts("TIKU S31 SRAM shell v1\n");
    tiku_mem_stats_t memory;
    if (tiku_tier_stats(TIKU_MEM_PSRAM, &memory) != TIKU_MEM_OK)
        tiku_s31_fatal("shell PSRAM tier");
    tiku_s31_report("psram_tier_bytes", memory.total_bytes);
#ifdef TIKU_S31_FLASH_BOOT
    tiku_s31_puts("flash_project=");
    tiku_s31_puts(tiku_s31_image_project());
    tiku_s31_puts("\n");
#endif
    tiku_shell_init();
    tiku_watchdog_config(TIKU_WDT_MODE_WATCHDOG, TIKU_WDT_SRC_ACLK,
                         65535u, 0, 1);
    tiku_cpu_irq_enable();
    tiku_sched_start(&tiku_shell_process, NULL);
    for (;;) {
        while (tiku_sched_run_once()) { }
        tiku_watchdog_kick();
        tiku_atomic_enter();
        if (!tiku_sched_has_pending()) {
            if (tiku_thread_worker_ready()) tiku_thread_kernel_block();
            else __asm__ volatile ("wfi" ::: "memory");
        }
        tiku_atomic_exit();
    }
}
