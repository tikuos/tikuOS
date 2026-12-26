/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_bt.c - "bt" command implementation.
 *
 * Calls the public Bluetooth API (tiku_bt.h), whatever controller is under
 * it, and its facades: the shell over the serial pipe and the beacon.  An
 * ESP32-C61 build also shows its driver's heap; an EM9305 build has a probe.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_cmd_bt.h"
#include <string.h>
#include <shell/tiku_shell.h>
#include <interfaces/bluetooth/tiku_bt.h>
#include <interfaces/bluetooth/tiku_ble_serial.h>  /* bt uart: the NUS pipe */
#include <interfaces/bluetooth/tiku_ble_adv.h>     /* bt beacon            */
#include <tikukits/crypto/sha256/tiku_kits_crypto_sha256.h>  /* key print */
#if TIKU_DRV_BLE_ESP_ENABLE
#include <drivers/wifi/esp/tiku_drv_ble_esp.h>
#endif

/* `bt uart` where the build links the serial facade for it (TIKU_BT_UART). */
#define BT_UART (TIKU_BLE_SERIAL_PRESENT && (TIKU_BT_UART + 0))

#if BT_UART
#include <shell/tiku_shell_io.h>      /* backend swap, rx_ready/getc */
#include <shell/tiku_shell_parser.h>  /* tiku_shell_parser_execute */
#include <shell/tiku_shell_cwd.h>     /* the prompt's directory */
#include <kernel/vfs/tiku_vfs.h>             /* TIKU_VFS_CAP_NONE */
#include <kernel/timers/tiku_clock.h>        /* the heartbeat */
#include <hal/tiku_cpu.h>                    /* tiku_cpu_idle_hook */
#include <kernel/cpu/tiku_watchdog.h>        /* the loop's check-in */
#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/process/tiku_process.h>     /* the others' events */
#if (TIKU_IPC_ENABLE + 0)
#include <kernel/scheduler/tiku_sched.h>
#endif
#include <kernel/threads/tiku_thread.h>      /* the CPU to the workers */
#endif
#endif
#if TIKU_DRV_BLE_EM9305_ENABLE
#include <arch/ambiq/tiku_em9305.h>          /* bt probe */
#endif

/*---------------------------------------------------------------------------*/

/**
 * @brief Compare two C strings for exact equality (1 if equal, else 0).
 */
static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

/**
 * @brief Print a byte as two zero-padded hex digits.
 */
static void put_hex2(uint8_t b)
{
    static const char digits[] = "0123456789abcdef";
    tiku_shell_io_putc(digits[(b >> 4) & 0xFU]);
    tiku_shell_io_putc(digits[b & 0xFU]);
}

/**
 * @brief Print a 16-bit value as four zero-padded hex nibbles.
 */
static void put_hex4(uint16_t w)
{
    put_hex2((uint8_t)((w >> 8) & 0xFFU));
    put_hex2((uint8_t)(w & 0xFFU));
}

/*---------------------------------------------------------------------------*/

/**
 * @brief Print the "bt" command usage summary.
 */
static void bt_help(void)
{
#if (TIKU_BT_ON_DEMAND + 0)
    SHELL_PRINTF("bt on | off             Power the BLE controller up / down\n");
#endif
    SHELL_PRINTF("bt status               The radio: address + version\n");
    SHELL_PRINTF("bt advertise <name>     Start GAP advertising with local name\n");
    SHELL_PRINTF("bt advertise stop       Stop GAP advertising\n");
    SHELL_PRINTF("bt scan [prefix]        Start LE scan (clears cache; only "
                 "names starting prefix)\n");
    SHELL_PRINTF("bt scan stop            Stop LE scan\n");
    SHELL_PRINTF("bt list                 Print cached scan results\n");
    SHELL_PRINTF("bt connections          List active LE links\n");
    SHELL_PRINTF("bt disconnect [N]       Tear down link N (default: first)\n");
    SHELL_PRINTF("bt connect <slot|addr>  Initiate central-role connection\n");
    SHELL_PRINTF("bt discover [N]         Service discovery on link N\n");
    SHELL_PRINTF("bt read <handle> [N]    ATT Read on link N\n");
    SHELL_PRINTF("bt write <h> <text> [N] ATT Write of text on link N\n");
#if (TIKU_BT_SERVICE_CHANGED + 0)
    SHELL_PRINTF("bt subscribe|indicate <h> [N]  CCCD 0x0001|0x0002, link N\n");
#else
    SHELL_PRINTF("bt subscribe <h> [N]    Write 0x0001 to CCCD on link N\n");
#endif
    SHELL_PRINTF("bt pair [N]             Pair + bond on link N (LE Secure Conn)\n");
#if (TIKU_BT_PASSKEY + 0)
    SHELL_PRINTF("bt io [none|display|yesno|keyboard|kbdisplay]  Pairing's IO "
                 "capability\n");
    SHELL_PRINTF("bt auth                 What a pairing waits on\n");
    SHELL_PRINTF("bt passkey <number>     Type the passkey the peer shows\n");
    SHELL_PRINTF("bt confirm yes|no       Answer the numeric comparison\n");
#endif
#if (TIKU_BT_LINK_UPDATE + 0)
#if (TIKU_BT_EXTENDED + 0)
    SHELL_PRINTF("bt advertise-ext <name> 1m|coded [1m|2m|coded]\n");
    SHELL_PRINTF("bt advset [N stop | N name [1m|coded [1m|2m|coded]] [long] [scan]]\n");
#if (TIKU_BT_PERIODIC + 0)
    SHELL_PRINTF("bt periodic N stop | N data <text> | N <text> [interval_ms] [1m|coded [1m|2m|coded]]\n");
    SHELL_PRINTF("bt psync [<scan slot> | stop]\n");
#endif
    SHELL_PRINTF("bt scan-ext 1m|coded|both [prefix]\n");
    SHELL_PRINTF("bt connect <addr> public|random [1m|coded]\n");
#endif
    SHELL_PRINTF("bt phy 1m|2m|coded|coded-s2|coded-s8 [N]\n");
    SHELL_PRINTF("bt dle <27..251> [N]    Ask for link N's packet length\n");
    SHELL_PRINTF("bt interval <ms> [N]    Ask for link N's interval, 7.5..4000\n");
    SHELL_PRINTF("bt bench [KB]           Time KB of notifications to the "
                 "subscriber\n");
#endif
#if (TIKU_BT_PRIVACY + 0)
    SHELL_PRINTF("bt privacy [on [s]|off] Private addresses, a new one every "
                 "s seconds\n");
#endif
    SHELL_PRINTF("bt bonds                List stored LE-SC bonds (LTK slots)\n");
    SHELL_PRINTF("bt unpair <N>|all       Clear bond slot N, or every slot\n");
#if BT_UART
    SHELL_PRINTF("bt uart [name]          The shell over BLE (Nordic UART "
                 "Service) until Ctrl-C\n");
#endif
#if TIKU_BLE_ADV_PRESENT
    SHELL_PRINTF("bt beacon <name> [ms]   Non-connectable beacon (every ms, "
                 "default 1000)\n");
    SHELL_PRINTF("bt beacon off           Stop the beacon\n");
#endif
#if TIKU_DRV_BLE_EM9305_ENABLE
    SHELL_PRINTF("bt probe                EM9305 first contact: SPI and HCI "
                 "Reset (radio off)\n");
#endif
    SHELL_PRINTF("bt help                 this help\n");
}

/**
 * @brief Map an HCI/LMP version code to its Bluetooth Core Spec name.
 *
 * Values per the Assigned Numbers "HCI_Version" table.
 */
static const char *hci_version_name(uint8_t v)
{
    switch (v) {
    case 0x00: return "1.0b";
    case 0x01: return "1.1";
    case 0x02: return "1.2";
    case 0x03: return "2.0+EDR";
    case 0x04: return "2.1+EDR";
    case 0x05: return "3.0+HS";
    case 0x06: return "4.0";
    case 0x07: return "4.1";
    case 0x08: return "4.2";
    case 0x09: return "5.0";
    case 0x0A: return "5.1";
    case 0x0B: return "5.2";
    case 0x0C: return "5.3";
    case 0x0D: return "5.4";
    case 0x0E: return "6.0";
    case 0x0F: return "6.1";
    default:   return "?";
    }
}

/**
 * @brief Print n bytes, rendering non-printable characters as '.'.
 *
 * @param s  Character buffer (not necessarily NUL-terminated).
 * @param n  Number of bytes to render.
 */
static void put_name(const char *s, uint8_t n)
{
    uint8_t i;
    for (i = 0U; i < n; ++i) {
        char c = s[i];
        /* Render only printable ASCII; replace anything else with '.'
         * so a corrupted name can't garble the terminal. */
        if (c >= 0x20 && c < 0x7F) tiku_shell_io_putc(c);
        else                       tiku_shell_io_putc('.');
    }
}

#if (TIKU_BT_PASSKEY + 0)
/* The IO capabilities by their TIKU_BT_IO_* value. */
static const char *const bt_io_names[] = {
    "display", "yesno", "keyboard", "none", "kbdisplay"
};
#endif

#if (TIKU_BT_PRIVACY + 0)
/**
 * @brief Print @p head and whether private addresses are on: how often a
 *        new one comes and the one on air now.
 */
static void bt_privacy_line(const char *head)
{
    uint16_t secs = 0U;
    uint8_t  rpa[6];
    uint8_t  k;
    uint8_t  any = 0U;

    if (!tiku_bt_privacy(&secs, rpa)) {
        SHELL_PRINTF("%soff (the identity address on air)\n", head);
        return;
    }
    SHELL_PRINTF("%son, a new private address every %u s", head,
                 (unsigned)secs);
    for (k = 0U; k < 6U; ++k) any = (uint8_t)(any | rpa[k]);
    if (any) {
        SHELL_PRINTF(", now ");
        for (k = 0U; k < 6U; ++k) {
            if (k > 0U) tiku_shell_io_putc(':');
            put_hex2(rpa[k]);
        }
    }
    tiku_shell_io_putc('\n');
}
#endif

/**
 * @brief Handle "bt status": print what the radio under the stack reports.
 *
 * When the controller is ready, prints the BD_ADDR, HCI and LMP versions
 * (with Core Spec names), manufacturer, firmware string, and current
 * advertising/scanning state.
 */
static void bt_status(void)
{
#if TIKU_DRV_BLE_ESP_ENABLE
    tiku_drv_ble_esp_status_t es;

    tiku_drv_ble_esp_status(&es);
    if (!es.up) {
        SHELL_PRINTF("BT: off (bt on brings it up; library %s)\n",
                     es.version);
        return;
    }
    SHELL_PRINTF("Heap:     %lu of %lu bytes in use, %lu at most, %lu "
                 "refused\n", (unsigned long)es.heap_used,
                 (unsigned long)es.heap_size, (unsigned long)es.heap_peak,
                 (unsigned long)es.heap_refused);
    SHELL_PRINTF("IRQs:     %lu\n", (unsigned long)es.irqs);
    if (es.rx_dropped != 0U) {
        SHELL_PRINTF("Dropped:  %lu HCI packets\n",
                     (unsigned long)es.rx_dropped);
    }
#endif
    if (tiku_bt_is_ready() == 0) {
#if (TIKU_BT_ON_DEMAND + 0)
        SHELL_PRINTF("BT: off (bt on brings it up)\n");
#else
        SHELL_PRINTF("BT: not ready (bring-up failed or not built in)\n");
#endif
        return;
    }

    {
        uint8_t mac[6];
        tiku_bt_version_t v;
        int rc;

        rc = tiku_bt_addr(mac);
        if (rc == 0) {
            uint8_t k;
            SHELL_PRINTF("BD_ADDR:  ");
            for (k = 0U; k < 6U; ++k) {
                if (k > 0U) tiku_shell_io_putc(':');
                put_hex2(mac[k]);
            }
            /* A controller with no public address: the host's own. */
            SHELL_PRINTF("%s\n", (tiku_bt_addr_type() == 1U)
                                      ? " (random static)" : "");
        } else {
            SHELL_PRINTF("BD_ADDR:  not cached\n");
        }

        rc = tiku_bt_local_version(&v);
        if (rc == 0) {
            SHELL_PRINTF("HCI:      %u (Core %s)\n",
                         v.hci_version, hci_version_name(v.hci_version));
            SHELL_PRINTF("HCI rev:  0x");
            put_hex4(v.hci_revision); tiku_shell_io_putc('\n');
            SHELL_PRINTF("LMP:      %u (Core %s)\n",
                         v.lmp_version, hci_version_name(v.lmp_version));
            SHELL_PRINTF("LMP sub:  0x");
            put_hex4(v.lmp_subversion); tiku_shell_io_putc('\n');
            SHELL_PRINTF("Mfr:      0x");
            put_hex4(v.manufacturer);
            if (v.manufacturer == 0x000FU)
                SHELL_PRINTF(" (Broadcom)");
            else if (v.manufacturer == 0x0131U)
                SHELL_PRINTF(" (Cypress/Infineon)");
            else if (v.manufacturer == 0x02E5U)
                SHELL_PRINTF(" (Espressif)");
            else if (v.manufacturer == 0x005AU)
                SHELL_PRINTF(" (EM Microelectronic)");
            tiku_shell_io_putc('\n');
        }
        SHELL_PRINTF("BTFW:     %s\n", tiku_bt_fw_version());
        SHELL_PRINTF("Adv:      %s\n",
                     tiku_bt_is_advertising() ? "yes" : "no");
        SHELL_PRINTF("Links:    %u of %u\n",
                     (unsigned)tiku_bt_connection_count(),
                     (unsigned)TIKU_BT_CONN_MAX);
        SHELL_PRINTF("Scan:     %s (%u devices)\n",
                     tiku_bt_is_scanning() ? "yes" : "no",
                     tiku_bt_scan_count());
#if (TIKU_BT_PRIVACY + 0)
        bt_privacy_line("Privacy:  ");
#endif
#if (TIKU_BT_PASSKEY + 0)
        SHELL_PRINTF("IO:       %s\n", bt_io_names[tiku_bt_io_capability()]);
#endif
    }
}

/*---------------------------------------------------------------------------*/

/**
 * @brief Handle "bt advertise <name>" and "bt advertise stop".
 */
static void bt_advertise(uint8_t argc, const char *argv[])
{
    int rc;
    if (argc < 3U) {
        SHELL_PRINTF("usage: bt advertise <name>  |  bt advertise stop\n");
        return;
    }
    if (str_eq(argv[2], "stop")) {
        rc = tiku_bt_advertise_stop();
        SHELL_PRINTF("bt: advertising stopped (rc=%d)\n", rc);
        return;
    }
    rc = tiku_bt_advertise_start(argv[2]);
    if (rc == 0) {
        SHELL_PRINTF("bt: advertising started as \"%s\"\n", argv[2]);
    } else {
        SHELL_PRINTF("bt: advertise start FAILED rc=%d\n", rc);
    }
}

/**
 * @brief Handle "bt scan [prefix]" (start an active scan, caching only the
 *        names that start with @p prefix) and "bt scan stop".
 */
static void bt_scan(uint8_t argc, const char *argv[])
{
    int rc;
    if (argc >= 3U && str_eq(argv[2], "stop")) {
        rc = tiku_bt_scan_stop();
        SHELL_PRINTF("bt: scan stopped (rc=%d, %u devices)\n",
                     rc, tiku_bt_scan_count());
        return;
    }
    tiku_bt_scan_filter(argc >= 3U ? argv[2] : (const char *)0);
    /* Active scan, 100 ms interval, 50 ms window (50% duty). */
    rc = tiku_bt_scan_start(1U, 100U, 50U);
    if (rc != 0) {
        SHELL_PRINTF("bt: scan start FAILED rc=%d\n", rc);
    } else if (argc >= 3U) {
        SHELL_PRINTF("bt: scan started (active, 100/50 ms, names starting "
                     "\"%s\")\n", argv[2]);
    } else {
        SHELL_PRINTF("bt: scan started (active, 100/50 ms)\n");
    }
}

#if (TIKU_BT_EXTENDED + 0)
/** @brief Parse a PHY name, returning zero for an unknown name. */
static uint8_t bt_phy_arg(const char *name)
{
    if (str_eq(name, "1m")) return 1U;
    if (str_eq(name, "2m")) return 2U;
    if (str_eq(name, "coded")) return 3U;
    return 0U;
}

/** @brief Start connectable extended advertising on the selected PHYs. */
static void bt_advertise_ext(uint8_t argc, const char *argv[])
{
    uint8_t primary, secondary;
    int rc;
    if (argc < 4U || argc > 5U) {
        SHELL_PRINTF("usage: bt advertise-ext <name> 1m|coded [1m|2m|coded]\n");
        return;
    }
    primary = bt_phy_arg(argv[3]);
    secondary = argc == 5U ? bt_phy_arg(argv[4]) : primary;
    if ((primary != 1U && primary != 3U) || secondary == 0U) {
        SHELL_PRINTF("bt: invalid advertising PHY\n");
        return;
    }
    rc = tiku_bt_advertise_extended(argv[2], (const uint8_t *)0,
                                     primary, secondary);
    SHELL_PRINTF("bt: extended advertising rc=%d\n", rc);
}

/** @brief Start an extended scan with an optional local-name prefix. */
static void bt_scan_ext(uint8_t argc, const char *argv[])
{
    uint8_t phys;
    int rc;
    if (argc < 3U || argc > 4U) {
        SHELL_PRINTF("usage: bt scan-ext 1m|coded|both [prefix]\n");
        return;
    }
    phys = str_eq(argv[2], "both") ? 5U :
           str_eq(argv[2], "coded") ? 4U : str_eq(argv[2], "1m") ? 1U : 0U;
    if (phys == 0U) {
        SHELL_PRINTF("bt: invalid scan PHY\n");
        return;
    }
    tiku_bt_scan_filter(argc == 4U ? argv[3] : (const char *)0);
    rc = tiku_bt_scan_extended(phys, 1U, 100U, 50U);
    SHELL_PRINTF("bt: extended scan rc=%d\n", rc);
}
#endif

/**
 * @brief Map an LE advertising event-type code to a short label.
 */
static const char *evt_type_name(uint8_t e)
{
    switch (e) {
    case 0x00: return "ADV_IND";
    case 0x01: return "ADV_DIRECT_IND";
    case 0x02: return "ADV_SCAN_IND";
    case 0x03: return "ADV_NONCONN_IND";
    case 0x04: return "SCAN_RSP";
    default:   return "?";
    }
}

/**
 * @brief Map a BLE address-type code to "public"/"random"/"?".
 */
static const char *bt_addr_type_name(uint8_t t)
{
    switch (t) {
    case 0x00: return "public";
    case 0x01: return "random";
    default:   return "?";
    }
}

/**
 * @brief Handle "bt connections": list active LE links in a table.
 *
 * Fetches up to TIKU_BT_CONN_MAX connections via tiku_bt_connections()
 * and prints peer address, address type, role, connection handle, and
 * connection interval for each; notes when none are active.
 */
static void bt_connections(void)
{
    tiku_bt_connection_t conns[TIKU_BT_CONN_MAX];
    uint8_t n = tiku_bt_connections(conns,
                                          TIKU_BT_CONN_MAX);
    uint8_t i;
    if (n == 0U) {
        SHELL_PRINTF("(no active connections)\n");
        return;
    }
    SHELL_PRINTF(" ##  Peer               Type    Role        "
                 "Handle  Interval\n");
    for (i = 0U; i < n; ++i) {
        uint32_t interval_us =
            (uint32_t)conns[i].conn_interval_units * 1250UL;
        SHELL_PRINTF("%3u  ", i + 1U);
        {
            uint8_t k;
            for (k = 0U; k < 6U; ++k) {
                if (k > 0U) tiku_shell_io_putc(':');
                put_hex2(conns[i].peer_addr[k]);
            }
        }
        SHELL_PRINTF(" %s  ", bt_addr_type_name(conns[i].peer_addr_type));
        SHELL_PRINTF("%s   0x",
                     conns[i].role == 1U ? "peripheral" : "central   ");
        put_hex4(conns[i].handle);
        SHELL_PRINTF("  %lu.%lu ms\n",
                     (unsigned long)(interval_us / 1000UL),
                     (unsigned long)((interval_us % 1000UL) / 100UL));
#if (TIKU_BT_LINK_UPDATE + 0)
        {
            static const char *const phy[] = { "?", "1M", "2M", "Coded" };
            SHELL_PRINTF("     PHY %s/%s  packets %u/%u B  MTU %u\n",
                         phy[conns[i].tx_phy & 3U], phy[conns[i].rx_phy & 3U],
                         (unsigned)conns[i].tx_octets,
                         (unsigned)conns[i].rx_octets,
                         (unsigned)conns[i].att_mtu);
        }
#endif
    }
}

/* ---- GATT client helpers ------------------------------------------------- */

/**
 * @brief Parse "aa:bb:cc:dd:ee:ff" into 6 MSB-first bytes.
 * @return 0 on success, -1 on a malformed address
 */
static int parse_mac(const char *s, uint8_t out[6])
{
    uint8_t i;
    for (i = 0U; i < 6U; ++i) {
        uint8_t hi, lo;
        char c1 = *s++;
        char c2 = *s++;
        if (c1 >= '0' && c1 <= '9')      hi = (uint8_t)(c1 - '0');
        else if (c1 >= 'a' && c1 <= 'f') hi = (uint8_t)(10 + c1 - 'a');
        else if (c1 >= 'A' && c1 <= 'F') hi = (uint8_t)(10 + c1 - 'A');
        else return -1;
        if (c2 >= '0' && c2 <= '9')      lo = (uint8_t)(c2 - '0');
        else if (c2 >= 'a' && c2 <= 'f') lo = (uint8_t)(10 + c2 - 'a');
        else if (c2 >= 'A' && c2 <= 'F') lo = (uint8_t)(10 + c2 - 'A');
        else return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
        if (i < 5U) {
            if (*s != ':') return -1;
            ++s;
        }
    }
    return 0;
}

/**
 * @brief Parse 0x-prefixed hex or decimal @p s, at most 0xFFFF, into *out.
 * @return 0 on success, else -1
 */
static int parse_u16(const char *s, uint16_t *out)
{
    uint32_t v = 0UL;
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    if (*s == '\0') return -1;
    while (*s) {
        uint32_t d;
        if (*s >= '0' && *s <= '9')      d = (uint32_t)(*s - '0');
        else if (base == 16 && *s >= 'a' && *s <= 'f') d = 10U + (uint32_t)(*s - 'a');
        else if (base == 16 && *s >= 'A' && *s <= 'F') d = 10U + (uint32_t)(*s - 'A');
        else return -1;
        v = v * (uint32_t)base + d;
        if (v > 0xFFFFUL) return -1;
        ++s;
    }
    *out = (uint16_t)v;
    return 0;
}

#if (TIKU_BT_EXTENDED + 0)
/**
 * @brief Inspect advertising sets or control one independent beacon.
 *
 * `long` fills the data to TIKU_BT_EXT_ADV_MAX bytes with the name last;
 * `scan` makes the set scannable, the data its scan response.
 */
static void bt_advset(uint8_t argc, const char *argv[])
{
    uint16_t set;
    uint8_t ad[TIKU_BT_EXT_ADV_MAX] = {2U, 1U, 6U}, primary = 1U, secondary = 1U;
    uint8_t is_long = 0U, scan = 0U, phys = 0U, len = 3U, a;
    unsigned n;
    int rc;
    if (argc == 2U) {
        int limit = tiku_bt_advertising_sets();
        SHELL_PRINTF("bt: advertising sets=%d\n", limit);
        for (int i = 0; i < limit; ++i)
            SHELL_PRINTF("  %d: %s\n", i, tiku_bt_advertise_set_active((uint8_t)i) ? "active" : "off");
        return;
    }
    if (argc < 4U || argc > 8U || parse_u16(argv[2], &set) || set >= TIKU_BT_ADV_SET_MAX) {
        SHELL_PRINTF("usage: bt advset [N stop | N name [1m|coded [1m|2m|coded]] [long] [scan]]\n");
        return;
    }
    if (str_eq(argv[3], "stop")) {
        if (argc != 4U) {
            SHELL_PRINTF("usage: bt advset N stop\n");
            return;
        }
        rc = tiku_bt_advertise_set_stop((uint8_t)set);
    } else {
        for (a = 4U; a < argc; ++a) {
            if (str_eq(argv[a], "long")) is_long = 1U;
            else if (str_eq(argv[a], "scan")) scan = 1U;
            else if (phys == 0U) { primary = secondary = bt_phy_arg(argv[a]); phys = 1U; }
            else if (phys == 1U) { secondary = bt_phy_arg(argv[a]); phys = 2U; }
            else primary = 0U;                 /* a third PHY: refused below */
        }
        n = 0U;
        while (argv[3][n] && n < 26U) ++n;
        if (is_long) {
            /* Manufacturer data of company 0xFFFF pads the name to the end. */
            ad[len] = (uint8_t)(sizeof ad - 6U - n);
            ad[len + 1U] = 0xFFU; ad[len + 2U] = 0xFFU; ad[len + 3U] = 0xFFU;
            memset(&ad[len + 4U], 0, sizeof ad - 9U - n);
            len = (uint8_t)(sizeof ad - 2U - n);
        }
        ad[len] = (uint8_t)(n + 1U); ad[len + 1U] = 9U;
        memcpy(&ad[len + 2U], argv[3], n);
        len = (uint8_t)(len + 2U + n);
        rc = scan ? tiku_bt_advertise_set_scannable((uint8_t)set, primary, secondary, 100U, ad, len)
                  : tiku_bt_advertise_set((uint8_t)set, primary, secondary, 100U, ad, len);
    }
    SHELL_PRINTF("bt: advertising set %u rc=%d\n", (unsigned)set, rc);
}
#endif

#if (TIKU_BT_PERIODIC + 0)
/** @brief Start a periodic train on a set, change its data, or stop it:
 *         `bt periodic N <text> [interval_ms] [1m|coded [1m|2m|coded]]`,
 *         `bt periodic N data <text>`, `bt periodic N stop`. */
static void bt_periodic(uint8_t argc, const char *argv[])
{
    uint16_t set, interval = 100U;
    uint8_t ad[32] = {2U, 1U, 6U}, data[32], primary = 1U, secondary = 1U, phys = 0U, a;
    unsigned n = 0U;
    int rc;
    if (argc < 4U || argc > 7U || parse_u16(argv[2], &set) || set == 0U ||
        set >= TIKU_BT_ADV_SET_MAX) {
        SHELL_PRINTF("usage: bt periodic N stop | N data <text> | N <text> [interval_ms] [1m|coded [1m|2m|coded]]\n");
        return;
    }
    if (str_eq(argv[3], "stop")) {
        if (argc != 4U) {
            SHELL_PRINTF("usage: bt periodic N stop\n");
            return;
        }
        rc = tiku_bt_periodic_stop((uint8_t)set);
    } else if (str_eq(argv[3], "data")) {
        if (argc != 5U) {
            SHELL_PRINTF("usage: bt periodic N data <text>\n");
            return;
        }
        /* New data for the running train, framed as at its start. */
        while (argv[4][n] && n < 26U) ++n;
        data[0] = (uint8_t)(n + 3U); data[1] = 0xFFU; data[2] = 0xFFU; data[3] = 0xFFU;
        memcpy(&data[4], argv[4], n);
        rc = tiku_bt_periodic_data((uint8_t)set, data, (uint8_t)(n + 4U));
    } else {
        for (a = 4U; a < argc; ++a) {
            uint16_t ms;
            if (parse_u16(argv[a], &ms) == 0) interval = ms;
            else if (phys == 0U) { primary = secondary = bt_phy_arg(argv[a]); phys = 1U; }
            else if (phys == 1U) { secondary = bt_phy_arg(argv[a]); phys = 2U; }
            else primary = 0U;                 /* a third PHY: refused below */
        }
        /* The set advertises the text as its name; the train carries it as
         * manufacturer data of company 0xFFFF. */
        while (argv[3][n] && n < 26U) ++n;
        ad[3] = (uint8_t)(n + 1U); ad[4] = 9U;
        memcpy(&ad[5], argv[3], n);
        data[0] = (uint8_t)(n + 3U); data[1] = 0xFFU; data[2] = 0xFFU; data[3] = 0xFFU;
        memcpy(&data[4], argv[3], n);
        rc = tiku_bt_periodic_advertise((uint8_t)set, primary, secondary, interval,
                                        ad, (uint8_t)(n + 5U), data, (uint8_t)(n + 4U));
    }
    SHELL_PRINTF("bt: periodic set %u rc=%d\n", (unsigned)set, rc);
}

/** @brief Sync to the periodic train of a scan entry, end the sync, or show
 *         it: `bt psync <slot>`, `bt psync stop`, `bt psync`. */
static void bt_psync(uint8_t argc, const char *argv[])
{
    tiku_bt_periodic_sync_t ps;
    tiku_bt_scan_entry_t entries[TIKU_BT_SCAN_MAX];
    uint16_t slot;
    uint8_t i;
    int rc;
    if (argc == 2U) {
        tiku_bt_periodic_sync_info(&ps);
        SHELL_PRINTF("bt: periodic sync %s sid=%u phy=%u interval=%u reports=%lu len=%u rssi=%d data=",
                     ps.state == 2U ? "held" : ps.state == 1U ? "sought" : "none",
                     (unsigned)ps.sid, (unsigned)ps.phy, (unsigned)ps.interval,
                     (unsigned long)ps.reports, (unsigned)ps.len, (int)ps.rssi_dbm);
        for (i = 0U; i < ps.len && i < TIKU_BT_PERIODIC_KEEP; ++i) {
            SHELL_PRINTF("%c", (ps.data[i] >= 0x20U && ps.data[i] < 0x7FU) ? (char)ps.data[i] : '.');
        }
        SHELL_PRINTF("\n");
        return;
    }
    if (str_eq(argv[2], "stop")) {
        rc = tiku_bt_periodic_sync_stop();
    } else if (parse_u16(argv[2], &slot) != 0 || slot == 0U ||
               slot > (uint16_t)tiku_bt_scan_results(entries, TIKU_BT_SCAN_MAX)) {
        SHELL_PRINTF("usage: bt psync [<scan slot> | stop]\n");
        return;
    } else {
        rc = tiku_bt_periodic_sync(entries[slot - 1U].addr_type, entries[slot - 1U].addr,
                                   entries[slot - 1U].sid, 4000U);
    }
    SHELL_PRINTF("bt: periodic sync rc=%d\n", rc);
}
#endif

/** @brief Handle of connection @p slot_1based (1-based), or 0xFFFF. */
static uint16_t conn_handle_for_slot(uint8_t slot_1based)
{
    tiku_bt_connection_t conns[TIKU_BT_CONN_MAX];
    uint8_t n = tiku_bt_connections(conns, TIKU_BT_CONN_MAX);
    if (slot_1based == 0U || slot_1based > n) return 0xFFFFU;
    return conns[slot_1based - 1U].handle;
}

/**
 * @brief Handle of the 1-based link slot in argv[@p pos], or of the first
 *        link when that argument is absent.
 *
 * @return The handle, or 0xFFFF when there is no such link; an unparsable
 *         slot also prints a message
 */
static uint16_t pick_conn_handle(uint8_t argc, const char *argv[], uint8_t pos)
{
    if (argc <= pos) {
        return conn_handle_for_slot(1U);     /* default: first */
    }
    {
        uint16_t n_arg;
        if (parse_u16(argv[pos], &n_arg) != 0 || n_arg > 0xFFU) {
            SHELL_PRINTF("bt: bad slot '%s'\n", argv[pos]);
            return 0xFFFFU;
        }
        return conn_handle_for_slot((uint8_t)n_arg);
    }
}

/**
 * @brief Handle "bt connect <slot|addr> [public]": connect as central.
 */
static void bt_connect_cmd(uint8_t argc, const char *argv[])
{
    uint8_t addr[6];
    uint8_t addr_type = 0U;
#if (TIKU_BT_EXTENDED + 0)
    uint8_t phy = 1U;
#endif
    int     rc;

    if (argc < 3U) {
        SHELL_PRINTF("usage: bt connect <slot|aa:bb:cc:dd:ee:ff>\n");
        return;
    }
    /* If it looks like a MAC, parse direct; else treat as scan slot. */
    if (parse_mac(argv[2], addr) == 0) {
        /* A BD_ADDR is taken as a random address unless "public" follows
         * it. */
        addr_type = 1U;
        if (argc >= 4U && str_eq(argv[3], "public")) addr_type = 0U;
#if (TIKU_BT_EXTENDED + 0)
        if (argc > 5U || (argc >= 4U && !str_eq(argv[3], "public")
                          && !str_eq(argv[3], "random"))) {
            SHELL_PRINTF("usage: bt connect <addr> public|random [1m|coded]\n");
            return;
        }
        if (argc == 5U) {
            phy = bt_phy_arg(argv[4]);
            if (phy != 1U && phy != 3U) {
                SHELL_PRINTF("bt: invalid discovery PHY\n");
                return;
            }
        }
#endif
    } else {
        uint16_t slot;
        tiku_bt_scan_entry_t entries[TIKU_BT_SCAN_MAX];
        uint8_t n_entries;
        if (parse_u16(argv[2], &slot) != 0 || slot == 0U) {
            SHELL_PRINTF("bt: '%s' is neither a slot number nor a "
                         "BD_ADDR\n", argv[2]);
            return;
        }
        n_entries = tiku_bt_scan_results(entries,
                                               TIKU_BT_SCAN_MAX);
        if (slot > (uint16_t)n_entries) {
            SHELL_PRINTF("bt: no scan entry %u (have %u; run 'bt scan' "
                         "first)\n", slot, n_entries);
            return;
        }
        {
            uint8_t k;
            for (k = 0U; k < 6U; ++k) addr[k] = entries[slot - 1U].addr[k];
            addr_type = entries[slot - 1U].addr_type;
#if (TIKU_BT_EXTENDED + 0)
            phy = entries[slot - 1U].primary_phy == 3U ? 3U : 1U;
            if (entries[slot - 1U].evt_type != 0U
                && entries[slot - 1U].evt_type != 1U
                && entries[slot - 1U].evt_type != 4U) {
                SHELL_PRINTF("bt: scan entry is not connectable\n");
                return;
            }
#endif
        }
    }
#if (TIKU_BT_EXTENDED + 0)
    rc = tiku_bt_connect_phy(addr, addr_type, phy);
#else
    rc = tiku_bt_connect_to(addr, addr_type);
#endif
    if (rc == 0) {
        SHELL_PRINTF("bt: connect requested (wait for "
                     "'*** connected ***' log)\n");
    } else {
        SHELL_PRINTF("bt: connect FAILED rc=%d\n", rc);
    }
}

/**
 * @brief Handle "bt pair [N]": pair and bond on link N (default: first).
 */
static void bt_pair_cmd(uint8_t argc, const char *argv[])
{
    uint16_t h = pick_conn_handle(argc, argv, 2U);
    int rc;
    if (h == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection (run 'bt connect ...' first)\n");
        return;
    }
    rc = tiku_bt_pair(h);
    SHELL_PRINTF(rc == 0 ? "bt: pairing on handle 0x%04x (watch for "
                           "'link encrypted')\n"
                         : "bt: pairing on handle 0x%04x FAILED rc=%d\n",
                 h, rc);
}

/**
 * @brief Handle "bt discover [N]": start service discovery on link N.
 */
static void bt_discover_cmd(uint8_t argc, const char *argv[])
{
    uint16_t h = pick_conn_handle(argc, argv, 2U);
    int rc;
    if (h == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection (run 'bt connect ...' first)\n");
        return;
    }
    rc = tiku_bt_client_discover_services(h);
    SHELL_PRINTF("bt: discover requested on handle 0x%04x (rc=%d)\n",
                 h, rc);
}

/**
 * @brief Handle "bt read <handle> [N]": issue an ATT Read on link N.
 */
static void bt_read_cmd(uint8_t argc, const char *argv[])
{
    uint16_t attr_handle;
    uint16_t conn_handle;
    int      rc;
    if (argc < 3U) {
        SHELL_PRINTF("usage: bt read <handle> [N]\n");
        return;
    }
    if (parse_u16(argv[2], &attr_handle) != 0) {
        SHELL_PRINTF("bt: bad handle '%s'\n", argv[2]);
        return;
    }
    conn_handle = pick_conn_handle(argc, argv, 3U);
    if (conn_handle == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection\n");
        return;
    }
    rc = tiku_bt_client_read(conn_handle, attr_handle);
    SHELL_PRINTF("bt: read requested (rc=%d)\n", rc);
}

/**
 * @brief Handle "bt write <handle> <text> [N]": ATT Write of @p text's
 *        bytes to an attribute on link N; \r, \n and \\ in the text are
 *        a CR, an LF and a backslash.
 */
static void bt_write_cmd(uint8_t argc, const char *argv[])
{
    uint8_t     buf[64];
    const char *t;
    uint16_t    attr_handle;
    uint16_t    conn_handle;
    uint16_t    len = 0U;
    int         rc;
    if (argc < 4U) {
        SHELL_PRINTF("usage: bt write <handle> <text> [N]\n");
        return;
    }
    if (parse_u16(argv[2], &attr_handle) != 0) {
        SHELL_PRINTF("bt: bad handle '%s'\n", argv[2]);
        return;
    }
    conn_handle = pick_conn_handle(argc, argv, 4U);
    if (conn_handle == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection\n");
        return;
    }
    for (t = argv[3]; *t != '\0' && len < sizeof buf; ++t) {
        char c = *t;
        if (c == '\\' && t[1] != '\0') {
            ++t;
            c = (*t == 'r') ? '\r' : (*t == 'n') ? '\n' : *t;
        }
        buf[len++] = (uint8_t)c;
    }
    rc = tiku_bt_client_write(conn_handle, attr_handle, buf, len);
    SHELL_PRINTF("bt: write of %u B requested (rc=%d)\n", len, rc);
}

/**
 * @brief Handle "bt subscribe <cccd> [N]" (notifications) and "bt indicate
 *        <cccd> [N]" (indications) on link N.
 */
static void bt_subscribe_cmd(uint8_t argc, const char *argv[])
{
#if (TIKU_BT_SERVICE_CHANGED + 0)
    static const uint8_t indicate[2] = { 0x02U, 0x00U };
#endif
    uint16_t cccd_handle;
    uint16_t conn_handle;
    int      rc;
    if (argc < 3U) {
        SHELL_PRINTF("usage: bt subscribe <cccd_handle> [N]\n");
        return;
    }
    if (parse_u16(argv[2], &cccd_handle) != 0) {
        SHELL_PRINTF("bt: bad handle '%s'\n", argv[2]);
        return;
    }
    conn_handle = pick_conn_handle(argc, argv, 3U);
    if (conn_handle == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection\n");
        return;
    }
#if (TIKU_BT_SERVICE_CHANGED + 0)
    if (str_eq(argv[1], "indicate")) {
        rc = tiku_bt_client_write(conn_handle, cccd_handle, indicate, 2U);
    } else
#endif
    {
        rc = tiku_bt_client_subscribe(conn_handle, cccd_handle);
    }
    SHELL_PRINTF("bt: subscribe requested (rc=%d)\n", rc);
}

/**
 * @brief Handle "bt disconnect [N]": tear down link N, or the first link.
 */
static void bt_disconnect(uint8_t argc, const char *argv[])
{
    int rc;
    uint16_t handle = 0xFFFFU;        /* default: first active link */
    if (argc >= 3U) {
        /* Parse decimal slot number (1-based). */
        const char *s = argv[2];
        uint16_t n_arg = 0U;
        while (*s >= '0' && *s <= '9') {
            n_arg = (uint16_t)(n_arg * 10U + (uint16_t)(*s - '0'));
            ++s;
        }
        if (n_arg == 0U) {
            SHELL_PRINTF("usage: bt disconnect [N]   (N = 1-based slot)\n");
            return;
        }
        {
            tiku_bt_connection_t conns[TIKU_BT_CONN_MAX];
            uint8_t n = tiku_bt_connections(conns,
                                                  TIKU_BT_CONN_MAX);
            if (n_arg > n) {
                SHELL_PRINTF("bt: no connection %u (have %u)\n",
                             n_arg, n);
                return;
            }
            handle = conns[n_arg - 1U].handle;
        }
    }
    rc = tiku_bt_disconnect(handle);
    if (rc == 0) {
        SHELL_PRINTF("bt: disconnect requested\n");
    } else {
        SHELL_PRINTF("bt: disconnect FAILED rc=%d\n", rc);
    }
}

/* ---- Bonding helpers ----------------------------------------------------- */

/**
 * @brief Handle "bt bonds": list the stored LE Secure Connections bonds.
 *
 * The Key column is the first 4 bytes of SHA-256 of the bond's LTK; the LTK
 * itself is not printed.
 */
static void bt_bonds(void)
{
    uint8_t slot;
    uint8_t shown = 0U;
    SHELL_PRINTF(" ##  Peer              Type    Key       Flags\n");
    for (slot = 0U; slot < TIKU_BT_BOND_MAX; ++slot) {
        tiku_bt_bond_record_t rec;
        int rc = tiku_bt_bond_load(slot, &rec);
        if (rc != 0) continue;
        if (rec.magic != TIKU_BT_BOND_MAGIC) continue;
        ++shown;
        SHELL_PRINTF("%3u  ", slot);
        {
            uint8_t k;
            for (k = 0U; k < 6U; ++k) {
                if (k > 0U) tiku_shell_io_putc(':');
                put_hex2(rec.peer_addr[k]);
            }
        }
        SHELL_PRINTF(" %s  ", bt_addr_type_name(rec.peer_addr_type));
        {
            uint8_t digest[TIKU_KITS_CRYPTO_SHA256_DIGEST_SIZE];
            uint8_t k;
            tiku_kits_crypto_sha256_hash(rec.ltk, sizeof(rec.ltk), digest);
            for (k = 0U; k < 4U; ++k) put_hex2(digest[k]);
        }
        SHELL_PRINTF("  0x");
        put_hex4((uint16_t)((rec.flags >> 16) & 0xFFFFU));
        put_hex4((uint16_t)(rec.flags & 0xFFFFU));
        tiku_shell_io_putc('\n');
    }
    if (shown == 0U) {
        SHELL_PRINTF("(no bonds stored)\n");
    }
}

/**
 * @brief Handle "bt unpair <N>|all": clear bond slot N, or every slot.
 */
static void bt_unpair_cmd(uint8_t argc, const char *argv[])
{
    uint16_t v;
    uint8_t  slot;
    int      rc = 0;
    if (argc < 3U) {
        SHELL_PRINTF("usage: bt unpair <N>|all   (N = slot from 'bt bonds')\n");
        return;
    }
    if (str_eq(argv[2], "all")) {
        for (slot = 0U; slot < TIKU_BT_BOND_MAX; ++slot) {
            if (tiku_bt_bond_clear(slot) != 0) rc = -1;
        }
        SHELL_PRINTF(rc == 0 ? "bt: all %u bond slots cleared\n"
                             : "bt: unpair FAILED (of %u slots)\n",
                     (unsigned)TIKU_BT_BOND_MAX);
        return;
    }
    if (parse_u16(argv[2], &v) != 0 || v >= TIKU_BT_BOND_MAX) {
        SHELL_PRINTF("bt: bad slot '%s' (range 0..%u, or all)\n",
                     argv[2], (unsigned)TIKU_BT_BOND_MAX - 1U);
        return;
    }
    slot = (uint8_t)v;
    rc = tiku_bt_bond_clear(slot);
    if (rc == 0) {
        SHELL_PRINTF("bt: bond slot %u cleared\n", slot);
    } else {
        SHELL_PRINTF("bt: unpair FAILED rc=%d\n", rc);
    }
}

/**
 * @brief Handle "bt list": print the cached LE scan results.
 *
 * Fetches up to TIKU_BT_SCAN_MAX entries via tiku_bt_scan_results() and
 * prints a table of address, RSSI, advertising event type, and device
 * name; notes when no devices have been found.
 */
static void bt_list(void)
{
    tiku_bt_scan_entry_t entries[TIKU_BT_SCAN_MAX];
    uint8_t n = tiku_bt_scan_results(entries,
                                           TIKU_BT_SCAN_MAX);
    uint8_t i;
    if (n == 0U) {
        SHELL_PRINTF("(no devices found yet -- try 'bt scan')\n");
        return;
    }
    SHELL_PRINTF(" ##  Addr               RSSI  Type             Name\n");
    for (i = 0U; i < n; ++i) {
        SHELL_PRINTF("%3u  ", i + 1U);
        {
            uint8_t k;
            for (k = 0U; k < 6U; ++k) {
                if (k > 0U) tiku_shell_io_putc(':');
                put_hex2(entries[i].addr[k]);
            }
        }
        SHELL_PRINTF(" %4d  %-16s ",
                     (int)entries[i].rssi_dbm,
                     evt_type_name(entries[i].evt_type));
        if (entries[i].name_len > 0U) {
            put_name(entries[i].name, entries[i].name_len);
        } else {
            SHELL_PRINTF("-");
        }
#if (TIKU_BT_EXTENDED + 0)
        {
            static const char *const phy[] = {"-", "1M", "2M", "Coded"};
            SHELL_PRINTF(" [%s %s/%s SID=%u]", entries[i].extended ? "EXT" : "legacy",
                         phy[entries[i].primary_phy & 3U],
                         phy[entries[i].secondary_phy & 3U], entries[i].sid);
        }
#endif
        tiku_shell_io_putc('\n');
    }
}

#if BT_UART
/*---------------------------------------------------------------------------*/
/* bt uart: the shell over the serial facade                                 */
/*---------------------------------------------------------------------------*/

/** Ctrl+C / ETX -- stops the session from the local console. */
#define BT_UART_CANCEL 0x03

/* Shell output gathers here between flushes; input is read a write at a
 * time.  Both ride the BLE serial facade (the Nordic UART Service). */
static uint8_t  s_out[244];
static uint16_t s_out_len;
static uint8_t  s_in[64];
static uint8_t  s_in_len;
static uint8_t  s_in_pos;

/** @brief Hand the buffered output to the pipe; a dead link drops it. */
static void bt_uart_flush(void)
{
    if (s_out_len > 0U) {
        (void)tiku_ble_serial_send(s_out, s_out_len);
        s_out_len = 0U;
    }
}

/** @brief Buffer one byte of output; a full buffer is sent first. */
static void bt_uart_putc(char c)
{
    if (s_out_len >= (uint16_t)sizeof(s_out)) {
        bt_uart_flush();
    }
    s_out[s_out_len++] = (uint8_t)c;
}

/** @brief 1 when an input byte is buffered, else 0; an empty buffer is
 *         refilled from the link first. */
static uint8_t bt_uart_rx_ready(void)
{
    if (s_in_pos < s_in_len) {
        return 1U;
    }
    {
        int n = tiku_ble_serial_recv(s_in, (uint16_t)sizeof(s_in));
        s_in_len = (uint8_t)((n > 0) ? n : 0);
        s_in_pos = 0U;
    }
    return (uint8_t)(s_in_len > 0U);
}

/** @brief The next input byte, or -1 when none is waiting. */
static int bt_uart_getc(void)
{
    if (!bt_uart_rx_ready()) {
        return -1;
    }
    return (int)s_in[s_in_pos++];
}

/* The shell's io backend over the pipe: output to TX notifications, input
 * from RX writes, \n sent as \r\n, no local echo (the central shows what
 * it sent), and a remote channel's restricted capability, as over TCP. */
static const tiku_shell_io_t s_bt_uart_io = {
    bt_uart_putc,              /* putc     */
    bt_uart_rx_ready,          /* rx_ready */
    bt_uart_getc,              /* getc     */
    TIKU_SHELL_IO_CRLF,        /* flags    */
    TIKU_VFS_CAP_NONE          /* remote channel: restricted, like TCP */
};

/**
 * @brief Over the pipe, print @p emit and/or run @p line, then the prompt;
 *        the console backend comes back before the output goes.
 */
static void bt_uart_run(const tiku_shell_io_t *console, const char *emit,
                        char *line)
{
    tiku_shell_io_set_backend(&s_bt_uart_io);
    if (emit != (const char *)0) {
        tiku_shell_io_puts(emit);
    }
    if (line != (char *)0 && line[0] != '\0') {
        tiku_shell_parser_execute(line);
    }
    tiku_shell_io_printf("tikuOS:%s> ", tiku_shell_cwd_get());
    tiku_shell_io_set_backend(console);
    bt_uart_flush();
}

/**
 * @brief "bt uart [name]": the shell over BLE until Ctrl-C on the console.
 *
 * Advertises connectably; once a central subscribes to TX, its RX writes
 * are shell input and the output comes back as TX notifications.
 */
static void bt_uart(uint8_t argc, const char *argv[])
{
    const char *name = (argc >= 3U) ? argv[2] : "tikuOS";
    const tiku_shell_io_t *console = tiku_shell_io_get_backend();
    static char line[128];
    uint16_t lpos = 0U;
    uint8_t  greeted = 0U;
    uint8_t  linked = 0U;
    tiku_clock_time_t beat;
    /* WFI between passes: light idle, as a controller on this core (the
     * ESP32-C61's) needs it awake; an off-chip one keeps the link alone. */
    tiku_cpu_idle_enter_t idle = tiku_cpu_idle_hook(TIKU_CPU_IDLE_LIGHT);
#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
    struct tiku_process *owner = tiku_current_process;
#endif

    s_out_len = 0U;
    s_in_len = s_in_pos = 0U;
    if (tiku_ble_serial_start(name) != 0) {
        SHELL_PRINTF("bt uart: start FAILED (bt status shows the radio)\n");
        return;
    }
    SHELL_PRINTF("bt: advertising as \"%s\" (connectable)\n", name);
    SHELL_PRINTF("    connect in nRF Connect, open its UART view, then type "
                 "commands.\n    Ctrl-C here stops the wireless shell.\n");

    beat = (tiku_clock_time_t)(tiku_clock_time() + TIKU_CLOCK_SECOND);
    for (;;) {
        /* An unbounded wait inside one shell dispatch: it checks in each
         * pass, or a quiet link would be taken for a hung shell. */
        tiku_watchdog_kick();
        /* ready() pumps the stack, and turns true once a subscriber has
         * settled (notifications sent sooner are discarded). */
        uint8_t ready = (uint8_t)(tiku_ble_serial_ready() != 0);
        uint8_t now_linked = (uint8_t)(tiku_ble_serial_connected() != 0);

        if (now_linked != linked) {
            SHELL_PRINTF(now_linked ? "\nbt: CONNECTED\n"
                                    : "\nbt: DISCONNECTED -- "
                                      "re-advertising\n");
            linked = now_linked;
            greeted = 0U;
            lpos = 0U;
        }
        if (!greeted && ready) {
            bt_uart_run(console,
                        "\r\ntikuOS wireless shell -- type 'help'\r\n", 0);
            greeted = 1U;
            SHELL_PRINTF("bt: wireless shell active (subscriber attached)\n");
        }

        /* Feed RX into the line buffer; run it at a newline. */
        while (bt_uart_rx_ready()) {
            int c = bt_uart_getc();
            if (c < 0) {
                break;
            }
            if (c == '\r' || c == '\n') {
                line[lpos] = '\0';
                lpos = 0U;
                bt_uart_run(console, 0, line);
            } else if (c == 0x08 || c == 0x7F) {          /* backspace */
                if (lpos > 0U) {
                    lpos--;
                }
            } else if (lpos < (uint16_t)(sizeof(line) - 1U)) {
                line[lpos++] = (char)c;
            }
        }

        /* Ctrl-C on the console stops the session (read the console's own
         * backend: the active one is the pipe while a line runs). */
        if (console && console->rx_ready && console->getc &&
            console->rx_ready()) {
            if (console->getc() == BT_UART_CANCEL) {
                break;
            }
        }

        /* A dot a second while waiting for a central. */
        if (TIKU_CLOCK_LT(beat, tiku_clock_time())) {
            if (!linked) {
                SHELL_PRINTF(".");
            }
            beat = (tiku_clock_time_t)(tiku_clock_time() + TIKU_CLOCK_SECOND);
        }

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
        /* The session holds the kernel thread inside one dispatch: the
         * other processes run their events here, and while none can, the
         * workers (the ESP32-C61's controller tasks among them) get the CPU
         * until the next tick or event. */
#if (TIKU_IPC_ENABLE + 0)
        while (tiku_sched_run_once_except(owner)) { }
#else
        while (tiku_process_run_except(owner)) { }
#endif
        tiku_current_process = owner;
        tiku_atomic_enter();
        if (!tiku_process_queue_dispatchable_except(owner) &&
            tiku_thread_worker_ready()) {
            tiku_thread_kernel_block();
            tiku_atomic_exit();
            continue;
        }
        tiku_atomic_exit();
#endif
        /* Nothing waiting: sleep until the next interrupt (the tick or the
         * console), at most one tick of RX latency. */
        if (idle != (tiku_cpu_idle_enter_t)0 && !bt_uart_rx_ready()) {
            idle();
        }
    }

    tiku_shell_io_set_backend(console);
    tiku_ble_serial_stop();
    SHELL_PRINTF("\nbt: session stopped.\n");
}
#endif /* BT_UART */

#if TIKU_BLE_ADV_PRESENT
/**
 * @brief Handle "bt beacon <name> [ms]" and "bt beacon off": the broadcast
 *        facade's non-connectable beacon, as /sys/radio/beacon drives it.
 */
static void bt_beacon(uint8_t argc, const char *argv[])
{
    uint16_t ms = 0U;
    if (argc < 3U) {
        SHELL_PRINTF("usage: bt beacon <name> [ms]  |  bt beacon off\n");
        return;
    }
    if (str_eq(argv[2], "off") || str_eq(argv[2], "stop")) {
        tiku_ble_adv_stop();
        SHELL_PRINTF("bt: beacon off\n");
        return;
    }
    if (argc >= 4U && parse_u16(argv[3], &ms) != 0) {
        SHELL_PRINTF("bt: bad interval '%s' (ms)\n", argv[3]);
        return;
    }
    if (tiku_ble_adv_beacon(argv[2], ms) != 0) {
        SHELL_PRINTF("bt: beacon FAILED (the radio busy or off?)\n");
        return;
    }
    SHELL_PRINTF("bt: beacon \"%s\" every %u ms\n", argv[2],
                 (unsigned)tiku_ble_adv_interval_ms());
}
#endif /* TIKU_BLE_ADV_PRESENT */

#if TIKU_DRV_BLE_EM9305_ENABLE
/**
 * @brief Handle "bt probe": the EM9305's first contact, SPI and HCI Reset.
 *
 * It resets the die, so it waits while the stack holds the radio.  It
 * passes when STS1 reads 0xC0 and HCI Reset completes with status 0.
 */
static void bt_probe(void)
{
    tiku_em9305_probe_t p;
    int      rc;
    uint16_t i;

    if (tiku_bt_is_ready()) {
        SHELL_PRINTF("bt: the radio is up (bt off first)\n");
        return;
    }
    SHELL_PRINTF("EM9305 first-contact probe (IOM6 SPI @16MHz)...\n");
    rc = tiku_em9305_probe(&p);
    SHELL_PRINTF("  reset:  spi_init=%s RDY[init=%u low=%u high=%u final=%u]\n",
                 p.spi_rc ? "FAIL" : "ok",
                 (unsigned)p.rdy_initial, (unsigned)p.saw_low,
                 (unsigned)p.saw_high, (unsigned)p.rdy_final);
    if (p.reset_rc != TIKU_EM9305_OK) {
        SHELL_PRINTF("  reset:  FAIL (rc=%d) -- radio never signalled ready\n",
                     p.reset_rc);
        return;
    }
    SHELL_PRINTF("  reset:  ok (RDY handshake completed)\n");
    SHELL_PRINTF("  SPI:    STS1=0x%02x STS2=0x%02x  [%s]\n",
                 (unsigned)p.sts1, (unsigned)p.sts2,
                 (p.sts1 == 0xC0U) ? "PASS: SPI talks to the radio"
                                   : "FAIL: no 0xC0 ready status");
    SHELL_PRINTF("  boot:   active-state event %s\n",
                 p.active_evt ? "seen (04 FF 01 01)" : "NOT seen");
    if (p.cc_seen) {
        SHELL_PRINTF("  HCI:    Reset -> Command Complete, status=0x%02x  "
                     "[%s]\n", (unsigned)p.hci_status,
                     (p.hci_status == 0U) ? "PASS" : "returned error");
    } else {
        SHELL_PRINTF("  HCI:    Reset send_rc=%d recv_rc=%d -- no Command "
                     "Complete  [FAIL]\n", (int)p.send_rc, (int)p.recv_rc);
    }
    if (p.evt_len) {
        SHELL_PRINTF("  event: ");
        for (i = 0U; i < p.evt_len; i++) {
            SHELL_PRINTF(" %02x", (unsigned)p.evt[i]);
        }
        SHELL_PRINTF("\n");
    }
    /* OK only when every line above passed: the SPI status, a Command
     * Complete, and a zero HCI status. */
    SHELL_PRINTF("%s\n", (rc == TIKU_EM9305_OK && p.sts1 == 0xC0U &&
                            p.cc_seen && p.hci_status == 0U)
                 ? "bt: first contact OK"
                 : "bt: first contact incomplete -- see above");
}
#endif /* TIKU_DRV_BLE_EM9305_ENABLE */

#if (TIKU_BT_LINK_UPDATE + 0)
/**
 * @brief Request a connection PHY and optional local Coded transmit preference.
 */
static void bt_phy_cmd(uint8_t argc, const char *argv[])
{
    uint16_t h;
    int      rc;
    uint8_t  phy, coding = TIKU_BT_CODED_ANY;

    if (argc < 3U || argc > 4U ||
        (!str_eq(argv[2], "1m") && !str_eq(argv[2], "2m") &&
         !str_eq(argv[2], "coded") && !str_eq(argv[2], "coded-s2") &&
         !str_eq(argv[2], "coded-s8"))) {
        SHELL_PRINTF("usage: bt phy 1m|2m|coded|coded-s2|coded-s8 [N]\n");
        return;
    }
    h = pick_conn_handle(argc, argv, 3U);
    if (h == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection\n");
        return;
    }
    phy = str_eq(argv[2], "1m") ? TIKU_BT_PHY_1M :
          str_eq(argv[2], "2m") ? TIKU_BT_PHY_2M : TIKU_BT_PHY_CODED;
    if (str_eq(argv[2], "coded-s2")) coding = TIKU_BT_CODED_S2;
    if (str_eq(argv[2], "coded-s8")) coding = TIKU_BT_CODED_S8;
    rc = phy == TIKU_BT_PHY_CODED ? tiku_bt_set_coded_phy(h, coding)
                                 : tiku_bt_set_phy(h, phy);
    SHELL_PRINTF(rc == 0 ? "bt: PHY %s asked for on handle 0x%04x\n"
                         : "bt: PHY %s on handle 0x%04x FAILED rc=%d\n",
                 argv[2], h, rc);
}

/**
 * @brief Handle "bt interval <ms> [N]": ask for link N's connection
 *        interval, in milliseconds with up to two decimals ("7.5").
 */
static void bt_interval_cmd(uint8_t argc, const char *argv[])
{
    const char *s = (argc >= 3U) ? argv[2] : "";
    uint32_t    us = 0UL, scale = 1000UL;
    uint16_t    h;
    int         rc, frac = -1;

    for (; *s != '\0'; ++s) {
        if (*s == '.' && frac < 0) {
            frac = 0;
        } else if (*s >= '0' && *s <= '9' && us <= 4000000UL &&
                   (frac < 0 || frac < 2)) {
            if (frac < 0) {
                us = us * 10UL + (uint32_t)(*s - '0') * 1000UL;
            } else {
                scale /= 10UL;
                us += (uint32_t)(*s - '0') * scale;
                frac++;
            }
        } else {
            us = 0UL;
            break;
        }
    }
    if (argc < 3U || argc > 4U || us < 7500UL || us > 4000000UL) {
        SHELL_PRINTF("usage: bt interval <7.5..4000 ms> [N]\n");
        return;
    }
    h = pick_conn_handle(argc, argv, 3U);
    if (h == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection\n");
        return;
    }
    rc = tiku_bt_set_interval(h, (uint16_t)((us + 625UL) / 1250UL));
    SHELL_PRINTF(rc == 0 ? "bt: interval %s ms asked for on handle 0x%04x\n"
                         : "bt: interval %s ms on handle 0x%04x FAILED rc=%d\n",
                 argv[2], h, rc);
}

/**
 * @brief Handle "bt dle <27..251> [N]": ask for link N's link-layer packet
 *        length.
 */
static void bt_dle_cmd(uint8_t argc, const char *argv[])
{
    uint16_t octets;
    uint16_t h;
    int      rc;

    if (argc < 3U || parse_u16(argv[2], &octets) != 0) {
        SHELL_PRINTF("usage: bt dle <27..251> [N]\n");
        return;
    }
    h = pick_conn_handle(argc, argv, 3U);
    if (h == 0xFFFFU) {
        SHELL_PRINTF("bt: no connection\n");
        return;
    }
    rc = tiku_bt_set_data_length(h, octets);
    SHELL_PRINTF(rc == 0 ? "bt: %u-byte packets asked for on handle 0x%04x\n"
                         : "bt: %u-byte packets on handle 0x%04x FAILED "
                           "rc=%d\n", (unsigned)octets, h, rc);
}

/**
 * @brief Handle "bt bench [KB]": time KB (16 by default) of notifications
 *        to the client subscribed to the uptime characteristic.
 */
static void bt_bench_cmd(uint8_t argc, const char *argv[])
{
    uint16_t kb = 16U;
    uint32_t bytes;
    uint32_t ms = 0UL;
    int      rc;

    if (argc >= 3U && (parse_u16(argv[2], &kb) != 0 || kb == 0U
                       || kb > 1024U)) {
        SHELL_PRINTF("usage: bt bench [KB, 1..1024]\n");
        return;
    }
    bytes = (uint32_t)kb * 1024UL;
    rc = tiku_bt_bench(bytes, &ms);
    if (rc == TIKU_DRV_ERR_NOT_PRESENT) {
        SHELL_PRINTF("bt: bench needs a link whose client subscribed to the "
                     "uptime characteristic\n");
        return;
    }
    if (rc != 0) {
        SHELL_PRINTF("bt: bench stopped: the link took nothing for 2 s\n");
        return;
    }
    SHELL_PRINTF("bt: bench %lu B in %lu ms: %lu B/s (%u B a "
                 "notification)\n", (unsigned long)bytes, (unsigned long)ms,
                 (unsigned long)(ms ? (bytes * 1000UL) / ms : 0UL),
                 (unsigned)tiku_bt_notify_max());
}
#endif

#if (TIKU_BT_PASSKEY + 0)
/**
 * @brief Print @p v as six digits, zero-padded.
 */
static void put_six(uint32_t v)
{
    char    d[7];
    uint8_t k;

    for (k = 6U; k > 0U; --k) {
        d[k - 1U] = (char)('0' + (char)(v % 10UL));
        v /= 10UL;
    }
    d[6] = '\0';
    SHELL_PRINTF("%s", d);
}

/**
 * @brief Handle "bt io [none|display|yesno|keyboard|kbdisplay]": show or set
 *        the IO capability pairing uses.
 */
static void bt_io_cmd(uint8_t argc, const char *argv[])
{
    uint8_t i;

    if (argc >= 3U) {
        for (i = 0U; i < 5U && !str_eq(argv[2], bt_io_names[i]); ++i) {
        }
        if (i == 5U) {
            SHELL_PRINTF("usage: bt io [none|display|yesno|keyboard|"
                         "kbdisplay]\n");
            return;
        }
        (void)tiku_bt_set_io_capability(i);
    }
    i = tiku_bt_io_capability();
    SHELL_PRINTF("bt: IO capability %s (%s)\n", bt_io_names[i],
                 (i == TIKU_BT_IO_NONE) ? "pairs by Just Works"
                                        : "passkey or numeric comparison "
                                          "where the peer can");
}

/**
 * @brief Handle "bt auth": what the pairing under way waits on.
 */
static void bt_auth_cmd(void)
{
    uint32_t n = 0UL;

    switch (tiku_bt_auth_pending(&n)) {
    case TIKU_BT_AUTH_DISPLAY:
        SHELL_PRINTF("bt: passkey ");
        put_six(n);
        SHELL_PRINTF(": type it on the peer\n");
        break;
    case TIKU_BT_AUTH_ENTER:
        SHELL_PRINTF("bt: type the passkey the peer shows: bt passkey "
                     "<number>\n");
        break;
    case TIKU_BT_AUTH_CONFIRM:
        SHELL_PRINTF("bt: does the peer show ");
        put_six(n);
        SHELL_PRINTF("? bt confirm yes|no\n");
        break;
    default:
        SHELL_PRINTF("bt: no pairing waits\n");
        break;
    }
}

/**
 * @brief Handle "bt passkey <number>": the passkey the peer shows.
 */
static void bt_passkey_cmd(uint8_t argc, const char *argv[])
{
    uint32_t    v = 0UL;
    const char *p;
    int         rc;

    if (argc < 3U || argv[2][0] == '\0') {
        SHELL_PRINTF("usage: bt passkey <0..999999>\n");
        return;
    }
    for (p = argv[2]; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9' || v > 99999UL) {
            SHELL_PRINTF("usage: bt passkey <0..999999>\n");
            return;
        }
        v = v * 10UL + (uint32_t)(*p - '0');
    }
    rc = tiku_bt_auth_passkey(v);
    SHELL_PRINTF(rc == 0 ? "bt: passkey given\n"
                         : "bt: no passkey is asked for\n");
}

/**
 * @brief Handle "bt confirm yes|no": answer the numeric comparison, or with
 *        no, refuse a passkey pairing under way.
 */
static void bt_confirm_cmd(uint8_t argc, const char *argv[])
{
    int rc;

    if (argc < 3U || (!str_eq(argv[2], "yes") && !str_eq(argv[2], "no"))) {
        SHELL_PRINTF("usage: bt confirm yes|no\n");
        return;
    }
    rc = tiku_bt_auth_confirm(str_eq(argv[2], "yes") ? 1U : 0U);
    SHELL_PRINTF(rc == 0 ? "bt: answered %s\n"
                         : "bt: nothing to answer %s to\n", argv[2]);
}
#endif

#if (TIKU_BT_PRIVACY + 0)
/**
 * @brief Handle "bt privacy [on [seconds]|off]": show or switch private
 *        addresses.
 */
static void bt_privacy_cmd(uint8_t argc, const char *argv[])
{
    uint16_t secs = 0U;
    int      rc;

    if (argc >= 3U) {
        if ((!str_eq(argv[2], "on") && !str_eq(argv[2], "off"))
            || (argc >= 4U && parse_u16(argv[3], &secs) != 0)) {
            SHELL_PRINTF("usage: bt privacy [on [10..3600 s]|off]\n");
            return;
        }
        rc = tiku_bt_set_privacy(str_eq(argv[2], "on") ? 1U : 0U, secs);
        if (rc == TIKU_DRV_ERR_INVALID) {
            SHELL_PRINTF("bt: privacy: 10..3600 seconds\n");
            return;
        }
        if (rc != 0) {
            SHELL_PRINTF("bt: privacy FAILED: the radio is off, or takes no "
                         "private address\n");
            return;
        }
    }
    bt_privacy_line("bt: privacy ");
}
#endif

/*---------------------------------------------------------------------------*/

void tiku_shell_cmd_bt(uint8_t argc, const char *argv[])
{
    if (argc < 2U || str_eq(argv[1], "help")) {
        bt_help();
        return;
    }
#if (TIKU_BT_ON_DEMAND + 0)
    if (str_eq(argv[1], "on") || str_eq(argv[1], "off")) {
        int rc = tiku_bt_power(str_eq(argv[1], "on") ? 1U : 0U);

        SHELL_PRINTF(rc == 0 ? "BT: %s\n" : "BT: %s failed (%d)\n",
                     argv[1], rc);
        return;
    }
#endif
    if (str_eq(argv[1], "status")) {
        bt_status();
        return;
    }
#if (TIKU_BT_PERIODIC + 0)
    if (str_eq(argv[1], "periodic")) {
        bt_periodic(argc, argv);
        return;
    }
    if (str_eq(argv[1], "psync")) {
        bt_psync(argc, argv);
        return;
    }
#endif
#if (TIKU_BT_EXTENDED + 0)
    if (str_eq(argv[1], "advset")) {
        bt_advset(argc, argv);
        return;
    }
    if (str_eq(argv[1], "advertise-ext")) {
        bt_advertise_ext(argc, argv);
        return;
    }
    if (str_eq(argv[1], "scan-ext")) {
        bt_scan_ext(argc, argv);
        return;
    }
#endif
    if (str_eq(argv[1], "advertise") || str_eq(argv[1], "adv")) {
        bt_advertise(argc, argv);
        return;
    }
    if (str_eq(argv[1], "scan")) {
        bt_scan(argc, argv);
        return;
    }
    if (str_eq(argv[1], "list")) {
        bt_list();
        return;
    }
    if (str_eq(argv[1], "connections") || str_eq(argv[1], "conns")) {
        bt_connections();
        return;
    }
    if (str_eq(argv[1], "disconnect")) {
        bt_disconnect(argc, argv);
        return;
    }
    if (str_eq(argv[1], "connect")) {
        bt_connect_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "discover")) {
        bt_discover_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "read")) {
        bt_read_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "write")) {
        bt_write_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "subscribe") || str_eq(argv[1], "sub")
#if (TIKU_BT_SERVICE_CHANGED + 0)
        || str_eq(argv[1], "indicate")
#endif
    ) {
        bt_subscribe_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "pair")) {
        bt_pair_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "bonds")) {
        bt_bonds();
        return;
    }
    if (str_eq(argv[1], "unpair")) {
        bt_unpair_cmd(argc, argv);
        return;
    }
#if (TIKU_BT_PASSKEY + 0)
    if (str_eq(argv[1], "io")) {
        bt_io_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "auth")) {
        bt_auth_cmd();
        return;
    }
    if (str_eq(argv[1], "passkey")) {
        bt_passkey_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "confirm")) {
        bt_confirm_cmd(argc, argv);
        return;
    }
#endif
#if (TIKU_BT_LINK_UPDATE + 0)
    if (str_eq(argv[1], "phy")) {
        bt_phy_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "interval")) {
        bt_interval_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "dle")) {
        bt_dle_cmd(argc, argv);
        return;
    }
    if (str_eq(argv[1], "bench")) {
        bt_bench_cmd(argc, argv);
        return;
    }
#endif
#if (TIKU_BT_PRIVACY + 0)
    if (str_eq(argv[1], "privacy")) {
        bt_privacy_cmd(argc, argv);
        return;
    }
#endif
#if BT_UART
    if (str_eq(argv[1], "uart")) {
        bt_uart(argc, argv);
        return;
    }
#endif
#if TIKU_BLE_ADV_PRESENT
    if (str_eq(argv[1], "beacon")) {
        bt_beacon(argc, argv);
        return;
    }
#endif
#if TIKU_DRV_BLE_EM9305_ENABLE
    if (str_eq(argv[1], "probe")) {
        bt_probe();
        return;
    }
#endif
    SHELL_PRINTF("bt: unknown subcommand '%s' (try 'bt help')\n", argv[1]);
}
