/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_ec.c - ECDSA (FIPS 186-5) and ECDH on P-256 and P-384.
 *
 * Points are (X : Y : Z), standing for (X / Z, Y / Z).  Additions are the
 * complete formulas of Renes, Costello and Batina (2016/1060, algorithm 4),
 * which hold for equal and opposite points and the point at infinity.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku_crypto_internal.h"
#include "sw/tiku_crypto_sw.h"          /* tiku_crypto_sw_wipe() */
#include <string.h>

/*---------------------------------------------------------------------------*/
/* PROGRAMS                                                                  */
/*---------------------------------------------------------------------------*/

/* Registers: the sum, the point to add, scratch, and constants. */
enum { X = 0, Y, Z, PX, PY, PZ, T0, T1, T2, T3, T4, T5, B, ZERO, U0, U1 };

#define MUL(d, a, b)   { TIKU_CRYPTO_PK_MUL, d, a, b }
#define SQR(d, a, n)   { TIKU_CRYPTO_PK_SQR, d, a, n }
#define ADD(d, a, b)   { TIKU_CRYPTO_PK_ADD, d, a, b }
#define SUB(d, a, b)   { TIKU_CRYPTO_PK_SUB, d, a, b }
#define COPY(d, a)     { TIKU_CRYPTO_PK_COPY, d, a, 0u }
#define RUN(m, p)      (m)->run((p), sizeof (p) / sizeof (p)[0])

/** @brief (X, Y, Z) += (PX, PY, PZ), whatever the two are. */
static const tiku_crypto_pk_step_t point_add[] = {
    ADD(T3, X, Y),    ADD(T4, Y, Z),    ADD(T5, X, Z),    MUL(T0, X, PX),
    MUL(T1, Y, PY),   MUL(T2, Z, PZ),   ADD(X, PX, PY),   MUL(T3, T3, X),
    ADD(X, T0, T1),   SUB(T3, T3, X),   ADD(X, PY, PZ),   MUL(T4, T4, X),
    ADD(X, T1, T2),   SUB(T4, T4, X),   ADD(Y, PX, PZ),   MUL(X, T5, Y),
    ADD(Y, T0, T2),   SUB(Y, X, Y),     MUL(Z, B, T2),    SUB(X, Y, Z),
    ADD(Z, X, X),     ADD(X, X, Z),     SUB(Z, T1, X),    ADD(X, T1, X),
    MUL(Y, B, Y),     ADD(T1, T2, T2),  ADD(T2, T1, T2),  SUB(Y, Y, T2),
    SUB(Y, Y, T0),    ADD(T1, Y, Y),    ADD(Y, T1, Y),    ADD(T1, T0, T0),
    ADD(T0, T1, T0),  SUB(T0, T0, T2),  MUL(T1, T4, Y),   MUL(T2, T0, Y),
    MUL(Y, X, Z),     ADD(Y, Y, T2),    MUL(X, T3, X),    SUB(X, X, T1),
    MUL(Z, T4, Z),    MUL(T1, T3, T0),  ADD(Z, Z, T1)
};

/** @brief (X, Y, Z) doubled; not for the point at infinity. */
static const tiku_crypto_pk_step_t point_double[] = {
    SUB(T0, X, Z),    ADD(T1, X, Z),    MUL(T0, T0, T1),  ADD(T1, T0, T0),
    ADD(T0, T0, T1),                                  /* w = 3(X^2 - Z^2)   */
    MUL(T1, Y, Z),    ADD(T1, T1, T1),                /* s = 2YZ            */
    MUL(T2, Y, T1),                                   /* R = Ys             */
    MUL(Z, T1, T1),   MUL(Z, Z, T1),                  /* s^3                */
    MUL(Y, X, T2),    ADD(Y, Y, Y),                   /* S = 2XR            */
    MUL(X, T0, T0),   SUB(X, X, Y),     SUB(X, X, Y), /* h = w^2 - 2S       */
    SUB(Y, Y, X),     MUL(Y, T0, Y),                  /* w(S - h)           */
    MUL(X, X, T1),                                    /* hs                 */
    MUL(T2, T2, T2),  ADD(T2, T2, T2),  SUB(Y, Y, T2) /* less 2R^2          */
};

/** @brief T0 = Y^2 - (X^3 - 3X + B), 0 on the curve. */
static const tiku_crypto_pk_step_t on_curve[] = {
    MUL(T0, X, X),    MUL(T0, T0, X),   ADD(T1, X, X),    ADD(T1, T1, X),
    SUB(T0, T0, T1),  ADD(T0, T0, B),   MUL(T1, Y, Y),    SUB(T0, T1, T0)
};

static const tiku_crypto_pk_step_t to_scratch[] = {
    COPY(T3, X), COPY(T4, Y), COPY(T5, Z)
};
static const tiku_crypto_pk_step_t from_point[] = {
    COPY(X, PX), COPY(Y, PY), COPY(Z, PZ)
};
static const tiku_crypto_pk_step_t to_point[] = {
    COPY(PX, X), COPY(PY, Y), COPY(PZ, Z)
};
static const tiku_crypto_pk_step_t negate[] = { SUB(U0, ZERO, PY) };
static const tiku_crypto_pk_step_t blind[] = {
    MUL(X, X, U0), MUL(Y, Y, U0), COPY(Z, U0)
};
static const tiku_crypto_pk_step_t scale[] = { MUL(X, X, T0), MUL(Y, Y, T0) };

/* T0 = Z^(p - 2) = 1 / Z.  xN stands for Z^(2^N - 1). */
#define INVERT_30                                                           \
    SQR(T0, Z, 1),    MUL(T1, T0, Z),                 /* T1 = x2  */        \
    SQR(T0, T1, 1),   MUL(T2, T0, Z),                 /* T2 = x3  */        \
    SQR(T0, T2, 3),   MUL(T3, T0, T2),                /* x6       */        \
    SQR(T0, T3, 6),   MUL(T3, T0, T3),                /* x12      */        \
    SQR(T0, T3, 3),   MUL(T3, T0, T2),                /* T3 = x15 */        \
    SQR(T0, T3, 15),  MUL(T4, T0, T3),                /* T4 = x30 */        \
    SQR(T0, T4, 2),   MUL(T5, T0, T1)                 /* T5 = x32 */
static const tiku_crypto_pk_step_t p256_invert[] = {
    INVERT_30,
    SQR(T0, T5, 32),  MUL(T0, T0, Z),   SQR(T0, T0, 128), MUL(T0, T0, T5),
    SQR(T0, T0, 32),  MUL(T0, T0, T5),  SQR(T0, T0, 30),  MUL(T0, T0, T4),
    SQR(T0, T0, 2),   MUL(T0, T0, Z)
};
static const tiku_crypto_pk_step_t p384_invert[] = {
    INVERT_30,
    SQR(T0, T4, 30),  MUL(U0, T0, T4),                /* x60      */
    SQR(T0, U0, 60),  MUL(U0, T0, U0),                /* x120     */
    SQR(T0, U0, 120), MUL(U0, T0, U0),                /* x240     */
    SQR(T0, U0, 15),  MUL(T0, T0, T3),                /* x255     */
    SQR(T0, T0, 33),  MUL(T0, T0, T5),  SQR(T0, T0, 94),  MUL(T0, T0, T4),
    SQR(T0, T0, 2),   MUL(T0, T0, Z)
};

/*---------------------------------------------------------------------------*/
/* CURVES (SP 800-186)                                                       */
/*---------------------------------------------------------------------------*/

#define WORDS_MAX  12u                   /* P-384 */

/* Four bits of a scalar at a time, as an odd digit from -15 to 15: a table
 * holds P, 3P .. 15P, three registers each. */
#define DIGIT    4u
#define ENTRIES  8u
#define TABLE    (3u * ENTRIES)
#define TABLE0   TIKU_CRYPTO_PK_NAMED
#define REGS     (TIKU_CRYPTO_PK_NAMED + 2u * TABLE)

struct tiku_crypto_curve {
    const uint32_t *p, *n, *b, *x, *y;   /* prime, order, b and G           */
    const tiku_crypto_pk_step_t *invert;
    uint32_t *work;
    uint8_t   steps;                     /* of invert                       */
    uint8_t   words;
    uint8_t   hash;                      /* a digest as long as the order   */
};

static const uint32_t p256_p[8] = {
    0xffffffffu, 0xffffffffu, 0xffffffffu, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000001u, 0xffffffffu
};
static const uint32_t p256_n[8] = {
    0xfc632551u, 0xf3b9cac2u, 0xa7179e84u, 0xbce6faadu, 0xffffffffu,
    0xffffffffu, 0x00000000u, 0xffffffffu
};
static const uint32_t p256_b[8] = {
    0x27d2604bu, 0x3bce3c3eu, 0xcc53b0f6u, 0x651d06b0u, 0x769886bcu,
    0xb3ebbd55u, 0xaa3a93e7u, 0x5ac635d8u
};
static const uint32_t p256_x[8] = {
    0xd898c296u, 0xf4a13945u, 0x2deb33a0u, 0x77037d81u, 0x63a440f2u,
    0xf8bce6e5u, 0xe12c4247u, 0x6b17d1f2u
};
static const uint32_t p256_y[8] = {
    0x37bf51f5u, 0xcbb64068u, 0x6b315eceu, 0x2bce3357u, 0x7c0f9e16u,
    0x8ee7eb4au, 0xfe1a7f9bu, 0x4fe342e2u
};
static uint32_t p256_work[TIKU_CRYPTO_PK_WORK(REGS, 8u)];

const tiku_crypto_curve_t tiku_crypto_p256 = {
    p256_p, p256_n, p256_b, p256_x, p256_y, p256_invert, p256_work,
    sizeof p256_invert / sizeof p256_invert[0], 8u, TIKU_CRYPTO_SHA256
};

static const uint32_t p384_p[12] = {
    0xffffffffu, 0x00000000u, 0x00000000u, 0xffffffffu, 0xfffffffeu,
    0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu,
    0xffffffffu, 0xffffffffu
};
static const uint32_t p384_n[12] = {
    0xccc52973u, 0xecec196au, 0x48b0a77au, 0x581a0db2u, 0xf4372ddfu,
    0xc7634d81u, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu,
    0xffffffffu, 0xffffffffu
};
static const uint32_t p384_b[12] = {
    0xd3ec2aefu, 0x2a85c8edu, 0x8a2ed19du, 0xc656398du, 0x5013875au,
    0x0314088fu, 0xfe814112u, 0x181d9c6eu, 0xe3f82d19u, 0x988e056bu,
    0xe23ee7e4u, 0xb3312fa7u
};
static const uint32_t p384_x[12] = {
    0x72760ab7u, 0x3a545e38u, 0xbf55296cu, 0x5502f25du, 0x82542a38u,
    0x59f741e0u, 0x8ba79b98u, 0x6e1d3b62u, 0xf320ad74u, 0x8eb1c71eu,
    0xbe8b0537u, 0xaa87ca22u
};
static const uint32_t p384_y[12] = {
    0x90ea0e5fu, 0x7a431d7cu, 0x1d7e819du, 0x0a60b1ceu, 0xb5f0b8c0u,
    0xe9da3113u, 0x289a147cu, 0xf8f41dbdu, 0x9292dc29u, 0x5d9e98bfu,
    0x96262c6fu, 0x3617de4au
};
static uint32_t p384_work[TIKU_CRYPTO_PK_WORK(REGS, 12u)];

const tiku_crypto_curve_t tiku_crypto_p384 = {
    p384_p, p384_n, p384_b, p384_x, p384_y, p384_invert, p384_work,
    sizeof p384_invert / sizeof p384_invert[0], 12u, TIKU_CRYPTO_SHA384
};

/*---------------------------------------------------------------------------*/
/* NUMBERS                                                                   */
/*---------------------------------------------------------------------------*/

void tiku_crypto_pk_words(uint32_t *w, size_t words, const uint8_t *be,
                          size_t len)
{
    size_t i;

    memset(w, 0, words * sizeof *w);
    for (i = 0u; i < len; i++) {
        w[i / 4u] |= (uint32_t)be[len - 1u - i] << (8u * (i % 4u));
    }
}

void tiku_crypto_pk_bytes(uint8_t *be, size_t len, const uint32_t *w)
{
    size_t i;

    for (i = 0u; i < len; i++) {
        be[len - 1u - i] = (uint8_t)(w[i / 4u] >> (8u * (i % 4u)));
    }
}

uint32_t tiku_crypto_pk_minus(uint32_t *d, const uint32_t *a,
                              const uint32_t *b, size_t words, uint32_t keep)
{
    uint32_t borrow = 0u, low;
    uint64_t v;
    size_t i;

    for (i = 0u; i < words; i++) {
        v = (uint64_t)a[i] - b[i] - borrow;
        borrow = (uint32_t)(v >> 32) & 1u;
        low = (uint32_t)v;
        d[i] = (low & ~keep) | (d[i] & keep);
    }
    return borrow;
}

/** @brief 1 when @p a is from 1 to @p n - 1, in a time that does not depend
 *         on it. */
static uint32_t in_range(const uint32_t *a, const uint32_t *n, size_t words)
{
    uint32_t spare[WORDS_MAX], any = 0u;
    size_t i;

    for (i = 0u; i < words; i++) {
        any |= a[i];
    }
    any = (any | (0u - any)) >> 31;
    any &= tiku_crypto_pk_minus(spare, a, n, words, 0u);
    tiku_crypto_sw_wipe(spare, sizeof spare);
    return any;
}

/** @brief @p a, below 2 @p n, less @p n unless that is negative. */
static void reduce_once(uint32_t *a, const uint32_t *n, size_t words)
{
    uint32_t spare[WORDS_MAX];
    uint32_t below = tiku_crypto_pk_minus(spare, a, n, words, 0u);

    (void)tiku_crypto_pk_minus(a, a, n, words, 0u - below);
    tiku_crypto_sw_wipe(spare, sizeof spare);
}

/** @brief The number a digest stands for: its first bits, as many as the
 *         order has, modulo the order. */
static void from_hash(uint32_t *e, const tiku_crypto_curve_t *c,
                      const uint8_t *hash, size_t len)
{
    tiku_crypto_pk_words(e, c->words, hash,
                         len < 4u * c->words ? len : 4u * c->words);
    reduce_once(e, c->n, c->words);
}

/*---------------------------------------------------------------------------*/
/* MULTIPLICATION                                                            */
/*---------------------------------------------------------------------------*/

/** @brief One scalar: odd, with the sign the change to odd gave it. */
typedef struct {
    uint32_t k[WORDS_MAX];
    uint32_t flip;                       /* 1: the order less the scalar    */
} scalar_t;

/** @brief @p s = @p k, below the order. */
static void make_odd(scalar_t *s, const uint32_t *k,
                     const tiku_crypto_curve_t *c)
{
    memcpy(s->k, k, 4u * c->words);
    s->flip = (k[0] & 1u) ^ 1u;
    (void)tiku_crypto_pk_minus(s->k, c->n, k, c->words, s->flip - 1u);
}

/** @brief Digit @p i of @p s: the table entry, and in @p neg its sign. */
static uint32_t digit(const scalar_t *s, unsigned i, unsigned words,
                      uint32_t *neg)
{
    unsigned at = DIGIT * i + 1u, w = at / 32u, by = at % 32u;
    uint32_t v = s->k[w] >> by;

    /* With k odd, k is the sum of 16^i d(i), d(i) = 2 b(i) - 15 and b(i) four
     * bits from bit 4i + 1 on; the top one lacks its bit, and is positive. */
    if (by > 28u && w + 1u < words) {
        v |= s->k[w + 1u] << (32u - by);
    }
    if (i == 8u * words - 1u) {
        v |= 8u;
    }
    v &= 15u;
    *neg = (v >> 3) ^ 1u ^ s->flip;
    return (v ^ ((v >> 3) - 1u)) & 7u;
}

/** @brief Fill the table at @p t with odd multiples of the point (X, Y, Z),
 *         which also sits in (PX, PY, PZ). */
static void make_table(const tiku_crypto_pk_t *m, unsigned t)
{
    unsigned i;

    RUN(m, point_double);
    m->swap(X, PX, 1u);                  /* the point, and twice it to add */
    m->swap(Y, PY, 1u);
    m->swap(Z, PZ, 1u);
    for (i = 0u; i < ENTRIES; i++) {
        if (i != 0u) {
            RUN(m, point_add);
        }
        RUN(m, to_scratch);
        m->keep(t++, T3);
        m->keep(t++, T4);
        m->keep(t++, T5);
    }
}

/** @brief Load the point (@p x, @p y); @p by makes Z that number, not 1. */
static void load_point(const tiku_crypto_pk_t *m, const uint32_t *x,
                       const uint32_t *y, const uint32_t *by)
{
    static const uint32_t one[WORDS_MAX] = { 1u };

    m->load(X, x);
    m->load(Y, y);
    m->load(Z, one);
    if (by != NULL) {
        m->load(U0, by);
        RUN(m, blind);
    }
    RUN(m, to_point);
}

/**
 * @brief (X, Y, Z) = the sum of @p count scalars times the tables' points.
 *
 * With one scalar the steps are the same for each value.  With two, which
 * are public, the sum may pass through infinity: no doubling runs there.
 */
static void multiply(const tiku_crypto_pk_t *m, const tiku_crypto_curve_t *c,
                     const scalar_t *s, unsigned count,
                     const tiku_crypto_progress_t *progress)
{
    unsigned i, j, d, at_infinity = 1u;
    uint32_t neg, entry;

    for (i = 8u * c->words; i-- != 0u; ) {
        for (d = 0u; d < DIGIT && !at_infinity; d++) {
            RUN(m, point_double);
        }
        for (j = 0u; j < count; j++) {
            entry = digit(&s[j], i, c->words, &neg);
            m->pick(PX, TABLE0 + TABLE * j, 3u, ENTRIES, entry);
            RUN(m, negate);
            m->swap(PY, U0, neg);
            if (at_infinity) {
                RUN(m, from_point);
                at_infinity = 0u;
            } else {
                RUN(m, point_add);
            }
            m->swap(PY, U0, neg);
            if (count != 1u) {
                at_infinity = (unsigned)m->zero(Z);
            }
        }
        if (progress != NULL && progress->call != NULL) {
            progress->call(progress->context);
        }
    }
}

/** @brief T0 = 1 / Z modulo the order: Z^(n - 2), four bits at a time. */
static void invert_order(const tiku_crypto_pk_t *m,
                         const tiku_crypto_curve_t *c)
{
    static const tiku_crypto_pk_step_t first[] = { COPY(X, Z), COPY(T3, Z) };
    static const tiku_crypto_pk_step_t next[] = { MUL(X, X, Z), COPY(T3, X) };
    static const tiku_crypto_pk_step_t take[] = { COPY(T0, PX) };
    static const tiku_crypto_pk_step_t square[] = { SQR(T0, T0, 4) };
    static const tiku_crypto_pk_step_t times[] = { MUL(T0, T0, PX) };
    unsigned i;
    uint32_t e;

    for (i = 0u; i < 15u; i++) {         /* Z, Z^2 .. Z^15 */
        if (i == 0u) {
            RUN(m, first);
        } else {
            RUN(m, next);
        }
        m->keep(TABLE0 + i, T3);
    }
    for (i = 8u * c->words; i-- != 0u; ) {
        /* The orders end in a byte above 2, so n - 2 borrows nothing. */
        e = c->n[i / 8u] - (i < 8u ? 2u : 0u);
        e = e >> (4u * (i % 8u)) & 15u;
        if (i == 8u * c->words - 1u) {
            m->pick(PX, TABLE0, 1u, 15u, e - 1u);
            RUN(m, take);
            continue;
        }
        RUN(m, square);
        if (e != 0u) {
            m->pick(PX, TABLE0, 1u, 15u, e - 1u);
            RUN(m, times);
        }
    }
}

/** @brief Start modulo the prime, with B and ZERO in place. */
static void open_field(const tiku_crypto_pk_t *m, const tiku_crypto_curve_t *c,
                       unsigned tables)
{
    static const uint32_t zero[WORDS_MAX];

    m->open(c->p, c->words, TIKU_CRYPTO_PK_NAMED + tables * TABLE, c->work);
    m->load(B, c->b);
    m->load(ZERO, zero);
}

/*---------------------------------------------------------------------------*/
/* JOBS                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief A secret scalar times a point. */
typedef struct {
    const tiku_crypto_curve_t *c;
    const uint32_t *x, *y;               /* the point                       */
    scalar_t s;
    uint32_t by[WORDS_MAX];              /* random, or 1                    */
    uint32_t rx[WORDS_MAX], ry[WORDS_MAX];
    const tiku_crypto_progress_t *progress;
} times_t;

static int times_job(const tiku_crypto_pk_t *m, void *arg)
{
    times_t *t = arg;
    const tiku_crypto_curve_t *c = t->c;
    int rc = TIKU_CRYPTO_OK;

    open_field(m, c, 1u);
    m->load(X, t->x);
    m->load(Y, t->y);
    RUN(m, on_curve);
    if (!m->zero(T0)) {
        rc = TIKU_CRYPTO_ERR_PARAM;
    } else {
        load_point(m, t->x, t->y, t->by);
        make_table(m, TABLE0);
        multiply(m, c, &t->s, 1u, t->progress);
        m->run(c->invert, c->steps);
        RUN(m, scale);
        m->store(t->rx, X);
        m->store(t->ry, Y);
        /* A result off the curve is a fault, and may tell of the scalar. */
        RUN(m, on_curve);
        if (!m->zero(T0)) {
            rc = TIKU_CRYPTO_ERR_ENGINE;
        }
    }
    return m->close() != 0 ? TIKU_CRYPTO_ERR_ENGINE : rc;
}

/** @brief (@p t rx, ry) = @p k (@p x, @p y); G for a NULL @p x.  @p k is
 *         from 1 to the order less 1. */
static int secret_times(times_t *t, const tiku_crypto_curve_t *c,
                        const uint32_t *k, const uint32_t *x,
                        const uint32_t *y,
                        const tiku_crypto_progress_t *progress)
{
    int rc;

    t->c = c;
    t->x = x != NULL ? x : c->x;
    t->y = x != NULL ? y : c->y;
    t->progress = progress;
    make_odd(&t->s, k, c);
    tiku_crypto_pk_blind(t->by, c->p, c->words);
    rc = tiku_crypto_pk_do(times_job, t);
    tiku_crypto_sw_wipe(&t->s, sizeof t->s);
    tiku_crypto_sw_wipe(t->by, sizeof t->by);
    return rc;
}

/** @brief One signature to check. */
typedef struct {
    const tiku_crypto_curve_t *c;
    uint32_t x[WORDS_MAX], y[WORDS_MAX]; /* the public key                  */
    uint32_t e[WORDS_MAX], r[WORDS_MAX], s[WORDS_MAX];
} verify_t;

static int verify_job(const tiku_crypto_pk_t *m, void *arg)
{
    static const tiku_crypto_pk_step_t shares[] = {
        MUL(U0, U0, T0), MUL(U1, U1, T0)
    };
    static const tiku_crypto_pk_step_t compare[] = {
        MUL(U1, U1, Z), SUB(U1, U1, X)
    };
    const verify_t *v = arg;
    const tiku_crypto_curve_t *c = v->c;
    uint32_t u[WORDS_MAX];
    scalar_t s[2];
    int rc = TIKU_CRYPTO_ERR_AUTH;

    /* u1 = e / s and u2 = r / s modulo the order. */
    m->open(c->n, c->words, TIKU_CRYPTO_PK_NAMED + 15u, c->work);
    m->load(Z, v->s);
    m->load(U0, v->e);
    m->load(U1, v->r);
    invert_order(m, c);
    RUN(m, shares);
    m->store(u, U0);
    make_odd(&s[0], u, c);
    m->store(u, U1);
    make_odd(&s[1], u, c);
    if (m->close() != 0) {
        return TIKU_CRYPTO_ERR_ENGINE;
    }

    open_field(m, c, 2u);
    m->load(X, v->x);
    m->load(Y, v->y);
    RUN(m, on_curve);
    if (m->zero(T0)) {
        load_point(m, c->x, c->y, NULL);
        make_table(m, TABLE0);
        load_point(m, v->x, v->y, NULL);
        make_table(m, TABLE0 + TABLE);
        multiply(m, c, s, 2u, NULL);
        /* The sum's x, X / Z, is r modulo the order: r itself, or r plus the
         * order where that is still below the prime. */
        if (!m->zero(Z)) {
            m->load(U1, v->r);
            RUN(m, compare);
            if (m->zero(U1)) {
                rc = TIKU_CRYPTO_OK;
            } else {
                tiku_crypto_pk_minus(u, c->p, c->n, c->words, 0u);
                if (tiku_crypto_pk_minus(s[0].k, v->r, u, c->words, 0u)) {
                    /* r < p - n: r + n = r - (0 - n) */
                    memset(u, 0, sizeof u);
                    tiku_crypto_pk_minus(u, u, c->n, c->words, 0u);
                    tiku_crypto_pk_minus(u, v->r, u, c->words, 0u);
                    m->load(U1, u);
                    RUN(m, compare);
                    rc = m->zero(U1) ? TIKU_CRYPTO_OK : rc;
                }
            }
        }
    }
    return m->close() != 0 ? TIKU_CRYPTO_ERR_ENGINE : rc;
}

/** @brief The second half of a signature: s = (e + r d) / k. */
typedef struct {
    const tiku_crypto_curve_t *c;
    const uint32_t *e, *d, *k, *r;
    uint32_t s[WORDS_MAX];
} finish_t;

static int finish_job(const tiku_crypto_pk_t *m, void *arg)
{
    static const tiku_crypto_pk_step_t sum[] = {
        MUL(U1, U1, U0), ADD(U1, U1, T5), MUL(U1, U1, T0)
    };
    static const tiku_crypto_pk_step_t check[] = {
        MUL(T4, T4, U0), ADD(T4, T4, T5), MUL(T3, U1, Z), SUB(T4, T4, T3)
    };
    finish_t *f = arg;
    const tiku_crypto_curve_t *c = f->c;
    int wrong;

    m->open(c->n, c->words, TIKU_CRYPTO_PK_NAMED + 15u, c->work);
    m->load(Z, f->k);
    m->load(U0, f->d);
    m->load(U1, f->r);
    m->load(T5, f->e);
    invert_order(m, c);
    RUN(m, sum);
    m->store(f->s, U1);
    /* s k is e + r d worked out again: a faulty s tells of the key. */
    m->load(U0, f->d);
    m->load(T4, f->r);
    RUN(m, check);
    wrong = !m->zero(T4);
    return m->close() != 0 || wrong ? TIKU_CRYPTO_ERR_ENGINE : TIKU_CRYPTO_OK;
}

/*---------------------------------------------------------------------------*/
/* NONCES (RFC 6979)                                                         */
/*---------------------------------------------------------------------------*/

/** @brief The generator of section 3.2, for one signature. */
typedef struct {
    tiku_crypto_hash_alg_t alg;
    size_t  size;
    uint8_t k[4u * WORDS_MAX], v[4u * WORDS_MAX];
} nonces_t;

/** @brief K = HMAC(K, V, @p sep and the four parts), then V = HMAC(K, V). */
static void nonces_mix(nonces_t *g, uint8_t sep, const uint8_t *priv,
                       const uint8_t *h1, const uint8_t *extra,
                       size_t extra_len)
{
    tiku_crypto_hmac_t h;

    (void)tiku_crypto_hmac_init(&h, g->alg, g->k, g->size);
    (void)tiku_crypto_hmac_update(&h, g->v, g->size);
    (void)tiku_crypto_hmac_update(&h, &sep, 1u);
    if (priv != NULL) {
        (void)tiku_crypto_hmac_update(&h, priv, g->size);
        (void)tiku_crypto_hmac_update(&h, h1, g->size);
        (void)tiku_crypto_hmac_update(&h, extra, extra_len);
    }
    (void)tiku_crypto_hmac_final(&h, g->k);
    (void)tiku_crypto_hmac(g->alg, g->k, g->size, g->v, g->size, g->v);
}

/** @brief The next candidate. */
static void nonces_next(nonces_t *g, int again, uint8_t *out)
{
    if (again) {
        nonces_mix(g, 0u, NULL, NULL, NULL, 0u);
    }
    (void)tiku_crypto_hmac(g->alg, g->k, g->size, g->v, g->size, g->v);
    memcpy(out, g->v, g->size);
}

/*---------------------------------------------------------------------------*/
/* INTERFACE                                                                 */
/*---------------------------------------------------------------------------*/

size_t tiku_crypto_curve_size(const tiku_crypto_curve_t *c)
{
    return 4u * c->words;
}

void tiku_crypto_ec_reduce(const tiku_crypto_curve_t *c, const uint8_t *seed,
                           uint8_t *priv)
{
    uint32_t d[WORDS_MAX];

    tiku_crypto_pk_words(d, c->words, seed, 4u * c->words);
    reduce_once(d, c->n, c->words);
    tiku_crypto_pk_bytes(priv, 4u * c->words, d);
    tiku_crypto_sw_wipe(d, sizeof d);
}

/** @brief @p x and @p y from the @p pub of a caller.  @return 1 when both are
 *         below the prime */
static int load_public(uint32_t *x, uint32_t *y, const tiku_crypto_curve_t *c,
                       const uint8_t *pub)
{
    uint32_t spare[WORDS_MAX];
    size_t size = 4u * c->words;

    tiku_crypto_pk_words(x, c->words, pub, size);
    tiku_crypto_pk_words(y, c->words, pub + size, size);
    return tiku_crypto_pk_minus(spare, x, c->p, c->words, 0u) != 0u &&
           tiku_crypto_pk_minus(spare, y, c->p, c->words, 0u) != 0u;
}

int tiku_crypto_ecdsa_verify(const tiku_crypto_curve_t *c, const uint8_t *pub,
                             const uint8_t *hash, size_t hash_len,
                             const uint8_t *sig)
{
    verify_t v;
    size_t size;

    if (c == NULL || pub == NULL || (hash == NULL && hash_len != 0u) ||
        sig == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    size = 4u * c->words;
    v.c = c;
    from_hash(v.e, c, hash, hash_len);
    tiku_crypto_pk_words(v.r, c->words, sig, size);
    tiku_crypto_pk_words(v.s, c->words, sig + size, size);
    if (!load_public(v.x, v.y, c, pub) || !in_range(v.r, c->n, c->words) ||
        !in_range(v.s, c->n, c->words)) {
        return TIKU_CRYPTO_ERR_AUTH;
    }
    return tiku_crypto_pk_do(verify_job, &v);
}

int tiku_crypto_ec_public_progress(const tiku_crypto_curve_t *c,
                                   const uint8_t *priv, uint8_t *pub,
                                   const tiku_crypto_progress_t *progress)
{
    uint32_t k[WORDS_MAX];
    times_t t;
    int rc = TIKU_CRYPTO_ERR_PARAM;

    if (c == NULL || priv == NULL || pub == NULL) {
        return rc;
    }
    tiku_crypto_pk_words(k, c->words, priv, 4u * c->words);
    if (in_range(k, c->n, c->words)) {
        rc = secret_times(&t, c, k, NULL, NULL, progress);
        if (rc == TIKU_CRYPTO_OK) {
            tiku_crypto_pk_bytes(pub, 4u * c->words, t.rx);
            tiku_crypto_pk_bytes(pub + 4u * c->words, 4u * c->words, t.ry);
        }
    }
    tiku_crypto_sw_wipe(k, sizeof k);
    return rc;
}

int tiku_crypto_ec_public(const tiku_crypto_curve_t *c, const uint8_t *priv,
                          uint8_t *pub)
{
    return tiku_crypto_ec_public_progress(c, priv, pub, NULL);
}

int tiku_crypto_ecdh_progress(const tiku_crypto_curve_t *c,
                              const uint8_t *priv, const uint8_t *peer,
                              uint8_t *secret,
                              const tiku_crypto_progress_t *progress)
{
    uint32_t k[WORDS_MAX], x[WORDS_MAX], y[WORDS_MAX];
    times_t t;
    int rc = TIKU_CRYPTO_ERR_PARAM;

    if (c == NULL || priv == NULL || peer == NULL || secret == NULL) {
        return rc;
    }
    tiku_crypto_pk_words(k, c->words, priv, 4u * c->words);
    if (in_range(k, c->n, c->words) && load_public(x, y, c, peer)) {
        rc = secret_times(&t, c, k, x, y, progress);
        if (rc == TIKU_CRYPTO_OK) {
            tiku_crypto_pk_bytes(secret, 4u * c->words, t.rx);
        }
        tiku_crypto_sw_wipe(&t, sizeof t);
    }
    tiku_crypto_sw_wipe(k, sizeof k);
    return rc;
}

int tiku_crypto_ecdh(const tiku_crypto_curve_t *c, const uint8_t *priv,
                     const uint8_t *peer, uint8_t *secret)
{
    return tiku_crypto_ecdh_progress(c, priv, peer, secret, NULL);
}

int tiku_crypto_ecdsa_sign_nonce(const tiku_crypto_curve_t *c,
                                 const uint8_t *priv, const uint8_t *hash,
                                 size_t hash_len, tiku_crypto_nonce_fn nonce,
                                 void *ctx, uint8_t *sig)
{
    uint32_t d[WORDS_MAX], e[WORDS_MAX], k[WORDS_MAX];
    uint8_t h1[4u * WORDS_MAX], kb[4u * WORDS_MAX];
    times_t t;
    finish_t f;
    int rc = TIKU_CRYPTO_ERR_PARAM, tries;
    size_t size;

    if (c == NULL || priv == NULL || (hash == NULL && hash_len != 0u) ||
        nonce == NULL || sig == NULL) {
        return rc;
    }
    size = 4u * c->words;
    tiku_crypto_pk_words(d, c->words, priv, size);
    from_hash(e, c, hash, hash_len);
    tiku_crypto_pk_bytes(h1, size, e);
    for (tries = 0; in_range(d, c->n, c->words) && tries < 64; tries++) {
        nonce(ctx, h1, tries != 0, kb);
        tiku_crypto_pk_words(k, c->words, kb, size);
        rc = TIKU_CRYPTO_ERR_ENGINE;     /* what 64 bad nonces are */
        if (!in_range(k, c->n, c->words)) {
            continue;
        }
        rc = secret_times(&t, c, k, NULL, NULL, NULL);
        if (rc != TIKU_CRYPTO_OK) {
            break;
        }
        reduce_once(t.rx, c->n, c->words);
        f = (finish_t){ c, e, d, k, t.rx, { 0u } };
        rc = tiku_crypto_pk_do(finish_job, &f);
        if (rc != TIKU_CRYPTO_OK) {
            break;
        }
        if (in_range(t.rx, c->n, c->words) && in_range(f.s, c->n, c->words)) {
            tiku_crypto_pk_bytes(sig, size, t.rx);
            tiku_crypto_pk_bytes(sig + size, size, f.s);
            break;
        }
        rc = TIKU_CRYPTO_ERR_ENGINE;
    }
    tiku_crypto_sw_wipe(d, sizeof d);
    tiku_crypto_sw_wipe(k, sizeof k);
    tiku_crypto_sw_wipe(kb, sizeof kb);
    tiku_crypto_sw_wipe(&t, sizeof t);
    return rc;
}

/** @brief A tiku_crypto_nonce_fn over nonces_t. */
static void rfc6979(void *ctx, const uint8_t *h1, int again, uint8_t *k)
{
    (void)h1;
    nonces_next(ctx, again, k);
}

int tiku_crypto_ecdsa_sign_extra(const tiku_crypto_curve_t *c,
                                 const uint8_t *priv, const uint8_t *hash,
                                 size_t hash_len, const uint8_t *extra,
                                 size_t extra_len, uint8_t *sig)
{
    uint32_t e[WORDS_MAX];
    uint8_t h1[4u * WORDS_MAX], sep;
    nonces_t g;
    int rc;

    if (c == NULL || priv == NULL || (hash == NULL && hash_len != 0u) ||
        (extra == NULL && extra_len != 0u) || sig == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    g.alg = (tiku_crypto_hash_alg_t)c->hash;
    g.size = 4u * c->words;
    memset(g.v, 1, sizeof g.v);
    memset(g.k, 0, sizeof g.k);
    from_hash(e, c, hash, hash_len);
    tiku_crypto_pk_bytes(h1, g.size, e);
    for (sep = 0u; sep < 2u; sep++) {
        nonces_mix(&g, sep, priv, h1, extra, extra_len);
    }
    rc = tiku_crypto_ecdsa_sign_nonce(c, priv, hash, hash_len, rfc6979, &g,
                                      sig);
    tiku_crypto_sw_wipe(&g, sizeof g);
    return rc;
}
