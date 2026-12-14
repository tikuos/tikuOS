/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sdio_select_arch.h - SDIO card enumeration and function selection.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_P4_SDIO_SELECT_ARCH_H_
#define TIKU_P4_SDIO_SELECT_ARCH_H_
#include "tiku_sdmmc_arch.h"

/** @brief Advance slot 1 through card selection, function enable and four-bit clocking. */
static inline tiku_ipc_err_t tiku_p4_sdmmc_select(uint8_t *step, uint32_t *rca)
{
    uint32_t reply = 0;
    uint8_t v = 0;
    tiku_ipc_err_t r;
    switch (*step) {
    case 0:
        r = tiku_p4_sdmmc_byte(0, 0, 0, &v);
        if (!r && v == 0x32) {
            *step = 5;
            return TIKU_IPC_AGAIN;
        }
        *step = 1;
        return TIKU_IPC_AGAIN;
    case 1:
        r = tiku_p4_sdmmc_command(0, 0, &reply);
        break;
    case 2:
        r = tiku_p4_sdmmc_command(5, 0x00ff8000u, &reply);
        if (r)
            return TIKU_IPC_AGAIN;
        if (!(reply & (1u << 31)))
            return TIKU_IPC_AGAIN;
        break;
    case 3:
        r = tiku_p4_sdmmc_command(3, 0, &reply);
        *rca = reply & 0xffff0000u;
        if (!r && (!*rca || (reply & 0xe000u)))
            r = TIKU_IPC_IO;
        break;
    case 4:
        r = tiku_p4_sdmmc_command(7, *rca, &reply);
        break;
    case 5:
        v = 2;
        r = tiku_p4_sdmmc_byte(1, 0, 2, &v);
        break;
    case 6:
        r = tiku_p4_sdmmc_byte(0, 0, 3, &v);
        if (!r && !(v & 2))
            return TIKU_IPC_AGAIN;
        break;
    case 7:
        v = 2;
        r = tiku_p4_sdmmc_byte(1, 0, 7, &v);
        break;
    case 8:
        r = tiku_p4_sdmmc_width(4);
        if (!r)
            r = tiku_p4_sdmmc_clock(10000000);
        return r;
    default:
        return TIKU_IPC_INVALID;
    }
    if (r) {
        return r;
    }
    (*step)++;
    return TIKU_IPC_AGAIN;
}

#endif
