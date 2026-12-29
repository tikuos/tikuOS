/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_arch.c - Apollo510 CryptoCell-312: power, DMA, hash, AES and
 * ChaCha20.
 *
 * Register sequence: TrustedFirmware tf-psa-crypto-drivers, vendor/arm/cc3xx
 * (BSD-3-Clause), and the power order of AmbiqSuite's am_hal_pwrctrl.c.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_crypto_arch.h"
#include "tiku_cpu_freq_boot_arch.h"      /* tiku_cpu_ambiq_dcache_clean() */
#include "tiku_device_select.h"
#include <hal/tiku_cpu.h>                 /* tiku_atomic_enter(), _exit() */
#include <kernel/cpu/tiku_watchdog.h>
#include <kernel/crypto/sw/tiku_crypto_sw.h>   /* CMAC's last block, wipe */
#include <string.h>
#include "apollo510.h"

#if defined(TIKU_THREADS_ENABLE) && TIKU_THREADS_ENABLE
#include <kernel/threads/tiku_thread.h>
static tiku_thread_lock_t cc_power_lock;
#define CC_POWER_LOCK()    tiku_thread_lock(&cc_power_lock)
#define CC_POWER_UNLOCK()  ((void)tiku_thread_unlock(&cc_power_lock))
#else
#define CC_POWER_LOCK()    ((void)0)
#define CC_POWER_UNLOCK()  ((void)0)
#endif

/* CryptoCell register access and the address its DMA uses for a pointer; a
 * host model defines the three to its own. */
#ifndef CC_WR
#define CC_WR(reg, v)  (CRYPTO->reg = (v))
#define CC_RD(reg)     (CRYPTO->reg)
#define CC_BUS(p)      ((uintptr_t)(p))
#endif

/*---------------------------------------------------------------------------*/
/* POWER                                                                     */
/*---------------------------------------------------------------------------*/

/* Bounds on the waits below.  The key manager settles in about 65 us with
 * the OTP powered; a 64 KB transfer takes under 2 ms. */
#define CC_POWER_SPIN   100000ul
#define CC_DMA_SPIN     1000000ul

/** @brief CHIPREV revision byte of silicon B0. */
#define CC_CHIPREV_B0   0x21u

static volatile uint8_t cc_holders;
static uint8_t  cc_ready;           /* the engines answered at power-up */
static uint8_t  cc_dirty;           /* what operations left behind      */
#define CC_DIRTY_HASH  1u           /* a chaining value                 */
#define CC_DIRTY_AES   2u           /* keys, counters and MAC state     */
#define CC_DIRTY_CHACHA 4u          /* a key                            */
static uint32_t cc_ups;

/** @brief Set or clear bits of DEVPWREN, which other drivers also write. */
static void cc_devpwr(uint32_t mask, int on)
{
    tiku_atomic_enter();
    if (on) {
        PWRCTRL->DEVPWREN |= mask;
    } else {
        PWRCTRL->DEVPWREN &= ~mask;
    }
    tiku_atomic_exit();
}

/** @brief Wait for DEVPWRSTATUS to show @p mask.  @return 0, or -1 */
static int cc_wait_powered(uint32_t mask)
{
    uint32_t n;

    for (n = 0u; n < CC_POWER_SPIN; n++) {
        if ((PWRCTRL->DEVPWRSTATUS & mask) != 0u) {
            return 0;
        }
    }
    return -1;
}

/**
 * @brief Power the CryptoCell and wait until its engines run.
 *
 * The engines start no transfer before the block's key manager is idle,
 * which takes 65 us when it can read the OTP and 11 ms when it cannot.
 * Silicon B0 needs the OTP on for as long as the CryptoCell is.
 */
static int cc_power_up(void)
{
    const uint32_t otp = PWRCTRL_DEVPWREN_PWRENOTP_Msk;
    const uint32_t cc = PWRCTRL_DEVPWREN_PWRENCRYPTO_Msk;
    int otp_was_on = (PWRCTRL->DEVPWREN & otp) != 0u;
    int rc;
    uint32_t n;

    cc_devpwr(otp, 1);
    rc = cc_wait_powered(otp);
    cc_devpwr(cc, 1);
    rc |= cc_wait_powered(cc);
    for (n = 0u; rc == 0 && CC_RD(NVMISIDLE) == 0u; n++) {
        if (n >= CC_POWER_SPIN) {
            rc = -1;
        }
    }
    if (!otp_was_on && (MCUCTRL->CHIPREV & 0xFFu) != CC_CHIPREV_B0) {
        cc_devpwr(otp, 0);
    }
    cc_ups++;
    return rc;
}

/**
 * @brief Power the CryptoCell down, in the AmbiqSuite order: wait for the
 *        block to go idle, set HOSTPOWERDOWN, wait for CRYPTOPWRDOWREADY,
 *        then clear PWRENCRYPTO.
 *
 * A powered CryptoCell adds about 0.4 mA to the idle current.  When
 * CRYPTOPWRDOWREADY does not rise within CC_POWER_SPIN polls the domain
 * stays on.
 */
static void cc_power_down(void)
{
    uint32_t n;

    for (n = 0u; n < CC_POWER_SPIN && (CC_RD(HOSTCCISIDLE) & 1u) == 0u; n++) {
    }
    CC_WR(HOSTPOWERDOWN, 1u);
    for (n = 0u; n < CC_POWER_SPIN; n++) {
        if (MCUCTRL->MRAMCRYPTOPWRCTRL_b.CRYPTOPWRDOWREADY != 0u) {
            cc_devpwr(PWRCTRL_DEVPWREN_PWRENCRYPTO_Msk, 0);
            if ((MCUCTRL->CHIPREV & 0xFFu) == CC_CHIPREV_B0) {
                cc_devpwr(PWRCTRL_DEVPWREN_PWRENOTP_Msk, 0);
            }
            return;
        }
    }
}

int tiku_crypto_arch_hold(void)
{
    int rc;

    CC_POWER_LOCK();
    if (cc_holders == 0u) {
        cc_ready = (cc_power_up() == 0) ? 1u : 0u;
    }
    cc_holders++;
    rc = cc_ready ? 0 : -1;
    CC_POWER_UNLOCK();
    return rc;
}

/**
 * @brief Overwrite the keys and chaining values an operation left behind.
 *
 * A power-down loses them; an engine another holder keeps on would not.
 */
static void cc_wipe(void)
{
    if ((cc_dirty & CC_DIRTY_HASH) != 0u) {
        CC_WR(HASHCLKENABLE, 1u);
        CC_WR(HASHH7, 0u);     CC_WR(HASHH6, 0u);
        CC_WR(HASHH5, 0u);     CC_WR(HASHH4, 0u);
        CC_WR(HASHH3, 0u);     CC_WR(HASHH2, 0u);
        CC_WR(HASHH1, 0u);     CC_WR(HASHH0, 0u);
        CC_WR(HASHCLKENABLE, 0u);
    }
    if ((cc_dirty & CC_DIRTY_AES) != 0u) {
        CC_WR(AESCLKENABLE, 1u);
        CC_WR(HASHCLKENABLE, 1u);
        CC_WR(AESKEY00, 0u);   CC_WR(AESKEY01, 0u);
        CC_WR(AESKEY02, 0u);   CC_WR(AESKEY03, 0u);
        CC_WR(AESKEY04, 0u);   CC_WR(AESKEY05, 0u);
        CC_WR(AESKEY06, 0u);   CC_WR(AESKEY07, 0u);
        CC_WR(AESKEY10, 0u);   CC_WR(AESKEY11, 0u);
        CC_WR(AESKEY12, 0u);   CC_WR(AESKEY13, 0u);
        CC_WR(AESKEY14, 0u);   CC_WR(AESKEY15, 0u);
        CC_WR(AESKEY16, 0u);   CC_WR(AESKEY17, 0u);
        CC_WR(AESIV00, 0u);    CC_WR(AESIV01, 0u);
        CC_WR(AESIV02, 0u);    CC_WR(AESIV03, 0u);
        CC_WR(AESIV10, 0u);    CC_WR(AESIV11, 0u);
        CC_WR(AESIV12, 0u);    CC_WR(AESIV13, 0u);
        CC_WR(GHASHSUBKEY00, 0u); CC_WR(GHASHSUBKEY01, 0u);
        CC_WR(GHASHSUBKEY02, 0u); CC_WR(GHASHSUBKEY03, 0u);
        CC_WR(GHASHIV00, 0u);  CC_WR(GHASHIV01, 0u);
        CC_WR(GHASHIV02, 0u);  CC_WR(GHASHIV03, 0u);
        CC_WR(HASHCLKENABLE, 0u);
        CC_WR(AESCLKENABLE, 0u);
    }
    if ((cc_dirty & CC_DIRTY_CHACHA) != 0u) {
        CC_WR(CHACHACLKENABLE, 1u);
        CC_WR(CHACHAKEY0, 0u); CC_WR(CHACHAKEY1, 0u);
        CC_WR(CHACHAKEY2, 0u); CC_WR(CHACHAKEY3, 0u);
        CC_WR(CHACHAKEY4, 0u); CC_WR(CHACHAKEY5, 0u);
        CC_WR(CHACHAKEY6, 0u); CC_WR(CHACHAKEY7, 0u);
        CC_WR(CHACHACLKENABLE, 0u);
    }
}

void tiku_crypto_arch_release(void)
{
    CC_POWER_LOCK();
    if (cc_holders != 0u && --cc_holders == 0u) {
        cc_power_down();
    } else if (cc_dirty) {
        cc_wipe();
    }
    cc_dirty = 0u;
    CC_POWER_UNLOCK();
}

/** @brief Power-cycle a CryptoCell whose transfer did not end; the holders
 *         keep their holds. */
static void cc_recover(void)
{
    CC_POWER_LOCK();
    cc_power_down();
    cc_ready = (cc_power_up() == 0) ? 1u : 0u;
    CC_POWER_UNLOCK();
}

unsigned tiku_crypto_arch_holders(void)
{
    return cc_holders;
}

uint32_t tiku_crypto_arch_power_ups(void)
{
    return cc_ups;
}

/*---------------------------------------------------------------------------*/
/* DMA                                                                       */
/*---------------------------------------------------------------------------*/

/* CRYPTOCTL data flows. */
#define CC_FLOW_BYPASS       0x00u
#define CC_FLOW_AES          0x01u
#define CC_FLOW_AES_HASH     0x03u   /* input to the AES and to the hash    */
#define CC_FLOW_HASH         0x07u
#define CC_FLOW_AES_TO_HASH  0x0Au   /* AES output to memory and to the hash */
#define CC_FLOW_CHACHA       0x10u

/* HOSTRGFIRR bits a transfer ends with, and every DMA bit of the clear and
 * mask registers; the mask leaves SYM_DMA_COMPLETED unmasked. */
#define CC_IRR_DONE      CRYPTO_HOSTRGFIRR_SYMDMACOMPLETED_Msk
#define CC_IRR_BUS_ERR   CRYPTO_HOSTRGFIRR_AHBERRINT_Msk
#define CC_ICR_ALL       0xFF0u
#define CC_IMR_DMA       0x7F0u

/* One transfer moves less than 64 KB.  A transfer from MRAM is shorter: it
 * runs with interrupts masked, 14 us at a time.  Each is a multiple of the
 * hash and the AES block. */
#define CC_DMA_MAX       0xFFC0u
#define CC_DMA_MRAM      512u
#define CC_BOUNCE        512u

#define CC_MRAM_START    0x00400000ul
#define CC_MRAM_SIZE     0x00400000ul

static uint8_t cc_bounce_in[CC_BOUNCE] __attribute__((aligned(32)));
static uint8_t cc_bounce_out[CC_BOUNCE] __attribute__((aligned(32)));

/** @brief True when [@p a, @p a + @p n) lies in the @p size bytes at @p base. */
static int cc_within(uintptr_t a, size_t n, uintptr_t base, uintptr_t size)
{
    return a >= base && a - base < size && n <= size - (a - base);
}

/**
 * @brief Run one transfer of @p n bytes from bus address @p in through the
 *        selected flow, to @p out unless that is 0, and wait for its end.
 * @return 0, or -1 on a DMA error
 */
static int cc_dma(uintptr_t in, uintptr_t out, size_t n)
{
    uint32_t irr = 0u, i;

    CC_WR(HOSTRGFICR, CC_ICR_ALL);
    __DSB();
    if (out != 0u) {
        CC_WR(DSTLLIWORD0, (uint32_t)out);
        CC_WR(DSTLLIWORD1, (uint32_t)n);
    }
    CC_WR(SRCLLIWORD0, (uint32_t)in);
    CC_WR(SRCLLIWORD1, (uint32_t)n);          /* starts the transfer */
    for (i = 0u; i < CC_DMA_SPIN; i++) {
        irr = CC_RD(HOSTRGFIRR);
        if ((irr & (CC_IRR_DONE | CC_IRR_BUS_ERR)) != 0u) {
            break;
        }
    }
    CC_WR(HOSTRGFICR, CC_ICR_ALL);
    return ((irr & CC_IRR_DONE) != 0u && (irr & CC_IRR_BUS_ERR) == 0u) ? 0 : -1;
}

/**
 * @brief Pass @p len bytes at @p in through the selected flow, writing as many
 *        to @p out unless that is NULL; @p out may be @p in.
 *
 * The engine reports no error for an address nothing answers, so input from
 * memory other than the DTCM, the shared SRAM and the MRAM goes through a
 * buffer in the DTCM, and so does output to anywhere but the DTCM.
 *
 * @return 0, or -1 on a DMA error
 */
static int cc_pass(const uint8_t *in, uint8_t *out, size_t len)
{
    uintptr_t a, b;
    size_t n;
    int rc = 0, masked;

    for (; len != 0u && rc == 0; len -= n, in += n) {
        a = CC_BUS(in);
        n = len < CC_DMA_MAX ? len : CC_DMA_MAX;
        masked = 0;
        b = 0u;
        if (out != NULL) {
            b = CC_BUS(out);
            if (!cc_within(b, n, TIKU_DEVICE_RAM_START, TIKU_DEVICE_RAM_SIZE)) {
                b = CC_BUS(cc_bounce_out);
                n = n < CC_BOUNCE ? n : CC_BOUNCE;
            }
        }
        if (cc_within(a, n, CC_MRAM_START, CC_MRAM_SIZE)) {
            /* An MRAM write during a burst read corrupts the data read
             * (erratum ERR043): with interrupts masked no other thread
             * starts one. */
            n = n < CC_DMA_MRAM ? n : CC_DMA_MRAM;
            masked = 1;
        } else if (cc_within(a, n, TIKU_DEVICE_RAM2_START, TIKU_DEVICE_RAM2_SIZE)) {
            /* The data cache may hold newer bytes than the shared SRAM. */
            tiku_cpu_ambiq_dcache_clean(in, (unsigned long)n);
        } else if (!cc_within(a, n, TIKU_DEVICE_RAM_START, TIKU_DEVICE_RAM_SIZE)) {
            n = n < CC_BOUNCE ? n : CC_BOUNCE;
            memcpy(cc_bounce_in, in, n);
            a = CC_BUS(cc_bounce_in);
        }
        /* The AES pads a transfer that ends inside a block by this count. */
        CC_WR(AESREMAININGBYTES, (uint32_t)n);
        if (masked) {
            tiku_atomic_enter();
            rc = cc_dma(a, b, n);
            tiku_atomic_exit();
        } else {
            rc = cc_dma(a, b, n);
        }
        if (out != NULL) {
            if (b == CC_BUS(cc_bounce_out)) {
                memcpy(out, cc_bounce_out, n);
            }
            out += n;
        }
        tiku_watchdog_kick();
    }
    return rc;
}

/** @brief Hold the engine and set up what every flow uses.  @return 0, or -1
 *         with the hold still to be given back by cc_end() */
static int cc_begin(void)
{
    int rc = tiku_crypto_arch_hold();

    if (rc == 0) {
        CC_WR(DMACLKENABLE, 1u);
        CC_WR(HOSTRGFENDIAN, 0u);
        CC_WR(HOSTRGFIMR, CC_IMR_DMA);
    }
    return rc;
}

/** @brief Idle the engine after an operation that returned @p rc and left
 *         @p dirty behind, restarting it after an error, and give the hold
 *         back.  @return @p rc */
static int cc_end(int rc, uint8_t dirty)
{
    if (cc_ready) {
        CC_WR(CRYPTOCTL, CC_FLOW_BYPASS);
        CC_WR(HASHCLKENABLE, 0u);
        CC_WR(AESCLKENABLE, 0u);
        CC_WR(CHACHACLKENABLE, 0u);
        CC_WR(DMACLKENABLE, 0u);
        cc_dirty |= dirty;
        if (rc != 0) {
            cc_recover();
        }
    }
    tiku_crypto_arch_release();
    return rc;
}

/** @brief Wait for a busy flag to clear.  @return 0, or -1 */
#define CC_WAIT_CLEAR(reg, rc) do {                                         \
    uint32_t n_;                                                            \
    for (n_ = 0u; (rc) == 0 && CC_RD(reg) != 0u; n_++) {                    \
        if (n_ >= CC_DMA_SPIN) { (rc) = -1; }                               \
    }                                                                       \
} while (0)

/*---------------------------------------------------------------------------*/
/* HASH                                                                      */
/*---------------------------------------------------------------------------*/

/* HASHCONTROL algorithm values. */
#define CC_HASH_SHA1     1u
#define CC_HASH_SHA256   2u

/** @brief Select the hash engine and load the chaining value; the engine
 *         takes H0 last. */
static void cc_hash_load(uint32_t control, const uint32_t s[8])
{
    CC_WR(HASHCLKENABLE, 1u);
    CC_WR(CRYPTOCTL, CC_FLOW_HASH);
    CC_WR(HASHSELAESMAC, 0u);
    CC_WR(HASHPADEN, 1u);
    CC_WR(AUTOHWPADDING, 0u);          /* kernel/crypto pads the message */
    CC_WR(HASHCONTROL, control);
    CC_WR(HASHCURLEN0, 0u);
    CC_WR(HASHCURLEN1, 0u);
    if (control == CC_HASH_SHA256) {
        CC_WR(HASHH7, s[7]);
        CC_WR(HASHH6, s[6]);
        CC_WR(HASHH5, s[5]);
    }
    CC_WR(HASHH4, s[4]);
    CC_WR(HASHH3, s[3]);
    CC_WR(HASHH2, s[2]);
    CC_WR(HASHH1, s[1]);
    CC_WR(HASHH0, s[0]);
}

/** @brief Read the chaining value back into @p s. */
static void cc_hash_store(uint32_t control, uint32_t s[8])
{
    s[0] = CC_RD(HASHH0);
    s[1] = CC_RD(HASHH1);
    s[2] = CC_RD(HASHH2);
    s[3] = CC_RD(HASHH3);
    s[4] = CC_RD(HASHH4);
    if (control == CC_HASH_SHA256) {
        s[5] = CC_RD(HASHH5);
        s[6] = CC_RD(HASHH6);
        s[7] = CC_RD(HASHH7);
    }
}

int tiku_crypto_arch_hash_blocks(tiku_crypto_arch_hash_t alg,
                                 uint32_t state[8], const void *data,
                                 size_t blocks)
{
    uint32_t control;
    int rc;

    if (blocks == 0u) {
        return 0;
    }
    control = (alg == TIKU_CRYPTO_ARCH_SHA1) ? CC_HASH_SHA1 : CC_HASH_SHA256;
    rc = cc_begin();
    if (rc == 0) {
        cc_hash_load(control, state);
        rc = cc_pass(data, NULL, blocks * TIKU_CRYPTO_ARCH_HASH_BLOCK);
        CC_WAIT_CLEAR(HASHBUSY, rc);
        if (rc == 0) {
            cc_hash_store(control, state);
        }
    }
    return cc_end(rc, CC_DIRTY_HASH);
}

/*---------------------------------------------------------------------------*/
/* AES                                                                       */
/*---------------------------------------------------------------------------*/

/* AESCONTROL: decrypt, the mode and key length of stage 0, the same of the
 * second stage a tunnel runs, and the tunnel's own switches. */
#define CC_AES_DECRYPT       CRYPTO_AESCONTROL_DECKEY0_Msk
#define CC_AES_GCTR          CRYPTO_AESCONTROL_MODE0ISCBCCTS_Msk /* 32-bit counter */
#define CC_AES_MODE0(m)      ((uint32_t)(m) << CRYPTO_AESCONTROL_MODEKEY0_Pos)
#define CC_AES_MODE1(m)      ((uint32_t)(m) << CRYPTO_AESCONTROL_MODEKEY1_Pos)
#define CC_AES_SIZE0(len)    (((uint32_t)(len) / 8u - 2u) << CRYPTO_AESCONTROL_NKKEY0_Pos)
#define CC_AES_SIZE1(len)    (((uint32_t)(len) / 8u - 2u) << CRYPTO_AESCONTROL_NKKEY1_Pos)
#define CC_AES_TUNNEL        CRYPTO_AESCONTROL_AESTUNNELISON_Msk
#define CC_AES_TUNNEL_SEAL   (CRYPTO_AESCONTROL_AESTUNB1USESPADDEDDATAIN_Msk | \
                              CRYPTO_AESCONTROL_AESTUNNEL0ENCRYPT_Msk |        \
                              CRYPTO_AESCONTROL_AESOUTPUTMIDTUNNELDATA_Msk)
#define CC_AES_TUNNEL_OPEN   (CRYPTO_AESCONTROL_AESOUTPUTMIDTUNNELDATA_Msk |   \
                              CRYPTO_AESCONTROL_AESTUNNELB1PADEN_Msk)
#define CC_MODE_ECB          0u
#define CC_MODE_CBC          1u
#define CC_MODE_CTR          2u
#define CC_MODE_CBC_MAC      3u

/** @brief The little-endian word at @p p, the order the AES registers use. */
static uint32_t cc_word(const uint8_t *p)
{
    uint32_t w;

    memcpy(&w, p, sizeof w);
    return w;
}

/** @brief Load the @p len-byte key of stage 0. */
static void cc_aes_key0(const uint8_t *key, size_t len)
{
    CC_WR(AESKEY00, cc_word(key));
    CC_WR(AESKEY01, cc_word(key + 4));
    CC_WR(AESKEY02, cc_word(key + 8));
    CC_WR(AESKEY03, cc_word(key + 12));
    if (len > 16u) {
        CC_WR(AESKEY04, cc_word(key + 16));
        CC_WR(AESKEY05, cc_word(key + 20));
    }
    if (len > 24u) {
        CC_WR(AESKEY06, cc_word(key + 24));
        CC_WR(AESKEY07, cc_word(key + 28));
    }
}

/** @brief Load the @p len-byte key of the tunnel's second stage. */
static void cc_aes_key1(const uint8_t *key, size_t len)
{
    CC_WR(AESKEY10, cc_word(key));
    CC_WR(AESKEY11, cc_word(key + 4));
    CC_WR(AESKEY12, cc_word(key + 8));
    CC_WR(AESKEY13, cc_word(key + 12));
    if (len > 16u) {
        CC_WR(AESKEY14, cc_word(key + 16));
        CC_WR(AESKEY15, cc_word(key + 20));
    }
    if (len > 24u) {
        CC_WR(AESKEY16, cc_word(key + 24));
        CC_WR(AESKEY17, cc_word(key + 28));
    }
}

static void cc_aes_ctr(const uint8_t c[16])
{
    CC_WR(AESCTR00, cc_word(c));
    CC_WR(AESCTR01, cc_word(c + 4));
    CC_WR(AESCTR02, cc_word(c + 8));
    CC_WR(AESCTR03, cc_word(c + 12));
}

static void cc_aes_iv(const uint8_t v[16])
{
    CC_WR(AESIV00, cc_word(v));
    CC_WR(AESIV01, cc_word(v + 4));
    CC_WR(AESIV02, cc_word(v + 8));
    CC_WR(AESIV03, cc_word(v + 12));
}

int tiku_crypto_arch_cipher(tiku_crypto_arch_cipher_t alg, int decrypt,
                            const uint8_t *key, size_t key_len,
                            uint8_t iv[16], const void *in, void *out,
                            size_t len)
{
    static const uint8_t mode[] = {
        [TIKU_CRYPTO_ARCH_ECB] = CC_MODE_ECB,
        [TIKU_CRYPTO_ARCH_CBC] = CC_MODE_CBC,
        [TIKU_CRYPTO_ARCH_CTR] = CC_MODE_CTR
    };
    uint32_t w[4];
    int rc;

    if (len == 0u) {
        return 0;
    }
    rc = cc_begin();
    if (rc == 0) {
        CC_WR(AESCLKENABLE, 1u);
        CC_WR(CRYPTOCTL, CC_FLOW_AES);
        /* The counter mode encrypts the counter in both directions. */
        CC_WR(AESCONTROL, CC_AES_MODE0(mode[alg]) | CC_AES_SIZE0(key_len) |
                              (decrypt && alg != TIKU_CRYPTO_ARCH_CTR
                                   ? CC_AES_DECRYPT : 0u));
        cc_aes_key0(key, key_len);
        if (alg == TIKU_CRYPTO_ARCH_CBC) {
            cc_aes_iv(iv);
        } else if (alg == TIKU_CRYPTO_ARCH_CTR) {
            cc_aes_ctr(iv);
        }
        rc = cc_pass(in, out, len);
        CC_WAIT_CLEAR(AESBUSY, rc);
        if (rc == 0 && alg == TIKU_CRYPTO_ARCH_CBC) {
            w[0] = CC_RD(AESIV00);
            w[1] = CC_RD(AESIV01);
            w[2] = CC_RD(AESIV02);
            w[3] = CC_RD(AESIV03);
            memcpy(iv, w, sizeof w);
        } else if (rc == 0 && alg == TIKU_CRYPTO_ARCH_CTR) {
            w[0] = CC_RD(AESCTR00);
            w[1] = CC_RD(AESCTR01);
            w[2] = CC_RD(AESCTR02);
            w[3] = CC_RD(AESCTR03);
            memcpy(iv, w, sizeof w);
        }
    }
    return cc_end(rc, CC_DIRTY_AES);
}

/** @brief Feed @p len bytes to the selected flow, the last block padded with
 *         zeros.  @return 0, or -1 on a DMA error */
static int cc_pass_padded(const uint8_t *in, size_t len)
{
    size_t whole = len & ~(size_t)15u;
    uint8_t last[16];
    int rc = cc_pass(in, NULL, whole);

    if (rc == 0 && len != whole) {
        memset(last, 0, sizeof last);
        memcpy(last, in + whole, len - whole);
        rc = cc_pass(last, NULL, sizeof last);
    }
    return rc;
}

int tiku_crypto_arch_gcm(int decrypt, const uint8_t *key, size_t key_len,
                         const uint8_t j0[16], const uint8_t lengths[16],
                         const void *aad, size_t aad_len, const void *in,
                         void *out, size_t len, uint8_t tag[16])
{
    static const uint8_t zero[16];
    uint8_t block[16], next[16];
    uint32_t w[4];
    int rc = cc_begin();

    if (rc == 0) {
        CC_WR(AESCLKENABLE, 1u);
        CC_WR(HASHCLKENABLE, 1u);
        CC_WR(AESCONTROL, CC_AES_MODE0(CC_MODE_CTR) | CC_AES_GCTR |
                              CC_AES_SIZE0(key_len));
        cc_aes_key0(key, key_len);

        /* The hash key: the zero block, encrypted. */
        CC_WR(CRYPTOCTL, CC_FLOW_AES);
        cc_aes_ctr(zero);
        rc = cc_pass(zero, block, sizeof block);
        CC_WR(HASHSELAESMAC, CRYPTO_HASHSELAESMAC_GHASHSEL_Msk);
        CC_WR(HASHXORDIN, 0u);
        CC_WR(GHASHSUBKEY00, cc_word(block));
        CC_WR(GHASHSUBKEY01, cc_word(block + 4));
        CC_WR(GHASHSUBKEY02, cc_word(block + 8));
        CC_WR(GHASHSUBKEY03, cc_word(block + 12));
        CC_WR(GHASHINIT, 1u);
        CC_WR(GHASHIV00, 0u);
        CC_WR(GHASHIV01, 0u);
        CC_WR(GHASHIV02, 0u);
        CC_WR(GHASHIV03, 0u);

        if (rc == 0 && aad_len != 0u) {
            CC_WR(CRYPTOCTL, CC_FLOW_HASH);
            rc = cc_pass_padded(aad, aad_len);
            CC_WAIT_CLEAR(GHASHBUSY, rc);
        }
        if (rc == 0 && len != 0u) {
            /* Data starts at the counter after J0, whose last byte is 1. */
            memcpy(next, j0, sizeof next);
            next[15] = 2u;
            cc_aes_ctr(next);
            CC_WR(CRYPTOCTL, decrypt ? CC_FLOW_AES_HASH : CC_FLOW_AES_TO_HASH);
            rc = cc_pass(in, out, len);
            CC_WAIT_CLEAR(AESBUSY, rc);
            CC_WAIT_CLEAR(GHASHBUSY, rc);
        }
        if (rc == 0) {
            CC_WR(CRYPTOCTL, CC_FLOW_HASH);
            rc = cc_pass(lengths, NULL, 16u);
            CC_WAIT_CLEAR(GHASHBUSY, rc);
        }
        if (rc == 0) {
            w[0] = CC_RD(GHASHIV00);
            w[1] = CC_RD(GHASHIV01);
            w[2] = CC_RD(GHASHIV02);
            w[3] = CC_RD(GHASHIV03);
            CC_WR(CRYPTOCTL, CC_FLOW_AES);
            cc_aes_ctr(j0);
            rc = cc_pass((const uint8_t *)w, block, sizeof block);
        }
        if (rc == 0) {
            memcpy(tag, block, sizeof block);
        }
    }
    return cc_end(rc, CC_DIRTY_AES);
}

int tiku_crypto_arch_ccm(int decrypt, const uint8_t *key, size_t key_len,
                         const uint8_t b0[16], const uint8_t a0[16],
                         const uint8_t *first, size_t first_len,
                         const void *aad, size_t aad_len, const void *in,
                         void *out, size_t len, uint8_t tag[16])
{
    static const uint8_t zero[16];
    uint8_t block[16], next[16];
    uint32_t w[4];
    size_t n;
    int rc = cc_begin();

    if (rc == 0) {
        CC_WR(AESCLKENABLE, 1u);
        CC_WR(CRYPTOCTL, CC_FLOW_AES);
        CC_WR(AESCONTROL, CC_AES_MODE0(CC_MODE_CBC_MAC) | CC_AES_SIZE0(key_len));
        cc_aes_key0(key, key_len);
        cc_aes_iv(zero);
        rc = cc_pass(b0, NULL, 16u);
        if (rc == 0 && aad_len != 0u) {
            /* The encoded length shares its block with the first bytes. */
            memset(block, 0, sizeof block);
            memcpy(block, first, first_len);
            n = 16u - first_len < aad_len ? 16u - first_len : aad_len;
            memcpy(block + first_len, aad, n);
            rc = cc_pass(block, NULL, sizeof block);
            if (rc == 0 && aad_len != n) {
                rc = cc_pass_padded((const uint8_t *)aad + n, aad_len - n);
            }
        }
        CC_WAIT_CLEAR(AESBUSY, rc);
        w[0] = CC_RD(AESIV00);
        w[1] = CC_RD(AESIV01);
        w[2] = CC_RD(AESIV02);
        w[3] = CC_RD(AESIV03);

        if (rc == 0 && len != 0u) {
            /* One pass for both: stage 0 runs the counter, stage 1 goes on
             * with the MAC over the plaintext. */
            CC_WR(AESCONTROL, CC_AES_MODE0(CC_MODE_CTR) | CC_AES_SIZE0(key_len) |
                                  CC_AES_MODE1(CC_MODE_CBC_MAC) |
                                  CC_AES_SIZE1(key_len) | CC_AES_TUNNEL |
                                  (decrypt ? CC_AES_TUNNEL_OPEN
                                           : CC_AES_TUNNEL_SEAL));
            cc_aes_key0(key, key_len);
            cc_aes_key1(key, key_len);
            CC_WR(AESIV10, w[0]);
            CC_WR(AESIV11, w[1]);
            CC_WR(AESIV12, w[2]);
            CC_WR(AESIV13, w[3]);
            memcpy(next, a0, sizeof next);
            next[15] = 1u;                         /* A_1: the counter is 0 */
            cc_aes_ctr(next);
            rc = cc_pass(in, out, len);
            CC_WAIT_CLEAR(AESBUSY, rc);
            w[0] = CC_RD(AESIV10);
            w[1] = CC_RD(AESIV11);
            w[2] = CC_RD(AESIV12);
            w[3] = CC_RD(AESIV13);
        }
        if (rc == 0) {
            CC_WR(AESCONTROL, CC_AES_MODE0(CC_MODE_CTR) | CC_AES_SIZE0(key_len));
            cc_aes_key0(key, key_len);
            cc_aes_ctr(a0);
            rc = cc_pass((const uint8_t *)w, block, sizeof block);
        }
        if (rc == 0) {
            memcpy(tag, block, sizeof block);
        }
    }
    return cc_end(rc, CC_DIRTY_AES);
}

int tiku_crypto_arch_cmac(const uint8_t *key, size_t key_len, const void *msg,
                          size_t len, uint8_t tag[16])
{
    static const uint8_t zero[16];
    const uint8_t *p = msg;
    size_t whole = len == 0u ? 0u : (len - 1u) & ~(size_t)15u;
    uint8_t last[16];
    uint32_t w[4];
    int rc = cc_begin();

    if (rc == 0) {
        CC_WR(AESCLKENABLE, 1u);
        CC_WR(CRYPTOCTL, CC_FLOW_AES);
        CC_WR(AESCONTROL, CC_AES_MODE0(CC_MODE_ECB) | CC_AES_SIZE0(key_len));
        cc_aes_key0(key, key_len);
        rc = cc_pass(zero, last, sizeof last);
        CC_WAIT_CLEAR(AESBUSY, rc);
        if (rc == 0) {
            tiku_crypto_sw_cmac_last(last, len == 0u ? zero : p + whole,
                                     len - whole);
            CC_WR(AESCONTROL, CC_AES_MODE0(CC_MODE_CBC_MAC) |
                                  CC_AES_SIZE0(key_len));
            cc_aes_key0(key, key_len);
            cc_aes_iv(zero);
            rc = cc_pass(p, NULL, whole);
        }
        if (rc == 0) {
            rc = cc_pass(last, NULL, sizeof last);
        }
        CC_WAIT_CLEAR(AESBUSY, rc);
        if (rc == 0) {
            w[0] = CC_RD(AESIV00);
            w[1] = CC_RD(AESIV01);
            w[2] = CC_RD(AESIV02);
            w[3] = CC_RD(AESIV03);
            memcpy(tag, w, sizeof w);
        }
        tiku_crypto_sw_wipe(last, sizeof last);
    }
    return cc_end(rc, CC_DIRTY_AES);
}

/*---------------------------------------------------------------------------*/
/* CHACHA20                                                                  */
/*---------------------------------------------------------------------------*/

int tiku_crypto_arch_chacha20(const uint8_t key[32], const uint8_t nonce[12],
                              uint32_t counter, const void *in, void *out,
                              size_t len)
{
    int rc = cc_begin();

    if (rc == 0 && len != 0u) {
        CC_WR(CHACHACLKENABLE, 1u);
        CC_WR(CRYPTOCTL, CC_FLOW_CHACHA);
        CC_WR(CHACHAKEY0, cc_word(key));
        CC_WR(CHACHAKEY1, cc_word(key + 4));
        CC_WR(CHACHAKEY2, cc_word(key + 8));
        CC_WR(CHACHAKEY3, cc_word(key + 12));
        CC_WR(CHACHAKEY4, cc_word(key + 16));
        CC_WR(CHACHAKEY5, cc_word(key + 20));
        CC_WR(CHACHAKEY6, cc_word(key + 24));
        CC_WR(CHACHAKEY7, cc_word(key + 28));
        CC_WR(CHACHABLOCKCNTLSB, counter);
        CC_WR(CHACHABLOCKCNTMSB, cc_word(nonce));
        CC_WR(CHACHAIV0, cc_word(nonce + 4));
        CC_WR(CHACHAIV1, cc_word(nonce + 8));
        /* Last: this write starts the first block from the registers above.
         * Zero in the other bits is a 256-bit key and 20 rounds. */
        CC_WR(CHACHACONTROLREG, CRYPTO_CHACHACONTROLREG_INITFROMHOST_Msk |
                                    CRYPTO_CHACHACONTROLREG_USEIV96BIT_Msk);
        rc = cc_pass(in, out, len);
        CC_WAIT_CLEAR(CHACHABUSY, rc);
    }
    return cc_end(rc, CC_DIRTY_CHACHA);
}
