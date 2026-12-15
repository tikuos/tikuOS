/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_arch.c - RA8P1 RSIP-E50D random generator.
 *
 * Startup runs the Renesas self-test and seeds the CTR-DRBG. Each
 * generation request returns four words through the same engine.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_trng_arch.h"
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_ra8p1_regs.h"
#include "tiku_rsip_wait.h"
#include <third_party/renesas-rsip/r_rsip_primitive.h>
#include <third_party/renesas-rsip/r_rsip_reg.h>
#include <string.h>

/* FSP p82 uses this workspace during seeding. */
uint32_t S_RAM[RSIP_PRV_WORD_SIZE_S_RAM];

static uint8_t rsip_busy;
static enum { RSIP_COLD, RSIP_READY, RSIP_FAILED } rsip_state;

/* FSP polls inside nested void functions. A timeout must leave the
 * sequence before the next register write. The engine owner holds this
 * GCC nonlocal jump buffer from entry through the last status read. */
static intptr_t rsip_abort[5];

void
tiku_ra8p1_rsip_wait(volatile uint32_t *reg, unsigned bit, unsigned value)
{
    for (unsigned left = 1000000u; left; --left) {
        if (((*reg >> bit) & 1u) == value) {
            return;
        }
    }
    __builtin_longjmp(rsip_abort, 1);
}

/** @brief Run the FSP E5xx open sequence while the core and bus clocks match. */
static int
rsip_open(void)
{
    uint32_t life_cycle;
    uint16_t protect;
    rsip_ret_t status;
    unsigned ick = (TIKU_REG32(RA8P1_SCKDIVCR) >> RA8P1_SCKDIVCR_ICK_SHIFT) & 15u;
    unsigned cpu = (TIKU_REG16(RA8P1_SCKDIVCR2) >> RA8P1_SCKDIVCR2_CPUCK0_SHIFT) & 15u;

    if (cpu != ick) {
        return TIKU_TRNG_ERR_NOT_READY;
    }
    protect = RA8P1_PRCR_KEY | (TIKU_REG16(RA8P1_PRCR_S) & 0xffu);
    TIKU_REG16(RA8P1_PRCR_S) = protect | RA8P1_PRCR_PRC4;
    TIKU_REG32(RA8P1_MSTPCRC) &= ~RA8P1_MSTPC_RSIP;
    TIKU_REG16(RA8P1_PRCR_S) = protect;
    if (TIKU_REG32(RA8P1_MSTPCRC) & RA8P1_MSTPC_RSIP) {
        return TIKU_TRNG_ERR_NOT_READY;
    }

    if (__builtin_setjmp(rsip_abort)) {
        return TIKU_TRNG_ERR_TIMEOUT;
    }
    r_rsip_p00();
    if (r_rsip_p81() != RSIP_RET_PASS) {
        return TIKU_TRNG_ERR_NOT_READY;
    }
    WR1_PROG(REG_1424H, RSIP_PRV_CMD_REG_1424H);
    WR1_PROG(REG_1428H, RSIP_PRV_CMD_REG_1428H);
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        status = r_rsip_p82();
        if (status != RSIP_RET_RETRY) {
            break;
        }
    }
    if (status != RSIP_RET_PASS) {
        return TIKU_TRNG_ERR_NOT_READY;
    }
    life_cycle = TIKU_REG32(RA8P1_PSCU_DLMMON);
    return r_rsip_p40(&life_cycle) == RSIP_RET_PASS ?
           TIKU_TRNG_OK : TIKU_TRNG_ERR_NOT_READY;
}

void
tiku_trng_arch_init(void)
{
    if (__atomic_test_and_set(&rsip_busy, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (rsip_state == RSIP_COLD) {
        rsip_state = rsip_open() == TIKU_TRNG_OK ? RSIP_READY : RSIP_FAILED;
        memset(S_RAM, 0, sizeof S_RAM);
    }
    __atomic_clear(&rsip_busy, __ATOMIC_RELEASE);
}

/** @brief Copy whole and partial blocks from word-aligned engine output. */
static int
rsip_generate(uint8_t *buf, size_t len, uint32_t block[4])
{
    if (__builtin_setjmp(rsip_abort)) {
        rsip_state = RSIP_FAILED;
        return TIKU_TRNG_ERR_TIMEOUT;
    }
    while (len) {
        size_t take = len < 16u ? len : 16u;
        rsip_ret_t status = r_rsip_p20(block);

        if (status != RSIP_RET_PASS) {
            if (status != RSIP_RET_RESOURCE_CONFLICT) {
                rsip_state = RSIP_FAILED;
            }
            return TIKU_TRNG_ERR_NOT_READY;
        }
        memcpy(buf, block, take);
        buf += take;
        len -= take;
    }
    return TIKU_TRNG_OK;
}

int
tiku_trng_arch_read_bytes(uint8_t *buf, size_t len)
{
    uint32_t block[4];
    int rc = TIKU_TRNG_ERR_NOT_READY;

    if (buf == NULL || len == 0u) {
        return TIKU_TRNG_ERR_INVALID;
    }
    if (__atomic_test_and_set(&rsip_busy, __ATOMIC_ACQUIRE)) {
        return TIKU_TRNG_ERR_NOT_READY;
    }
    if (rsip_state == RSIP_READY) {
        rc = rsip_generate(buf, len, block);
        for (unsigned i = 0; i < 4; ++i) {
            ((volatile uint32_t *)block)[i] = 0;
        }
        if (rc != TIKU_TRNG_OK) {
            memset(buf, 0, len);
        }
    }
    __atomic_clear(&rsip_busy, __ATOMIC_RELEASE);
    return rc;
}

int
tiku_trng_arch_read_u32(uint32_t *out)
{
    return tiku_trng_arch_read_bytes((uint8_t *)out, sizeof *out);
}

int
tiku_trng_arch_raw_counts(uint16_t *out, size_t n)
{
    if (out == NULL || n == 0u) {
        return TIKU_TRNG_ERR_INVALID;
    }
    for (size_t i = 0; i < n; ++i) {
        out[i] = tiku_cpu_ra8p1_cac_measure(RA8P1_CAC_CLK_MOCO,
                                            RA8P1_CAC_CLK_LOCO, 0u);
        if (out[i] == 0u) {
            return TIKU_TRNG_ERR_TIMEOUT;
        }
    }
    return TIKU_TRNG_OK;
}
