/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_sw_pk.c - arithmetic modulo an odd number, in software.
 *
 * A register holds x as x * 2^(32 * words) mod n (Montgomery's form).  No
 * branch and no address depends on a register's value.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_sw.h"
#include <string.h>

/* What open() set, for the one caller there is. */
static struct {
    const uint32_t *n;
    uint32_t *rr;                    /* 2^(64 * words) mod n                */
    uint32_t *t;                     /* words + 1 of scratch                */
    uint32_t *reg;
    uint32_t  n0;                    /* -1 / n mod 2^32                     */
    size_t    words;
    unsigned  regs;
} s;

#define REG(r)  (s.reg + (size_t)(r) * s.words)

/** @brief hi:lo = @p a * @p b + @p hi + @p lo, which 64 bits always hold. */
static inline void mac(uint32_t *lo, uint32_t *hi, uint32_t a, uint32_t b)
{
#if !defined(TIKU_CRYPTO_SW_PORTABLE) &&                                    \
    (defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) ||               \
     defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__))
    __asm__ ("umaal %0, %1, %2, %3" : "+r" (*lo), "+r" (*hi)
                                    : "r" (a), "r" (b));
#else
    uint64_t v = (uint64_t)a * b + *hi + *lo;

    *lo = (uint32_t)v;
    *hi = (uint32_t)(v >> 32);
#endif
}

/** @brief @p d = @p high : @p a, less n unless that is negative; @p a is not
 *         @p d. */
static void reduce(uint32_t *d, const uint32_t *a, uint32_t high)
{
    uint32_t borrow = 0u, keep;
    uint64_t v;
    size_t i;

    for (i = 0u; i < s.words; i++) {
        v = (uint64_t)a[i] - s.n[i] - borrow;
        d[i] = (uint32_t)v;
        borrow = (uint32_t)(v >> 32) & 1u;
    }
    keep = 0u - (uint32_t)(high < borrow);           /* below n already */
    for (i = 0u; i < s.words; i++) {
        d[i] ^= (d[i] ^ a[i]) & keep;
    }
}

/** @brief @p d = @p a * @p b / 2^(32 * words) mod n. */
static void mul(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
    const uint32_t *n = s.n;
    const size_t k = s.words;
    uint32_t *t = s.t, lo, c1, c2, m, bi;
    uint64_t v;
    size_t i, j;

    memset(t, 0, (k + 1u) * sizeof *t);
    for (i = 0u; i < k; i++) {
        bi = b[i];
        c1 = c2 = 0u;
        lo = t[0];
        mac(&lo, &c1, a[0], bi);
        m = lo * s.n0;                   /* makes the low word 0 */
        mac(&lo, &c2, m, n[0]);
        for (j = 1u; j < k; j++) {
            lo = t[j];
            mac(&lo, &c1, a[j], bi);
            mac(&lo, &c2, m, n[j]);
            t[j - 1u] = lo;
        }
        v = (uint64_t)t[k] + c1 + c2;
        t[k - 1u] = (uint32_t)v;
        t[k] = (uint32_t)(v >> 32);
    }
    reduce(d, t, t[k]);
}

static void add(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
    uint64_t v = 0u;
    size_t i;

    for (i = 0u; i < s.words; i++) {
        v += (uint64_t)a[i] + b[i];
        s.t[i] = (uint32_t)v;
        v >>= 32;
    }
    reduce(d, s.t, (uint32_t)v);
}

static void sub(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
    uint32_t borrow = 0u, back;
    uint64_t v;
    size_t i;

    for (i = 0u; i < s.words; i++) {
        v = (uint64_t)a[i] - b[i] - borrow;
        s.t[i] = (uint32_t)v;
        borrow = (uint32_t)(v >> 32) & 1u;
    }
    back = 0u - borrow;                  /* negative: n goes back on */
    v = 0u;
    for (i = 0u; i < s.words; i++) {
        v += (uint64_t)s.t[i] + (s.n[i] & back);
        d[i] = (uint32_t)v;
        v >>= 32;
    }
}

static void sw_open(const uint32_t *n, size_t words, unsigned regs,
                    uint32_t *work)
{
    uint32_t inv = 1u, *rr = work, borrow = 0u;
    uint64_t v;
    size_t i, bit;
    unsigned spare;

    s.n = n;
    s.words = words;
    s.regs = regs;
    s.rr = rr;
    s.t = work + words;
    s.reg = work + 2u * words + 1u;
    for (i = 0u; i < 5u; i++) {
        inv *= 2u - n[0] * inv;
    }
    s.n0 = 0u - inv;

    /* 2^(32 * words) mod n: 2^bits - n, bits being n's length, doubled up to
     * it.  That is 1 in the form above. */
    for (spare = 0u; (n[words - 1u] << spare & 0x80000000u) == 0u; spare++) {
    }
    for (i = 0u; i < words; i++) {
        v = 0u - (uint64_t)n[i] - borrow;
        rr[i] = (uint32_t)v;
        borrow = (uint32_t)(v >> 32) & 1u;
    }
    if (spare != 0u) {
        rr[words - 1u] &= 0xffffffffu >> spare;
    }
    for (; spare != 0u; spare--) {
        add(rr, rr, rr);
    }
    /* 2 to the power of 32 * words, from the exponent's top bit. */
    for (bit = 1u; bit <= 32u * words; bit <<= 1) {
    }
    while ((bit >>= 1) != 0u) {
        mul(rr, rr, rr);
        if ((32u * words & bit) != 0u) {
            add(rr, rr, rr);
        }
    }
}

static void sw_load(unsigned r, const uint32_t *v)
{
    mul(REG(r), v, s.rr);
}

static void sw_store(uint32_t *v, unsigned r)
{
    const uint32_t *a = REG(r);
    uint32_t *t = s.t, lo, c, m;
    uint64_t sum;
    size_t i, j;

    /* mul() by 1. */
    memcpy(t, a, s.words * sizeof *t);
    for (i = 0u; i < s.words; i++) {
        c = 0u;
        lo = t[0];
        m = lo * s.n0;
        mac(&lo, &c, m, s.n[0]);
        for (j = 1u; j < s.words; j++) {
            lo = t[j];
            mac(&lo, &c, m, s.n[j]);
            t[j - 1u] = lo;
        }
        sum = c;
        t[s.words - 1u] = (uint32_t)sum;
    }
    reduce(v, t, 0u);
}

static void sw_run(const tiku_crypto_pk_step_t *p, size_t count)
{
    unsigned i;

    for (; count != 0u; count--, p++) {
        switch (p->op) {
        case TIKU_CRYPTO_PK_MUL:
            mul(REG(p->d), REG(p->a), REG(p->b));
            break;
        case TIKU_CRYPTO_PK_SQR:
            mul(REG(p->d), REG(p->a), REG(p->a));
            for (i = 1u; i < p->b; i++) {
                mul(REG(p->d), REG(p->d), REG(p->d));
            }
            break;
        case TIKU_CRYPTO_PK_ADD:
            add(REG(p->d), REG(p->a), REG(p->b));
            break;
        case TIKU_CRYPTO_PK_SUB:
            sub(REG(p->d), REG(p->a), REG(p->b));
            break;
        default:
            if (p->d != p->a) {
                memcpy(REG(p->d), REG(p->a), s.words * sizeof *s.reg);
            }
            break;
        }
    }
}

static void sw_keep(unsigned t, unsigned r)
{
    memcpy(REG(t), REG(r), s.words * sizeof *s.reg);
}

/** @brief All ones when @p a is @p b, else 0. */
static uint32_t same(uint32_t a, uint32_t b)
{
    uint32_t x = a ^ b;

    return ((x | (0u - x)) >> 31) - 1u;
}

static void sw_pick(unsigned r, unsigned t, unsigned width, unsigned entries,
                    uint32_t index)
{
    const size_t n = width * s.words;
    uint32_t *d = REG(r), take;
    const uint32_t *e = REG(t);
    unsigned k;
    size_t i;

    /* Every entry is read, whichever is taken. */
    memset(d, 0, n * sizeof *d);
    for (k = 0u; k < entries; k++, e += n) {
        take = same(k, index);
        for (i = 0u; i < n; i++) {
            d[i] |= e[i] & take;
        }
    }
}

static void sw_swap(unsigned a, unsigned b, uint32_t on)
{
    uint32_t *x = REG(a), *y = REG(b), mask = 0u - on, d;
    size_t i;

    for (i = 0u; i < s.words; i++) {
        d = (x[i] ^ y[i]) & mask;
        x[i] ^= d;
        y[i] ^= d;
    }
}

static int sw_zero(unsigned r)
{
    const uint32_t *a = REG(r);
    uint32_t any = 0u;
    size_t i;

    for (i = 0u; i < s.words; i++) {
        any |= a[i];
    }
    return any == 0u;
}

static int sw_close(void)
{
    tiku_crypto_sw_wipe(s.t, (s.words + 1u) * sizeof *s.t);
    tiku_crypto_sw_wipe(s.reg, s.regs * s.words * sizeof *s.reg);
    return 0;
}

const tiku_crypto_pk_t tiku_crypto_sw_pk = {
    sw_open, sw_load, sw_store, sw_run, sw_keep, sw_pick, sw_swap, sw_zero,
    sw_close
};
