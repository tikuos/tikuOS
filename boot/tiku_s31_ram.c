/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_s31_ram.c - S31 shell assembly with optional native Wi-Fi services.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <tiku.h>
#include <arch/esp32s31/tiku_runtime_arch.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/threads/tiku_thread.h>
#include <shell/tiku_shell.h>
#if TIKU_MEM_NVM_ENABLE
#include "tiku_boot.h"
#include "tiku_boot_vfs.h"
#include <kernel/cpu/tiku_stack.h>
#include <kernel/memory/tiku_nvm_sync.h>
#include <kernel/cpu/tiku_rtc.h>
static unsigned services_ready;
tiku_boot_stage_e tiku_boot_get_stage(void)
{ return services_ready ? TIKU_BOOT_STAGE_COMPLETE : TIKU_BOOT_STAGE_SERVICES; }
int tiku_boot_is_complete(void) { return services_ready; }
#endif
#if TIKU_S31_WIFI_ENABLE
#include "tiku_boot_s31_net.h"
#include <drivers/wifi/esp/tiku_drv_wifi_esp.h>
#endif
#ifdef TIKU_APPLICATION_HEADER
#include TIKU_APPLICATION_HEADER
#endif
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
#if TIKU_S31_SERVICES_TEST
    extern void tiku_s31_services_test(void);
    tiku_s31_services_test();
#endif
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
#if TIKU_MEM_NVM_ENABLE
    tiku_stack_paint();
    tiku_rtc_init();
    if (tiku_boot_vfs_init()) tiku_s31_fatal("namespace init");
    services_ready = 1;
#endif
    tiku_shell_init();
    tiku_watchdog_config(TIKU_WDT_MODE_WATCHDOG, TIKU_WDT_SRC_ACLK,
                         65535u, 0, 1);
    tiku_cpu_irq_enable();
#ifdef TIKU_APPLICATION_HEADER
    tiku_s31_report("application_started", (uint32_t)tiku_application_start());
#endif
#if TIKU_S31_WIFI_ENABLE
#ifdef TIKU_APPLICATION_HEADER
    tiku_boot_s31_net_start(1);
#else
    if (tiku_drv_wifi_esp.init()) tiku_s31_fatal("Wi-Fi init");
    tiku_boot_s31_net_start(0);
#endif
#endif
    tiku_sched_start(&tiku_shell_process, NULL);
    for (;;) {
        while (tiku_sched_run_once()) { }
        tiku_watchdog_kick();
#if TIKU_MEM_NVM_ENABLE
        tiku_nvm_sync_poll();
#endif
        tiku_atomic_enter();
        if (!tiku_sched_has_pending()) {
            if (tiku_thread_worker_ready()) tiku_thread_kernel_block();
            else __asm__ volatile ("wfi" ::: "memory");
        }
        tiku_atomic_exit();
    }
}
