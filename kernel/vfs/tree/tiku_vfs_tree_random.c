/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_tree_random.c - Random bytes through VFS character nodes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_vfs_tree_random.h"
#include <stdio.h>
#if TIKU_VFS_HAS_RANDOM
#if (TIKU_CRYPTO_ENABLE + 0)
#include <kernel/crypto/tiku_crypto.h>
#define RANDOM_FILL(p, n)  (tiku_crypto_random((p), (n)) == TIKU_CRYPTO_OK)
#else
#include TIKU_VFS_TRNG_HEADER
#define RANDOM_FILL(p, n)                                                  \
    (tiku_trng_arch_read_bytes((uint8_t *)(p), (n)) == TIKU_TRNG_OK)
#endif

int tiku_vfs_random_text(char *buf, size_t max)
{
    uint32_t word;

    if (!RANDOM_FILL(&word, sizeof word)) return TIKU_VFS_EIO;
    return snprintf(buf, max, "%08lx\n", (unsigned long)word);
}

/** @brief One sample of up to 64 bytes per kernel call. */
static int random_bytes(uint32_t offset, char *buf, size_t max, uint32_t *total)
{
    size_t n = max < 64u ? max : 64u;

    if (total != NULL) *total = 0;
    if (offset != 0) return 0;
    if (!RANDOM_FILL(buf, n)) return TIKU_VFS_EIO;
    if (total != NULL) *total = (uint32_t)n;
    return (int)n;
}

const tiku_vfs_desc_t tiku_vfs_random_desc = {
    .fresh = TIKU_VFS_FRESH_LIVE, .ecost = TIKU_VFS_E_PERIPH,
    .flags = TIKU_VFS_DF_CHAR | TIKU_VFS_DF_READ_CONSUMES, .read_at = random_bytes
};
#endif
