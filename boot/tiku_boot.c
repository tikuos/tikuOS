/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_boot.c - the kernel boot sequence.
 *
 * Runs the CPU, memory, peripheral and service stages in order, with the
 * per-port steps each stage needs, and records the stage reached.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_boot.h"
#if defined(PLATFORM_STM32N6)
#include <arch/stm32n6/tiku_xspi_arch.h>
#include <arch/stm32n6/tiku_sram_arch.h>
#elif defined(PLATFORM_ESP32C61)
#include <arch/esp32c61/tiku_flash_arch.h>
#include <arch/esp32c61/tiku_psram_arch.h>
#include <arch/esp32c61/tiku_xip_arch.h>
#elif defined(PLATFORM_ESP32C3)
#include <arch/esp32c3/tiku_flash_arch.h>
#include <arch/esp32c3/tiku_sleep_arch.h>
#include <arch/esp32c3/tiku_xip_arch.h>
#include <services/console/tiku_usb_serial_jtag.h>
#elif defined(PLATFORM_ESP32P4)
#include <arch/esp32p4/tiku_nvm_arch.h>
#include <arch/esp32p4/tiku_psram_arch.h>
#include <services/console/tiku_usb_serial_jtag.h>
#elif defined(PLATFORM_ESP32C5)
#include <arch/esp32c5/tiku_flash_arch.h>
#include <services/console/tiku_usb_serial_jtag.h>
#elif defined(PLATFORM_ESP32S31)
#include <arch/esp32s31/tiku_mem_arch.h>
#include <arch/esp32s31/tiku_runtime_arch.h>
#endif
#include <kernel/cpu/tiku_stack.h>   /* stack-paint for /sys/mem/stack_free */
#include "kernel/cpu/tiku_common.h"
#include "kernel/memory/tiku_mem.h"
#include "kernel/timers/tiku_clock.h"
#include "kernel/scheduler/tiku_sched.h"
#include <kernel/cpu/tiku_power_policy.h>
#include <hal/tiku_cpu_cores.h>
#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
#include "kernel/threads/tiku_thread.h"
#endif
#if TIKU_IPC_ENABLE
#include "tiku_boot_ipc.h"
#endif
#if (TIKU_MAILBOX_ENABLE + 0)
#include <services/mailbox/tiku_mailbox_vfs.h>
#endif
#include "hal/tiku_cpu.h"        /* tiku_cpu_irq_enable() at boot-complete */
#if defined(PLATFORM_MSP430)
#include "arch/msp430/tiku_uart_arch.h"
#elif defined(PLATFORM_RP2350)
#include "arch/arm-rp2350/tiku_uart_arch.h"
#if defined(TIKU_CONSOLE_USB)
#include "arch/arm-rp2350/tiku_usb_cdc_arch.h"
#endif
#elif defined(PLATFORM_AMBIQ)
#include "arch/ambiq/tiku_uart_arch.h"
#elif defined(PLATFORM_NORDIC)
#if defined(TIKU_CONSOLE_USB)
#include "arch/nordic/tiku_usb_cdc_arch.h"
#endif
#endif

/*---------------------------------------------------------------------------*/
/* PRIVATE VARIABLES                                                         */
/*---------------------------------------------------------------------------*/

/** Current boot stage */
static tiku_boot_stage_e current_boot_stage = TIKU_BOOT_STAGE_INIT;

/** 1 once every stage has run */
static volatile int boot_complete = 0;

/*---------------------------------------------------------------------------*/
/* PRIVATE FUNCTION PROTOTYPES                                               */
/*---------------------------------------------------------------------------*/

static int tiku_boot_init_cpu(unsigned int cpu_freq);
static int tiku_boot_init_memory(void);
static int tiku_boot_init_peripherals(void);
static int tiku_boot_init_services(void);

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

int
tiku_cpu_full_init(unsigned int cpu_freq)
{
    int result;

    current_boot_stage = TIKU_BOOT_STAGE_INIT;

    boot_complete = 0;

    /* At the shallowest call depth of boot, fills the stack below this frame
     * down to the arch's stack bottom, for /sys/mem/stack_free.  An arch
     * that declares no stack bottom paints nothing. */
    tiku_stack_paint();

    /* CPU initialization stage */
    current_boot_stage = TIKU_BOOT_STAGE_CPU;
    MAIN_PRINTF("Boot: CPU init\n");

    result = tiku_boot_init_cpu(cpu_freq);
    if (result != TIKU_BOOT_SUCCESS) {
        return result;
    }
    MAIN_PRINTF("Boot: CPU done\n");

    /* Memory initialization stage */
    current_boot_stage = TIKU_BOOT_STAGE_MEMORY;
    MAIN_PRINTF("Boot: Memory init\n");

    result = tiku_boot_init_memory();
    if (result != TIKU_BOOT_SUCCESS) {
        return result;
    }
    MAIN_PRINTF("Boot: Memory done\n");

    /* Applies the CPU-rate preference that tiku_mem_init() restored, before
     * the clock and peripherals start.  On Nordic the call does nothing: that
     * port picks its rate earlier, from RRAM. */
    tiku_cpu_freq_boot_apply();
#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
    /* The online core count /sys/cpu/online saved, before a worker starts. */
    tiku_thread_online_boot();
#endif

    /* Peripheral initialization stage */
    current_boot_stage = TIKU_BOOT_STAGE_PERIPHERALS;
    MAIN_PRINTF("Boot: Peripherals init\n");

    result = tiku_boot_init_peripherals();
    if (result != TIKU_BOOT_SUCCESS) {
        return result;
    }
    MAIN_PRINTF("Boot: Peripherals done\n");

    /* System services initialization stage */
    current_boot_stage = TIKU_BOOT_STAGE_SERVICES;
    MAIN_PRINTF("Boot: Services init\n");

    result = tiku_boot_init_services();
    if (result != TIKU_BOOT_SUCCESS) {
        return result;
    }
    MAIN_PRINTF("Boot: Services done\n");

    /* Mark boot as complete */
    current_boot_stage = TIKU_BOOT_STAGE_COMPLETE;

#if defined(PLATFORM_AMBIQ) || defined(PLATFORM_RP2350) || \
    defined(PLATFORM_NORDIC) || defined(PLATFORM_STM32N6) || \
    defined(PLATFORM_RA8P1) || defined(PLATFORM_ESP32C61) || defined(PLATFORM_ESP32C5) || \
    defined(PLATFORM_ESP32P4) || defined(PLATFORM_ESP32S31) || \
    defined(PLATFORM_ESP32C3)
    /* Interrupts stay masked from reset to here (cpsid i in each Cortex-M
     * tiku_crt_early.c, mstatus.MIE clear on the RISC-V ports), so no ISR
     * runs against half-built kernel state.  Everything an ISR touches exists
     * once tiku_sched_init() has built the process queue, and interrupts are
     * unmasked here for work that runs before or instead of the scheduler:
     * TEST_ENABLE, TIKU_TURBO_BENCH, the power autorun, embedded BASIC.  With
     * interrupts masked the tick does not advance, and WFI wakes on a pending
     * IRQ without running its ISR.  tiku_sched_loop() unmasks again; the call
     * is idempotent.  On MSP430 GIE stays clear until tiku_sched_loop() sets
     * it. */
    tiku_cpu_irq_enable();
#endif

    boot_complete = 1;
    MAIN_PRINTF("Boot: complete\n");

    return TIKU_BOOT_SUCCESS;
}

tiku_boot_stage_e
tiku_boot_get_stage(void)
{
    return current_boot_stage;
}

int
tiku_boot_is_complete(void)
{
    return boot_complete;
}

/*---------------------------------------------------------------------------*/
/* PRIVATE FUNCTIONS                                                         */
/*---------------------------------------------------------------------------*/

/**
 * @brief Arch CPU boot, the board's boot pad levels, then the CPU clock at
 *        @p cpu_freq.
 * @param cpu_freq Boot CPU rate: MHz, or on MSP430 a DCO preset index
 * @return TIKU_BOOT_SUCCESS
 */
static int
tiku_boot_init_cpu(unsigned int cpu_freq)
{
    tiku_cpu_boot_init();
#if defined(TIKU_BOARD_PINS_SAFE_INIT) && !defined(PLATFORM_MSP430)
    /* The MSP430 boot applies these itself, before it unlocks its pins. */
    TIKU_BOARD_PINS_SAFE_INIT();
#endif
    tiku_cpu_freq_init(cpu_freq);

    return TIKU_BOOT_SUCCESS;
}

/**
 * @brief Durable-memory backends, tiku_mem_init(), then the tier allocator.
 * @return TIKU_BOOT_SUCCESS, or TIKU_BOOT_ERROR when the ESP32-C5 flash, the
 *         ESP32-P4 PSRAM or its tier attach, or the ESP32-S31 memory
 *         start-up fails
 */
static int
tiku_boot_init_memory(void)
{
#if defined(PLATFORM_STM32N6)
    /* The XSPI NOR starts first: tiku_mem_init() restores the durable mirror
     * from it.  When it fails, boot continues from SRAM and the durable
     * region keeps its reset contents. */
    (void)tiku_xspi_init();
#elif defined(PLATFORM_ESP32C61) || defined(PLATFORM_ESP32C3)
#if defined(PLATFORM_ESP32C3)
    tiku_esp32c3_sleep_boot();
#endif
    /* The flash starts first: tiku_mem_init() restores the durable mirror
     * from it. */
    (void)tiku_flash_init();
#elif defined(PLATFORM_ESP32C5)
    if (tiku_flash_init() != TIKU_FLASH_OK) { return TIKU_BOOT_ERROR; }
#elif defined(PLATFORM_ESP32P4)
    /* A corrupt mirror keeps commits disabled; do not replace it at boot. */
    (void)tiku_p4_nvm_init();
#elif defined(PLATFORM_ESP32S31)
    /* tiku_s31_memory_init() does the work of tiku_mem_init() and
     * tiku_tier_init() below: PSRAM, flash storage with the durable mirrors,
     * the MPU, moved persist cells and the tier allocator.  The region
     * registry goes first, as there: persist and arena registrations check
     * their buffers against it. */
    {
        tiku_mem_arch_size_t count;
        const tiku_mem_region_t *table = tiku_region_arch_get_table(&count);
        tiku_region_init(table, count);
        int result = tiku_s31_memory_init();
        if (result != 0) tiku_s31_report("memory_result", (uint32_t)result);
#if TIKU_S31_SERVICES_TEST
        /* The durable guard's probe (TikuBench/tests/esp32s31/test_services.c)
         * needs the store and the MPU this stage set up. */
        else {
            extern void tiku_s31_services_test(void);
            tiku_s31_services_test();
        }
#endif
        return result == 0 ? TIKU_BOOT_SUCCESS : TIKU_BOOT_ERROR;
    }
#endif

    /* Initialize memory subsystem (arch-specific setup + module state) */
    tiku_mem_init();

#if defined(PLATFORM_AMBIQ) || defined(PLATFORM_RP2350) || \
    defined(PLATFORM_NORDIC) || defined(PLATFORM_STM32N6) || \
    defined(PLATFORM_ESP32C61) || defined(PLATFORM_RA8P1) || defined(PLATFORM_ESP32C5) || \
    defined(PLATFORM_ESP32P4) || defined(PLATFORM_ESP32C3)
    /* Every port with a carved NVM region wires the tier allocator here,
     * before any consumer allocates: tiku_tier_init() runs the layout
     * service, which fixes the NVM tier's extent for this boot.  The call is
     * idempotent, so a later one (BASIC, free) does nothing.  MSP430 wires
     * its tier on the first tiku_tier_init() call. */
    (void)tiku_tier_init();
#endif

#if defined(PLATFORM_ESP32P4)
    if (tiku_p4_psram_init() != 0 ||
        tiku_tier_attach_psram((void *)(uintptr_t)TIKU_P4_PSRAM_BASE,
                              tiku_p4_psram_size()) != TIKU_MEM_OK)
        return TIKU_BOOT_ERROR;
#endif

    return TIKU_BOOT_SUCCESS;
}

/**
 * @brief Console, per-port boot checks, then the system clock.
 * @return TIKU_BOOT_SUCCESS, or TIKU_BOOT_ERROR when the ESP32-C5 UART
 *         console is not ready
 */
static int
tiku_boot_init_peripherals(void)
{
    /* The console starts first, so it carries the output of the rest of
     * boot.  On MSP430 tiku_cpu_boot_init() has already cleared LOCKLPM5,
     * which unlocks the pins. */
#if defined(TIKU_CONSOLE_JTAG)
    tiku_usb_serial_jtag_init();
#elif defined(PLATFORM_ESP32S31)
    /* tiku_cpu_boot_init() started UART0. */
#else
    tiku_uart_init();
#if defined(PLATFORM_ESP32C5)
    if (!tiku_c5_uart_ready()) { return TIKU_BOOT_ERROR; }
#endif
#endif

#if defined(PLATFORM_STM32N6) && defined(TIKU_N6_SRAM_PROBE)
    /* The probe prints as it walks the SRAM banks, so it runs after the
     * console starts, and before anything owns the banks it writes. */
    tiku_stm32n6_sram_probe();
#endif

#if defined(PLATFORM_ESP32C61)
    /* After the console starts and before any call into the XIP image or
     * any PSRAM access.  Boot halts with a message when the kernel has code
     * in the XIP image and xip.bin is from another build, or when a build
     * that places buffers in PSRAM finds no PSRAM to hold them.  Those
     * buffers are zeroed here. */
    tiku_esp32c61_xip_require();
    tiku_esp32c61_psram_data_boot();
#endif
#if defined(PLATFORM_ESP32C3)
    /* Before any call into the XIP image: boot halts with a message when the
     * kernel has code there and xip.bin is from another build. */
    tiku_esp32c3_xip_require();
#endif

#if defined(TIKU_CONSOLE_USB)
    /* Native USB CDC-ACM console (TIKU_CONSOLE=usb or both), polled by the
     * console pump and the shell, and on RP2350 by its own putc and getc.
     * tiku_sched_init() in the services stage replaces the idle hook set
     * here. */
    tiku_usb_cdc_init();
    tiku_sched_set_idle_hook(tiku_usb_cdc_poll);
#endif

    /* The system clock starts before tiku_sched_init() starts the timers. */
    tiku_clock_init();

    return TIKU_BOOT_SUCCESS;
}

/**
 * @brief The scheduler, which starts processes and both timer services; then
 *        IPC with its endpoints, the mailbox and the saved idle mode.
 * @return TIKU_BOOT_SUCCESS, or TIKU_BOOT_ERROR when IPC does not start
 */
static int
tiku_boot_init_services(void)
{
    /* Starts the process subsystem, the htimer and the software timers. */
    tiku_sched_init();
#if TIKU_IPC_ENABLE
    if (tiku_boot_ipc_init() != 0)
        return TIKU_BOOT_ERROR;
#endif
#if (TIKU_MAILBOX_ENABLE + 0)
    /* After the peers start, so the bus goes to a peer already powered. */
    tiku_mailbox_start();
#endif
    /* The saved idle mode replaces the hook tiku_sched_init() set. */
    tiku_power_policy_boot();

    return TIKU_BOOT_SUCCESS;
}
