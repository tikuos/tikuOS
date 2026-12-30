/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_crypto.c - "crypto" command: the crypto service at the prompt.
 *
 * "test" and "bench" run every operation on the engine, when there is one, and
 * then in software.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_cmd_crypto.h"
#include "tiku.h"
#include <shell/tiku_shell_config.h>

#if TIKU_SHELL_CMD_CRYPTO

#include <shell/tiku_shell_cwd.h>
#include <shell/tiku_shell_io.h>
#include "tiku_shell_cmd_util.h"
#include <hal/tiku_crypto_hal.h>
#include <kernel/cpu/tiku_hang.h>
#include <kernel/cpu/tiku_watchdog.h>
#include <kernel/crypto/tiku_crypto.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/timers/tiku_htimer.h>
#include <kernel/vfs/tiku_vfs.h>
#include <string.h>

/* The message of "bench", and the piece of a file "hash" reads at a time.
 * Static: the shell's stack is small. */
#if defined(PLATFORM_MSP430)
#define BUF_LEN  256u
#else
#define BUF_LEN  1024u
#endif
#define TEST_LEN 80u                     /* the message of "test" */

/* 1 adds the public-key operations to "test" and "bench".  They link all of
 * that code: 10 KB of it and as much RAM, in an image that may not use it. */
#ifndef TIKU_SHELL_CRYPTO_PK
#define TIKU_SHELL_CRYPTO_PK  TIKU_CRYPTO_ENGINE
#endif

static uint8_t s_buf[BUF_LEN] __attribute__((aligned(4)));
static uint8_t s_out[96];

/*---------------------------------------------------------------------------*/
/* OPERATIONS                                                                */
/*---------------------------------------------------------------------------*/

/** @brief What a row of the table below calls. */
enum { HASH, HMAC, CIPHER, AEAD, CMAC, PUBLIC, SIGN, VERIFY, ECDH, X25519,
       RSA };

/** @brief One operation, and the first bytes of its result for "test": from
 *         OpenSSL, for the message and the keys prepare() makes. */
typedef struct {
    const char *name;
    uint8_t     kind;
    uint8_t     alg;                     /* in the enumeration of its kind */
    uint8_t     expect[4];
} op_t;

static const op_t ops[] = {
    { "sha1",      HASH,   TIKU_CRYPTO_SHA1,    { 0xde, 0x25, 0xce, 0x79 } },
    { "sha224",    HASH,   TIKU_CRYPTO_SHA224,  { 0xe9, 0xb9, 0xda, 0x4d } },
    { "sha256",    HASH,   TIKU_CRYPTO_SHA256,  { 0xc6, 0xb3, 0x37, 0x7d } },
#if TIKU_CRYPTO_SHA512_ENABLE
    { "sha384",    HASH,   TIKU_CRYPTO_SHA384,  { 0xa6, 0x6f, 0xae, 0x86 } },
    { "sha512",    HASH,   TIKU_CRYPTO_SHA512,  { 0x90, 0xdb, 0xa1, 0x26 } },
#endif
    { "hmac",      HMAC,   TIKU_CRYPTO_SHA256,  { 0x6c, 0xed, 0x71, 0x24 } },
    { "aes-ecb",   CIPHER, TIKU_CRYPTO_AES_ECB, { 0x3f, 0x15, 0xaa, 0xeb } },
    { "aes-cbc",   CIPHER, TIKU_CRYPTO_AES_CBC, { 0x2b, 0xc1, 0xab, 0x55 } },
    { "aes-ctr",   CIPHER, TIKU_CRYPTO_AES_CTR, { 0x75, 0x3a, 0x68, 0xa7 } },
    { "aes-gcm",   AEAD,   TIKU_CRYPTO_AES_GCM, { 0x7d, 0x0e, 0xb5, 0x82 } },
    { "aes-ccm",   AEAD,   TIKU_CRYPTO_AES_CCM, { 0xec, 0x23, 0x1e, 0x50 } },
    { "aes-cmac",  CMAC,   0u,                  { 0x2f, 0x19, 0xc4, 0x4a } },
#if TIKU_CRYPTO_CHACHA_ENABLE
    { "chacha20",  AEAD,   TIKU_CRYPTO_CHACHA20_POLY1305,
                                                { 0x65, 0x8e, 0xde, 0x27 } },
#endif
#if TIKU_SHELL_CRYPTO_PK
    /* A curve's rows follow each other: each uses what the ones above it
     * left.  A signature is a new one every time, so "verify" checks it. */
    { "p256 key",    PUBLIC, 0u,                { 0x51, 0x5c, 0x3d, 0x6e } },
    { "p256 sign",   SIGN,   0u,                { 0u, 0u, 0u, 0u } },
    { "p256 verify", VERIFY, 0u,                { 0u, 0u, 0u, 0u } },
    { "p256 ecdh",   ECDH,   0u,                { 0xb4, 0xf1, 0xfc, 0xce } },
    { "p384 key",    PUBLIC, 1u,                { 0xc7, 0x6f, 0x22, 0x83 } },
    { "p384 sign",   SIGN,   1u,                { 0u, 0u, 0u, 0u } },
    { "p384 verify", VERIFY, 1u,                { 0u, 0u, 0u, 0u } },
    { "p384 ecdh",   ECDH,   1u,                { 0x2e, 0x90, 0x3b, 0xc4 } },
    { "x25519",      X25519, 0u,                { 0x07, 0xa3, 0x7c, 0xbc } },
    { "rsa2048",     RSA,    0u,                { 0u, 0u, 0u, 0u } },
#endif
};
#define OPS  (sizeof ops / sizeof ops[0])

#if TIKU_SHELL_CRYPTO_PK
/* A 2048-bit key with exponent 65537, and its PKCS #1 signature of the test
 * message with SHA-256. */
static const uint8_t rsa_n[256] = {
    0xbe, 0x45, 0x83, 0xd0, 0xc8, 0xaa, 0x37, 0x8d, 0x95, 0x9b, 0x16, 0x77,
    0x8e, 0x7d, 0xbd, 0xee, 0x82, 0x62, 0x2e, 0x05, 0xca, 0x28, 0x33, 0xa2,
    0xa3, 0x8e, 0x58, 0x58, 0x29, 0xbb, 0x8c, 0x01, 0x8a, 0x96, 0xa7, 0x8a,
    0xf6, 0xbb, 0xe1, 0x6a, 0x8f, 0x02, 0x58, 0xef, 0xfc, 0x63, 0x8a, 0x76,
    0x5a, 0xd2, 0x4d, 0xdf, 0xdb, 0xe5, 0x62, 0xae, 0x25, 0xda, 0xc7, 0xcd,
    0x29, 0x68, 0xdc, 0x6a, 0xd2, 0xb6, 0x7e, 0x3c, 0x25, 0x1f, 0xc5, 0xeb,
    0xf1, 0x43, 0x9c, 0xfc, 0x5f, 0xe5, 0xc2, 0x2b, 0xa9, 0xa9, 0x0a, 0xb4,
    0x61, 0xf2, 0x74, 0xd5, 0xb8, 0xa5, 0x59, 0x93, 0xab, 0x6a, 0x83, 0xa1,
    0x23, 0xf2, 0x6e, 0xa1, 0xf5, 0x63, 0xd8, 0x8e, 0x9d, 0xa0, 0xfe, 0xde,
    0xee, 0x9b, 0x74, 0xbf, 0x74, 0x9f, 0xe2, 0x24, 0x91, 0x89, 0xc7, 0x8f,
    0x3c, 0xf5, 0xdc, 0x3c, 0x03, 0xe5, 0xb8, 0xe6, 0xfd, 0xc5, 0xd6, 0x73,
    0xca, 0x89, 0x50, 0x16, 0xd6, 0x69, 0xd5, 0x85, 0xbf, 0x46, 0x41, 0x45,
    0x79, 0x4a, 0x84, 0xfb, 0x66, 0x05, 0xa4, 0xec, 0x2d, 0xee, 0x70, 0x2d,
    0x9a, 0xae, 0xdc, 0x44, 0x6b, 0xb0, 0x70, 0x16, 0x5d, 0x21, 0x60, 0x72,
    0x70, 0x39, 0xc2, 0xf1, 0x5b, 0xe4, 0xd2, 0xdc, 0xa1, 0x51, 0x20, 0x44,
    0x87, 0x8d, 0x4b, 0xd0, 0x11, 0x95, 0x38, 0xf3, 0x4b, 0xfc, 0xc8, 0xcf,
    0x37, 0xfb, 0x50, 0xa3, 0x17, 0xf7, 0xdf, 0xfa, 0x16, 0xd4, 0x8f, 0xc0,
    0x1c, 0xbd, 0xa4, 0xfe, 0x21, 0xfc, 0x86, 0xd0, 0x9c, 0xb6, 0x61, 0xca,
    0x25, 0x5f, 0x0c, 0xc0, 0x83, 0x84, 0xd9, 0x14, 0xd1, 0x7a, 0x8a, 0x76,
    0x6b, 0x70, 0xf7, 0xea, 0x3f, 0x05, 0xa3, 0x1e, 0x92, 0xbc, 0x71, 0xaf,
    0x9d, 0x1d, 0xf7, 0xc7, 0x6b, 0xf5, 0x0d, 0x0c, 0x4e, 0x03, 0xe7, 0x22,
    0x58, 0xf5, 0x16, 0xb7
};
static const uint8_t rsa_sig[256] = {
    0x61, 0x93, 0x5b, 0x1e, 0x0f, 0x2b, 0x65, 0x6a, 0x81, 0x33, 0xa2, 0x44,
    0x5b, 0xdf, 0xee, 0x72, 0xb9, 0x9b, 0x68, 0x19, 0xdd, 0x1f, 0x20, 0x05,
    0x7d, 0x42, 0x89, 0x7e, 0xf8, 0x68, 0x4c, 0x3e, 0x7c, 0x2f, 0x9f, 0x64,
    0x87, 0x94, 0x88, 0xbb, 0x05, 0x74, 0x7e, 0xf4, 0xbe, 0xc1, 0xe9, 0x17,
    0x3b, 0xff, 0x10, 0xc2, 0x5c, 0x7a, 0x5b, 0xd8, 0xb7, 0xa5, 0x42, 0xd3,
    0xa3, 0x08, 0xa4, 0x84, 0x60, 0x90, 0x38, 0xb6, 0x89, 0x77, 0x80, 0xc4,
    0xbd, 0xb7, 0x8b, 0x8c, 0xac, 0xb3, 0x10, 0x73, 0xf7, 0xd5, 0xb2, 0xb1,
    0x7e, 0x03, 0x26, 0x1c, 0xcc, 0xc3, 0xeb, 0x72, 0x3c, 0x8f, 0x4a, 0x3f,
    0xca, 0x8d, 0x12, 0x1d, 0xad, 0xd3, 0xb3, 0xe9, 0x02, 0x70, 0x48, 0x78,
    0x89, 0x6b, 0x1c, 0xdf, 0xd2, 0xc7, 0x23, 0xa9, 0xee, 0x2c, 0x1c, 0x11,
    0x7d, 0xc2, 0x14, 0xe0, 0x5d, 0xfd, 0x86, 0xbd, 0x6d, 0x9f, 0x20, 0xeb,
    0xd7, 0x3c, 0xb2, 0xb6, 0xdd, 0xc4, 0xd7, 0xa4, 0x2f, 0x8b, 0x07, 0x45,
    0x72, 0x6e, 0xa6, 0xe4, 0x34, 0x5a, 0xf9, 0xfc, 0x09, 0x5e, 0xf7, 0xac,
    0x4e, 0xed, 0x60, 0xd1, 0xb7, 0x9e, 0x18, 0xbb, 0xbb, 0x9b, 0x26, 0xb2,
    0x75, 0xd7, 0x5f, 0xe5, 0x9c, 0x93, 0xea, 0xad, 0xf6, 0xa2, 0xd2, 0xd0,
    0x7b, 0x19, 0x7a, 0x9b, 0x72, 0xe3, 0x8a, 0x87, 0x4b, 0x31, 0x27, 0xc9,
    0x08, 0x87, 0x63, 0x36, 0x18, 0x11, 0x51, 0xb1, 0x26, 0xd4, 0x32, 0xcf,
    0x30, 0x25, 0xbe, 0xb7, 0xba, 0x84, 0xc9, 0x9f, 0x07, 0x92, 0xdb, 0x4d,
    0x65, 0x38, 0x5e, 0xe0, 0x30, 0xbd, 0xb0, 0xa0, 0x97, 0xf5, 0x37, 0x5c,
    0x43, 0x78, 0xda, 0x7f, 0xb1, 0xdb, 0x43, 0x2a, 0xb7, 0x5d, 0xd7, 0x92,
    0xca, 0xa5, 0xb0, 0xab, 0xc7, 0xab, 0x1e, 0x3e, 0x4c, 0x25, 0x36, 0x1b,
    0xdd, 0x84, 0x43, 0x10
};

static uint8_t s_hash[32];               /* SHA-256 of the test message */
static uint8_t s_pub[96], s_sig[96];
#endif

/** @brief Fill the message with what the known answers are for. */
static void prepare(void)
{
    size_t i;

    for (i = 0u; i < BUF_LEN; i++) {
        s_buf[i] = (uint8_t)(i * 7u + 3u);
    }
#if TIKU_SHELL_CRYPTO_PK
    (void)tiku_crypto_hash(TIKU_CRYPTO_SHA256, s_buf, TEST_LEN, s_hash);
#endif
}

/** @brief Run @p op over @p len bytes of the message, which a cipher
 *         encrypts in place; the result goes to s_out. */
static int run(const op_t *op, size_t len)
{
    static const uint8_t iv0[16] = {
        0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
        0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0xaf
    };
    uint8_t secret[48], iv[16], i;
    tiku_crypto_key_t key = { secret, 16u };
    tiku_crypto_msg_t m = { iv0, 12u, NULL, 0u, s_buf, s_buf, len };
#if TIKU_SHELL_CRYPTO_PK
    const tiku_crypto_curve_t *c = op->alg != 0u ? &tiku_crypto_p384
                                                 : &tiku_crypto_p256;
    static const uint8_t e[3] = { 1u, 0u, 1u };
    const tiku_crypto_rsa_key_t rsa = { rsa_n, sizeof rsa_n, e, sizeof e };
#endif
    int rc;

    for (i = 0u; i < sizeof secret; i++) {
        secret[i] = (uint8_t)(i + (op->kind >= PUBLIC ? 1u : 0u));
    }
    switch (op->kind) {
    case HASH:
        return tiku_crypto_hash((tiku_crypto_hash_alg_t)op->alg, s_buf, len,
                                s_out);
    case HMAC:
        return tiku_crypto_hmac((tiku_crypto_hash_alg_t)op->alg, secret, 32u,
                                s_buf, len, s_out);
    case CIPHER:
        memcpy(iv, iv0, sizeof iv);
        rc = tiku_crypto_cipher((tiku_crypto_cipher_alg_t)op->alg, 0, &key,
                                iv, s_buf, s_buf, len);
        memcpy(s_out, s_buf + len - 16u, 16u);
        return rc;
    case AEAD:
        key.len = op->alg == TIKU_CRYPTO_CHACHA20_POLY1305 ? 32u : 16u;
        return tiku_crypto_aead_seal((tiku_crypto_aead_alg_t)op->alg, &key,
                                     &m, s_out, 16u);
    case CMAC:
        return tiku_crypto_cmac(&key, s_buf, len, s_out);
#if TIKU_SHELL_CRYPTO_PK
    case PUBLIC:
        rc = tiku_crypto_ec_public(c, secret, s_pub);
        memcpy(s_out, s_pub, 4u);
        return rc;
    case SIGN:
        return tiku_crypto_ecdsa_sign(c, secret, s_hash, sizeof s_hash, s_sig);
    case VERIFY:
        return tiku_crypto_ecdsa_verify(c, s_pub, s_hash, sizeof s_hash,
                                        s_sig);
    case ECDH:
        return tiku_crypto_ecdh(c, secret, s_pub, s_out);
    case X25519:
        return tiku_crypto_x25519(secret, NULL, s_out);
    default:
        return tiku_crypto_rsa_verify(TIKU_CRYPTO_RSA_PKCS1,
                                      TIKU_CRYPTO_SHA256, &rsa, s_hash,
                                      rsa_sig, sizeof rsa_sig);
#else
    default:
        return TIKU_CRYPTO_ERR_PARAM;
#endif
    }
}

/** @brief 1 when @p op gives its known answer after prepare(), and a check
 *         refuses another digest. */
static int right(const op_t *op)
{
    memset(s_out, 0, sizeof s_out);
    if (run(op, TEST_LEN) != TIKU_CRYPTO_OK ||
        memcmp(s_out, op->expect, sizeof op->expect) != 0) {
        return 0;
    }
#if TIKU_SHELL_CRYPTO_PK
    if (op->kind == VERIFY || op->kind == RSA) {
        s_hash[0] ^= 1u;
        return run(op, TEST_LEN) == TIKU_CRYPTO_ERR_AUTH;
    }
#endif
    return 1;
}

/**
 * @brief Hardware-timer counts since the moments @p tick and @p fine.
 *
 * The timer's count may turn over within one operation.  The tick is coarse
 * but says how many turns there were.
 */
static uint32_t since(tiku_clock_time_t tick, tiku_htimer_clock_t fine)
{
    const uint32_t turn = (uint32_t)(tiku_htimer_clock_t)~0u;
    uint32_t rough = (uint32_t)((uint64_t)(tiku_clock_time_t)
                                (tiku_clock_time() - tick) *
                                TIKU_HTIMER_SECOND / TIKU_CLOCK_SECOND);
    uint32_t part = (tiku_htimer_clock_t)(TIKU_HTIMER_NOW() - fine);

    if (turn == 0xFFFFFFFFu) {
        return part;
    }
    return part + (rough - part + turn / 2u) / (turn + 1u) * (turn + 1u);
}

/** @brief Microseconds an @p op takes, in tenths, from a quarter of a second
 *         of them; 0 when it failed. */
static uint32_t tenths(const op_t *op)
{
    tiku_clock_time_t tick = tiku_clock_time();
    tiku_htimer_clock_t fine = TIKU_HTIMER_NOW();
    uint32_t total, n = 0u;

    do {
        if (run(op, BUF_LEN) != TIKU_CRYPTO_OK) {
            return 0u;
        }
        n++;
        tiku_watchdog_kick();
        tiku_hang_checkin();
        total = since(tick, fine);
    } while (total < TIKU_HTIMER_SECOND / 4u);
    return (uint32_t)((uint64_t)total * 10000000u / TIKU_HTIMER_SECOND / n);
}

/*---------------------------------------------------------------------------*/
/* SUBCOMMANDS                                                               */
/*---------------------------------------------------------------------------*/

/** @brief List the algorithms, each with its provider. */
static void list(void)
{
    tiku_crypto_alg_info_t a;
    unsigned i;

    SHELL_PRINTF("engine: %s, mode: %s\n", tiku_crypto_engine_name(),
                 tiku_crypto_mode() == TIKU_CRYPTO_MODE_SW ? "sw" : "auto");
    for (i = 0u; tiku_crypto_alg_info(i, &a) != 0; i++) {
        if (a.from > 1u) {
            SHELL_PRINTF("  %-9s engine from %u bytes\n", a.name,
                         (unsigned)a.from);
        } else {
            SHELL_PRINTF("  %-9s %s\n", a.name,
                         a.from != 0u ? "engine" : "software");
        }
    }
}

/**
 * @brief Test or time every operation, on the engine and in software.
 *
 * The engine is held, so that it takes messages of any length, and the mode
 * is put back at the end.
 */
static void each(int bench)
{
    tiku_crypto_mode_t mode = tiku_crypto_mode();
    tiku_crypto_stats_t before, after;
    unsigned i, bad = 0u, ran = 0u;
    const char *who;
    uint32_t t;
    uint8_t pass, held, ok, lost;

    if (bench) {
        SHELL_PRINTF("microseconds, for %u bytes where there is a message\n",
                     (unsigned)BUF_LEN);
    }
    for (i = 0u; i < OPS; i++) {
        SHELL_PRINTF("  %-12s", ops[i].name);
        for (pass = 0u; pass < 2u; pass++) {
            tiku_crypto_mode_set(pass == 0u ? TIKU_CRYPTO_MODE_AUTO
                                            : TIKU_CRYPTO_MODE_SW);
            held = pass == 0u && tiku_crypto_hold() == TIKU_CRYPTO_OK;
            prepare();
            tiku_crypto_stats(&before);
            t = bench ? tenths(&ops[i]) : 0u;
            ok = bench ? t != 0u : (uint8_t)right(&ops[i]);
            tiku_crypto_stats(&after);
            if (held) {
                tiku_crypto_release();
            }
            /* Software makes up for an engine that fails, so an error is a
             * failure even with the right answer. */
            lost = after.errors != before.errors;
            who = lost || after.engine != before.engine ? "engine"
                                                        : "software";
            /* Software runs both passes where the engine does not have the
             * operation, and is shown once. */
            if (held && !lost && after.engine == before.engine) {
                continue;
            }
            ran++;
            if (!ok || lost) {
                bad++;
                SHELL_PRINTF("  %s FAILED", who);
            } else if (bench) {
                SHELL_PRINTF("  %s %lu.%lu", who, (unsigned long)(t / 10u),
                             (unsigned long)(t % 10u));
            } else {
                SHELL_PRINTF("  %s ok", who);
            }
            if (!held) {
                break;                   /* no engine to compare with */
            }
        }
        SHELL_PRINTF("\n");
        tiku_watchdog_kick();
        tiku_hang_checkin();
    }
    tiku_crypto_mode_set(mode);
    memset(s_out, 0, sizeof s_out);
    SHELL_PRINTF("crypto: %u of %u passed\n", ran - bad, ran);
}

/** @brief Print the digest of the file or node at @p path. */
static void hash_path(tiku_crypto_hash_alg_t alg, const char *path)
{
    char at[TIKU_SHELL_CWD_SIZE];
    tiku_crypto_hash_t h;
    uint32_t off = 0u, total = 0u;
    int n, held;
    size_t i;

    tiku_shell_cwd_resolve(path, at, sizeof at);
    (void)tiku_crypto_hash_init(&h, alg);
    held = tiku_crypto_hold() == TIKU_CRYPTO_OK;
    do {
        n = tiku_vfs_read_at(at, off, (char *)s_buf, sizeof s_buf, &total);
        if (n > 0) {
            (void)tiku_crypto_hash_update(&h, s_buf, (size_t)n);
            off += (uint32_t)n;
        }
        tiku_watchdog_kick();
        tiku_hang_checkin();
    } while (n > 0 && off < total);
    if (held) {
        tiku_crypto_release();
    }
    (void)tiku_crypto_hash_final(&h, s_out);
    if (n < 0 || off < total) {
        SHELL_PRINTF("crypto: cannot read '%s' (%s)\n", at,
                     n < 0 ? tiku_vfs_strerror(n) : "it ended early");
        return;
    }
    for (i = 0u; i < tiku_crypto_hash_size(alg); i++) {
        SHELL_PRINTF("%02x", s_out[i]);
    }
    SHELL_PRINTF("  %s\n", at);
}

void tiku_shell_cmd_crypto(uint8_t argc, const char *argv[])
{
    tiku_crypto_hash_alg_t alg = TIKU_CRYPTO_SHA256;
    unsigned i;

    if (argc < 2u) {
        list();
        return;
    }
    if (argc == 2u && tiku_cmd_streq(argv[1], "test")) {
        each(0);
        return;
    }
    if (argc == 2u && tiku_cmd_streq(argv[1], "bench")) {
        each(1);
        return;
    }
    if (tiku_cmd_streq(argv[1], "hash") && argc == 3u) {
        hash_path(alg, argv[2]);
        return;
    }
    if (tiku_cmd_streq(argv[1], "hash") && argc == 4u) {
        for (i = 0u; i < OPS && ops[i].kind == HASH; i++) {
            if (tiku_cmd_streq(argv[2], ops[i].name)) {
                hash_path((tiku_crypto_hash_alg_t)ops[i].alg, argv[3]);
                return;
            }
        }
        SHELL_PRINTF("crypto: no hash '%s'\n", argv[2]);
        return;
    }
    SHELL_PRINTF("Usage: crypto [test | bench | hash [alg] <path>]\n");
}

#endif /* TIKU_SHELL_CMD_CRYPTO */
