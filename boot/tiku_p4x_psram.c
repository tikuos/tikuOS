/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_p4x_psram.c - P4X bootstrap for a flash-backed PSRAM application.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_p4x_psram.h"
#include <arch/esp32p4/tiku_boot_arch.h>
#include <arch/esp32p4/tiku_clock_arch.h>
#include <arch/esp32p4/tiku_esp32p4_regs.h>
#include <arch/esp32p4/tiku_irq_arch.h>
#include <arch/esp32p4/tiku_p4x_flash_layout.h>
#include <arch/esp32p4/tiku_psram_arch.h>
#include <arch/esp32p4/tiku_systimer_arch.h>
#include <arch/esp32p4/tiku_trng_arch.h>
#include <interfaces/bus/tiku_i2c_bus.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/process/tiku_proc_vfs.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/vfs/tree/tiku_vfs_tree_random.h>
#include <kernel/vfs/tree/tiku_vfs_tree_timer.h>
#include <kernel/vfs/tree/tiku_vfs_tree_watch.h>
#include <services/audio/tiku_audio_vfs.h>
#include <services/audio/tiku_mic_vfs.h>
#if TIKU_SPEAKER_ENABLE
#include <services/audio/tiku_speaker_vfs.h>
#endif
#include <services/console/tiku_usb_serial_jtag.h>
#include <hal/tiku_cpu.h>
#include <hal/tiku_cpu_cores.h>
#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
#include <kernel/threads/tiku_thread.h>
#include <kernel/vfs/tiku_vfs_text.h>
#endif
#include <tikukits/crypto/sha256/tiku_kits_crypto_sha256.h>
#if TIKU_SHELL_ENABLE
#include <shell/tiku_shell.h>
#include <shell/tiku_shell_io.h>
#endif
#if (TIKU_MCP_ENABLE + 0)
#include <services/tinymcp/tiku_mcp.h>
#include <services/tinymcp/tiku_mcp_vfs.h>
#include <shell/tiku_shell_vfs.h>
#endif
#if TIKU_P4X_DURABLE
#include <arch/esp32p4/tiku_nvm_arch.h>
#endif
#if (TIKU_P4X_RTC_ENABLE + 0)
#include <kernel/cpu/tiku_rtc.h>
#endif
#if (TIKU_NET_MGR_ENABLE + 0)
#include <kernel/vfs/tree/tiku_vfs_tree_net.h>
#include <services/net/tiku_net_mgr.h>
#include <services/net/tiku_net_vfs.h>
#endif
#if (TIKU_DRV_WIFI_HOSTED_ENABLE + 0)
#include <arch/esp32p4/tiku_hosted_sdio_arch.h>
#include <arch/esp32p4/tiku_hosted_wifi_arch.h>
#include <arch/esp32p4/tiku_sdmmc_arch.h>
#endif
#if TIKU_P4X_BLUETOOTH_HID
#include <arch/esp32p4/tiku_hosted_ble_arch.h>
#include <arch/esp32p4/tiku_sdmmc_arch.h>
#include <interfaces/bluetooth/tiku_bt.h>
#include <interfaces/bluetooth/tiku_hog.h>
#include <kernel/timers/tiku_timer.h>
#endif
#include <stdio.h>
#include <string.h>
#include TIKU_APPLICATION_HEADER

extern uint8_t __assets_start[], __assets_end[], __p4x_psram_bss_start[], __surface_psram_bss_end[];
extern const uint8_t __payload_digest[];

/*---------------------------------------------------------------------------*/
/* DEVICE AND SYSTEM NODES                                                   */
/*---------------------------------------------------------------------------*/

static const tiku_vfs_node_t random_nodes[] = {
    TIKU_VFS_RANDOM_NODE("random"), TIKU_VFS_RANDOM_NODE("urandom")
};
static const tiku_vfs_node_t dev_node = {
    .name = "dev", .type = TIKU_VFS_DIR, .children = random_nodes, .child_count = 2
};

/** @brief Read handler for /sys/uptime: seconds since boot. */
static int uptime_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%lu\n", (unsigned long)tiku_clock_seconds());
}

/** @brief Read handler for /sys/device/mcu: the device name. */
static int mcu_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%s\n", TIKU_DEVICE_NAME);
}

/** @brief Read handler for /sys/cpu/freq: the CPU clock in Hz. */
static int freq_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%lu\n", tiku_cpu_mclk_hz());
}

#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
/** @brief Read handler for /sys/cpu/cores: the cores the build runs. */
static int cores_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%u\n", (unsigned)TIKU_CPU_CORES);
}

/** @brief Read handler for /sys/cpu/online: the core count last chosen. */
static int online_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%u\n", (unsigned)tiku_thread_cores_chosen());
}

/** @brief Write handler for /sys/cpu/online: 1 to TIKU_CPU_CORES, in decimal. */
static int online_write(const char *buf, size_t len)
{
    unsigned long n = 0;
    size_t i = 0;
    while (i < len && (buf[i] == ' ' || buf[i] == '\t')) i++;
    if (i == len || buf[i] < '0' || buf[i] > '9') return TIKU_VFS_EINVAL;
    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
        n = n * 10u + (unsigned long)(buf[i++] - '0');
        if (n > TIKU_CPU_CORES) return TIKU_VFS_EINVAL;
    }
    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) i++;
    if (i != len || n < 1u) return TIKU_VFS_EINVAL;
    return tiku_thread_cores_set_online((uint8_t)n) == 0 ? TIKU_VFS_OK : TIKU_VFS_EIO;
}

/** @brief Read handler for /sys/cpu/core1/cycles: cycles core 1 has spent
 *         running workers. */
static int core1_cycles_read(char *buf, size_t cap)
{
    char cycles[TIKU_VFS_U64_MAX];

    return snprintf(buf, cap, "%s\n",
                    tiku_vfs_u64(cycles, tiku_thread_core_cycles(1u)));
}

static const tiku_vfs_node_t core1_nodes[] = {
    {.name = "cycles", .type = TIKU_VFS_FILE, .read = core1_cycles_read}
};

static const tiku_vfs_node_t cpu_nodes[] = {
    {.name = "freq", .type = TIKU_VFS_FILE, .read = freq_read},
    {.name = "cores", .type = TIKU_VFS_FILE, .read = cores_read},
    {.name = "online", .type = TIKU_VFS_FILE, .read = online_read,
     .write = online_write, .req_cap = TIKU_VFS_CAP_SYS},
    {.name = "core1", .type = TIKU_VFS_DIR, .children = core1_nodes,
     .child_count = sizeof core1_nodes / sizeof core1_nodes[0]}
};
#else
static const tiku_vfs_node_t cpu_nodes[] = {
    {.name = "freq", .type = TIKU_VFS_FILE, .read = freq_read}
};
#endif

#if TIKU_P4X_BLUETOOTH_HID
/** @brief Read handler for /sys/keyboard-paired: 1 when a saved bond has a
 *         keyboard input report. */
static int keyboard_paired_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%d\n", tiku_hog_keyboard_paired());
}
#endif

#if (TIKU_P4X_RTC_ENABLE + 0)
/** @brief Read handler for /sys/time: Unix seconds from the RTC. */
static int time_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%lu\n", (unsigned long)tiku_rtc_get_seconds());
}

/** @brief Write handler for /sys/time: Unix seconds, in decimal. */
static int time_write(const char *buf, size_t len)
{
    uint32_t v = 0;
    size_t i;
    int seen_digit = 0;

    for (i = 0; i < len; i++) {
        char c = buf[i];
        if (c == '\n' || c == '\r' || c == '\0') {
            break;
        }
        if (c < '0' || c > '9') {
            return TIKU_VFS_EINVAL;
        }
        if (v > (UINT32_MAX - (uint32_t)(c - '0')) / 10u) {
            return TIKU_VFS_ERANGE;
        }
        v = v * 10u + (uint32_t)(c - '0');
        seen_digit = 1;
    }
    if (!seen_digit) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_rtc_set_seconds_status(v) == 0 ? 0 : TIKU_VFS_EIO;
}
#endif

#if (TIKU_DRV_WIFI_HOSTED_ENABLE + 0)
/** @brief Read handler for /sys/hosted: the C6 link, its counters and the
 *         raw INIT event. */
static int hosted_read(char *buf, size_t cap)
{
    tiku_p4_hosted_info_t info;
    tiku_p4_hosted_stats_t s;
    tiku_p4_hosted_wifi_stats_t ws;
    int n;

    tiku_p4_hosted_sdio_info(&info);
    tiku_p4_hosted_sdio_stats(&s);
    tiku_p4_hosted_wifi_stats(&ws);
    n = snprintf(buf, cap,
        "valid=%u wire=%s chip=%u present=0x%lx cap=0x%02x wlan=%u hci=%u "
        "ext=0x%lx fw=0x%lx rxq=%u txq=%u sdiomode=%u rpc=%u prop_rpc=%u "
        "hdr=%u xfer=%lu ep_req=%s ep_evt=%s "
        "sdio_tx=%lu sdio_rx=%lu waits=%lu drops=%lu/%lu/%lu bad=%lu "
        "rpc_tx=%lu rpc_rx=%lu stale=%lu tmo=%lu eth=%lu/%lu raw=",
        (unsigned)info.valid, info.legacy_wire ? "legacy" : "canonical",
        (unsigned)info.chip_id, (unsigned long)info.present,
        (unsigned)info.basic_cap, (unsigned)info.has_wlan, (unsigned)info.has_hci,
        (unsigned long)info.ext_cap, (unsigned long)info.fw_version,
        (unsigned)info.rx_q_size, (unsigned)info.tx_q_size,
        (unsigned)info.sdio_mode, (unsigned)info.rpc_version,
        (unsigned)info.proposed_rpc_version, (unsigned)info.hdr_version,
        (unsigned long)info.transfer_size, info.ep_req, info.ep_evt,
        (unsigned long)s.tx_frames, (unsigned long)s.rx_frames,
        (unsigned long)s.tx_credit_waits, (unsigned long)s.hci_drops,
        (unsigned long)s.rpc_drops, (unsigned long)s.sta_drops,
        (unsigned long)s.bad_frames, (unsigned long)ws.rpc_tx,
        (unsigned long)ws.rpc_rx, (unsigned long)ws.stale_rpc_replies,
        (unsigned long)ws.rpc_timeouts, (unsigned long)ws.eth_tx,
        (unsigned long)ws.eth_rx);
    if (n < 0 || (size_t)n >= cap) {
        return n;
    }
    for (uint16_t i = 0; i < info.raw_event_len && (size_t)n + 3u < cap; i++) {
        n += snprintf(buf + n, cap - (size_t)n, "%02x", info.raw_event[i]);
    }
    if ((size_t)n + 2u <= cap) {
        buf[n++] = '\n';
        buf[n] = '\0';
    }
    return n;
}
#endif

/** @brief Read handler for /sys/version: the TikuOS version. */
static int version_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%s\n", TIKU_VERSION);
}

static const tiku_vfs_node_t mcu = {
    .name = "mcu", .type = TIKU_VFS_FILE, .read = mcu_read
};

static const tiku_vfs_node_t sys_nodes[] = {
#if TIKU_P4X_BLUETOOTH_HID
    {.name = "keyboard-paired", .type = TIKU_VFS_FILE, .read = keyboard_paired_read},
#endif
#if (TIKU_P4X_RTC_ENABLE + 0)
    {.name = "time", .type = TIKU_VFS_FILE, .read = time_read,
     .write = time_write, .req_cap = TIKU_VFS_CAP_SYS},
#endif
#if (TIKU_NET_MGR_ENABLE + 0)
    {.name = "net", .type = TIKU_VFS_DIR, .children = tiku_vfs_tree_net_children,
     .child_count = TIKU_VFS_TREE_NET_NCHILD},
#endif
#if (TIKU_DRV_WIFI_HOSTED_ENABLE + 0)
    {.name = "hosted", .type = TIKU_VFS_FILE, .read = hosted_read},
#endif
    {.name = "clock", .type = TIKU_VFS_DIR, .children = tiku_vfs_tree_clock_children,
     .child_count = TIKU_VFS_TREE_CLOCK_NCHILD},
    {.name = "vfs", .type = TIKU_VFS_DIR, .children = tiku_vfs_tree_vfs_children,
     .child_count = TIKU_VFS_TREE_VFS_NCHILD},
    {.name = "uptime", .type = TIKU_VFS_FILE, .read = uptime_read},
    {.name = "device", .type = TIKU_VFS_DIR, .children = &mcu, .child_count = 1},
    {.name = "cpu", .type = TIKU_VFS_DIR, .children = cpu_nodes,
     .child_count = sizeof cpu_nodes / sizeof cpu_nodes[0]},
    {.name = "version", .type = TIKU_VFS_FILE, .read = version_read}
};

static const tiku_vfs_node_t root_children[] = {
    {.name = "sys", .type = TIKU_VFS_DIR, .children = sys_nodes,
     .child_count = sizeof sys_nodes / sizeof sys_nodes[0]}
};

static const tiku_vfs_node_t root = {
    .name = "", .type = TIKU_VFS_DIR, .children = root_children, .child_count = 1
};

/*---------------------------------------------------------------------------*/
/* APPLICATION IMAGE                                                         */
/*---------------------------------------------------------------------------*/

/** @brief Verify the linked PSRAM section before executing code from it. */
static int load_application(void)
{
    size_t bytes = (uintptr_t)__assets_end - (uintptr_t)__assets_start;
    uint8_t digest[32];
    if (!bytes || bytes > TIKU_P4X_FLASH_DESKTOP_END - TIKU_P4X_FLASH_DESKTOP_START ||
        tiku_p4x_boot_read(TIKU_P4X_FLASH_DESKTOP_START, __assets_start, bytes)) return -1;
    tiku_cpu_dcache_clean(__assets_start, bytes);
    if (tiku_kits_crypto_sha256_hash(__assets_start, bytes, digest) ||
        memcmp(digest, __payload_digest, sizeof digest)) return -1;
    tiku_cpu_icache_invalidate();
    memset(__p4x_psram_bss_start, 0,
           (uintptr_t)__surface_psram_bss_end - (uintptr_t)__p4x_psram_bss_start);
    return 0;
}

/** @brief Hold at the failing boot stage with a readable USB console. */
static void halt(const char *stage)
{
    const uint8_t *message = (const uint8_t *)stage;
    size_t remaining = strlen(stage);
    for (;;) {
        size_t n = tiku_usb_serial_jtag_write(message, remaining);
        message += n;
        remaining -= n;
        tiku_usb_serial_jtag_poll();
    }
}

#if TIKU_P4X_BLUETOOTH_HID
/*---------------------------------------------------------------------------*/
/* BLUETOOTH KEYBOARD                                                        */
/*---------------------------------------------------------------------------*/

static int bond_store_ready;
static struct tiku_timer input_timer;
TIKU_PROCESS(p4x_hid, "Bluetooth HID");

TIKU_PROCESS_THREAD(p4x_hid, ev, data)
{
    static int preparing;
    TIKU_PROCESS_BEGIN();
    preparing = !tiku_p4_hosted_ble_open();
    for (;;) {
        if (preparing) {
            int ready = tiku_p4_hosted_ble_prepare();
            if (ready) {
                preparing = 0;
                if (ready > 0 && !tiku_bt_register_transport(&tiku_p4_hosted_ble_transport) &&
                    !tiku_bt_init()) tiku_hog_init(bond_store_ready);
            }
        }
        tiku_hog_poll((uint32_t)(tiku_clock_usec() / 1000u));
        tiku_timer_set_event(&input_timer, 1);
        TIKU_PROCESS_WAIT_EVENT_UNTIL(ev == TIKU_EVENT_TIMER && data == &input_timer);
    }
    TIKU_PROCESS_END();
}
#endif

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

void tiku_p4x_psram_boot(void)
{
    tiku_usb_serial_jtag_init();
    tiku_esp32p4_boot_watchdogs_disable();
    if (TIKU_P4_REG_READ(TIKU_P4_ROM_CHIP_ID) != 18 ||
        TIKU_P4_REG_READ(TIKU_P4_ROM_ECO) != 7 || tiku_p4_clock_xtal_init()) {
        halt("P4X boot: silicon or XTAL\r\n");
    }
    tiku_esp32p4_boot_park_cores();
    tiku_p4_irq_init();
    if (tiku_p4_systimer_init()) halt("P4X boot: system timer\r\n");
    tiku_sched_init();
    TIKU_P4_IRQ_RESTORE(8u);
    tiku_p4x_boot_i2c_pads();
    const tiku_i2c_config_t bus = {.speed = TIKU_I2C_SPEED_STANDARD};
    if (tiku_i2c_init(&bus) != TIKU_I2C_OK || tiku_p4_psram_init() ||
        tiku_p4_psram_size() != 32u * 1024u * 1024u) halt("P4X boot: I2C or PSRAM\r\n");
    uint32_t irq = TIKU_P4_IRQ_SAVE();
    int clock = tiku_p4_clock_pll_init();
    if (!clock) clock = tiku_p4_clock_set_mhz(MAIN_CPU_FREQ);
    TIKU_P4_IRQ_RESTORE(irq);
    if (clock) halt("P4X boot: CPU clock\r\n");
    if (tiku_p4x_boot_flash_init()) halt("P4X boot: flash\r\n");
    if (load_application()) halt("P4X boot: application payload\r\n");
    uint8_t *base = (uint8_t *)(TIKU_P4_PSRAM_BASE + 0x10000u);
    if (tiku_tier_init() ||
        tiku_tier_attach_psram(base, (uintptr_t)__assets_start - (uintptr_t)base))
        halt("P4X boot: PSRAM tier\r\n");
    tiku_trng_arch_init();
#if TIKU_P4X_DURABLE
    int durable_store_ready = tiku_p4_nvm_init() == 0;
#if (TIKU_P4X_RTC_ENABLE + 0) || (TIKU_P4X_WIFI_VAULT_ENABLE + 0)
    tiku_mpu_init();
#endif
#if (TIKU_P4X_RTC_ENABLE + 0)
    tiku_rtc_init();
#endif
#if (TIKU_P4X_WIFI_VAULT_ENABLE + 0)
    tiku_p4_hosted_wifi_vault_set_storage_ready(durable_store_ready);
#endif
#if TIKU_P4X_BLUETOOTH_HID
    bond_store_ready = durable_store_ready;
#else
    (void)durable_store_ready;
#endif
#endif
#if (TIKU_NET_MGR_ENABLE + 0)
    tiku_net_boot_prepare();
#endif
    tiku_vfs_init(&root);
#if (TIKU_NET_MGR_ENABLE + 0)
    if (tiku_net_vfs_mount() != TIKU_VFS_OK) halt("P4X boot: net mount\r\n");
#endif
    if (tiku_vfs_mount("/", &dev_node) ||
        tiku_vfs_mount("/dev", tiku_mic_vfs_dev()) ||
        tiku_vfs_mount("/sys", tiku_audio_vfs_sys())) halt("P4X boot: device mounts\r\n");
#if TIKU_SPEAKER_ENABLE
    if (tiku_vfs_mount("/dev", tiku_speaker_vfs_dev())) halt("P4X boot: speaker mount\r\n");
#endif
    if (tiku_vfs_mount("/", tiku_proc_vfs_get())) halt("P4X boot: proc mount\r\n");
#if TIKU_SHELL_ENABLE
    tiku_shell_io_set_backend(&tiku_shell_io_uart);
    tiku_shell_init();
#endif
#if (TIKU_MCP_ENABLE + 0)
    /* The server on the console line, with the nodes an agent reads: its own
     * state, the rules and the jobs. */
    tiku_mcp_init();
    if (tiku_vfs_mount("/sys", tiku_mcp_vfs_get()) ||
        tiku_vfs_mount("/sys", tiku_shell_vfs_rules()) ||
        tiku_vfs_mount("/sys", tiku_shell_vfs_jobs())) halt("P4X boot: MCP mounts\r\n");
#endif
#if TIKU_P4X_BLUETOOTH_HID || (TIKU_DRV_WIFI_HOSTED_ENABLE + 0)
    {
        int sdio_quiesced = tiku_p4_sdmmc_boot_quiesce() == 0;
#if TIKU_P4X_BLUETOOTH_HID
        if (sdio_quiesced)
            (void)tiku_process_register("Bluetooth HID", &p4x_hid);
#else
        (void)sdio_quiesced;
#endif
    }
#endif
#if (TIKU_NET_MGR_ENABLE + 0)
    tiku_net_boot_start();
#endif
    if (!tiku_application_start()) {
        static const uint8_t message[] = "P4X boot: application startup failed\r\n";
        (void)tiku_usb_serial_jtag_write(message, sizeof message - 1u);
        tiku_usb_serial_jtag_poll();
    }
}
