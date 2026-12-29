/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_arch.c - the MSP430's AES256 unit, for kernel/crypto.
 *
 * The CPU moves the blocks and waits: a block takes 168, 204 or 234 cycles
 * of MCLK by the length of the key (SLAU367P, table 14-1), and the unit
 * keeps MCLK on by itself.  It has no power switch and no clock gate.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <msp430.h>
#include <hal/tiku_crypto_engine.h>

/** @brief A register's two bytes, at an even address of any buffer. */
typedef uint16_t __attribute__((may_alias)) pair_t;

/** @brief Wait for the unit. */
static void wait_idle(void)
{
    while ((AESASTAT & AESBUSY) != 0u) {
    }
}

/** @brief The two bytes at an odd address. */
static uint16_t odd_pair(const uint8_t *p)
{
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

/** @brief Write the @p n bytes at @p p, an even count, to register @p reg. */
#define PUT(reg, p, n)                                          \
    do {                                                        \
        const uint8_t *p_ = (p), *end_ = p_ + (n);              \
                                                                \
        if (((uintptr_t)p_ & 1u) != 0u) {                       \
            for (; p_ != end_; p_ += 2) {                       \
                (reg) = odd_pair(p_);                           \
            }                                                   \
        } else {                                                \
            for (; p_ != end_; p_ += 2) {                       \
                (reg) = *(const pair_t *)(const void *)p_;      \
            }                                                   \
        }                                                       \
    } while (0)

void tiku_crypto_arch_aes_key(const uint8_t *key, size_t key_len, int decrypt)
{
    uint16_t length = key_len == 16u ? AESKL__128 :
                      key_len == 24u ? AESKL__192 : AESKL__256;

    if (!decrypt) {
        AESACTL0 = length | AESOP_0;
        PUT(AESAKEY, key, key_len);
        return;
    }
    /* The key decryption starts from is the last round's: it is made once
     * and stays, where AESOP_1 would make it again for every block. */
    AESACTL0 = length | AESOP_2;
    PUT(AESAKEY, key, key_len);
    wait_idle();
    AESACTL0 = length | AESOP_3;
    AESASTAT |= AESKEYWR;                /* the key in the unit is valid */
}

void tiku_crypto_arch_aes_block(const uint8_t in[16], uint8_t out[16])
{
    const pair_t *p = (const pair_t *)(const void *)in;
    pair_t *q = (pair_t *)(void *)out;
    uint16_t w;
    uint8_t i;

    /* The last pair written starts the unit.  There is no loop at even
     * addresses: counting would take longer than the copy. */
    if (((uintptr_t)in & 1u) != 0u) {
        PUT(AESADIN, in, 16u);
    } else {
        AESADIN = p[0];
        AESADIN = p[1];
        AESADIN = p[2];
        AESADIN = p[3];
        AESADIN = p[4];
        AESADIN = p[5];
        AESADIN = p[6];
        AESADIN = p[7];
    }
    wait_idle();
    if (((uintptr_t)out & 1u) != 0u) {
        for (i = 0u; i < 16u; i += 2u) {
            w = AESADOUT;
            out[i] = (uint8_t)w;
            out[i + 1u] = (uint8_t)(w >> 8);
        }
    } else {
        q[0] = AESADOUT;
        q[1] = AESADOUT;
        q[2] = AESADOUT;
        q[3] = AESADOUT;
        q[4] = AESADOUT;
        q[5] = AESADOUT;
        q[6] = AESADOUT;
        q[7] = AESADOUT;
    }
}

void tiku_crypto_arch_aes_clear(void)
{
    AESACTL0 = AESSWRST;                 /* the key and the last block */
}
