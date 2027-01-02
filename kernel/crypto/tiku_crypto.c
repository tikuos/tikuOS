/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto.c - hashes and ciphers: the provider of each call, and counts.
 *
 * The chip's engine (hal/tiku_crypto_engine.h) and the software (sw/) take
 * the same blocks and formed counters; padding, nonces and tag checks are
 * here.  An engine that fails a known answer at its first use stays unused.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto.h"
#include "tiku_crypto_internal.h"
#include "sw/tiku_crypto_sw.h"
#include <hal/tiku_crypto_hal.h>
#include <string.h>

/*---------------------------------------------------------------------------*/
/* STATE                                                                     */
/*---------------------------------------------------------------------------*/

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <hal/tiku_cpu.h>
#define COUNT_ENTER()  tiku_atomic_enter()
#define COUNT_EXIT()   tiku_atomic_exit()
#else
#define COUNT_ENTER()  ((void)0)
#define COUNT_EXIT()   ((void)0)
#endif

static volatile uint8_t s_mode;                /* tiku_crypto_mode_t */
static uint32_t s_software_ops;
#if TIKU_CRYPTO_AES_UNIT
static uint32_t s_unit_ops;                    /* those with AES */
#define AES_OPS  (&s_unit_ops)
#else
#define AES_OPS  (&s_software_ops)
#endif

/** @brief Add one to a count any thread may be adding to. */
static void count(uint32_t *n)
{
    COUNT_ENTER();
    (*n)++;
    COUNT_EXIT();
}

tiku_crypto_mode_t tiku_crypto_mode(void)
{
    return (tiku_crypto_mode_t)s_mode;
}

void tiku_crypto_mode_set(tiku_crypto_mode_t mode)
{
    s_mode = (uint8_t)mode;
}

/*---------------------------------------------------------------------------*/
/* MESSAGES                                                                  */
/*---------------------------------------------------------------------------*/

/** @brief Store @p v big-endian in the @p n bytes at @p p. */
static void store_be(uint8_t *p, uint64_t v, size_t n)
{
    while (n-- != 0u) {
        p[n] = (uint8_t)v;
        v >>= 8;
    }
}

/** @brief Store @p v big-endian at @p p. */
static void store_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

#if TIKU_CRYPTO_CHACHA_ENABLE
/** @brief Store @p v little-endian in eight bytes at @p p. */
static void store_le64(uint8_t *p, uint64_t v)
{
    uint8_t i;

    for (i = 0u; i < 8u; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}
#endif

/** @brief What a provider needs of a message besides its bytes. */
typedef struct {
    uint8_t first[16];               /**< GCM's length block; CCM's B0      */
    uint8_t ctr[16];                 /**< GCM's J0; CCM's A0                */
    uint8_t enc[6];                  /**< CCM: encoded length of the AAD    */
    uint8_t enc_len;
} aead_form_t;

/**
 * @brief Form the blocks of one message.
 *
 * GCM: J0 is the nonce and a 32-bit 1.  CCM: B0 is the flags, the nonce and
 * the length in the q bytes left; A0 is the flags of q alone, the nonce and
 * a zero counter; additional data starts with its encoded length.
 */
static void aead_form(aead_form_t *f, tiku_crypto_aead_alg_t alg,
                      const tiku_crypto_msg_t *m, size_t tag_len)
{
    size_t q;

    memset(f, 0, sizeof *f);
    if (alg == TIKU_CRYPTO_AES_GCM) {
        memcpy(f->ctr, m->nonce, m->nonce_len);
        f->ctr[15] = 1u;
        store_be(f->first, (uint64_t)m->aad_len * 8u, 8u);
        store_be(f->first + 8, (uint64_t)m->len * 8u, 8u);
        return;
    }
    q = 15u - m->nonce_len;
    f->ctr[0] = (uint8_t)(q - 1u);
    memcpy(f->ctr + 1, m->nonce, m->nonce_len);
    memcpy(f->first, f->ctr, sizeof f->first);
    f->first[0] |= (uint8_t)(((tag_len - 2u) / 2u) << 3 |
                             (m->aad_len != 0u ? 0x40u : 0u));
    store_be(f->first + 16u - q, m->len, q);
    if (m->aad_len < 0xFF00u) {
        store_be(f->enc, m->aad_len, 2u);
        f->enc_len = 2u;
    } else {
        f->enc[0] = 0xFFu;
        f->enc[1] = 0xFEu;
        store_be(f->enc + 2, m->aad_len, 4u);
        f->enc_len = 6u;
    }
}

/* FIPS 180-4 initial values. */
static const uint32_t iv_sha1[8] = {
    0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u
};
static const uint32_t iv_sha224[8] = {
    0xc1059ed8u, 0x367cd507u, 0x3070dd17u, 0xf70e5939u,
    0xffc00b31u, 0x68581511u, 0x64f98fa7u, 0xbefa4fa4u
};
static const uint32_t iv_sha256[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
};

#if TIKU_CRYPTO_SHA512_ENABLE
static const uint64_t iv_sha384[8] = {
    0xcbbb9d5dc1059ed8ull, 0x629a292a367cd507ull, 0x9159015a3070dd17ull,
    0x152fecd8f70e5939ull, 0x67332667ffc00b31ull, 0x8eb44a8768581511ull,
    0xdb0c2e0d64f98fa7ull, 0x47b5481dbefa4fa4ull
};
static const uint64_t iv_sha512[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull,
    0xa54ff53a5f1d36f1ull, 0x510e527fade682d1ull, 0x9b05688c2b3e6c1full,
    0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull
};
#endif

/** @brief The compression function under @p alg, one with 32-bit words. */
static tiku_crypto_arch_hash_t compression(uint8_t alg)
{
    return alg == TIKU_CRYPTO_SHA1 ? TIKU_CRYPTO_ARCH_SHA1
                                   : TIKU_CRYPTO_ARCH_SHA256;
}

/*---------------------------------------------------------------------------*/
/* ENGINE                                                                    */
/*---------------------------------------------------------------------------*/

#if TIKU_CRYPTO_ENGINE

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/threads/tiku_thread.h>
static tiku_thread_lock_t s_lock;
#define ENGINE_LOCK()    tiku_thread_lock(&s_lock)
#define ENGINE_UNLOCK()  ((void)tiku_thread_unlock(&s_lock))
#else
#define ENGINE_LOCK()    ((void)0)
#define ENGINE_UNLOCK()  ((void)0)
#endif

static uint32_t s_engine_ops, s_errors;

/** @brief What the known-answer checks said of the engine. */
enum { ENGINE_UNTRIED = 0, ENGINE_GOOD, ENGINE_BAD };
static volatile uint8_t s_health;

/** @brief Run one message through the engine; @p full gets the tag. */
static int engine_aead(tiku_crypto_aead_alg_t alg, int decrypt,
                       const tiku_crypto_key_t *key,
                       const tiku_crypto_msg_t *m, size_t tag_len,
                       uint8_t full[16])
{
    aead_form_t f;
    int rc;

    aead_form(&f, alg, m, tag_len);
    ENGINE_LOCK();
    if (alg == TIKU_CRYPTO_AES_GCM) {
        rc = tiku_crypto_arch_gcm(decrypt, key->bytes, key->len, f.ctr,
                                  f.first, m->aad, m->aad_len, m->in, m->out,
                                  m->len, full);
    } else {
        rc = tiku_crypto_arch_ccm(decrypt, key->bytes, key->len, f.first,
                                  f.ctr, f.enc, f.enc_len, m->aad, m->aad_len,
                                  m->in, m->out, m->len, full);
    }
    ENGINE_UNLOCK();
    return rc;
}

/** @brief 1 when the engine hashes "abc" to the FIPS 180-4 digests. */
static int hash_check(void)
{
    static const uint32_t sha1_abc[5] = {
        0xa9993e36u, 0x4706816au, 0xba3e2571u, 0x7850c26cu, 0x9cd0d89du
    };
    static const uint32_t sha256_abc[8] = {
        0xba7816bfu, 0x8f01cfeau, 0x414140deu, 0x5dae2223u,
        0xb00361a3u, 0x96177a9cu, 0xb410ff61u, 0xf20015adu
    };
    uint8_t block[TIKU_CRYPTO_ARCH_HASH_BLOCK] = { 'a', 'b', 'c', 0x80u };
    uint32_t s1[8], s2[8];

    block[TIKU_CRYPTO_ARCH_HASH_BLOCK - 1u] = 24u;     /* bits hashed */
    memcpy(s1, iv_sha1, sizeof s1);
    memcpy(s2, iv_sha256, sizeof s2);
    return tiku_crypto_arch_hash_blocks(TIKU_CRYPTO_ARCH_SHA1, s1, block,
                                        1u) == 0 &&
           tiku_crypto_arch_hash_blocks(TIKU_CRYPTO_ARCH_SHA256, s2, block,
                                        1u) == 0 &&
           memcmp(s1, sha1_abc, sizeof sha1_abc) == 0 &&
           memcmp(s2, sha256_abc, sizeof sha256_abc) == 0;
}

/** @brief 1 when the engine seals GCM's second test case (128-bit key) and
 *         SP 800-38C's first example. */
static int aead_check(void)
{
    static const uint8_t gcm_out[32] = {
        0x03, 0x88, 0xda, 0xce, 0x60, 0xb6, 0xa3, 0x92,
        0xf3, 0x28, 0xc2, 0xb9, 0x71, 0xb2, 0xfe, 0x78,
        0xab, 0x6e, 0x47, 0xd4, 0x2c, 0xec, 0x13, 0xbd,
        0xf5, 0x3a, 0x67, 0xb2, 0x12, 0x57, 0xbd, 0xdf
    };
    static const uint8_t ccm_out[8] = {
        0x71, 0x62, 0x01, 0x5b, 0x4d, 0xac, 0x25, 0x5d
    };
    uint8_t bytes[16], nonce[12], aad[8], text[16], full[16];
    tiku_crypto_key_t key = { bytes, sizeof bytes };
    tiku_crypto_msg_t m = { nonce, 12u, NULL, 0u, text, text, 16u };
    uint8_t i;

    memset(bytes, 0, sizeof bytes);
    memset(nonce, 0, sizeof nonce);
    memset(text, 0, sizeof text);
    if (engine_aead(TIKU_CRYPTO_AES_GCM, 0, &key, &m, 16u, full) != 0 ||
        memcmp(text, gcm_out, 16u) != 0 ||
        memcmp(full, gcm_out + 16, 16u) != 0) {
        return 0;
    }
    for (i = 0u; i < 16u; i++) {
        bytes[i] = (uint8_t)(0x40u + i);
        text[i] = (uint8_t)(0x20u + i);
        nonce[i % 12u] = (uint8_t)(0x10u + i % 12u);
        aad[i % 8u] = (uint8_t)(i % 8u);
    }
    m.nonce_len = 7u;
    m.aad = aad;
    m.aad_len = sizeof aad;
    m.len = 4u;
    return engine_aead(TIKU_CRYPTO_AES_CCM, 0, &key, &m, 4u, full) == 0 &&
           memcmp(text, ccm_out, 4u) == 0 &&
           memcmp(full, ccm_out + 4, 4u) == 0;
}

/** @brief 1 when the engine finds a b + a - b to be c modulo 2^127 - 1. */
static int pk_check(void)
{
    static const uint32_t n[4] = {
        0xffffffffu, 0xffffffffu, 0xffffffffu, 0x7fffffffu
    };
    static const uint32_t a[4] = {
        0x89abcdefu, 0x01234567u, 0x76543210u, 0x7edcba98u
    };
    static const uint32_t b[4] = {
        0x0f1e2d3cu, 0x4b5a6978u, 0x8796a5b4u, 0x43d2e1f0u
    };
    static const uint32_t c[4] = {
        0x597eb4fbu, 0xdd46c14du, 0x90d70c30u, 0x76786949u
    };
    static const tiku_crypto_pk_step_t p[] = {
        { TIKU_CRYPTO_PK_MUL, 3u, 0u, 1u }, { TIKU_CRYPTO_PK_ADD, 3u, 3u, 0u },
        { TIKU_CRYPTO_PK_SUB, 3u, 3u, 1u }, { TIKU_CRYPTO_PK_SUB, 3u, 3u, 2u }
    };
    const tiku_crypto_pk_t *m = &tiku_crypto_arch_pk;
    int right;

    m->open(n, 4u, 4u, NULL);
    m->load(0u, a);
    m->load(1u, b);
    m->load(2u, c);
    m->run(p, sizeof p / sizeof p[0]);
    right = m->zero(3u);
    return m->close() == 0 && right;
}

/** @brief 1 when the mode allows the engine and it passed its checks, which
 *         the first call runs. */
static int engine_usable(void)
{
    if (s_mode != TIKU_CRYPTO_MODE_AUTO) {
        return 0;
    }
    if (s_health == ENGINE_UNTRIED) {
        ENGINE_LOCK();
        if (s_health == ENGINE_UNTRIED) {
            (void)tiku_crypto_arch_hold();
            if (hash_check() && aead_check() && pk_check()) {
                s_health = ENGINE_GOOD;
            } else {
                s_health = ENGINE_BAD;
                count(&s_errors);
            }
            tiku_crypto_arch_release();
        }
        ENGINE_UNLOCK();
    }
    return s_health == ENGINE_GOOD;
}

/** @brief 1 when an operation whose shortest worthwhile length is @p min
 *         costs less on the engine: it is held, or @p len covers its
 *         power-up. */
static int engine_pays(size_t len, size_t min)
{
    return (tiku_crypto_arch_holders() != 0u || len >= min) &&
           engine_usable();
}

/** @brief Count what the engine made of an operation; one that failed is
 *         checked again before its next use.  @return @p rc */
static int engine_done(int rc)
{
    if (rc != 0) {
        s_health = ENGINE_UNTRIED;
    }
    count(rc == 0 ? &s_engine_ops : &s_errors);
    return rc;
}

int tiku_crypto_hold(void)
{
    if (!engine_usable()) {
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    if (tiku_crypto_arch_hold() != 0) {
        tiku_crypto_arch_release();
        return TIKU_CRYPTO_ERR_UNSUPPORTED;
    }
    return TIKU_CRYPTO_OK;
}

void tiku_crypto_release(void)
{
    tiku_crypto_arch_release();
}

void tiku_crypto_stats(tiku_crypto_stats_t *out)
{
    out->engine = s_engine_ops;
    out->software = s_software_ops;
    out->errors = s_errors;
    out->power_ups = tiku_crypto_arch_power_ups();
    out->holders = tiku_crypto_arch_holders();
}

const char *tiku_crypto_engine_name(void)
{
    return s_health == ENGINE_BAD ? "none" : TIKU_CRYPTO_ARCH_NAME;
}

#else /* !TIKU_CRYPTO_ENGINE */

int tiku_crypto_hold(void)
{
    return TIKU_CRYPTO_ERR_UNSUPPORTED;
}

void tiku_crypto_release(void)
{
}

void tiku_crypto_stats(tiku_crypto_stats_t *out)
{
    memset(out, 0, sizeof *out);
    out->software = s_software_ops;
#if TIKU_CRYPTO_AES_UNIT
    out->engine = s_unit_ops;
#endif
}

const char *tiku_crypto_engine_name(void)
{
#if TIKU_CRYPTO_AES_UNIT
    return TIKU_CRYPTO_ARCH_NAME;
#else
    return "none";
#endif
}

#endif

/*---------------------------------------------------------------------------*/
/* LISTING                                                                   */
/*---------------------------------------------------------------------------*/

#if TIKU_CRYPTO_ENGINE
#define FROM_HASH    TIKU_CRYPTO_ARCH_HASH_MIN
#define FROM_AES     TIKU_CRYPTO_ARCH_AES_MIN
#define FROM_AEAD    TIKU_CRYPTO_ARCH_AEAD_MIN
#define FROM_CMAC    TIKU_CRYPTO_ARCH_CMAC_MIN
#define FROM_CHACHA  TIKU_CRYPTO_ARCH_CHACHA_MIN
#define FROM_PK      1u
#else
#define FROM_HASH    0u
#define FROM_AES     (TIKU_CRYPTO_AES_UNIT ? 1u : 0u)
#define FROM_AEAD    FROM_AES
#define FROM_CMAC    FROM_AES
#define FROM_CHACHA  0u
#define FROM_PK      0u
#endif

int tiku_crypto_alg_info(unsigned index, tiku_crypto_alg_info_t *out)
{
    static const tiku_crypto_alg_info_t algs[] = {
        { "sha1", FROM_HASH }, { "sha224", FROM_HASH }, { "sha256", FROM_HASH },
#if TIKU_CRYPTO_SHA512_ENABLE
        { "sha384", 0u }, { "sha512", 0u },
#endif
        { "aes", FROM_AES }, { "gcm", FROM_AEAD }, { "ccm", FROM_AEAD },
        { "cmac", FROM_CMAC },
#if TIKU_CRYPTO_CHACHA_ENABLE
        { "chacha20", FROM_CHACHA },
#endif
        { "p256", FROM_PK }, { "p384", FROM_PK }, { "x25519", FROM_PK },
        { "rsa", FROM_PK }
    };

    if (index >= sizeof algs / sizeof algs[0]) {
        return 0;
    }
    *out = algs[index];
#if TIKU_CRYPTO_ENGINE
    if (s_mode != TIKU_CRYPTO_MODE_AUTO || s_health == ENGINE_BAD) {
        out->from = 0u;
    }
#endif
    return 1;
}

/*---------------------------------------------------------------------------*/
/* HASH                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Compress @p blocks blocks at @p data into the state of @p h. */
static void hash_blocks(tiku_crypto_hash_t *h, const uint8_t *data,
                        size_t blocks)
{
    tiku_crypto_arch_hash_t alg = compression(h->alg);

#if TIKU_CRYPTO_SHA512_ENABLE
    if (h->alg >= TIKU_CRYPTO_SHA384) {
        tiku_crypto_sw_sha512_blocks(h->state.d, data, blocks);
        count(&s_software_ops);
        return;
    }
#endif
#if TIKU_CRYPTO_ENGINE
    if (engine_pays(blocks * TIKU_CRYPTO_ARCH_HASH_BLOCK,
                    TIKU_CRYPTO_ARCH_HASH_MIN)) {
        int rc;

        ENGINE_LOCK();
        rc = tiku_crypto_arch_hash_blocks(alg, h->state.w, data, blocks);
        ENGINE_UNLOCK();
        if (engine_done(rc) == 0) {
            return;
        }
        /* The state is as it was, and the software goes on from it. */
    }
#endif
    tiku_crypto_sw_hash_blocks(alg, h->state.w, data, blocks);
    count(&s_software_ops);
}

size_t tiku_crypto_hash_size(tiku_crypto_hash_alg_t alg)
{
    switch (alg) {
    case TIKU_CRYPTO_SHA1:   return 20u;
    case TIKU_CRYPTO_SHA224: return 28u;
    case TIKU_CRYPTO_SHA256: return 32u;
#if TIKU_CRYPTO_SHA512_ENABLE
    case TIKU_CRYPTO_SHA384: return 48u;
    case TIKU_CRYPTO_SHA512: return 64u;
#endif
    default:                 return 0u;
    }
}

size_t tiku_crypto_hash_block(tiku_crypto_hash_alg_t alg)
{
    return alg >= TIKU_CRYPTO_SHA384 ? 128u : 64u;
}

int tiku_crypto_hash_init(tiku_crypto_hash_t *h, tiku_crypto_hash_alg_t alg)
{
    if (h == NULL || tiku_crypto_hash_size(alg) == 0u) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
#if TIKU_CRYPTO_SHA512_ENABLE
    if (alg >= TIKU_CRYPTO_SHA384) {
        memcpy(h->state.d, alg == TIKU_CRYPTO_SHA384 ? iv_sha384 : iv_sha512,
               sizeof h->state.d);
    } else
#endif
    {
        memcpy(h->state.w, alg == TIKU_CRYPTO_SHA1 ? iv_sha1 :
                           alg == TIKU_CRYPTO_SHA224 ? iv_sha224 : iv_sha256,
               sizeof h->state.w);
    }
    h->total = 0u;
    h->alg = (uint8_t)alg;
    h->open = 1u;
    return TIKU_CRYPTO_OK;
}

int tiku_crypto_hash_update(tiku_crypto_hash_t *h, const void *msg, size_t len)
{
    const uint8_t *p = msg;
    size_t have, n, block;

    if (h == NULL || (msg == NULL && len != 0u) || h->open != 1u) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    block = tiku_crypto_hash_block((tiku_crypto_hash_alg_t)h->alg);
    have = (size_t)h->total & (block - 1u);
    h->total += len;
    if (have != 0u) {
        n = block - have;
        n = len < n ? len : n;
        memcpy(h->block + have, p, n);
        p += n;
        len -= n;
        if (have + n < block) {
            return TIKU_CRYPTO_OK;
        }
        hash_blocks(h, h->block, 1u);
    }
    n = len / block;
    if (n != 0u) {
        hash_blocks(h, p, n);
        p += n * block;
        len -= n * block;
    }
    if (len != 0u) {
        memcpy(h->block, p, len);
    }
    return TIKU_CRYPTO_OK;
}

int tiku_crypto_hash_final(tiku_crypto_hash_t *h, uint8_t *digest)
{
    size_t have, i, size, block, wide;

    if (h == NULL || digest == NULL || h->open != 1u) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    /* The tail: 0x80, zeros, and the message length in bits, big-endian, in
     * the last eighth of a block. */
    block = tiku_crypto_hash_block((tiku_crypto_hash_alg_t)h->alg);
    wide = block / 8u;
    have = (size_t)h->total & (block - 1u);
    h->block[have++] = 0x80u;
    if (have > block - wide) {
        memset(h->block + have, 0, block - have);
        hash_blocks(h, h->block, 1u);
        have = 0u;
    }
    memset(h->block + have, 0, block - 8u - have);
    store_be(h->block + block - 8u, h->total * 8u, 8u);
    hash_blocks(h, h->block, 1u);
    size = tiku_crypto_hash_size((tiku_crypto_hash_alg_t)h->alg);
    for (i = 0u; i < size; i += 4u) {
#if TIKU_CRYPTO_SHA512_ENABLE
        if (wide == 16u) {
            store_be32(digest + i, (uint32_t)(h->state.d[i / 8u] >>
                                              (32u - 8u * (i % 8u))));
            continue;
        }
#endif
        store_be32(digest + i, h->state.w[i / 4u]);
    }
    tiku_crypto_sw_wipe(h, sizeof *h);
    return TIKU_CRYPTO_OK;
}

int tiku_crypto_hash_hold(tiku_crypto_hash_alg_t alg, size_t len)
{
#if TIKU_CRYPTO_ENGINE
    return alg <= TIKU_CRYPTO_SHA256 &&
           engine_pays(len, TIKU_CRYPTO_ARCH_HASH_MIN) &&
           tiku_crypto_hold() == TIKU_CRYPTO_OK;
#else
    (void)alg;
    (void)len;
    return 0;
#endif
}

int tiku_crypto_hash(tiku_crypto_hash_alg_t alg, const void *msg, size_t len,
                     uint8_t *digest)
{
    tiku_crypto_hash_t h;
    int rc, held;

    if ((msg == NULL && len != 0u) || digest == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    rc = tiku_crypto_hash_init(&h, alg);
    if (rc == TIKU_CRYPTO_OK) {
        /* One power-up for the message and its padding. */
        held = tiku_crypto_hash_hold(alg, len);
        (void)tiku_crypto_hash_update(&h, msg, len);
        rc = tiku_crypto_hash_final(&h, digest);
        if (held) {
            tiku_crypto_release();
        }
    }
    return rc;
}

/*---------------------------------------------------------------------------*/
/* CIPHERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief 1 for a key AES takes. */
static int aes_key_ok(const tiku_crypto_key_t *key)
{
    return key != NULL && key->bytes != NULL &&
           (key->len == 16u || key->len == 24u || key->len == 32u);
}

/** @brief 1 when @p len bytes can go from @p in to @p out: both given, and
 *         the same memory or none in common. */
static int buffers_ok(const void *in, const void *out, size_t len)
{
    uintptr_t a = (uintptr_t)in, b = (uintptr_t)out;

    return len == 0u ||
           (in != NULL && out != NULL &&
            (a == b || (a < b ? b - a : a - b) >= len));
}

int tiku_crypto_cipher(tiku_crypto_cipher_alg_t alg, int decrypt,
                       const tiku_crypto_key_t *key, uint8_t *iv,
                       const void *in, void *out, size_t len)
{
    static const uint8_t mode[] = {
        [TIKU_CRYPTO_AES_ECB] = TIKU_CRYPTO_ARCH_ECB,
        [TIKU_CRYPTO_AES_CBC] = TIKU_CRYPTO_ARCH_CBC,
        [TIKU_CRYPTO_AES_CTR] = TIKU_CRYPTO_ARCH_CTR
    };

    if ((unsigned)alg >= sizeof mode || !aes_key_ok(key) ||
        !buffers_ok(in, out, len) ||
        (iv == NULL && alg != TIKU_CRYPTO_AES_ECB) ||
        (alg != TIKU_CRYPTO_AES_CTR && len % TIKU_CRYPTO_AES_BLOCK != 0u)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
#if TIKU_CRYPTO_ENGINE
    if (engine_pays(len, TIKU_CRYPTO_ARCH_AES_MIN)) {
        int rc;

        ENGINE_LOCK();
        rc = tiku_crypto_arch_cipher((tiku_crypto_arch_cipher_t)mode[alg],
                                     decrypt, key->bytes, key->len, iv, in,
                                     out, len);
        ENGINE_UNLOCK();
        if (engine_done(rc) == 0) {
            return TIKU_CRYPTO_OK;
        }
        if (in == out && len != 0u) {
            /* The input is gone: nothing is left for the software. */
            tiku_crypto_sw_wipe(out, len);
            return TIKU_CRYPTO_ERR_ENGINE;
        }
    }
#endif
    tiku_crypto_sw_cipher((tiku_crypto_arch_cipher_t)mode[alg], decrypt,
                          key->bytes, key->len, iv, in, out, len);
    count(AES_OPS);
    return TIKU_CRYPTO_OK;
}

int tiku_crypto_cmac(const tiku_crypto_key_t *key, const void *msg, size_t len,
                     uint8_t *tag)
{
    if (!aes_key_ok(key) || (msg == NULL && len != 0u) || tag == NULL) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
#if TIKU_CRYPTO_ENGINE
    if (engine_pays(len, TIKU_CRYPTO_ARCH_CMAC_MIN)) {
        int rc;

        ENGINE_LOCK();
        rc = tiku_crypto_arch_cmac(key->bytes, key->len, msg, len, tag);
        ENGINE_UNLOCK();
        if (engine_done(rc) == 0) {
            return TIKU_CRYPTO_OK;
        }
    }
#endif
    tiku_crypto_sw_cmac(key->bytes, key->len, msg, len, tag);
    count(AES_OPS);
    return TIKU_CRYPTO_OK;
}

#if TIKU_CRYPTO_CHACHA_ENABLE
/** @brief ChaCha20 over @p len bytes from block @p counter.  @return 0, or -1
 *         when the engine failed, with @p out undefined */
static int chacha20(const uint8_t *key, const uint8_t *nonce, uint32_t counter,
                    const void *in, void *out, size_t len)
{
#if TIKU_CRYPTO_ENGINE
    if (engine_pays(len, TIKU_CRYPTO_ARCH_CHACHA_MIN)) {
        int rc;

        ENGINE_LOCK();
        rc = tiku_crypto_arch_chacha20(key, nonce, counter, in, out, len);
        ENGINE_UNLOCK();
        return engine_done(rc);
    }
#endif
    tiku_crypto_sw_chacha20(key, nonce, counter, in, out, len);
    count(&s_software_ops);
    return 0;
}

/** @brief ChaCha20-Poly1305 over one message (RFC 8439, 2.8).  @return as
 *         aead_run() */
static int chacha_poly(int decrypt, const tiku_crypto_key_t *key,
                       const tiku_crypto_msg_t *m, uint8_t full[16])
{
    tiku_crypto_sw_poly1305_t poly;
    uint8_t b[32];
    int rc = TIKU_CRYPTO_OK;

    /* The tag's key is the first half of block 0; the data starts at 1. */
    memset(b, 0, sizeof b);
    tiku_crypto_sw_chacha20(key->bytes, m->nonce, 0u, b, b, sizeof b);
    tiku_crypto_sw_poly1305_init(&poly, b);
    tiku_crypto_sw_poly1305_padded(&poly, m->aad, m->aad_len);
    if (decrypt) {
        tiku_crypto_sw_poly1305_padded(&poly, m->in, m->len);
    }
    if (m->len != 0u &&
        chacha20(key->bytes, m->nonce, 1u, m->in, m->out, m->len) != 0) {
        if (m->in == m->out) {
            rc = TIKU_CRYPTO_ERR_ENGINE;
        } else {
            tiku_crypto_sw_chacha20(key->bytes, m->nonce, 1u, m->in, m->out,
                                    m->len);
            count(&s_software_ops);
        }
    }
    if (!decrypt) {
        tiku_crypto_sw_poly1305_padded(&poly, m->out, m->len);
    }
    store_le64(b, m->aad_len);
    store_le64(b + 8, m->len);
    tiku_crypto_sw_poly1305_padded(&poly, b, 16u);
    tiku_crypto_sw_poly1305_final(&poly, full);
    tiku_crypto_sw_wipe(b, sizeof b);
    return rc;
}
#endif

/** @brief Run one message; @p full gets the tag it makes.  @return
 *         TIKU_CRYPTO_OK, or TIKU_CRYPTO_ERR_ENGINE with the input lost */
static int aead_run(tiku_crypto_aead_alg_t alg, int decrypt,
                    const tiku_crypto_key_t *key, const tiku_crypto_msg_t *m,
                    size_t tag_len, uint8_t full[16])
{
    aead_form_t f;

#if TIKU_CRYPTO_CHACHA_ENABLE
    if (alg == TIKU_CRYPTO_CHACHA20_POLY1305) {
        return chacha_poly(decrypt, key, m, full);
    }
#endif
#if TIKU_CRYPTO_ENGINE
    if (engine_pays(m->len + m->aad_len, TIKU_CRYPTO_ARCH_AEAD_MIN)) {
        if (engine_done(engine_aead(alg, decrypt, key, m, tag_len,
                                    full)) == 0) {
            return TIKU_CRYPTO_OK;
        }
        if (m->in == m->out && m->len != 0u) {
            return TIKU_CRYPTO_ERR_ENGINE;
        }
    }
#endif
    aead_form(&f, alg, m, tag_len);
    if (alg == TIKU_CRYPTO_AES_GCM) {
        tiku_crypto_sw_gcm(decrypt, key->bytes, key->len, f.ctr, f.first,
                           m->aad, m->aad_len, m->in, m->out, m->len, full);
    } else {
        tiku_crypto_sw_ccm(decrypt, key->bytes, key->len, f.first, f.ctr,
                           f.enc, f.enc_len, m->aad, m->aad_len, m->in,
                           m->out, m->len, full);
    }
    count(AES_OPS);
    return TIKU_CRYPTO_OK;
}

/** @brief 1 when @p alg takes the lengths of @p m and of its tag. */
static int aead_ok(tiku_crypto_aead_alg_t alg, const tiku_crypto_key_t *key,
                   const tiku_crypto_msg_t *m, const uint8_t *tag,
                   size_t tag_len)
{
    if (!aes_key_ok(key) || m == NULL || m->nonce == NULL || tag == NULL ||
        (m->aad == NULL && m->aad_len != 0u) ||
        !buffers_ok(m->in, m->out, m->len)) {
        return 0;
    }
    if (alg == TIKU_CRYPTO_AES_GCM) {
        return m->nonce_len == 12u && tag_len >= 12u && tag_len <= 16u;
    }
    if (alg == TIKU_CRYPTO_CHACHA20_POLY1305) {
        return TIKU_CRYPTO_CHACHA_ENABLE && key->len == 32u &&
               m->nonce_len == 12u && tag_len == 16u;
    }
    return alg == TIKU_CRYPTO_AES_CCM && m->nonce_len >= 7u &&
           m->nonce_len <= 13u && tag_len >= 4u && tag_len <= 16u &&
           tag_len % 2u == 0u &&
           /* The length must fit the q bytes B0 has for it. */
           (15u - m->nonce_len >= sizeof(size_t) ||
            m->len >> (8u * (15u - m->nonce_len)) == 0u);
}

int tiku_crypto_aead_seal(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, uint8_t *tag,
                          size_t tag_len)
{
    uint8_t full[16];
    int rc;

    if (!aead_ok(alg, key, m, tag, tag_len)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    rc = aead_run(alg, 0, key, m, tag_len, full);
    if (rc == TIKU_CRYPTO_OK) {
        memcpy(tag, full, tag_len);
    } else {
        tiku_crypto_sw_wipe(m->out, m->len);
        tiku_crypto_sw_wipe(tag, tag_len);
    }
    return rc;
}

int tiku_crypto_aead_open(tiku_crypto_aead_alg_t alg,
                          const tiku_crypto_key_t *key,
                          const tiku_crypto_msg_t *m, const uint8_t *tag,
                          size_t tag_len)
{
    uint8_t full[16], differ = 0u;
    size_t i;
    int rc;

    if (!aead_ok(alg, key, m, tag, tag_len)) {
        return TIKU_CRYPTO_ERR_PARAM;
    }
    rc = aead_run(alg, 1, key, m, tag_len, full);
    if (rc == TIKU_CRYPTO_OK) {
        /* Every byte is compared, so the time says nothing of the tag. */
        for (i = 0u; i < tag_len; i++) {
            differ |= (uint8_t)(full[i] ^ tag[i]);
        }
        rc = differ == 0u ? TIKU_CRYPTO_OK : TIKU_CRYPTO_ERR_AUTH;
    }
    if (rc != TIKU_CRYPTO_OK) {
        tiku_crypto_sw_wipe(m->out, m->len);
    }
    tiku_crypto_sw_wipe(full, sizeof full);
    return rc;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC KEY                                                                */
/*---------------------------------------------------------------------------*/

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/threads/tiku_thread.h>
static tiku_thread_lock_t s_pk_lock;
#define PK_LOCK()    tiku_thread_lock(&s_pk_lock)
#define PK_UNLOCK()  ((void)tiku_thread_unlock(&s_pk_lock))
#else
#define PK_LOCK()    ((void)0)
#define PK_UNLOCK()  ((void)0)
#endif

int tiku_crypto_pk_do(int (*job)(const tiku_crypto_pk_t *m, void *arg),
                      void *arg)
{
    int rc = TIKU_CRYPTO_ERR_ENGINE, refused;

    PK_LOCK();
#if TIKU_CRYPTO_ENGINE
    if (tiku_crypto_hold() == TIKU_CRYPTO_OK) {
        ENGINE_LOCK();
        rc = job(&tiku_crypto_arch_pk, arg);
        ENGINE_UNLOCK();
        (void)engine_done(rc == TIKU_CRYPTO_ERR_ENGINE ? -1 : 0);
        tiku_crypto_release();
    }
#endif
    /* A point the engine refuses may be its own mistake, and costs little to
     * look at again. */
    refused = rc == TIKU_CRYPTO_ERR_PARAM;
    if (rc == TIKU_CRYPTO_ERR_ENGINE || refused) {
        rc = job(&tiku_crypto_sw_pk, arg);
        count(&s_software_ops);
#if TIKU_CRYPTO_ENGINE
        if (refused && rc != TIKU_CRYPTO_ERR_PARAM) {
            (void)engine_done(-1);
        }
#endif
    }
    PK_UNLOCK();
    return rc;
}

void tiku_crypto_pk_blind(uint32_t *by, const uint32_t *n, size_t words)
{
    uint32_t any = 0u;
    size_t i;

#if (TIKU_CRYPTO_ENABLE + 0)
    if (tiku_crypto_random(by, words * sizeof *by) == TIKU_CRYPTO_OK) {
        by[words - 1u] &= n[words - 1u] >> 1;            /* below n */
        for (i = 0u; i < words; i++) {
            any |= by[i];
        }
    }
#else
    (void)n;
#endif
    if (any == 0u) {
        for (i = 0u; i < words; i++) {
            by[i] = i == 0u;
        }
    }
}
