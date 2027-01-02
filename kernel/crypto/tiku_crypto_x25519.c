/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_x25519.c - X25519 key agreement (RFC 7748).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku_crypto_internal.h"
#include "sw/tiku_crypto_sw.h"          /* tiku_crypto_sw_wipe() */
#include <string.h>

#define WORDS  8u

/* Registers: the ladder's two points, scratch, and constants. */
enum { X2 = 0, X3, Z2, Z3, T0 = 6, T1, T2, T3, U = 12, A24, BY, REGS };

#define MUL(d, a, b)   { TIKU_CRYPTO_PK_MUL, d, a, b }
#define SQR(d, a, n)   { TIKU_CRYPTO_PK_SQR, d, a, n }
#define ADD(d, a, b)   { TIKU_CRYPTO_PK_ADD, d, a, b }
#define SUB(d, a, b)   { TIKU_CRYPTO_PK_SUB, d, a, b }
#define COPY(d, a)     { TIKU_CRYPTO_PK_COPY, d, a, 0u }
#define RUN(m, p)      (m)->run((p), sizeof (p) / sizeof (p)[0])

/** @brief One step of the ladder (section 5): the first point doubled, the
 *         two added. */
static const tiku_crypto_pk_step_t ladder[] = {
    ADD(T0, X2, Z2),  SUB(T1, X2, Z2),  ADD(T2, X3, Z3),  SUB(X3, X3, Z3),
    MUL(X3, X3, T0),  MUL(Z3, T2, T1),  ADD(T2, X3, Z3),  SUB(T3, X3, Z3),
    MUL(X3, T2, T2),  MUL(Z3, T3, T3),  MUL(Z3, Z3, U),   MUL(T0, T0, T0),
    MUL(T1, T1, T1),  MUL(X2, T0, T1),  SUB(T2, T0, T1),  MUL(T1, A24, T2),
    ADD(T1, T0, T1),  MUL(Z2, T2, T1)
};

/** @brief X2 = X2 / Z2, by Z2^(p - 2). */
static const tiku_crypto_pk_step_t divide[] = {
    SQR(T0, Z2, 1),   SQR(T1, T0, 2),   MUL(T1, T1, Z2),      /* ^9          */
    MUL(T2, T1, T0),                                          /* T2 = ^11    */
    SQR(T0, T2, 1),   MUL(T1, T0, T1),                        /* 2^5 - 1     */
    SQR(T0, T1, 5),   MUL(T1, T0, T1),                        /* 2^10 - 1    */
    SQR(T0, T1, 10),  MUL(T3, T0, T1),                        /* 2^20 - 1    */
    SQR(T0, T3, 20),  MUL(T0, T0, T3),                        /* 2^40 - 1    */
    SQR(T0, T0, 10),  MUL(T1, T0, T1),                        /* 2^50 - 1    */
    SQR(T0, T1, 50),  MUL(T3, T0, T1),                        /* 2^100 - 1   */
    SQR(T0, T3, 100), MUL(T0, T0, T3),                        /* 2^200 - 1   */
    SQR(T0, T0, 50),  MUL(T0, T0, T1),                        /* 2^250 - 1   */
    SQR(T0, T0, 5),   MUL(T0, T0, T2),                        /* 2^255 - 21  */
    MUL(X2, X2, T0)
};

static const tiku_crypto_pk_step_t blind[] = {
    MUL(X3, U, BY), COPY(Z3, BY), COPY(X2, BY)
};

static const uint32_t prime[WORDS] = {
    0xffffffedu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu,
    0xffffffffu, 0xffffffffu, 0x7fffffffu
};
static uint32_t work[TIKU_CRYPTO_PK_WORK(REGS, WORDS)];

typedef struct {
    uint32_t k[WORDS], u[WORDS], by[WORDS], out[WORDS];
} x25519_t;

static int x25519_job(const tiku_crypto_pk_t *m, void *arg)
{
    static const uint32_t zero[WORDS], a24[WORDS] = { 121665u };
    x25519_t *x = arg;
    uint32_t bit, last = 0u;
    unsigned i;

    m->open(prime, WORDS, REGS, work);
    m->load(U, x->u);
    m->load(A24, a24);
    m->load(BY, x->by);
    m->load(Z2, zero);
    RUN(m, blind);
    for (i = 255u; i-- != 0u; last = bit) {
        bit = x->k[i / 32u] >> (i % 32u) & 1u;
        m->swap(X2, X3, bit ^ last);
        m->swap(Z2, Z3, bit ^ last);
        RUN(m, ladder);
    }
    m->swap(X2, X3, last);
    m->swap(Z2, Z3, last);
    RUN(m, divide);
    m->store(x->out, X2);
    return m->close() != 0 ? TIKU_CRYPTO_ERR_ENGINE : TIKU_CRYPTO_OK;
}

/** @brief The number in the 32 little-endian bytes at @p le. */
static void from_le(uint32_t w[WORDS], const uint8_t *le)
{
    unsigned i;

    memset(w, 0, WORDS * sizeof *w);
    for (i = 0u; i < 32u; i++) {
        w[i / 4u] |= (uint32_t)le[i] << (8u * (i % 4u));
    }
}

int tiku_crypto_x25519(const uint8_t *priv, const uint8_t *peer,
                       uint8_t *secret)
{
    static const uint8_t nine[32] = { 9u };
    uint32_t spare[WORDS], any = 0u, below;
    x25519_t x;
    unsigned i;
    int rc;

    if (priv == NULL || secret == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    from_le(x.k, priv);
    x.k[0] &= ~7u;
    x.k[7] = (x.k[7] & 0x7fffffffu) | 0x40000000u;
    from_le(x.u, peer != NULL ? peer : nine);
    x.u[7] &= 0x7fffffffu;
    /* The standard takes numbers from the prime up too, modulo the prime. */
    below = tiku_crypto_pk_minus(spare, x.u, prime, WORDS, 0u);
    (void)tiku_crypto_pk_minus(x.u, x.u, prime, WORDS, 0u - below);
    tiku_crypto_pk_blind(x.by, prime, WORDS);
    rc = tiku_crypto_pk_do(x25519_job, &x);
    if (rc == TIKU_CRYPTO_OK) {
        for (i = 0u; i < 32u; i++) {
            secret[i] = (uint8_t)(x.out[i / 4u] >> (8u * (i % 4u)));
            any |= secret[i];
        }
        rc = any != 0u ? TIKU_CRYPTO_OK : TIKU_CRYPTO_ERR_PARAM;
    }
    tiku_crypto_sw_wipe(&x, sizeof x);
    return rc;
}
