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
#include <services/audio/tiku_mic_vfs.h>
#include <services/console/tiku_usb_serial_jtag.h>
#include <hal/tiku_cpu.h>
#include <hal/tiku_cpu_cores.h>
#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
#include <kernel/threads/tiku_thread.h>
#endif
#include <tikukits/crypto/sha256/tiku_kits_crypto_sha256.h>
#if TIKU_SHELL_ENABLE
#include <shell/tiku_shell.h>
#include <shell/tiku_shell_io.h>
#endif
#if TIKU_P4X_BLUETOOTH_HID
#include <arch/esp32p4/tiku_hosted_ble_arch.h>
#include <arch/esp32p4/tiku_nvm_arch.h>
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

static const tiku_vfs_node_t random_nodes[] = {
    TIKU_VFS_RANDOM_NODE("random"), TIKU_VFS_RANDOM_NODE("urandom")
};
static const tiku_vfs_node_t dev_node = {
    .name = "dev", .type = TIKU_VFS_DIR, .children = random_nodes, .child_count = 2
};
static int uptime_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%lu\n", (unsigned long)tiku_clock_seconds());
}
static int mcu_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%s\n", TIKU_DEVICE_NAME);
}
static int freq_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%lu\n", tiku_cpu_mclk_hz());
}
#if TIKU_CPU_CORES > 1 && (TIKU_THREADS_ENABLE + 0)
static int cores_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%u\n", (unsigned)TIKU_CPU_CORES);
}
static int online_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%u\n", (unsigned)tiku_thread_cores_chosen());
}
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
static int core1_cycles_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%llu\n", (unsigned long long)tiku_thread_core_cycles(1u));
}
static const tiku_vfs_node_t core1_nodes[] = {
    {.name = "cycles", .type = TIKU_VFS_FILE, .read = core1_cycles_read}
};
static const tiku_vfs_node_t cpu_nodes[] = {
    {.name = "freq", .type = TIKU_VFS_FILE, .read = freq_read},
    {.name = "cores", .type = TIKU_VFS_FILE, .read = cores_read},
    {.name = "online", .type = TIKU_VFS_FILE, .read = online_read, .write = online_write},
    {.name = "core1", .type = TIKU_VFS_DIR, .children = core1_nodes,
     .child_count = sizeof core1_nodes / sizeof core1_nodes[0]}
};
#else
static const tiku_vfs_node_t cpu_nodes[] = {
    {.name = "freq", .type = TIKU_VFS_FILE, .read = freq_read}
};
#endif
#if TIKU_P4X_BLUETOOTH_HID
static int keyboard_paired_read(char *buf, size_t cap)
{
    return snprintf(buf, cap, "%d\n", tiku_hog_keyboard_paired());
}
#endif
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

/** @brief Verify the linked PSRAM section before executing code from it. */
static int load_application(void)
{
    size_t bytes = (uintptr_t)__assets_end - (uintptr_t)__assets_start;
    uint8_t digest[32];
    if (!bytes || bytes > 0x330000u ||
        tiku_p4x_boot_read(0x50000u, __assets_start, bytes)) return -1;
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

void tiku_p4x_psram_boot(void)
{
    tiku_usb_serial_jtag_init();
    tiku_esp32p4_boot_watchdogs_disable();
    if (TIKU_P4_REG_READ(TIKU_P4_ROM_CHIP_ID) != 18 ||
        TIKU_P4_REG_READ(TIKU_P4_ROM_ECO) != 7 || tiku_p4_clock_xtal_init()) halt("P4X boot: silicon or XTAL\r\n");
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
    tiku_vfs_init(&root);
    if (tiku_vfs_mount("/", &dev_node) ||
        tiku_vfs_mount("/dev", tiku_mic_vfs_dev()) ||
        tiku_vfs_mount("/sys", tiku_mic_vfs_sys())) halt("P4X boot: device mounts\r\n");
    if (tiku_vfs_mount("/", tiku_proc_vfs_get())) halt("P4X boot: proc mount\r\n");
#if TIKU_SHELL_ENABLE
    tiku_shell_io_set_backend(&tiku_shell_io_uart);
    tiku_shell_init();
#endif
#if TIKU_P4X_BLUETOOTH_HID
    bond_store_ready = tiku_p4_nvm_init() == 0;
    if (!tiku_p4_sdmmc_boot_quiesce())
        (void)tiku_process_register("Bluetooth HID", &p4x_hid);
#endif
    if (!tiku_application_start()) {
        static const uint8_t message[] = "P4X boot: application startup failed\r\n";
        (void)tiku_usb_serial_jtag_write(message, sizeof message - 1u);
        tiku_usb_serial_jtag_poll();
    }
}
