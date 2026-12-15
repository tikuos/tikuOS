/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hog_names.c - Display names keyed by bonded device identity.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hog.h"
#include "tiku_bt.h"
#include <kernel/memory/tiku_mem.h>
#include <string.h>

typedef struct {
    uint8_t address[6], type;
    char name[TIKU_BT_SCAN_NAME_MAX + 1];
} peer_name_t;
static TIKU_DURABLE peer_name_t names[TIKU_BT_BOND_MAX];

const char *tiku_hog_bond_name(unsigned slot)
{
    tiku_bt_bond_record_t b;
    if (slot >= TIKU_BT_BOND_MAX || tiku_bt_bond_load(slot, &b) || b.magic != TIKU_BT_BOND_MAGIC ||
        names[slot].type != b.peer_addr_type || memcmp(names[slot].address, b.peer_addr, 6) ||
        names[slot].name[TIKU_BT_SCAN_NAME_MAX])
        return "";
    return names[slot].name;
}

void tiku_hog_save_name(unsigned slot, const char *name)
{
    tiku_bt_bond_record_t b;
    peer_name_t next = {0};
    if (slot >= TIKU_BT_BOND_MAX || !name || !*name || tiku_bt_bond_load(slot, &b) ||
        b.magic != TIKU_BT_BOND_MAGIC)
        return;
    next.type = b.peer_addr_type;
    memcpy(next.address, b.peer_addr, 6);
    for (unsigned i = 0; i < TIKU_BT_SCAN_NAME_MAX && name[i]; i++)
        next.name[i] = name[i];
    if (!memcmp(&names[slot], &next, sizeof next))
        return;
    uint16_t saved = tiku_mpu_unlock_nvm();
    names[slot] = next;
    tiku_mpu_lock_nvm(saved);
}

int tiku_hog_clear_name(unsigned slot)
{
    if (slot >= TIKU_BT_BOND_MAX)
        return -1;
    if (!names[slot].name[0])
        return 0;
    uint16_t saved = tiku_mpu_unlock_nvm();
    memset(&names[slot], 0, sizeof names[slot]);
    return tiku_mpu_lock_nvm_status(saved) == TIKU_MEM_OK ? 0 : -1;
}
