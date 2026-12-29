/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_pk_arch.c - Apollo510 CryptoCell-312: the public-key unit.
 *
 * Operation codes, sizes and the reduction constant are those of
 * TrustedFirmware's tf-psa-crypto-drivers, vendor/arm/cc3xx (BSD-3-Clause).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_arch.h"
#include <kernel/cpu/tiku_watchdog.h>
#include "apollo510.h"

/* Register access; a host model defines the two to its own. */
#ifndef PK_WR
#define PK_WR(reg, v)     (CRYPTO->reg = (v))
#define PK_RD(reg)        (CRYPTO->reg)
#define PK_MAP_WR(i, v)   ((&CRYPTO->MEMORYMAP0)[i] = (v))
#define PK_MAP_RD(i)      ((&CRYPTO->MEMORYMAP0)[i])
#endif

/* The unit's own registers are the modulus, its reduction constant and two
 * it writes results through: it writes a result to a spare place and
 * exchanges the two places in its memory map. */
#define PK_N         0u
#define PK_NP        1u
#define PK_MASK      2u              /* ones, as many as the modulus has bits */
#define PK_FIRST     3u              /* register 0 of a program             */
#define PK_WORK      28u             /* one for the driver, and the next    */
#define PK_SPARE     30u             /* and 31                              */

#define PK_SRAM      1536u           /* words of its memory                 */
#define PK_TABLES    (2u * 24u)      /* registers above the named ones      */

/* Operation codes. */
#define PK_OP_MADD   0x06u
#define PK_OP_MSUB   0x07u
#define PK_OP_AND    0x08u
#define PK_OP_OR     0x09u
#define PK_OP_MMUL   0x11u
#define PK_OP_DIV    0x14u

#define PK_LEN_N     0u              /* as many bits as the modulus         */
#define PK_LEN_REG   1u              /* a whole register                    */
#define PK_NUMBER    0x20u           /* operand B is a number, not a register */
#define PK_NOWHERE   0x20u           /* no result; the status alone         */

/* The bits of a register above the largest number it holds: the multiplier
 * needs 72 of them. */
#define PK_ABOVE     72u

/* A multiplication of 4,096 bits takes 35,000 of the unit's cycles. */
#define PK_SPIN      1000000ul

static uint16_t pk_place[PK_TABLES]; /* where each table register is        */
static uint16_t pk_size;             /* of a register, in words             */
static uint16_t pk_words;            /* of a number                         */
static uint16_t pk_used;             /* words of the memory                 */
static uint8_t  pk_failed;

/** @brief Wait until the unit has nothing left to do. */
static void pk_finish(void)
{
    uint32_t n;

    for (n = 0u; PK_RD(PKADONE) == 0u; n++) {
        if (n >= PK_SPIN) {
            pk_failed = 1u;
            return;
        }
    }
}

/** @brief Hand over one operation, once there is room for it. */
static void pk_op(uint32_t op, uint32_t len, uint32_t d, uint32_t a,
                  uint32_t b)
{
    uint32_t n;

    for (n = 0u; PK_RD(PKAPIPERDY) == 0u; n++) {
        if (n >= PK_SPIN) {
            pk_failed = 1u;
            return;
        }
    }
    PK_WR(OPCODE, op << CRYPTO_OPCODE_OPCODE_Pos |
                      len << CRYPTO_OPCODE_LEN_Pos |
                      a << CRYPTO_OPCODE_REGA_Pos |
                      b << CRYPTO_OPCODE_REGB_Pos |
                      d << CRYPTO_OPCODE_REGR_Pos);
}

/** @brief Fill register @p r with the @p words words at @p v, zeros above. */
static void pk_put(uint32_t r, const uint32_t *v, size_t words)
{
    size_t i;

    pk_finish();
    PK_WR(PKASRAMADDR, PK_MAP_RD(r));
    for (i = 0u; i < pk_size; i++) {
        PK_WR(PKASRAMWDATA, i < words ? v[i] : 0u);
    }
    pk_finish();
}

/** @brief Fill register @p r with 2 ^ @p bit, less 1 for a @p less of 1. */
static void pk_put_power(uint32_t r, uint32_t bit, uint32_t less)
{
    uint32_t top = 1ul << (bit % 32u), i;

    pk_finish();
    PK_WR(PKASRAMADDR, PK_MAP_RD(r));
    for (i = 0u; i < pk_size; i++) {
        PK_WR(PKASRAMWDATA, i < bit / 32u ? 0u - less :
                            i == bit / 32u ? top - less : 0u);
    }
    pk_finish();
}

/** @brief Work out the reduction constant, 2 ^ (@p bits + 71) / n; a
 *         register is long enough for that power. */
static void pk_constant(uint32_t bits)
{
    pk_put_power(PK_WORK, bits + PK_ABOVE - 1u, 0u);
    pk_op(PK_OP_OR, PK_LEN_REG, PK_WORK + 1u, PK_N, PK_NUMBER);
    pk_op(PK_OP_DIV, PK_LEN_REG, PK_NP, PK_WORK, PK_WORK + 1u);
    pk_finish();
}

static void arch_open(const uint32_t *n, size_t words, unsigned regs,
                      uint32_t *work)
{
    uint32_t bits = 32u * (uint32_t)words, at = 0u, i;

    (void)work;
    while ((n[words - 1u] >> ((bits - 1u) % 32u) & 1u) == 0u) {
        bits--;
    }
    pk_failed = 0u;
    pk_words = (uint16_t)words;
    pk_size = (uint16_t)((bits + PK_ABOVE + 63u) / 64u * 2u);
    PK_WR(PKACLKENABLE, 1u);
    PK_WR(PKASWRESET, 1u);
    pk_finish();
    PK_WR(PKAL0, bits);
    PK_WR(PKAL1, 32u * pk_size);
    for (i = 0u; i < 32u; i++) {
        if (i >= PK_FIRST + regs && i < PK_WORK) {
            continue;                    /* named by no program */
        }
        PK_MAP_WR(i, at);
        at += pk_size;
    }
    for (i = TIKU_CRYPTO_PK_NAMED; i < regs; i++, at += pk_size) {
        pk_place[i - TIKU_CRYPTO_PK_NAMED] = (uint16_t)at;
    }
    pk_used = (uint16_t)at;
    if (at > PK_SRAM) {
        pk_failed = 1u;
        return;
    }
    pk_put(PK_N, n, words);
    pk_put_power(PK_MASK, bits, 1u);
    pk_constant(bits);
}

static void arch_load(unsigned r, const uint32_t *v)
{
    pk_put(PK_FIRST + r, v, pk_words);
}

static void arch_store(uint32_t *v, unsigned r)
{
    size_t i;

    pk_finish();
    PK_WR(PKASRAMRADDR, PK_MAP_RD(PK_FIRST + r));
    for (i = 0u; i < pk_words; i++) {
        v[i] = PK_RD(PKASRAMRDATA);
    }
    pk_finish();
}

static void arch_run(const tiku_crypto_pk_step_t *p, size_t count)
{
    uint32_t d, a, b, i;

    for (; count != 0u && !pk_failed; count--, p++) {
        d = PK_FIRST + p->d;
        a = PK_FIRST + p->a;
        b = PK_FIRST + p->b;
        switch (p->op) {
        /* A product has stray bits above the modulus.  The next product
         * does not see them; a sum would. */
        case TIKU_CRYPTO_PK_MUL:
            pk_op(PK_OP_MMUL, PK_LEN_N, d, a, b);
            pk_op(PK_OP_AND, PK_LEN_REG, d, d, PK_MASK);
            break;
        case TIKU_CRYPTO_PK_SQR:
            for (i = 0u; i < p->b; i++, a = d) {
                pk_op(PK_OP_MMUL, PK_LEN_N, d, a, a);
            }
            pk_op(PK_OP_AND, PK_LEN_REG, d, d, PK_MASK);
            break;
        case TIKU_CRYPTO_PK_ADD:
            pk_op(PK_OP_MADD, PK_LEN_REG, d, a, b);
            break;
        case TIKU_CRYPTO_PK_SUB:
            pk_op(PK_OP_MSUB, PK_LEN_REG, d, a, b);
            break;
        default:
            pk_op(PK_OP_OR, PK_LEN_REG, d, a, PK_NUMBER);
            break;
        }
    }
    tiku_watchdog_kick();
}

static void arch_keep(unsigned t, unsigned r)
{
    uint16_t *place = &pk_place[t - TIKU_CRYPTO_PK_NAMED];
    uint32_t at;

    pk_finish();
    at = PK_MAP_RD(PK_FIRST + r);
    PK_MAP_WR(PK_FIRST + r, *place);
    *place = (uint16_t)at;
}

static void arch_pick(unsigned r, unsigned t, unsigned width,
                      unsigned entries, uint32_t index)
{
    const uint16_t *place = &pk_place[t - TIKU_CRYPTO_PK_NAMED +
                                      width * index];
    unsigned i;

    (void)entries;
    pk_finish();
    for (i = 0u; i < width; i++) {
        PK_MAP_WR(PK_FIRST + r + i, place[i]);
    }
}

static void arch_swap(unsigned a, unsigned b, uint32_t on)
{
    uint32_t x, y, d;

    pk_finish();
    x = PK_MAP_RD(PK_FIRST + a);
    y = PK_MAP_RD(PK_FIRST + b);
    d = (x ^ y) & (0u - on);
    PK_MAP_WR(PK_FIRST + a, x ^ d);
    PK_MAP_WR(PK_FIRST + b, y ^ d);
}

static int arch_zero(unsigned r)
{
    pk_op(PK_OP_AND, PK_LEN_REG, PK_NOWHERE, PK_FIRST + r, PK_FIRST + r);
    pk_finish();
    return (PK_RD(PKASTATUS) & CRYPTO_PKASTATUS_ALUOUTZERO_Msk) != 0u;
}

static int arch_close(void)
{
    uint32_t i;

    /* Its memory outlasts this when another holder keeps the engine on. */
    pk_finish();
    PK_WR(PKASRAMADDR, 0u);
    for (i = 0u; i < pk_used && i < PK_SRAM; i++) {
        PK_WR(PKASRAMWDATA, 0u);
    }
    pk_finish();
    PK_WR(PKACLKENABLE, 0u);
    return pk_failed ? -1 : 0;
}

const tiku_crypto_pk_t tiku_crypto_arch_pk = {
    arch_open, arch_load, arch_store, arch_run, arch_keep, arch_pick,
    arch_swap, arch_zero, arch_close
};
