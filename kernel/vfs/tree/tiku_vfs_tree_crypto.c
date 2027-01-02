/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_crypto.c - /sys/crypto VFS nodes over kernel/crypto.
 *
 * engine names the hardware, mode switches it off and on, ops counts which
 * provider ran, and power counts the engine's power-ups.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_vfs_tree_crypto.h"
#include <kernel/crypto/tiku_crypto.h>
#include <stdio.h>
#include <string.h>

/** @brief Read handler for /sys/crypto/engine: its name, or "none". */
static int crypto_engine_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n", tiku_crypto_engine_name());
}

/** @brief Read handler for /sys/crypto/mode: "auto" or "sw". */
static int crypto_mode_read(char *buf, size_t max)
{
    return snprintf(buf, max, "%s\n",
                    tiku_crypto_mode() == TIKU_CRYPTO_MODE_SW ? "sw" : "auto");
}

/** @brief Write handler for /sys/crypto/mode: "sw" or "auto" as a prefix. */
static int crypto_mode_write(const char *buf, size_t len)
{
    if (len >= 2u && memcmp(buf, "sw", 2) == 0) {
        tiku_crypto_mode_set(TIKU_CRYPTO_MODE_SW);
        return 0;
    }
    if (len >= 4u && memcmp(buf, "auto", 4) == 0) {
        tiku_crypto_mode_set(TIKU_CRYPTO_MODE_AUTO);
        return 0;
    }
    return TIKU_VFS_EINVAL;
}

/** @brief Read handler for /sys/crypto/ops: "hw=<n> sw=<n> err=<n>". */
static int crypto_ops_read(char *buf, size_t max)
{
    tiku_crypto_stats_t s;

    tiku_crypto_stats(&s);
    return snprintf(buf, max, "hw=%lu sw=%lu err=%lu\n",
                    (unsigned long)s.engine, (unsigned long)s.software,
                    (unsigned long)s.errors);
}

/** @brief Read handler for /sys/crypto/power: "ups=<n> holds=<n>". */
static int crypto_power_read(char *buf, size_t max)
{
    tiku_crypto_stats_t s;

    tiku_crypto_stats(&s);
    return snprintf(buf, max, "ups=%lu holds=%u\n",
                    (unsigned long)s.power_ups, s.holders);
}

/** @brief Read handler for /sys/crypto/algs: a line for each algorithm, its
 *         name and "software", or "engine <n>" for messages from n bytes. */
static int crypto_algs_read(char *buf, size_t max)
{
    tiku_crypto_alg_info_t a;
    unsigned i;
    int n = 0, w;

    for (i = 0u; tiku_crypto_alg_info(i, &a) != 0; i++) {
        w = a.from != 0u
            ? snprintf(buf + n, max - (size_t)n, "%s engine %u\n", a.name,
                       (unsigned)a.from)
            : snprintf(buf + n, max - (size_t)n, "%s software\n", a.name);
        if (w < 0 || (size_t)w >= max - (size_t)n) {
            buf[n] = '\0';               /* whole lines only */
            break;
        }
        n += w;
    }
    return n;
}

const tiku_vfs_node_t tiku_vfs_tree_crypto_children[] = {
    { "algs",   TIKU_VFS_FILE, crypto_algs_read,   NULL, NULL, 0 },
    { "engine", TIKU_VFS_FILE, crypto_engine_read, NULL, NULL, 0 },
    { "mode",   TIKU_VFS_FILE, crypto_mode_read, crypto_mode_write, NULL, 0,
      NULL, NULL, TIKU_VFS_CAP_SYS },
    { "ops",    TIKU_VFS_FILE, crypto_ops_read,    NULL, NULL, 0 },
    { "power",  TIKU_VFS_FILE, crypto_power_read,  NULL, NULL, 0 },
};

_Static_assert(sizeof tiku_vfs_tree_crypto_children /
                       sizeof tiku_vfs_tree_crypto_children[0] ==
                   TIKU_VFS_TREE_CRYPTO_NCHILD,
               "TIKU_VFS_TREE_CRYPTO_NCHILD");
