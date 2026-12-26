/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * main.c - Main application entry point
 *
 * System initialization and main event loop for the Tiku Operating System.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku.h"
#include "boot/tiku_boot.h"
#if TIKU_P4X_PSRAM_BOOT
#include "boot/tiku_p4x_psram.h"
#endif
#include "kernel/scheduler/tiku_sched.h"

#if TEST_ENABLE
#include "tests/test_runner.h"
#endif

#if defined(HAS_TIKUKITS) && defined(HAS_EXAMPLES)
#include "examples/kits/example_kits_runner.h"
#endif

#include "boot/tiku_boot_vfs.h"
#ifdef TIKU_APPLICATION_HEADER
#include TIKU_APPLICATION_HEADER
#endif

#if TIKU_DRV_WIFI_IPC_ENABLE && TIKU_KITS_NET_WIFI_ENABLE
#include "tikukits/net/wifi/tiku_kits_net_wifi.h"
#endif
#if defined(PLATFORM_ESP32S31) && TIKU_S31_WIFI_ENABLE && TIKU_KITS_NET_WIFI_ENABLE
#include "boot/tiku_boot_s31_net.h"
#endif

#if TIKU_SHELL_ENABLE
#include "shell/tiku_shell.h"
#endif

#if TIKU_INIT_ENABLE
#include "kernel/memory/tiku_nvm_map.h"
#include "services/init/tiku_init.h"
#endif

#if TIKU_MCP_ENABLE
#include "services/tinymcp/tiku_mcp.h"
#endif

#if (TIKU_NET_MGR_ENABLE + 0)
#include "services/net/tiku_net_mgr.h"
#endif

#ifdef TIKU_BASIC_EMBEDDED
#include "basic/tiku_basic.h"
extern const char tiku_basic_embedded_src[];
#endif

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

/**
 * @brief Main application entry point
 *
 * Turns the watchdog off and boots; then, each where built, the power autorun
 * or turbo benchmark (neither returns), shell, embedded BASIC and init load;
 * then the VFS tree, the drivers, tests or kit examples, and the scheduler.
 *
 * @return 0, reached only after tiku_sched_stop() ends the scheduler loop
 */
int main(void) {
#if TIKU_P4X_PSRAM_BOOT
  tiku_p4x_psram_boot();
#else
  int ret;

  /* The watchdog goes off before any other init: on MSP430 it runs from
   * reset. */
  tiku_watchdog_off();

  /* The boot sequence (boot/tiku_boot.c): CPU and its rate; memory, then
   * the saved CPU rate; the console and the system clock; then the
   * scheduler, which starts processes and both timer services. */
  ret = tiku_cpu_full_init(MAIN_CPU_FREQ);
  if (ret != TIKU_BOOT_SUCCESS) {
    MAIN_PRINTF("ERROR: Boot failed at stage %d\n", (int)tiku_boot_get_stage());
    while (1) { /* halt */ }
  }

  MAIN_PRINTF("TikuOS starting up...\n");

  MAIN_PRINTF("Boot complete\n");

#if defined(TIKU_POWER_AUTORUN) && TIKU_POWER_AUTORUN
  /* Deep-sleep measurement firmware: runs the console-free power staircase
   * (tiku_ambiq_power_autorun) and never reaches the scheduler. */
  {
    extern void tiku_ambiq_power_autorun(void);
    MAIN_PRINTF("POWER AUTORUN: spin3s / idle8s / deep30s / "
                "spin2s / deep20s, repeat.\n");
    MAIN_PRINTF("Unplug J16 (J-Link) and power via the Apollo5 USB connector\n");
    MAIN_PRINTF("for the real deep-sleep measurement; reconnect J16 to flash.\n");
    tiku_ambiq_power_autorun();
  }
#endif

#if TIKU_TURBO_BENCH
  /* Frequency-scaling benchmark firmware (TikuBench turbo_bench.c): runs
   * TikuKits workloads after tiku_cpu_freq_init(96) and again after
   * tiku_cpu_freq_init(192), which on Ambiq select low-power mode and turbo,
   * prints serial markers the host times, then halts here. */
  {
    extern void turbo_bench_run(void);
    turbo_bench_run();
  }
  for (;;) { /* benchmark complete -- halt */ }
#endif

#if TIKU_SHELL_ENABLE
  tiku_shell_init();
#endif
#if TIKU_MCP_ENABLE
  /* The console channel, the shell pump that runs requests, and the
   * process that reports watched nodes; /sys/mcp is a boot mount below. */
  tiku_mcp_init();
#endif

#ifdef TIKU_BASIC_EMBEDDED
  /* Build-time-embedded BASIC program, parsed and run here: after the shell
   * init, before the VFS tree, the drivers and the scheduler.  It returns
   * when the program ends (END, STOP or past its last line); the scheduler
   * then takes over, with a shell prompt when the shell is built. */
  tiku_basic_run_source(tiku_basic_embedded_src);
#endif

#if TIKU_INIT_ENABLE
  /* Loads the init entries without running them.  The shell process runs
   * them in its first pass (tiku_shell.c), once its command table and
   * console backend exist and after the VFS tree and the drivers below. */
  tiku_nvm_map_init();
  tiku_init_load();
#endif

#if (TIKU_NET_MGR_ENABLE + 0)
  tiku_net_boot_prepare();
#endif
  /* /proc is assembled here: a process registered after this point gets a
   * /proc/<pid> directory only in a build with TIKU_PROCESS_RESOURCES_ENABLE,
   * which refreshes the tree. */
  ret = tiku_boot_vfs_init();
  if (ret != 0) {
    MAIN_PRINTF("ERROR: VFS assembly failed (%d)\n", ret);
    while (1) { /* halt */ }
  }

  /* Publishes /sys/drivers and runs init() of each driver in the table;
   * with HAS_DRIVERS=0 the table is empty.  See drivers.md. */
  {
    extern void tiku_drv_init_all(void);
    tiku_drv_init_all();
  }
#if (TIKU_NET_MGR_ENABLE + 0)
  tiku_net_boot_start();
#else
#if TIKU_DRV_WIFI_IPC_ENABLE && TIKU_KITS_NET_WIFI_ENABLE
  (void)tiku_kits_net_wifi_init();
#endif
#if defined(PLATFORM_ESP32S31) && TIKU_S31_WIFI_ENABLE && TIKU_KITS_NET_WIFI_ENABLE
  /* The registry has initialised the radio driver; IPv4 follows the
   * radio's station and access-point state from a process. */
  tiku_boot_s31_net_start();
#endif
#endif

#if TEST_ENABLE
  test_run_all();
#endif

#if defined(HAS_TIKUKITS) && defined(HAS_EXAMPLES) && TIKU_EXAMPLES_ENABLE
  example_kits_run();
#endif

#if TIKU_APPS_ENABLE
  MAIN_PRINTF("App mode active\n");
#endif

#ifdef TIKU_APPLICATION_HEADER
  ret = tiku_application_start();
  MAIN_PRINTF("Application started: %d\n", ret);
#endif

#endif

  /* The scheduler loop dispatches events and runs the processes. */
  MAIN_PRINTF("Entering scheduler\n");
  tiku_sched_loop();

  /* Reached only after tiku_sched_stop(). */
  return 0;
}
