/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_sys.c - /sys subtree (files and assembly).
 *
 * Owns the /sys content too small for its own module -- version, uptime,
 * time, device identity, memory, CPU, scheduler, crypto, radio, Bluetooth,
 * FLPR and config nodes -- and assembles /sys from the sibling modules.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_vfs_tree_sys.h"
#include <errno.h>
#include <hal/tiku_crypto_hal.h>   /* /sys/crypto mode + counters */
#if (TIKU_CRYPTO_ENABLE + 0)
#include "tiku_vfs_tree_crypto.h"
#endif
#if (TIKU_COMPUTE_ENABLE + 0)
#include "tiku_vfs_tree_compute.h"
#endif
#if (TIKU_HAS_BLE_ADV + 0)
#include <interfaces/bluetooth/tiku_ble_adv.h>  /* /sys/radio beacon + scan */
#if !(TIKU_BT_HOST + 0)
#include <arch/nordic/tiku_radio_arch.h>        /* /sys/radio/mode (live)   */
#endif
#endif
#if (TIKU_BT_HOST + 0)
#include <interfaces/bluetooth/tiku_bt.h>  /* /sys/bt, /sys/radio/backend */
#include <string.h>                        /* memcmp: /sys/bt/scan write  */
#endif
#if (TIKU_HAS_154_LISTEN + 0)
#include "tiku_vfs_tree_radio154.h"        /* /sys/radio/154              */
#endif
#if (TIKU_HAS_COPROC + 0)
#include "tiku_vfs_tree_coproc.h"
#endif
#if (TIKU_LPCORE_ENABLE + 0)
#include "tiku_vfs_tree_lp.h"
#endif
#if (TIKU_HAS_NPU + 0)
#include "tiku_vfs_tree_npu.h"
#endif
#if (TIKU_FLPR_ENABLE + 0)
#include <arch/nordic/tiku_flpr_arch.h>         /* /sys/flpr coprocessor    */
#include <arch/nordic/flpr/tiku_flpr_ipc.h>     /* TIKU_FLPR_MSG_CAP        */
#include <arch/nordic/tiku_device_select.h>     /* NRF_VPR00_NS readbacks   */
#endif
#include "tiku_vfs_tree_boot.h"
#include <kernel/cpu/tiku_stack.h>   /* /sys/mem/stack_free */
#include <kernel/memory/tiku_nvm_media.h>  /* /sys/mem/media */
#include <kernel/memory/tiku_nvm_meter.h>  /* /sys/mem/nvm_writes */
#include <kernel/memory/tiku_nvm_sync.h>   /* /sys/mem/sync */
#include "tiku_vfs_tree_timer.h"
#include "tiku_vfs_tree_watchdog.h"
#include "tiku_vfs_tree_power.h"
#include "tiku_vfs_tree_net.h"
#if (TIKU_DRV_GPU_ENABLE + 0)
#include "tiku_vfs_tree_gpu.h"       /* /sys/gpu -- Apollo510 GPU status     */
#endif
#if (TIKU_DRV_PSRAM_ENABLE + 0) || defined(PLATFORM_ESP32C5) || defined(PLATFORM_ESP32P4)
#include "tiku_vfs_tree_psram.h"
#endif
#if (TIKU_DRV_NOR_ENABLE + 0)
#include "tiku_vfs_tree_flash.h"     /* /sys/flash -- external 8 MB NOR      */
#endif
#if (TIKU_DRV_EMMC_ENABLE + 0)
#include "tiku_vfs_tree_emmc.h"      /* /sys/emmc -- on-board 8 GB eMMC      */
#endif
#include "tiku_vfs_tree_persist.h"
#if (TIKU_DRV_USBHS_ENABLE + 0) || (TIKU_DRV_USB_ENABLE + 0)
#include "tiku_vfs_tree_usb.h"
#endif
#include "tiku_vfs_tree_watch.h"
#include <hal/tiku_cpu_cores.h>
#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
#include <kernel/threads/tiku_thread.h>   /* /sys/cpu/online, core1/ */
#define SYS_CPU_CORES 1
#else
#define SYS_CPU_CORES 0
#endif
#include "tiku.h"
#include <kernel/timers/tiku_clock.h>
#include <kernel/cpu/tiku_common.h>
#include <hal/tiku_cpu.h>
#include <kernel/cpu/tiku_rtc.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/process/tiku_process.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/vfs/tiku_vfs_text.h>
#include <stdio.h>
#include <string.h>
#if (TIKU_VFS_CONFIG_ENABLE + 0)
static int cfg_managed_write(uint32_t, const char *, size_t, int *);
#endif
#include <kernel/memory/tiku_nvm_map.h>  /* TIKU_DEVICE_RAM_USABLE */
#include <kernel/memory/tiku_nvm_region.h> /* the carved region: nvm_map */
#include "tiku_vfs_tree_layout.h"
#include "tiku_vfs_tree_data.h"   /* backing extents and mounted occupancy */
#if (TIKU_HAS_BLE_ADV + 0)
#include <stdlib.h>                  /* strtoul: /sys/radio/beacon interval */
#include <string.h>                  /* strchr/strcmp: beacon write parse   */
#endif

/*---------------------------------------------------------------------------*/
/* UPTIME                                                                    */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/uptime.
 *
 * Renders seconds since boot as a decimal line ("3600\n" after an hour), from
 * the 32-bit tiku_clock_seconds().  On MSP430 the tick from tiku_clock_time()
 * is 16 bits and wraps every 512 s at 128 Hz, so seconds cannot come from it.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
uptime_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n", tiku_clock_seconds());
}

/*---------------------------------------------------------------------------*/
/* WALL CLOCK                                                                */
/*---------------------------------------------------------------------------*/

/*
 * Read returns the current wall-clock seconds; write takes decimal seconds
 * since the epoch (`write /sys/time $(date +%s)`) and rebases the offset.
 * Both go through tiku_rtc_*(), which keeps the durable epoch offset and its
 * MPU unlock.
 */

/**
 * @brief Read handler for /sys/time.
 *
 * Renders wall-clock time as decimal seconds since the Unix epoch
 * ("1750000000\n").  Until the time is set the value is uptime plus the
 * persisted offset, 0 on blank memory, so a small number means never set.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
time_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n",
                    (unsigned long)tiku_rtc_get_seconds());
}

/**
 * @brief Write handler for /sys/time.
 *
 * Parses a strict decimal seconds-since-epoch value; any non-digit before the
 * terminator rejects the whole write, so a malformed script line cannot
 * half-set the clock.  tiku_rtc_set_seconds_status() rebases and saves it.
 *
 * @param buf  Input text, decimal digits ("1750000000\n")
 * @param len  Input length in bytes
 * @return 0; TIKU_VFS_EINVAL for empty or malformed input, TIKU_VFS_ERANGE
 *         past 32 bits, or TIKU_VFS_EIO when the offset cannot be saved
 */
static int
time_write(const char *buf, size_t len)
{
    uint32_t v = 0;
    size_t   i;
    int      seen_digit = 0;

    for (i = 0; i < len; i++) {
        char c = buf[i];
        if (c == '\n' || c == '\r' || c == '\0') {
            break;
        }
        if (c < '0' || c > '9') {
            return TIKU_VFS_EINVAL;
        }
        if (v > (UINT32_MAX - (uint32_t)(c - '0')) / 10u) {
            return TIKU_VFS_ERANGE;   /* overflows the 32-bit seconds */
        }
        v = v * 10U + (uint32_t)(c - '0');
        seen_digit = 1;
    }
    if (!seen_digit) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_rtc_set_seconds_status(v) == 0 ? 0 : TIKU_VFS_EIO;
}

/*---------------------------------------------------------------------------*/
/* MEMORY SIZES                                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/mem/sram.
 *
 * Renders the usable SRAM size in bytes ("8192\n" on FR5994), the
 * TIKU_DEVICE_RAM_USABLE constant from the device header, not a live
 * measurement -- see /sys/mem/free for runtime headroom.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
sram_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n",
                    (unsigned long)TIKU_DEVICE_RAM_USABLE);
}

/**
 * @brief Read handler for /sys/mem/kind: the NVM technology.
 *
 * Renders TIKU_DEVICE_NVM_LABEL ("FRAM", "RRAM", "MRAM", "Flash", ...); the
 * kernel's TIKU_DEVICE_FRAM_* names cover every NVM technology.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
mem_kind_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", TIKU_DEVICE_NVM_LABEL);
}

/**
 * @brief Read handler for /sys/mem/nvm.
 *
 * Renders the device's total non-volatile memory (FRAM on MSP430,
 * flash on RP2350) in bytes as a decimal line.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
nvm_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n",
                    (unsigned long)TIKU_DEVICE_FRAM_SIZE);
}

/**
 * @brief Read handler for /sys/mem/media: the port's medium descriptor.
 *
 * One fact a line: the program unit in bytes, what a cut leaves in it
 * (none, byte, line), the programs a unit is rated for (0: no limit) and
 * the erase unit in bytes (0: rewritten in place).
 */
static int
media_read(char *buf, size_t max)
{
    static const char *const tear[] = { "none", "byte", "line" };
    const tiku_nvm_media_t *m = tiku_nvm_media();

    return snprintf(buf, max,
                    "unit\t%u\ntear\t%s\nendurance\t%lu\nerase\t%lu\n",
                    (unsigned)m->unit,
                    m->tear <= TIKU_NVM_TEAR_LINE ? tear[m->tear] : "?",
                    (unsigned long)m->endurance, (unsigned long)m->erase_unit);
}

/**
 * @brief Read handler for /sys/mem/nvm_writes: the metered NVM writes since
 *        boot, one total a line (bytes, programs, erases, busy_us).
 */
static int
nvm_writes_read(char *buf, size_t max)
{
    tiku_nvm_spent_t s;

    tiku_nvm_spent(&s);
    return snprintf(buf, max,
                    "bytes\t%lu\nprograms\t%lu\nerases\t%lu\nbusy_us\t%lu\n",
                    (unsigned long)s.bytes, (unsigned long)s.programs,
                    (unsigned long)s.erases, (unsigned long)s.busy_us);
}

#if TIKU_NVM_SYNC_ENABLE
/**
 * @brief Read handler for /sys/mem/sync: the syncs since boot, the last
 *        one's reason, the supply warning's level in mV (0 when none is
 *        armed), then each hook's interval in seconds a line, tagged
 *        power-fail where the warning runs it.
 */
static int
mem_sync_read(char *buf, size_t max)
{
    const tiku_nvm_sync_hook_t *h;
    size_t at;
    int n;

    n = snprintf(buf, max, "syncs\t%lu\nlast\t%s\nwarning_mv\t%u\n",
                 (unsigned long)tiku_nvm_sync_count(),
                 tiku_nvm_sync_reason_name(tiku_nvm_sync_last()),
                 (unsigned)tiku_nvm_sync_warning_mv());
    at = (n > 0) ? (size_t)n : 0u;
    for (h = tiku_nvm_sync_hooks(); h != NULL; h = h->next) {
        n = snprintf(buf + (at < max ? at : max), at < max ? max - at : 0u,
                     "%s\t%lu%s\n", h->name, (unsigned long)h->every_s,
                     (h->on_power_fail && tiku_nvm_sync_warning_mv() != 0u)
                         ? "\tpower-fail" : "");
        at += (n > 0) ? (size_t)n : 0u;
    }
    return (int)at;
}
#endif

/**
 * @brief Read handler for /sys/mem/nvmfree.
 *
 * Free bytes in the NVM memory tier (capacity - used).  On region-backed
 * parts the tier is the front of the carved NVM region; on MSP430 the FRAM
 * NVM pool.  Reports 0 when the tier is unavailable.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
nvmfree_read(char *buf, size_t max)
{
    tiku_mem_stats_t st;
    /* Boot wires the tier with tiku_tier_init() on every port with a carved
     * NVM region; on MSP430 the first call wires it.  The call is
     * idempotent, so the stats succeed before anything has allocated. */
    (void)tiku_tier_init();
    if (tiku_tier_stats(TIKU_MEM_NVM, &st) != TIKU_MEM_OK) {
        return snprintf(buf, max, "0\n");
    }
    return snprintf(buf, max, "%lu\n",
                    (unsigned long)(st.total_bytes - st.used_bytes));
}

/*---------------------------------------------------------------------------*/
/* MEMORY TIERS                                                              */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/mem/tiers.
 *
 * One line per available tier: capacity, used, peak, carves and refused
 * carves from tiku_tier_stats(), then free, largest gap, split, live and
 * held bytes over its spans.  A part without HIFRAM gets no HIFRAM line.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
mem_tiers_read(char *buf, size_t max)
{
    static const struct { tiku_mem_tier_t t; const char *name; } tiers[] = {
        { TIKU_MEM_SRAM,   "sram"   },
        { TIKU_MEM_NVM,    "nvm"    },
        { TIKU_MEM_HIFRAM, "hifram" },
        { TIKU_MEM_PSRAM,  "psram"  },   /* listed only while attached */
    };
    tiku_mem_stats_t st;
    size_t at = 0u;
    uint8_t i;

    /* Boot wires the tier with tiku_tier_init() on every port with a carved
     * NVM region; on MSP430 the first call wires it.  The call is
     * idempotent, so the stats succeed before anything has allocated, and an
     * unused tier is listed too. */
    (void)tiku_tier_init();

    for (i = 0; i < (uint8_t)(sizeof(tiers) / sizeof(tiers[0])); i++) {
        tiku_mem_space_t space, total = {0};
        uint8_t si;
        if (tiku_tier_stats(tiers[i].t, &st) != TIKU_MEM_OK) {
            continue;
        }
        for (si = 0; tiku_tier_span_space(tiers[i].t, si, &space) == TIKU_MEM_OK; si++) {
            total.free_bytes += space.free_bytes;
            total.split_free += space.split_free;
            total.live_bytes += space.live_bytes;
            total.held_bytes += space.held_bytes;
            if (space.largest_gap > total.largest_gap) total.largest_gap = space.largest_gap;
        }
        TIKU_VFS_PUT(buf, max, at,
                     "%s total=%lu used=%lu peak=%lu allocs=%lu fail=%lu "
                     "free=%lu largest=%lu split=%lu live=%lu held=%lu\n",
                     tiers[i].name,
                     (unsigned long)st.total_bytes,
                     (unsigned long)st.used_bytes,
                     (unsigned long)st.peak_bytes,
                     (unsigned long)st.alloc_count,
                     (unsigned long)st.fail_count,
                     (unsigned long)total.free_bytes,
                     (unsigned long)total.largest_gap,
                     (unsigned long)total.split_free,
                     (unsigned long)total.live_bytes,
                     (unsigned long)total.held_bytes);
    }
    return (int)at;
}

/**
 * @brief Read handler for /sys/mem/reservations: one line per reservation.
 *
 * A buffer too short for every line returns -1, with no partial list.
 */
static int mem_reservations_read(char *buf, size_t max)
{
    static const char *const names[] = {"sram", "nvm", "auto", "hifram", "psram"};
    uint16_t cursor = 0;
    tiku_mem_reservation_info_t r;
    size_t at = 0;
    while (tiku_mem_reservation_next(&cursor, &r) == TIKU_MEM_OK) {
        int n;
        if (at >= max) return -1;
        n = snprintf(buf + at, max - at,
                     "%u:%lu %s:%u %s %s off=%lu len=%lu align=%lu state=%s owner=%u:%lu key=%u\n",
                     (unsigned)r.handle.slot_plus_one, (unsigned long)r.handle.generation,
                     names[r.tier], (unsigned)r.span_index,
                     r.kind == 1 ? "arena" : "pool",
                     r.allocation_class == TIKU_MEM_FIXED ? "fixed" :
                     r.allocation_class == TIKU_MEM_RESTARTABLE ? "restartable" : "transient",
                     (unsigned long)r.offset, (unsigned long)r.length,
                     (unsigned long)r.alignment,
                     r.state == 1 ? "live" : r.state == 2 ? "held" : "initializing",
                     (unsigned)r.owner.slot_plus_one, (unsigned long)r.owner.generation,
                     (unsigned)r.owner_slot);
        if (n < 0 || (size_t)n >= max - at) return -1;
        at += (size_t)n;
    }
    return (int)at;
}

/**
 * @brief Read handler for /sys/mem/failed.
 *
 * Total refused carve requests across all tiers since boot.  Non-zero
 * means something asked for memory it did not get.
 */
static int
mem_failed_read(char *buf, size_t max)
{
    static const tiku_mem_tier_t all[] = {
        TIKU_MEM_SRAM, TIKU_MEM_NVM, TIKU_MEM_HIFRAM, TIKU_MEM_PSRAM
    };
    tiku_mem_stats_t st;
    unsigned long total = 0;
    uint8_t i;

    for (i = 0; i < (uint8_t)(sizeof(all) / sizeof(all[0])); i++) {
        if (tiku_tier_stats(all[i], &st) == TIKU_MEM_OK) {
            total += (unsigned long)st.fail_count;
        }
    }
    return snprintf(buf, max, "%lu\n", total);
}

/*---------------------------------------------------------------------------*/
/* STACK HEADROOM                                                            */
/*---------------------------------------------------------------------------*/

/** Linker symbols bounding the gap the stack grows into: _end is
 *  the top of static data, __stack the initial stack pointer. */
extern char _end;
extern char __stack;

/**
 * @brief Read handler for /sys/mem/free.
 *
 * Reports live SP headroom, including this handler's frames, down to the
 * bound the #if chain below picks per port: _end, or a stack floor that
 * leaves out allocator space.  Zero once SP reaches it, and on the host.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
mem_free_read(char *buf, size_t max)
{
#if defined(PLATFORM_MSP430)
    /* MSP430: 16-bit SP via R1. */
    uint16_t sp;
    uint16_t end_addr = (uint16_t)(uintptr_t)&_end;
    __asm__ volatile ("mov r1, %0" : "=r"(sp));
    if (sp > end_addr) {
        return snprintf(buf, max, "%u\n", sp - end_addr);
    }
    return snprintf(buf, max, "0\n");
#elif defined(PLATFORM_NORDIC) || defined(PLATFORM_AMBIQ)
    /* Lower-bank allocator space is not usable stack headroom. */
    extern char __tiku_stack_bottom;
    uintptr_t sp;
    uintptr_t bottom = (uintptr_t)&__tiku_stack_bottom;
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    return snprintf(buf, max, "%lu\n",
                    sp > bottom ? (unsigned long)(sp - bottom) : 0UL);
#elif defined(PLATFORM_RP2350) || defined(PLATFORM_STM32N6)
    /* Cortex-M: 32-bit SP. The stack grows down from __stack toward
     * _end; live free space is (SP - _end). */
    uintptr_t sp;
    uintptr_t end_addr = (uintptr_t)&_end;
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    if (sp > end_addr) {
        return snprintf(buf, max, "%lu\n",
                        (unsigned long)(sp - end_addr));
    }
    return snprintf(buf, max, "0\n");
#elif defined(PLATFORM_RA8P1)
    /* The SRAM tier lies between the statics and the stack, so the headroom
     * is SP down to the stack floor the port declares, not down to _end. */
    uintptr_t sp;
    uintptr_t bottom = (uintptr_t)tiku_stack_arch_bottom();
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    return snprintf(buf, max, "%lu\n",
                    sp > bottom ? (unsigned long)(sp - bottom) : 0UL);
#elif defined(PLATFORM_ESP32C61) || defined(PLATFORM_ESP32C5) || \
    defined(PLATFORM_ESP32C6) || defined(PLATFORM_ESP32P4) || \
    defined(PLATFORM_ESP32S31) || defined(PLATFORM_ESP32C3)
    /* Measure live headroom above the port's declared stack floor. */
    uintptr_t sp;
    uintptr_t bottom = (uintptr_t)tiku_stack_arch_bottom();
    __asm__ volatile ("mv %0, sp" : "=r"(sp));
    return snprintf(buf, max, "%lu\n",
                    sp > bottom ? (unsigned long)(sp - bottom) : 0UL);
#else
    (void)max;
    return snprintf(buf, max, "0\n");
#endif
}

/*---------------------------------------------------------------------------*/
/* PROCESS MEMORY                                                            */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/mem/used.
 *
 * Sums every registered process's declared proc-mem footprint plus its
 * measured live allocation (tiku_process_sram_used()); kernel statics and the
 * stack are excluded.  32 bits wide: one BASIC arena can exceed 64 KB.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
mem_used_read(char *buf, size_t max)
{
    uint32_t total = 0;
    uint8_t i;
    for (i = 0; i < TIKU_PROCESS_MAX; i++) {
        struct tiku_process *p = tiku_process_get((int8_t)i);
        if (p != NULL) {
            total += tiku_process_sram_used(p);
        }
    }
    return snprintf(buf, max, "%lu\n", (unsigned long)total);
}

/*---------------------------------------------------------------------------*/
/* SCHEDULER                                                                 */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/sched/idle.
 *
 * Renders the scheduler's idle counter: how many times the main loop found no
 * runnable process and dropped into the configured sleep mode.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
sched_idle_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%u\n", tiku_sched_idle_count());
}

/*---------------------------------------------------------------------------*/
/* VERSION                                                                   */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/version.
 *
 * Renders the TIKU_VERSION string from tiku.h ("0.06\n"), which
 * /sys/device/version also renders.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
version_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", TIKU_VERSION);
}

/*---------------------------------------------------------------------------*/
/* DEVICE IDENTITY                                                           */
/*---------------------------------------------------------------------------*/

/*
 * Device name: a durable user-set string in a persist cell with its own
 * gate.
 */

/**
 * Maximum stored device-name length, excluding the terminator.
 * Sized to fit a typical mDNS hostname; a longer plain write is
 * truncated to it, while a longer managed one is refused.
 */
#define DEVICE_NAME_MAX  31

/** Gate key for the device-name cell ('NAME') */
#define DEVICE_NAME_MAGIC  0x4E414D45UL /* 'NAME' */

/** Durable cell: NUL-terminated user-visible device name */
static TIKU_DURABLE char device_name_persist[DEVICE_NAME_MAX + 1];

/** Gate + descriptor: primed to the default name "tiku" */
TIKU_PERSIST_CELL(device_name_cell, device_name_persist,
                  DEVICE_NAME_MAGIC, "tiku", 5);

/**
 * @brief Read handler for /sys/device/name.
 *
 * Renders the persisted device name plus newline ("tiku\n" until
 * someone renames the board).  The backing store survives reboots
 * and power loss.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
device_name_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%.*s\n", DEVICE_NAME_MAX, device_name_persist);
}

/**
 * @brief Write handler for /sys/device/name.
 *
 * Stores up to DEVICE_NAME_MAX bytes as the new persistent name, stripping one
 * trailing newline and truncating longer input; an empty result is rejected.
 * A usable configuration journal takes the write instead (cfg_managed_write()).
 *
 * @param buf  New name text
 * @param len  Text length in bytes
 * @return 0; -1 for empty input; TIKU_VFS_EIO when the cell cannot be
 *         saved; or the journal's status for a write it takes
 */
static int
device_name_write(const char *buf, size_t len)
{
    char tmp[DEVICE_NAME_MAX + 1];
    size_t i;
    size_t copy_len;
#if (TIKU_VFS_CONFIG_ENABLE + 0)
    int managed_rc;
    if (cfg_managed_write(1, buf, len, &managed_rc)) return managed_rc;
#endif

    /* Strip a trailing newline (shell typically appends one) */
    if (len > 0 && buf[len - 1] == '\n') {
        len--;
    }

    /* An empty name is refused. */
    if (len == 0) {
        return -1;
    }

    copy_len = (len > DEVICE_NAME_MAX) ? DEVICE_NAME_MAX : len;

    for (i = 0; i < copy_len; i++) {
        tmp[i] = buf[i];
    }
    tmp[copy_len] = '\0';
    return tiku_persist_cell_write_status(&device_name_cell, tmp,
               (uint16_t)(copy_len + 1)) == TIKU_MEM_OK ? 0 : TIKU_VFS_EIO;
}

/**
 * @brief Read handler for /sys/device/id.
 *
 * Renders a stable per-chip identifier from the MCU's unique-device-ID
 * registers: "tiku-XXXX\n", the first two ID bytes in hex.  Unlike
 * /sys/device/name it cannot be changed, so it survives renames.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
device_id_read(char *buf, size_t max)
{
    uint8_t id[2] = {0, 0};
    (void)tiku_common_unique_id(id, sizeof(id));
    return snprintf(buf, max, "tiku-%02x%02x\n",
                    (unsigned)id[0], (unsigned)id[1]);
}

/**
 * @brief Read handler for /sys/device/uid.
 *
 * Renders the whole per-die identifier as hex, however many bytes this part
 * has; /sys/device/id renders only the first two.  A part with no unique ID
 * renders an empty line.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style), or -1 when the hex
 *         digits do not fit in @p max
 */
static int
device_uid_read(char *buf, size_t max)
{
    uint8_t  id[16];
    uint8_t  n;
    unsigned i;
    int      used = 0;

    n = tiku_common_unique_id(id, (uint8_t)sizeof(id));
    for (i = 0U; i < (unsigned)n; i++) {
        int w = snprintf(buf + used, max - (size_t)used, "%02x",
                         (unsigned)id[i]);
        if (w < 0 || (size_t)(used + w) >= max) {
            return -1;
        }
        used += w;
    }
    return used + snprintf(buf + used, max - (size_t)used, "\n");
}

/**
 * @brief Read handler for /sys/device/mcu.
 *
 * Renders the silicon name from the selected device header
 * ("MSP430FR5994\n", "RP2350\n", ...).
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
device_mcu_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", TIKU_DEVICE_NAME);
}

/**
 * @brief Read handler for /sys/device/version.
 *
 * Same payload as /sys/version.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
device_version_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", TIKU_VERSION);
}

/* Written into every image by the build (tools/firmware_options.mk); weak so
 * an image linked some other way still reads "unknown". */
extern const char tiku_build_id[] __attribute__((weak));
extern const char tiku_build_board[] __attribute__((weak));

/**
 * @brief Read handler for /sys/device/build.
 *
 * The commit the image was built from, with a + when tracked files differed
 * from it, then a checksum of its build options: two images agree here only
 * if they came from the same source built the same way.
 */
static int
device_build_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n",
                    (tiku_build_id != NULL) ? tiku_build_id : "unknown");
}

/** @brief Read handler for /sys/device/board: the board it was built for. */
static int
device_board_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n",
                    (tiku_build_board != NULL) ? tiku_build_board : "unknown");
}

/*---------------------------------------------------------------------------*/
/* CPU CLOCK                                                                 */
/*---------------------------------------------------------------------------*/

/**
 * @brief Read handler for /sys/cpu/freq.
 *
 * Renders the CPU clock in Hz as the HAL reports it (tiku_cpu_mclk_hz()),
 * not the build-time constant.
 *
 * @param buf  Output buffer for the rendered text
 * @param max  Capacity of @p buf in bytes
 * @return The full length of the text (snprintf-style)
 */
static int
cpu_freq_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n", tiku_cpu_mclk_hz());
}

/** @brief Read the validated next-boot target (current rate if fixed). */
static int cpu_target_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n", tiku_cpu_freq_target_hz());
}

/** @brief Enumerate safe selectable rates in Hz on a single line. */
static int cpu_available_read(char *buf, size_t max)
{
    unsigned int i;
    size_t at = 0u;

    for (i = 0; i < 32; i++) {
        unsigned long hz = tiku_cpu_freq_available(i);

        if (hz == 0) {
            break;
        }
        TIKU_VFS_PUT(buf, max, at, "%s%lu", i ? " " : "", hz);
    }
    TIKU_VFS_PUT(buf, max, at, "\n");
    return (int)at;
}

/** @brief Report whether changing a rate needs a reboot or is unsupported. */
static int cpu_mode_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", tiku_cpu_freq_change_mode());
}

#if defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__)
#define SYS_CPU_VECTOR 1
/** MVFR1, whose field [11:8] says which Helium instructions the core has. */
#define SYS_CPU_MVFR1  (*(const volatile uint32_t *)0xE000EF44UL)

/** @brief Read handler for /sys/cpu/vector: the vector instructions the chip
 *         reports, "none", "helium int" or "helium int float". */
static int cpu_vector_read(char *buf, size_t max)
{
    static const char *const names[] = {
        "none", "helium int", "helium int float"
    };
    uint32_t mve = (SYS_CPU_MVFR1 >> 8) & 0xFu;

    return snprintf(buf, max, "%s\n", mve < 3u ? names[mve] : "unknown");
}
#endif

#if SYS_CPU_CORES
/** @brief Read handler for /sys/cpu/cores: the main cores built in. */
static int cpu_cores_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%u\n", (unsigned)TIKU_CPU_CORES);
}

/** @brief Read handler for /sys/cpu/online: the cores chosen for workers,
 *         in use from the first worker start. */
static int cpu_online_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%u\n", (unsigned)tiku_thread_cores_chosen());
}

/** @brief Take one core count 1..cores into use and keep it for the next
 *         boot. */
static int cpu_online_write(const char *buf, size_t len)
{
    if (len && buf[len - 1] == '\n') len--;
    if (len != 1 || buf[0] < '1' || buf[0] > (char)('0' + TIKU_CPU_CORES)) {
        return -1;
    }
    return tiku_thread_online_save((uint8_t)(buf[0] - '0'));
}

/** @brief Read handler for /sys/cpu/core1/state: off, idle or run. */
static int cpu_core1_state_read(char *buf, size_t max)
{
    static const char *const names[] = { "off", "idle", "run" };

    return snprintf(buf, max, "%s\n", names[tiku_thread_core_state(1u)]);
}

/** @brief Read handler for /sys/cpu/core1/cycles: cycles spent on workers. */
static int cpu_core1_cycles_read(char *buf, size_t max)
{
    char cycles[TIKU_VFS_U64_MAX];

    return snprintf(buf, max, "%s\n",
                    tiku_vfs_u64(cycles, tiku_thread_core_cycles(1u)));
}

/** /sys/cpu/core1 directory table */
static const tiku_vfs_node_t sys_cpu_core1_children[] = {
    { "state",  TIKU_VFS_FILE, cpu_core1_state_read,  NULL, NULL, 0 },
    { "cycles", TIKU_VFS_FILE, cpu_core1_cycles_read, NULL, NULL, 0 },
};
#endif

#if defined(PLATFORM_NORDIC) || defined(PLATFORM_RP2350) || \
    defined(PLATFORM_AMBIQ) || defined(PLATFORM_MSP430) || \
    defined(PLATFORM_STM32N6) || defined(PLATFORM_RA8P1) || \
    defined(PLATFORM_ESP32C61) || defined(PLATFORM_ESP32C5) || \
    defined(PLATFORM_ESP32P4) || defined(PLATFORM_ESP32C3)
/**
 * @brief Save a strictly parsed Hz target; never retune a running CPU.
 *
 * A usable configuration journal takes the write instead.
 */
static int cpu_target_write(const char *buf, size_t len)
{
    unsigned long hz = 0;
    size_t i;
#if (TIKU_VFS_CONFIG_ENABLE + 0)
    int managed_rc;
    if (cfg_managed_write(2, buf, len, &managed_rc)) return managed_rc;
#endif
    if (len && buf[len - 1] == '\n') len--;
    if (len == 0 || len > 10) return -1;
    for (i = 0; i < len; i++) {
        if (buf[i] < '0' || buf[i] > '9') return -1;
        if (hz > (1000000000UL - (unsigned long)(buf[i] - '0')) / 10UL)
            return -1;
        hz = hz * 10UL + (unsigned long)(buf[i] - '0');
    }
    return tiku_cpu_freq_target_set(hz);
}
#define CPU_TARGET_WRITE cpu_target_write
#else
#define CPU_TARGET_WRITE NULL
#endif

#if (TIKU_VFS_CONFIG_ENABLE + 0)
#include "tiku_vfs_config_service.inl"
#endif

/*---------------------------------------------------------------------------*/
/* NODE TABLES                                                               */
/*---------------------------------------------------------------------------*/

/* Type descriptors for the typed /sys nodes below. */
static const tiku_vfs_desc_t desc_mem_static =     /* sram, nvm: fixed sizes */
    TIKU_VFS_DESC(TIKU_VFS_T_U32, TIKU_VFS_U_BYTES,
                  TIKU_VFS_FRESH_STATIC, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_mem_live =       /* free, used: vary, cheap */
    TIKU_VFS_DESC(TIKU_VFS_T_U32, TIKU_VFS_U_BYTES,
                  TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_mem_map =        /* one fact a line */
    TIKU_VFS_DESC(TIKU_VFS_T_STR, TIKU_VFS_U_NONE,
                  TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_mem_kind =       /* kind: a fixed word */
    TIKU_VFS_DESC(TIKU_VFS_T_STR, TIKU_VFS_U_NONE,
                  TIKU_VFS_FRESH_STATIC, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_mem_count =      /* failed: a count */
    TIKU_VFS_DESC(TIKU_VFS_T_U32, TIKU_VFS_U_COUNT,
                  TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_freq =
    TIKU_VFS_DESC(TIKU_VFS_T_U32, TIKU_VFS_U_HERTZ,
                  TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_idle =
    TIKU_VFS_DESC(TIKU_VFS_T_U32, TIKU_VFS_U_COUNT,
                  TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);
static const tiku_vfs_desc_t desc_uptime =
    TIKU_VFS_DESC(TIKU_VFS_T_U32, TIKU_VFS_U_SECONDS,
                  TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_FREE);

/**
 * @brief Read handler for /sys/mem/stack_free: the lowest stack headroom
 *        since boot, in bytes.
 *
 * The painted stack still intact above the MPU stack guard; /sys/mem/free
 * reports the live gap instead.  "0" on a port that has not declared its stack
 * bounds.
 */
static int stack_free_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n", (unsigned long)tiku_stack_free());
}

/*---------------------------------------------------------------------------*/
/* MEMORY MAPS                                                               */
/*---------------------------------------------------------------------------*/

/* Weak: where the linker does not carve an area, its symbol is at address 0
 * and the maps leave that area out. */
extern char _etext __attribute__((weak));
extern char __datastart __attribute__((weak));
extern char __sram_start __attribute__((weak));
extern char __sram_end __attribute__((weak));
extern char __tier_sram_start __attribute__((weak));
extern char __tier_sram_end __attribute__((weak));
extern char __tiku_stack_bottom __attribute__((weak));
extern char __tiku_stack_guard_start __attribute__((weak));
extern char __tiku_layout_code_cap __attribute__((weak));
extern char __tiku_code_limit __attribute__((weak));
extern char __data_load __attribute__((weak));
extern char __data_start __attribute__((weak));
extern char __data_end __attribute__((weak));
extern char __tiku_layout_persist_size __attribute__((weak));

/** @brief Append one line; @p at counts the text past @p max too. */
static void
map_line(char *buf, size_t max, size_t *at, const char *fmt,
         unsigned long a, unsigned long b, unsigned long c)
{
    TIKU_VFS_PUT(buf, max, *at, fmt, a, b, c);
}

/**
 * @brief Read handler for /sys/mem/sram_map: the RAM by area.
 *
 * The primary bank, what the image's statics take of it, the pool the
 * stack grows in with its lowest headroom since boot, and the tier arena
 * with the bank that holds it: a part may carve the tier from a second bank.
 */
static int
sram_map_read(char *buf, size_t max)
{
#if defined(PLATFORM_ESP32P4)
    size_t at = 0;
    tiku_mem_stats_t stats;
    const uint8_t *base;
    unsigned long assigned = (uintptr_t)&_end - (uintptr_t)&__datastart;
    unsigned long bottom = (uintptr_t)&__tiku_stack_bottom;
    unsigned long guard = (uintptr_t)&__tiku_stack_guard_start;
    unsigned long stack = (uintptr_t)&__stack - bottom;
    uint8_t span;
    if (!max) return 0;
    buf[0] = '\0';
    /* These working ranges exclude ROM workspace and L2 cache SRAM. */
    map_line(buf, max, &at, "bank\t%lu\n", TIKU_DEVICE_RAM_USABLE, 0, 0);
    map_line(buf, max, &at, "static\t%lu\n", assigned, 0, 0);
    for (span = 0; tiku_tier_span_stats(TIKU_MEM_SRAM, span, &base, &stats)
                   == TIKU_MEM_OK; span++) {
        map_line(buf, max, &at, "tier\t%lu\t%lu\t%lu\n",
                 stats.total_bytes, stats.used_bytes, 1);
        assigned += stats.total_bytes;
    }
    assigned += stack + bottom - guard;
    map_line(buf, max, &at, "guard\t%lu\n", bottom - guard, 0, 0);
    map_line(buf, max, &at, "unassigned\t%lu\n",
             assigned < TIKU_DEVICE_RAM_USABLE ? TIKU_DEVICE_RAM_USABLE - assigned : 0, 0, 0);
    map_line(buf, max, &at, "stack\t%lu\t%lu\n", stack, tiku_stack_free(), 0);
    return (int)at;
#elif defined(PLATFORM_ESP32C6)
    extern unsigned char __native_image_start[], __native_image_end[];
    extern unsigned char __bss_start[], __bss_end[];
    extern unsigned char __uninit_start[], __uninit_end[];
    extern unsigned char __retained_start[], __retained_end[];
    extern unsigned char __worker_reserve_start[], __worker_reserve_end[];
    extern unsigned char __radio_reserve_start[], __radio_reserve_end[];
    extern unsigned char __native_irq_bottom[], __native_irq_top[];
    extern unsigned char __native_stack_bottom[], __native_stack_top[];
    extern unsigned char __native_arena_end[];
    const struct {
        const char *name;
        const unsigned char *lo, *hi;
    } spans[] = {
        { "initialized", __native_image_start, __native_image_end },
        { "static", __bss_start, __bss_end },
        { "durable", __uninit_start, __uninit_end },
        { "retained", __retained_start, __retained_end },
        { "tier", (unsigned char *)&__tier_sram_start,
          (unsigned char *)&__tier_sram_end },
        { "workers", __worker_reserve_start, __worker_reserve_end },
        { "radio", __radio_reserve_start, __radio_reserve_end },
        { "irq_stack", __native_irq_bottom, __native_irq_top },
        { "stack", __native_stack_bottom, __native_stack_top },
        { "cold_entry", __native_stack_top, __native_arena_end }
    };
    size_t at = 0;
    unsigned long assigned = 64u;

    if (!max) {
        return 0;
    }
    buf[0] = '\0';
    map_line(buf, max, &at, "bank\t%lu\n", TIKU_DEVICE_RAM_USABLE, 0, 0);
    for (unsigned i = 0; i < sizeof spans / sizeof spans[0]; i++) {
        unsigned long bytes = (uintptr_t)spans[i].hi - (uintptr_t)spans[i].lo;
        int n = snprintf(at < max ? buf + at : NULL, at < max ? max - at : 0,
                         "%s\t%lu\n", spans[i].name, bytes);

        if (n > 0) {
            at += (size_t)n;
        }
        assigned += bytes;
    }
    map_line(buf, max, &at, "guard\t%lu\n", 64, 0, 0);
    map_line(buf, max, &at, "alignment\t%lu\n",
             assigned <= TIKU_DEVICE_RAM_USABLE
                 ? TIKU_DEVICE_RAM_USABLE - assigned : 0, 0, 0);
    return (int)at;

#else
    size_t at = 0u;
    unsigned long lo = (unsigned long)(uintptr_t)&__sram_start;
    unsigned long hi = (unsigned long)(uintptr_t)&__sram_end;
    unsigned long tlo = (unsigned long)(uintptr_t)&__tier_sram_start;
    unsigned long thi = (unsigned long)(uintptr_t)&__tier_sram_end;
    unsigned long gap_lo = (unsigned long)(uintptr_t)&_end;
    unsigned long gap_hi = (unsigned long)(uintptr_t)&__stack;
    unsigned long stack = gap_hi > gap_lo ? gap_hi - gap_lo : 0UL;
    unsigned long bottom = (unsigned long)(uintptr_t)&__tiku_stack_bottom;
    unsigned long guard = (unsigned long)(uintptr_t)&__tiku_stack_guard_start;
    unsigned long primary_tier = 0UL;
    unsigned long static_lo = (unsigned long)(uintptr_t)&__datastart;
    unsigned long statics = gap_lo >= static_lo ? gap_lo - static_lo : 0UL;
    int bounded = guard >= gap_lo && bottom >= guard && bottom <= gap_hi;
    tiku_mem_stats_t st;
    const uint8_t *base;
    uint8_t si;

    if (max == 0) { return 0; }
    buf[0] = '\0';
    map_line(buf, max, &at, "bank\t%lu\n",
             (hi > lo) ? hi - lo : (unsigned long)TIKU_DEVICE_RAM_USABLE,
             0UL, 0UL);
    if (&__datastart != (char *)0) {
        map_line(buf, max, &at, "static\t%lu\n",
                 statics,
                 0UL, 0UL);
    }
    if (thi > tlo) {
        (void)tiku_tier_init();
        for (si = 0; tiku_tier_span_stats(TIKU_MEM_SRAM, si, &base, &st)
                     == TIKU_MEM_OK; si++) {
            unsigned long start = (unsigned long)(uintptr_t)base;
            int primary = start >= lo && start <= hi &&
                          st.total_bytes <= hi - start;
            if (st.total_bytes == 0u) { continue; }
            if (primary) { primary_tier += st.total_bytes; }
            map_line(buf, max, &at, "tier\t%lu\t%lu\t%lu\n",
                     st.total_bytes, st.used_bytes, primary ? 1UL : 2UL);
        }
    }
    if (bounded) {
        unsigned long assigned = statics + primary_tier + gap_hi - guard;
        stack = gap_hi - bottom;
        map_line(buf, max, &at, "guard\t%lu\n", bottom - guard, 0UL, 0UL);
        map_line(buf, max, &at, "unassigned\t%lu\n",
                 hi - lo > assigned ? hi - lo - assigned : 0UL, 0UL, 0UL);
    } else {
        /* Without guard symbols the stack is the gap less the primary tier. */
        stack = stack >= primary_tier ? stack - primary_tier : 0UL;
    }
    map_line(buf, max, &at, "stack\t%lu\t%lu\n", stack,
             (unsigned long)tiku_stack_free(), 0UL);
#if defined(TIKU_DEVICE_RAM2_SIZE)
    map_line(buf, max, &at, "bank2\t%lu\n",
             (unsigned long)TIKU_DEVICE_RAM2_SIZE, 0UL, 0UL);
#endif
    return (int)at;
#endif
}

/**
 * @brief Report the file store's occupancy, when mounted, from its bitmap.
 * Used includes metadata and slot slack; free is unallocated slot space.
 * A streamed write's staged slots count too, until committed or aborted.
 */
static void
nvm_store_map(char *buf, size_t max, size_t *at, unsigned long size)
{
    tiku_tfs_t *fs = tiku_vfs_tree_data_store_if_mounted();
    unsigned long freeb;

    if (fs != NULL && fs->mounted && fs->be->size == size) {
        /* Free whole slots, headers included; df counts payload only. */
        freeb = (unsigned long)(fs->nslots - tiku_tfs_used_slots(fs)) *
                (unsigned long)TIKU_TFS_SLOT_BYTES;
        if (freeb <= size) {
            map_line(buf, max, at, "store\t%lu\t%lu\n",
                     size, size - freeb, 0UL);
            return;
        }
    }
    map_line(buf, max, at, "store\t%lu\n", size, 0UL, 0UL);
}

/**
 * @brief Read handler for /sys/mem/nvm_map: the non-volatile memory by area.
 *
 * Lines kind, total, code, module, tier, store, persist, then a port's own
 * (scratch, reserved).  Tier and store are the region as df reports it; a
 * part without the carve symbols omits code, module and persist.
 */
static int
nvm_map_read(char *buf, size_t max)
{
    size_t at = 0u;
    unsigned long cap = (unsigned long)(uintptr_t)&__tiku_layout_code_cap;
    unsigned long lim = (unsigned long)(uintptr_t)&__tiku_code_limit;
    unsigned long text = (unsigned long)(uintptr_t)&_etext;
    unsigned long load = (unsigned long)(uintptr_t)&__data_load;
    /* Where the image ends, not where .text ends: .rodata and .data's
     * load copy sit after _etext in the same window.  Without
     * __data_load the image is taken to end at _etext. */
    unsigned long image = (load != 0UL)
        ? load + ((unsigned long)(uintptr_t)&__data_end -
                  (unsigned long)(uintptr_t)&__data_start)
        : text;

    if (max == 0) { return 0; }
    buf[0] = '\0';
    at += (size_t)snprintf(buf, max, "kind\t%s\ntotal\t%lu\n",
                           TIKU_DEVICE_NVM_LABEL,
                           (unsigned long)TIKU_DEVICE_FRAM_SIZE);
    if (cap != 0UL) {
        unsigned long end = (lim != 0UL) ? lim : cap;
        unsigned long in_use = (image > (unsigned long)TIKU_DEVICE_FRAM_START &&
                                image <= (unsigned long)TIKU_DEVICE_FRAM_END)
                               ? image - (unsigned long)TIKU_DEVICE_FRAM_START
                               : 0UL;
#if defined(PLATFORM_ESP32C5) || defined(PLATFORM_ESP32P4)
        extern char __tiku_flash_payload_bytes;
        in_use = (unsigned long)(uintptr_t)&__tiku_flash_payload_bytes;
#endif

        /* The limit is a linker address, the end of the code window;
         * the NVM start is subtracted so the line reports a size like
         * every other line here. */
        map_line(buf, max, &at, "code\t%lu\t%lu\n",
                 (end > (unsigned long)TIKU_DEVICE_FRAM_START)
                     ? end - (unsigned long)TIKU_DEVICE_FRAM_START : end,
                 in_use, 0UL);
        if (lim != 0UL && cap > lim) {
            map_line(buf, max, &at, "module\t%lu\n", cap - lim, 0UL, 0UL);
        }
    }
    {
        unsigned long tier = 0UL;
        unsigned long used = 0UL;
        tiku_mem_stats_t st;
        tiku_data_df_t extents;

        (void)tiku_tier_init();
        if (tiku_tier_stats(TIKU_MEM_NVM, &st) == TIKU_MEM_OK) {
            tier = (unsigned long)st.total_bytes;
            used = (unsigned long)st.used_bytes;
        }
        map_line(buf, max, &at, "tier\t%lu\t%lu\n", tier, used, 0UL);
        tiku_vfs_tree_data_extents(&extents);
        nvm_store_map(buf, max, &at, (unsigned long)extents.fs_bytes);
    }
    if (&__tiku_layout_persist_size != (char *)0) {
        map_line(buf, max, &at, "persist\t%lu\n",
                 (unsigned long)(uintptr_t)&__tiku_layout_persist_size,
                 0UL, 0UL);
    }
#if defined(PLATFORM_ESP32C5) || defined(PLATFORM_ESP32P4)
    {
        extern char __tiku_layout_scratch_size;
        map_line(buf, max, &at, "scratch\t%lu\n",
                 (unsigned long)(uintptr_t)&__tiku_layout_scratch_size, 0UL, 0UL);
    }
#endif
#if defined(PLATFORM_ESP32P4)
    {
        extern char __tiku_layout_reserved_tail_size;
        map_line(buf, max, &at, "reserved\t%lu\n",
                 (unsigned long)(uintptr_t)&__tiku_layout_reserved_tail_size,
                 0UL, 0UL);
    }
#endif
    return (int)at;
}

#include "tiku_vfs_tree_mem_reclaim.inl"

/**
 * /sys/mem directory table: sizes and NVM kind, live usage, tier and
 * reservation views, reclaim/, failed carves, stack headroom, the two maps
 * and layout/.
 */
static const tiku_vfs_node_t sys_mem_children[] = {
    { "sram", TIKU_VFS_FILE, sram_read,      NULL, NULL, 0, &desc_mem_static },
    { "nvm",  TIKU_VFS_FILE, nvm_read,       NULL, NULL, 0, &desc_mem_static },
    { "media", TIKU_VFS_FILE, media_read,    NULL, NULL, 0, &desc_mem_map },
    { "nvm_writes", TIKU_VFS_FILE, nvm_writes_read, NULL, NULL, 0, &desc_mem_map },
#if TIKU_NVM_SYNC_ENABLE
    { "sync", TIKU_VFS_FILE, mem_sync_read,  NULL, NULL, 0, &desc_mem_map },
#endif
    { "kind", TIKU_VFS_FILE, mem_kind_read,  NULL, NULL, 0, &desc_mem_kind },
    { "free", TIKU_VFS_FILE, mem_free_read,  NULL, NULL, 0, &desc_mem_live },
    { "used", TIKU_VFS_FILE, mem_used_read,  NULL, NULL, 0, &desc_mem_live },
    { "nvmfree", TIKU_VFS_FILE, nvmfree_read, NULL, NULL, 0, &desc_mem_live },
    { "tiers",   TIKU_VFS_FILE, mem_tiers_read,  NULL, NULL, 0, &desc_mem_map },
    { "reservations", TIKU_VFS_FILE, mem_reservations_read, NULL, NULL, 0, &desc_mem_map },
#if TIKU_MEM_RECLAIM_ENABLE
    { "reclaim", TIKU_VFS_DIR, NULL, NULL, mem_reclaim_children,
      sizeof mem_reclaim_children / sizeof mem_reclaim_children[0] },
#endif
    { "failed",  TIKU_VFS_FILE, mem_failed_read, NULL, NULL, 0,
      &desc_mem_count },
    { "stack_free", TIKU_VFS_FILE, stack_free_read, NULL, NULL, 0,
      &desc_mem_live },
    { "sram_map", TIKU_VFS_FILE, sram_map_read, NULL, NULL, 0,
      &desc_mem_map },
    { "nvm_map",  TIKU_VFS_FILE, nvm_map_read,  NULL, NULL, 0,
      &desc_mem_map },
#if !defined(PLATFORM_MSP430)
    { "layout",   TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_layout_children, TIKU_VFS_TREE_LAYOUT_NCHILD },
#endif
};

#define SYS_MEM_NCHILD  (sizeof sys_mem_children / sizeof sys_mem_children[0])

/** /sys/cpu directory table */
static const tiku_vfs_node_t sys_cpu_children[] = {
    { "freq", TIKU_VFS_FILE, cpu_freq_read, NULL, NULL, 0, &desc_freq },
    { "freq_available", TIKU_VFS_FILE, cpu_available_read, NULL, NULL, 0 },
    { "freq_target", TIKU_VFS_FILE, cpu_target_read, CPU_TARGET_WRITE,
      NULL, 0, &desc_freq, NULL, TIKU_VFS_CAP_SYS },
    { "freq_change_mode", TIKU_VFS_FILE, cpu_mode_read, NULL, NULL, 0 },
#if SYS_CPU_CORES
    { "cores", TIKU_VFS_FILE, cpu_cores_read, NULL, NULL, 0 },
    { "online", TIKU_VFS_FILE, cpu_online_read, cpu_online_write, NULL, 0,
      NULL, NULL, TIKU_VFS_CAP_SYS },
    { "core1", TIKU_VFS_DIR, NULL, NULL, sys_cpu_core1_children,
      sizeof sys_cpu_core1_children / sizeof sys_cpu_core1_children[0] },
#endif
#if (SYS_CPU_VECTOR + 0)
    { "vector", TIKU_VFS_FILE, cpu_vector_read, NULL, NULL, 0 },
#endif
};

/** /sys/sched directory table */
static const tiku_vfs_node_t sys_sched_children[] = {
    { "idle", TIKU_VFS_FILE, sched_idle_read, NULL, NULL, 0, &desc_idle },
};

/** /sys/device directory table — name is the only writable node */
static const tiku_vfs_node_t sys_device_children[] = {
    { "name",    TIKU_VFS_FILE, device_name_read,    device_name_write, NULL, 0,
      NULL, NULL, TIKU_VFS_CAP_FS },   /* writes a durable cell */
    { "id",      TIKU_VFS_FILE, device_id_read,      NULL,              NULL, 0 },
    { "uid",     TIKU_VFS_FILE, device_uid_read,     NULL,              NULL, 0 },
    { "mcu",     TIKU_VFS_FILE, device_mcu_read,     NULL,              NULL, 0 },
    { "version", TIKU_VFS_FILE, device_version_read, NULL,              NULL, 0 },
    { "build",   TIKU_VFS_FILE, device_build_read,   NULL,              NULL, 0 },
    { "board",   TIKU_VFS_FILE, device_board_read,   NULL,              NULL, 0 },
};

#if TIKU_CRYPTO_HW
/*---------------------------------------------------------------------------*/
/* CRYPTO                                                                    */
/*---------------------------------------------------------------------------*/
/*
 * Runtime control of the hardware-crypto backend: `mode` selects auto
 * (hardware with software fallback) or sw (software only); `ops` counts the
 * calls each path served; `pk` reports the public-key path.
 */

/** @brief Read handler for /sys/crypto/mode: "auto" or "sw". */
static int
crypto_mode_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n",
                    (tiku_crypto_hw_mode() == TIKU_CRYPTO_HW_MODE_SW)
                        ? "sw" : "auto");
}

/** @brief Write handler for /sys/crypto/mode: "sw" or "auto" as a prefix. */
static int
crypto_mode_write(const char *buf, size_t len)
{
    if (len >= 2u && buf[0] == 's' && buf[1] == 'w') {
        tiku_crypto_hw_mode_set(TIKU_CRYPTO_HW_MODE_SW);
        return 0;
    }
    if (len >= 4u && buf[0] == 'a' && buf[1] == 'u' &&
        buf[2] == 't' && buf[3] == 'o') {
        tiku_crypto_hw_mode_set(TIKU_CRYPTO_HW_MODE_AUTO);
        return 0;
    }
    return TIKU_VFS_EINVAL;
}

/** @brief Read handler for /sys/crypto/ops: "hw=<n> sw=<n> err=<n>". */
static int
crypto_ops_read(char *buf, size_t max)
{
    uint16_t hw, sw, errs;
    tiku_crypto_hw_counters(&hw, &sw, &errs);
    return snprintf(buf, max, "hw=%u sw=%u err=%u\n",
                    (unsigned)hw, (unsigned)sw, (unsigned)errs);
}

/**
 * @brief Read handler for /sys/crypto/pk: "hw-capable ops=<n> errs=<n>" when
 *        CRACEN public-key support is built, else "sw".
 */
static int
crypto_pk_read(char *buf, size_t max)
{
#if defined(TIKU_CRACEN_PK_ENABLE)
    uint16_t ops, errs;
    tiku_crypto_arch_pk_counters(&ops, &errs);
    return snprintf(buf, max, "hw-capable ops=%u errs=%u\n",
                    (unsigned)ops, (unsigned)errs);
#else
    (void)buf; (void)max;
    return snprintf(buf, max, "sw\n");
#endif
}

static const tiku_vfs_node_t sys_crypto_children[] = {
    { "mode", TIKU_VFS_FILE, crypto_mode_read, crypto_mode_write, NULL, 0,
      NULL, NULL, TIKU_VFS_CAP_SYS },
    { "ops",  TIKU_VFS_FILE, crypto_ops_read,  NULL,              NULL, 0 },
    { "pk",   TIKU_VFS_FILE, crypto_pk_read,   NULL,              NULL, 0 },
};
#endif /* TIKU_CRYPTO_HW */

#if (TIKU_HAS_BLE_ADV + 0)
/*---------------------------------------------------------------------------*/
/* RADIO                                                                     */
/*---------------------------------------------------------------------------*/
/*
 * Control over the tiku_ble_adv facade: `beacon` starts the beacon with
 * "NAME[,interval_ms[,data]]" and stops it with "off" or "0" (data is a
 * telemetry payload carried after the 'TK' manufacturer id), and `txpower`
 * sets the power in signed dBm, silicon steps only.  The other nodes report
 * state.
 */

/** @brief Read handler for /sys/radio/beacon: "name,ms[,data]" or "off". */
static int
radio_beacon_read(char *buf, size_t max)
{
    const uint8_t *d;
    uint8_t dlen;

    if (!tiku_ble_adv_active()) {
        return snprintf(buf, max, "off\n");
    }
    dlen = tiku_ble_adv_data(&d);
    if (dlen != 0u) {
        return snprintf(buf, max, "%s,%u,%.*s\n", tiku_ble_adv_name(),
                        (unsigned)tiku_ble_adv_interval_ms(), (int)dlen,
                        (const char *)d);
    }
    return snprintf(buf, max, "%s,%u\n", tiku_ble_adv_name(),
                    (unsigned)tiku_ble_adv_interval_ms());
}

/** @brief Write handler for /sys/radio/beacon: start or stop the beacon. */
static int
radio_beacon_write(const char *buf, size_t len)
{
    char tmp[64];
    char *comma;
    const char *data = NULL;
    uint8_t dlen = 0u;
    unsigned long ms = 0ul;

    if (len == 0u || len >= sizeof(tmp)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(tmp, buf, len);
    tmp[len] = '\0';
    /* Trim a trailing newline from `write /sys/radio/beacon ...`. */
    while (len > 0u && (tmp[len - 1u] == '\n' || tmp[len - 1u] == '\r')) {
        tmp[--len] = '\0';
    }
    if (len == 0u) {
        return TIKU_VFS_EINVAL;
    }
    if (strcmp(tmp, "off") == 0 || strcmp(tmp, "0") == 0) {
        tiku_ble_adv_stop();
        return 0;
    }
    comma = strchr(tmp, ',');
    if (comma != NULL) {
        char *comma2;
        *comma = '\0';
        ms = strtoul(comma + 1, NULL, 10);
        if (ms > UINT16_MAX) {
            ms = UINT16_MAX;          /* the facade cuts it to its longest */
        }
        /* Third field = telemetry payload (raw bytes after the 'TK' id);
         * everything past the second comma, commas included. */
        comma2 = strchr(comma + 1, ',');
        if (comma2 != NULL) {
            data = comma2 + 1;
            dlen = (uint8_t)strlen(data);
        }
    }
    return (tiku_ble_adv_beacon_data(tmp, (uint16_t)ms,
                                     (const uint8_t *)data, dlen) == 0)
               ? 0 : TIKU_VFS_EINVAL;
}

/** @brief Read handler for /sys/radio/bursts: advertising bursts sent. */
static int
radio_bursts_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n",
                    (unsigned long)tiku_ble_adv_bursts());
}

/** @brief Read handler for /sys/radio/state: the radio arbiter's owner. */
static int
radio_state_read(char *buf, size_t max)
{
    /* The arbiter's owner is the radio state: idle, beacon, beacon-flpr,
     * scan, observe, beacon+observe, conn or 154. */
    return snprintf(buf, max, "%s\n", tiku_ble_adv_owner_str());
}

/**
 * @brief The background observer's new-data hook: notifies /sys/radio/scan.
 *
 * tiku_ble_adv calls it outside interrupt context each time its background
 * observer refreshes the scan summary; tiku_vfs_notify() then posts
 * TIKU_EVENT_VFS to every /sys/radio/scan watcher.
 */
static void
radio_scan_notify_hook(void)
{
    static const tiku_vfs_node_t *scan_node;

    if (scan_node == NULL) {
        scan_node = tiku_vfs_resolve("/sys/radio/scan");
    }
    if (scan_node != NULL) {
        tiku_vfs_notify(scan_node);
    }
}

/**
 * @brief Read handler for /sys/radio/scan: the device count, and the
 *        strongest device's address, RSSI and name when there is one.
 */
static int
radio_scan_read(char *buf, size_t max)
{
    const tiku_ble_adv_report_t *b = tiku_ble_adv_last_scan_best();
    if (b == NULL) {
        return snprintf(buf, max, "devices=%u\n",
                        (unsigned)tiku_ble_adv_last_scan_count());
    }
    return snprintf(buf, max,
                    "devices=%u best=%02X:%02X:%02X:%02X:%02X:%02X "
                    "rssi=%d name=%s\n",
                    (unsigned)tiku_ble_adv_last_scan_count(),
                    b->addr[5], b->addr[4], b->addr[3],
                    b->addr[2], b->addr[1], b->addr[0],
                    (int)b->rssi, b->name);
}

/** @brief Read handler for /sys/radio/txpower: the TX power in dBm. */
static int
radio_txpower_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%d\n", (int)tiku_ble_adv_txpower());
}

/**
 * @brief Write handler for /sys/radio/txpower: signed dBm.
 *
 * Only the silicon's discrete steps are accepted; any other value returns
 * TIKU_VFS_EINVAL.
 */
static int
radio_txpower_write(const char *buf, size_t len)
{
    char tmp[16];
    char *end;
    long v;

    if (len == 0u || len >= sizeof(tmp)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(tmp, buf, len);
    tmp[len] = '\0';
    v = strtol(tmp, &end, 10);
    if (end == tmp || v < -128 || v > 127) {
        return TIKU_VFS_EINVAL;
    }
    return (tiku_ble_adv_set_txpower((int8_t)v) == 0) ? 0 : TIKU_VFS_EINVAL;
}

/**
 * @brief Read handler for /sys/radio/mode: the PHY in RADIO.MODE now.
 *
 * "ieee802154" while the 15.4 PHY owns the radio, "ble-1m" at rest.
 */
static int
radio_mode_read(char *buf, size_t max)
{
#if (TIKU_BT_HOST + 0)
    /* An HCI controller's legacy advertising and scans run on 1M. */
    return snprintf(buf, max, "ble-1m\n");
#else
    return snprintf(buf, max, "%s\n", tiku_radio_arch_mode_str());
#endif
}

/*
 * `backend` names what drives the radio now: with TIKU_BT_HOST the HCI
 * controller, otherwise the Nordic M33 broadcast path or the FLPR connection
 * controller.  `caps` lists what this build's radio can do, from the
 * capability flags; `state` (above) is the arbiter owner.
 */

/** @brief Read handler for /sys/radio/backend: nordic-m33 or nordic-flpr,
 *         or an HCI controller's "hci" and its firmware name. */
static int
radio_backend_read(char *buf, size_t max)
{
#if (TIKU_BT_HOST + 0)
    return snprintf(buf, max, "hci %s\n", tiku_bt_fw_version());
#else
    tiku_ble_adv_owner_t o = tiku_ble_adv_owner();
    const char *b = (o == TIKU_BLE_ADV_OWNER_BEACON_FLPR ||
                     o == TIKU_BLE_ADV_OWNER_CONN)
                    ? "nordic-flpr" : "nordic-m33";
    return snprintf(buf, max, "%s\n", b);
#endif
}

/** @brief Read handler for /sys/radio/caps: what this build's radio can do. */
static int
radio_caps_read(char *buf, size_t max)
{
#if (TIKU_BT_HOST + 0)
    /* An HCI controller under the host stack: links, pairing included. */
    return snprintf(buf, max, "adv scan observe conn\n");
#else
    return snprintf(buf, max, "adv scan observe 2m coded"
#if (TIKU_FLPR_ENABLE + 0)
                    " conn"
#endif
#if (TIKU_HAS_154 + 0)
                    " ieee802154 aes-ccm"
#endif
                    "\n");
#endif
}

#endif /* TIKU_HAS_BLE_ADV */

#if (TIKU_HAS_BLE_ADV + 0) || (TIKU_HAS_154_LISTEN + 0)
/* /sys/radio: the broadcast facade's files where the build has it, and the
 * 802.15.4 radio's under 154 where its PHY listens in the background. */
static const tiku_vfs_node_t sys_radio_children[] = {
#if (TIKU_HAS_BLE_ADV + 0)
    { "beacon",  TIKU_VFS_FILE, radio_beacon_read, radio_beacon_write,
      NULL, 0 },
    { "bursts",  TIKU_VFS_FILE, radio_bursts_read,  NULL, NULL, 0 },
    { "mode",    TIKU_VFS_FILE, radio_mode_read,    NULL, NULL, 0 },
    { "state",   TIKU_VFS_FILE, radio_state_read,   NULL, NULL, 0 },
    { "backend", TIKU_VFS_FILE, radio_backend_read, NULL, NULL, 0 },
    { "caps",    TIKU_VFS_FILE, radio_caps_read,    NULL, NULL, 0 },
    { "scan",    TIKU_VFS_FILE, radio_scan_read,    NULL, NULL, 0 },
    { "txpower", TIKU_VFS_FILE, radio_txpower_read, radio_txpower_write,
      NULL, 0 },
#endif
#if (TIKU_HAS_154_LISTEN + 0)
    { "154",     TIKU_VFS_DIR,  NULL, NULL, tiku_vfs_tree_radio154_children,
      TIKU_VFS_TREE_RADIO154_NCHILD },
#endif
};
#endif

#if (TIKU_BT_HOST + 0)
/*---------------------------------------------------------------------------*/
/* BLUETOOTH                                                                 */
/*---------------------------------------------------------------------------*/

/** @brief Format of a device address, MSB first, for TIKU_VFS_PUT(). */
#define BT_ADDR_FMT      "%02x:%02x:%02x:%02x:%02x:%02x"
#define BT_ADDR_ARGS(a)  (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5]

/** @brief Read handler for /sys/bt/addr: the controller's BD_ADDR, or off. */
static int
bt_addr_read(char *buf, size_t max)
{
    uint8_t a[6];

    if (!tiku_bt_is_ready() || tiku_bt_addr(a) != 0) {
        return snprintf(buf, max, "off\n");
    }
    return snprintf(buf, max, BT_ADDR_FMT "\n", BT_ADDR_ARGS(a));
}

/** @brief Read handler for /sys/bt/state: off, or on and what is running
 *         (advertising, scanning, linked). */
static int
bt_state_read(char *buf, size_t max)
{
    tiku_bt_connection_t c[TIKU_BT_CONN_MAX];
    if (!tiku_bt_is_ready()) {
        return snprintf(buf, max, "off\n");
    }
    return snprintf(buf, max, "on%s%s%s\n",
                    tiku_bt_is_advertising() ? " advertising" : "",
                    tiku_bt_is_scanning() ? " scanning" : "",
                    tiku_bt_connections(c, TIKU_BT_CONN_MAX) ? " linked" : "");
}

/** @brief Read handler for /sys/bt/power: on or off. */
static int
bt_power_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", tiku_bt_is_ready() ? "on" : "off");
}

#if (TIKU_BT_ON_DEMAND + 0)
/** @brief Write handler for /sys/bt/power: on (or 1) brings the controller
 *         up, off (or 0) takes it down, as `bt on` / `bt off` do. */
static int
bt_power_write(const char *buf, size_t len)
{
    while (len > 0u && (buf[len - 1u] == '\n' || buf[len - 1u] == '\r')) {
        --len;
    }
    if ((len == 2u && buf[0] == 'o' && buf[1] == 'n')
        || (len == 1u && buf[0] == '1')) {
        return (tiku_bt_power(1u) == 0) ? 0 : TIKU_VFS_EINVAL;
    }
    if ((len == 3u && buf[0] == 'o' && buf[1] == 'f' && buf[2] == 'f')
        || (len == 1u && buf[0] == '0')) {
        return (tiku_bt_power(0u) == 0) ? 0 : TIKU_VFS_EINVAL;
    }
    return TIKU_VFS_EINVAL;
}
#endif

/**
 * @brief Read handler for /sys/bt/scan: devices=N, the scan cache's count,
 *        then each device's address, address type, RSSI in dBm and name.
 * @return The full length of the text (snprintf-style)
 */
static int
bt_scan_read(char *buf, size_t max)
{
    tiku_bt_scan_entry_t e;
    uint8_t n = tiku_bt_is_ready() ? tiku_bt_scan_count() : 0u;
    uint8_t i;
    size_t  at = 0u;

    TIKU_VFS_PUT(buf, max, at, "devices=%u\n", (unsigned)n);
    for (i = 0u; i < n && tiku_bt_scan_entry(i, &e); ++i) {
        TIKU_VFS_PUT(buf, max, at, BT_ADDR_FMT " %s %d%s%.*s\n",
                     BT_ADDR_ARGS(e.addr), e.addr_type ? "random" : "public",
                     (int)e.rssi_dbm, e.name_len ? " " : "",
                     (int)e.name_len, e.name);
    }
    return (int)at;
}

/**
 * @brief Write handler for /sys/bt/scan: "on" starts an active scan, as
 *        `bt scan` does, "on PREFIX" caches only the names that start with
 *        PREFIX, and "off" stops it.
 * @return 0, TIKU_VFS_EINVAL for another value, or TIKU_VFS_EIO when the
 *         controller is off or refuses
 */
static int
bt_scan_write(const char *buf, size_t len)
{
    char   prefix[TIKU_BT_SCAN_NAME_MAX + 1u];
    size_t plen;

    while (len > 0u && (buf[len - 1u] == '\n' || buf[len - 1u] == '\r')) {
        --len;
    }
    if (len == 3u && memcmp(buf, "off", 3u) == 0) {
        return (tiku_bt_scan_stop() == 0) ? 0 : TIKU_VFS_EIO;
    }
    if (len < 2u || memcmp(buf, "on", 2u) != 0 ||
        (len > 2u && buf[2] != ' ')) {
        return TIKU_VFS_EINVAL;
    }
    plen = (len > 3u) ? len - 3u : 0u;
    if (plen > TIKU_BT_SCAN_NAME_MAX) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(prefix, buf + 3, plen);
    prefix[plen] = '\0';
    tiku_bt_scan_filter(prefix);
    /* Active, 100 ms interval, 50 ms window, as `bt scan` asks. */
    return (tiku_bt_scan_start(1u, 100u, 50u) == 0) ? 0 : TIKU_VFS_EIO;
}

/** @brief Read handler for /sys/bt/version: the controller's HCI and LMP
 *         versions and manufacturer id, or off. */
static int
bt_version_read(char *buf, size_t max)
{
    tiku_bt_version_t v;
    if (!tiku_bt_is_ready() || tiku_bt_local_version(&v) != 0) {
        return snprintf(buf, max, "off\n");
    }
    return snprintf(buf, max, "HCI=%u LMP=%u mfr=0x%04x\n",
                    v.hci_version, v.lmp_version, v.manufacturer);
}

/**
 * @brief Read handler for /sys/bt/connections: links=N, then each link's
 *        peer, address type, this end's role and handle.
 * @return The full length of the text (snprintf-style)
 */
static int
bt_connections_read(char *buf, size_t max)
{
    tiku_bt_connection_t c[TIKU_BT_CONN_MAX];
    uint8_t n = tiku_bt_is_ready() ? tiku_bt_connections(c, TIKU_BT_CONN_MAX)
                                   : 0u;
    uint8_t i;
    size_t  at = 0u;

    TIKU_VFS_PUT(buf, max, at, "links=%u\n", (unsigned)n);
    for (i = 0u; i < n; ++i) {
        TIKU_VFS_PUT(buf, max, at, BT_ADDR_FMT " %s %s handle=0x%04x\n",
                     BT_ADDR_ARGS(c[i].peer_addr),
                     c[i].peer_addr_type ? "random" : "public",
                     c[i].role == 1u ? "peripheral" : "central",
                     (unsigned)c[i].handle);
    }
    return (int)at;
}

/** @brief Load bond slot @p slot into @p r.  @return 1 for a stored bond. */
static int
bt_bond_stored(uint8_t slot, tiku_bt_bond_record_t *r)
{
    return tiku_bt_bond_load(slot, r) == 0 && r->magic == TIKU_BT_BOND_MAGIC;
}

/**
 * @brief Read handler for /sys/bt/bonds: bonds=N, then each stored bond's
 *        slot, peer and address type (no key material).
 * @return The full length of the text (snprintf-style)
 */
static int
bt_bonds_read(char *buf, size_t max)
{
    tiku_bt_bond_record_t r;
    uint8_t slot;
    uint8_t n = 0u;
    size_t  at = 0u;

    for (slot = 0u; slot < TIKU_BT_BOND_MAX; ++slot) {
        n += (uint8_t)bt_bond_stored(slot, &r);
    }
    TIKU_VFS_PUT(buf, max, at, "bonds=%u\n", (unsigned)n);
    for (slot = 0u; slot < TIKU_BT_BOND_MAX; ++slot) {
        if (bt_bond_stored(slot, &r)) {
            TIKU_VFS_PUT(buf, max, at, "%u " BT_ADDR_FMT " %s\n",
                         (unsigned)slot, BT_ADDR_ARGS(r.peer_addr),
                         r.peer_addr_type ? "random" : "public");
        }
    }
    return (int)at;
}

static const tiku_vfs_node_t sys_bt_children[] = {
    { "addr",        TIKU_VFS_FILE, bt_addr_read,        NULL, NULL, 0 },
    { "state",       TIKU_VFS_FILE, bt_state_read,       NULL, NULL, 0 },
#if (TIKU_BT_ON_DEMAND + 0)
    { "power",       TIKU_VFS_FILE, bt_power_read, bt_power_write, NULL, 0 },
#else
    { "power",       TIKU_VFS_FILE, bt_power_read,       NULL, NULL, 0 },
#endif
    { "scan",        TIKU_VFS_FILE, bt_scan_read, bt_scan_write, NULL, 0,
      NULL, NULL, TIKU_VFS_CAP_HW },
    { "connections", TIKU_VFS_FILE, bt_connections_read, NULL, NULL, 0 },
    { "bonds",       TIKU_VFS_FILE, bt_bonds_read,       NULL, NULL, 0 },
    { "version",     TIKU_VFS_FILE, bt_version_read,     NULL, NULL, 0 },
};
#endif /* TIKU_BT_HOST */

#if (TIKU_FLPR_ENABLE + 0)
/*---------------------------------------------------------------------------*/
/* FLPR                                                                      */
/*---------------------------------------------------------------------------*/
/*
 * Control and liveness for the FLPR: `run` starts (loads the embedded image
 * first) and stops the core; `state` distinguishes stopped / running-but-
 * not-yet-in-main / alive; `heartbeat` is the firmware's free-running
 * counter, which advances while RISC-V code is executing.
 */

/** @brief Read handler for /sys/flpr/state: "stopped", "started" or "alive". */
static int
flpr_state_read(char *buf, size_t max)
{
    const char *s = "stopped";
    if (tiku_flpr_arch_running()) {
        s = tiku_flpr_arch_alive() ? "alive" : "started";
    }
    return snprintf(buf, max, "%s\n", s);
}

/** @brief Read handler for /sys/flpr/heartbeat: the firmware's counter. */
static int
flpr_heartbeat_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu\n",
                    (unsigned long)tiku_flpr_arch_heartbeat());
}

/**
 * @brief Read handler for /sys/flpr/image: the image size and the doorbell
 *        registers INTEN, EVENTS_TRIGGERED[16] and INTPEND.
 */
static int
flpr_image_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%lu inten=%lx trig16=%lu intpend=%lx\n",
                    (unsigned long)tiku_flpr_arch_image_size(),
                    (unsigned long)NRF_VPR00_NS->INTEN,
                    (unsigned long)NRF_VPR00_NS->EVENTS_TRIGGERED[16],
                    (unsigned long)NRF_VPR00_NS->INTPEND);
}

/** @brief Read handler for /sys/flpr/run: 1 while the core runs. */
static int
flpr_run_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%d\n", tiku_flpr_arch_running());
}

/** @brief Write handler for /sys/flpr/run: "1" starts the core, "0" stops. */
static int
flpr_run_write(const char *buf, size_t len)
{
    if (len >= 1u && buf[0] == '1') {
        return (tiku_flpr_arch_start() == 0) ? 0 : TIKU_VFS_EINVAL;
    }
    if (len >= 1u && buf[0] == '0') {
        tiku_flpr_arch_stop();
        return 0;
    }
    return TIKU_VFS_EINVAL;
}

/**
 * @brief Read handler for /sys/flpr/echo: "<reply_seq> <last reply>".
 *
 * A write sends bytes to the FLPR, whose echo service mirrors them back
 * (doorbell, then ISR capture); reply_seq advances when a reply comes back.
 */
static int
flpr_echo_read(char *buf, size_t max)
{
    char body[TIKU_FLPR_MSG_CAP + 1];
    uint32_t n;
    tiku_flpr_arch_poll();                      /* doorbell fallback: pull */
    n = tiku_flpr_arch_reply(body, sizeof(body) - 1u);
    body[n] = '\0';
    return snprintf(buf, max, "%lu %s\n",
                    (unsigned long)tiku_flpr_arch_reply_seq(), body);
}

/** @brief Write handler for /sys/flpr/echo: send the bytes over the mailbox. */
static int
flpr_echo_write(const char *buf, size_t len)
{
    return (tiku_flpr_arch_send(buf, (uint32_t)len) == 0)
               ? 0 : TIKU_VFS_EINVAL;
}

/* Pulse-engine surface: write "period_us,edges" -> the coprocessor emits
 * the waveform on P2.07 (LED3) while this core samples the pad; read
 * returns "cmd=<edges> meas=<transitions> ms=<duration> rc=<0|err>". */
static uint32_t flpr_pulse_cmd, flpr_pulse_meas, flpr_pulse_ms;
static int      flpr_pulse_rc = -1;

/** @brief Read handler for /sys/flpr/pulse: the last run's result. */
static int
flpr_pulse_read(char *buf, size_t max)
{
    return snprintf(buf, max, "cmd=%lu meas=%lu ms=%lu rc=%d\n",
                    (unsigned long)flpr_pulse_cmd,
                    (unsigned long)flpr_pulse_meas,
                    (unsigned long)flpr_pulse_ms, flpr_pulse_rc);
}

/** @brief Write handler for /sys/flpr/pulse: run "period_us,edges". */
static int
flpr_pulse_write(const char *buf, size_t len)
{
    char tmp[32];
    char *comma;
    unsigned long period_us, edges;

    if (len == 0u || len >= sizeof(tmp)) {
        return TIKU_VFS_EINVAL;
    }
    memcpy(tmp, buf, len);
    tmp[len] = '\0';
    comma = strchr(tmp, ',');
    if (comma == NULL) {
        return TIKU_VFS_EINVAL;
    }
    *comma = '\0';
    period_us = strtoul(tmp, NULL, 10);
    edges     = strtoul(comma + 1, NULL, 10);

    flpr_pulse_cmd = (uint32_t)edges;
    flpr_pulse_rc = tiku_flpr_arch_pulse((uint32_t)period_us,
                                         (uint32_t)edges, &flpr_pulse_meas,
                                         &flpr_pulse_ms);
    return (flpr_pulse_rc == 0) ? 0 : TIKU_VFS_EINVAL;
}

/* Compute-only coprocessor load (power characterisation).
 * "spin"      write N -> start N passes and return (so the caller can sleep
 *                        while the coprocessor works), 0 cancels;
 *                        read -> passes + done
 * "spinbench" write N -> run N passes and time them against the GRTC;
 *                        read -> passes, microseconds and kpass/s          */

/** @brief Read handler for /sys/flpr/spin: "passes=<n> done=<0|1>". */
static int
flpr_spin_read(char *buf, size_t max)
{
    return snprintf(buf, max, "passes=%lu done=%d\n",
                    (unsigned long)tiku_flpr_arch_spin_passes(),
                    tiku_flpr_arch_spin_done());
}

/** @brief Write handler for /sys/flpr/spin: N passes, or 0 to cancel. */
static int
flpr_spin_write(const char *buf, size_t len)
{
    char tmp[24], *end;
    long iters;
    if (buf == NULL || len == 0 || len >= sizeof tmp) return TIKU_VFS_EINVAL;
    memcpy(tmp, buf, len);
    tmp[len] = '\0';
    errno = 0;
    iters = strtol(tmp, &end, 0);
    if (end == tmp) return TIKU_VFS_EINVAL;
    while (end < tmp + len && (*end == ' ' || *end == '\t' ||
           *end == '\n' || *end == '\r')) end++;
    if (errno == ERANGE || end == tmp || end != tmp + len ||
        iters < 0 || (unsigned long)iters > UINT32_MAX) return TIKU_VFS_EINVAL;
    if (iters == 0) {                  /* 0 = cancel a running load          */
        tiku_flpr_arch_spin_abort();
        return 0;
    }
    return (tiku_flpr_arch_spin_start((uint32_t)iters) == 0)
           ? 0 : TIKU_VFS_EINVAL;
}

static uint32_t flpr_sb_passes, flpr_sb_us;
static int      flpr_sb_rc = -1;

/** @brief Read handler for /sys/flpr/spinbench: the last timed run. */
static int
flpr_spinbench_read(char *buf, size_t max)
{
    /* passes/s reported as kpass/s to stay in 32-bit range at either clock. */
    unsigned long kps = flpr_sb_us
        ? (unsigned long)(((uint64_t)flpr_sb_passes * 1000u) / flpr_sb_us)
        : 0ul;
    return snprintf(buf, max, "passes=%lu us=%lu kpass/s=%lu rc=%d\n",
                    (unsigned long)flpr_sb_passes,
                    (unsigned long)flpr_sb_us, kps, flpr_sb_rc);
}

/** @brief Write handler for /sys/flpr/spinbench: run and time N passes. */
static int
flpr_spinbench_write(const char *buf, size_t len)
{
    char tmp[24], *end;
    long iters;
    if (buf == NULL || len == 0 || len >= sizeof tmp) return TIKU_VFS_EINVAL;
    memcpy(tmp, buf, len);
    tmp[len] = '\0';
    errno = 0;
    iters = strtol(tmp, &end, 0);
    if (end == tmp) return TIKU_VFS_EINVAL;
    while (end < tmp + len && (*end == ' ' || *end == '\t' ||
           *end == '\n' || *end == '\r')) end++;
    if (errno == ERANGE || end == tmp || end != tmp + len ||
        (unsigned long)iters > UINT32_MAX) return TIKU_VFS_EINVAL;
    if (iters <= 0) {
        return TIKU_VFS_EINVAL;
    }
    flpr_sb_rc = tiku_flpr_arch_spin_timed((uint32_t)iters, &flpr_sb_passes,
                                           &flpr_sb_us);
    return (flpr_sb_rc == 0) ? 0 : TIKU_VFS_EINVAL;
}

static const tiku_vfs_node_t sys_flpr_children[] = {
    /* Starts the core /sys/coproc/run starts, so it needs the same CAP_SYS. */
    { "run",       TIKU_VFS_FILE, flpr_run_read,       flpr_run_write,
      NULL, 0, NULL, NULL, TIKU_VFS_CAP_SYS },
    /* spin, spinbench and pulse drive the core and, for pulse, a pin, so
     * they need TIKU_VFS_CAP_HW. */
    { "spin",      TIKU_VFS_FILE, flpr_spin_read,      flpr_spin_write,
      NULL, 0, NULL, NULL, TIKU_VFS_CAP_HW },
    { "spinbench", TIKU_VFS_FILE, flpr_spinbench_read, flpr_spinbench_write,
      NULL, 0, NULL, NULL, TIKU_VFS_CAP_HW },
    { "state",     TIKU_VFS_FILE, flpr_state_read,     NULL, NULL, 0 },
    { "heartbeat", TIKU_VFS_FILE, flpr_heartbeat_read, NULL, NULL, 0 },
    { "image",     TIKU_VFS_FILE, flpr_image_read,     NULL, NULL, 0 },
    { "echo",      TIKU_VFS_FILE, flpr_echo_read,      flpr_echo_write,
      NULL, 0 },
    { "pulse",     TIKU_VFS_FILE, flpr_pulse_read,     flpr_pulse_write,
      NULL, 0, NULL, NULL, TIKU_VFS_CAP_HW },
};
#endif /* TIKU_FLPR_ENABLE */

static const tiku_vfs_desc_t desc_lifetime = TIKU_VFS_DESC(
    TIKU_VFS_T_U32, TIKU_VFS_U_SECONDS, TIKU_VFS_FRESH_CACHED, TIKU_VFS_E_CHEAP);

/*
 * The static /sys directory table; boot mounts (drivers, rules, jobs, init)
 * list after it.  Three kinds of entry: files handled in this module; files
 * whose handlers the boot module exports (boot_count, last_reset and
 * cold_boots); and directories, either the local tables above or a sibling
 * module's exported children + NCHILD pair.  To add a node, implement the
 * handler and append the entry, keeping any NCHILD beside its pointer.
 */
static const tiku_vfs_node_t sys_children[] = {
    { "version",    TIKU_VFS_FILE, version_read,    NULL, NULL, 0 },
    { "device",     TIKU_VFS_DIR,  NULL, NULL, sys_device_children, 7 },
    { "uptime",     TIKU_VFS_FILE, uptime_read,     NULL, NULL, 0,
      &desc_uptime },
    { "time",       TIKU_VFS_FILE, time_read,       time_write, NULL, 0,
      NULL, NULL, TIKU_VFS_CAP_SYS },   /* skew breaks TLS cert validity */
    { "boot_count", TIKU_VFS_FILE,
      tiku_vfs_tree_boot_count_read,      NULL, NULL, 0 },
    { "last_reset", TIKU_VFS_FILE,
      tiku_vfs_tree_boot_last_reset_read, NULL, NULL, 0 },
    { "cold_boots", TIKU_VFS_FILE,
      tiku_vfs_tree_boot_cold_boots_read, NULL, NULL, 0, &desc_lifetime },
    { "mem",      TIKU_VFS_DIR,  NULL, NULL, sys_mem_children,
      SYS_MEM_NCHILD },
    { "fs",       TIKU_VFS_DIR, NULL, NULL, tiku_vfs_tree_fs_children,
      TIKU_VFS_TREE_FS_NCHILD },
    { "net",      TIKU_VFS_DIR, NULL, NULL,
      tiku_vfs_tree_net_children, TIKU_VFS_TREE_NET_NCHILD },
    { "cpu",      TIKU_VFS_DIR,  NULL, NULL, sys_cpu_children,
      sizeof sys_cpu_children / sizeof sys_cpu_children[0] },
    { "power",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_power_children,    TIKU_VFS_TREE_POWER_NCHILD },
#if (TIKU_DRV_GPU_ENABLE + 0)
    { "gpu",      TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_gpu_children,      TIKU_VFS_TREE_GPU_NCHILD },
#endif
#if (TIKU_DRV_PSRAM_ENABLE + 0) || defined(PLATFORM_ESP32C5) || defined(PLATFORM_ESP32P4)
    { "psram",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_psram_children,    TIKU_VFS_TREE_PSRAM_NCHILD },
#endif
#if (TIKU_DRV_NOR_ENABLE + 0)
    { "flash",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_flash_children,    TIKU_VFS_TREE_FLASH_NCHILD },
#endif
#if (TIKU_DRV_EMMC_ENABLE + 0)
    { "emmc",     TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_emmc_children,     TIKU_VFS_TREE_EMMC_NCHILD },
#endif
    { "timer",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_timer_children,    TIKU_VFS_TREE_TIMER_NCHILD },
    { "clock",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_clock_children,    TIKU_VFS_TREE_CLOCK_NCHILD },
    { "watchdog", TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_watchdog_children, TIKU_VFS_TREE_WATCHDOG_NCHILD },
    { "htimer",   TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_htimer_children,   TIKU_VFS_TREE_HTIMER_NCHILD },
    { "boot",     TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_boot_children,     TIKU_VFS_TREE_BOOT_NCHILD },
    { "persist",  TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_persist_children,  TIKU_VFS_TREE_PERSIST_NCHILD },
#if (TIKU_VFS_CONFIG_ENABLE + 0)
    { "config", TIKU_VFS_DIR, NULL, NULL, cfg_children,
      sizeof cfg_children / sizeof cfg_children[0] },
#endif
#if (TIKU_DRV_USBHS_ENABLE + 0) || (TIKU_DRV_USB_ENABLE + 0)
    { "usb",      TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_usb_children,      TIKU_VFS_TREE_USB_NCHILD },
#endif
#if (TIKU_DRV_USBHS_ENABLE + 0)
    { "store",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_store_children,    TIKU_VFS_TREE_STORE_NCHILD },
#endif
    { "watch",    TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_watch_children,    TIKU_VFS_TREE_WATCH_NCHILD },
    { "vfs",      TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_vfs_children,      TIKU_VFS_TREE_VFS_NCHILD },
    { "sched",    TIKU_VFS_DIR,  NULL, NULL, sys_sched_children, 1 },
#if TIKU_CRYPTO_HW
    { "crypto",   TIKU_VFS_DIR,  NULL, NULL, sys_crypto_children, 3 },
#elif (TIKU_CRYPTO_ENABLE + 0)
    { "crypto",   TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_crypto_children,   TIKU_VFS_TREE_CRYPTO_NCHILD },
#endif
#if (TIKU_COMPUTE_ENABLE + 0)
    { "compute",  TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_compute_children,  TIKU_VFS_TREE_COMPUTE_NCHILD },
#endif
#if (TIKU_HAS_BLE_ADV + 0) || (TIKU_HAS_154_LISTEN + 0)
    { "radio",    TIKU_VFS_DIR,  NULL, NULL, sys_radio_children,
      sizeof(sys_radio_children) / sizeof(sys_radio_children[0]) },
#endif
#if (TIKU_BT_HOST + 0)
    { "bt",       TIKU_VFS_DIR,  NULL, NULL, sys_bt_children,     7 },
#endif
#if (TIKU_FLPR_ENABLE + 0)
    { "flpr",     TIKU_VFS_DIR,  NULL, NULL, sys_flpr_children,   8 },
#endif
#if (TIKU_HAS_COPROC + 0)
    { "coproc",   TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_coproc_children,   TIKU_VFS_TREE_COPROC_NCHILD },
#endif
#if (TIKU_LPCORE_ENABLE + 0)
    { "lp",       TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_lp_children,       TIKU_VFS_TREE_LP_NCHILD },
#endif
#if (TIKU_HAS_NPU + 0)
    { "npu",      TIKU_VFS_DIR,  NULL, NULL,
      tiku_vfs_tree_npu_children,      TIKU_VFS_TREE_NPU_NCHILD },
#endif
};

/**
 * The /sys directory node, with a sizeof-derived child count;
 * tiku_vfs_tree_sys_get() returns it for the root assembly to copy.
 */
static const tiku_vfs_node_t sys_node = {
    "sys", TIKU_VFS_DIR, NULL, NULL, sys_children,
    sizeof(sys_children) / sizeof(sys_children[0])
};

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

const tiku_vfs_node_t *
tiku_vfs_tree_sys_get(void)
{
    return &sys_node;
}

void
tiku_vfs_tree_sys_init(void)
{
    /* Validate (and on first boot, prime) the persistent wall-clock
     * epoch offset. Idempotent — short-circuits when valid. */
    tiku_rtc_init();

    /* Validate/prime the device name ("tiku" until renamed via
     * /sys/device/name). */
    (void)tiku_persist_cell_init(&device_name_cell);
#if (TIKU_VFS_CONFIG_ENABLE + 0)
    cfg_service_init();
#endif

#if (TIKU_LPCORE_ENABLE + 0)
    tiku_vfs_tree_lp_init();
#endif

#if (TIKU_HAS_BLE_ADV + 0)
    /* New background-observer scan data notifies /sys/radio/scan, which
     * `watch` and the rules engine subscribe to. */
    tiku_ble_adv_set_scan_notify(radio_scan_notify_hook);
#endif
#if (TIKU_HAS_154_LISTEN + 0)
    tiku_vfs_tree_radio154_init();
#endif
}
