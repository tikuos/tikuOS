/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_arch.c - Apollo510 CryptoCell-312: power, DMA and hash engine.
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

void tiku_crypto_arch_release(void)
{
    CC_POWER_LOCK();
    if (cc_holders != 0u && --cc_holders == 0u) {
        cc_power_down();
    }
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
#define CC_FLOW_BYPASS   0u
#define CC_FLOW_HASH     7u

/* HOSTRGFIRR bits a transfer ends with, and every DMA bit of the clear and
 * mask registers; the mask leaves SYM_DMA_COMPLETED unmasked. */
#define CC_IRR_DONE      CRYPTO_HOSTRGFIRR_SYMDMACOMPLETED_Msk
#define CC_IRR_BUS_ERR   CRYPTO_HOSTRGFIRR_AHBERRINT_Msk
#define CC_ICR_ALL       0xFF0u
#define CC_IMR_DMA       0x7F0u

/* One transfer moves less than 64 KB.  A transfer from MRAM is shorter: it
 * runs with interrupts masked, 14 us at a time. */
#define CC_DMA_MAX       0xFFC0u
#define CC_DMA_MRAM      512u
#define CC_BOUNCE        512u

#define CC_MRAM_START    0x00400000ul
#define CC_MRAM_SIZE     0x00400000ul

static uint8_t cc_bounce[CC_BOUNCE] __attribute__((aligned(32)));

/** @brief True when [@p a, @p a + @p n) lies in the @p size bytes at @p base. */
static int cc_within(uintptr_t a, size_t n, uintptr_t base, uintptr_t size)
{
    return a >= base && a - base < size && n <= size - (a - base);
}

/** @brief Feed @p n bytes at bus address @p a to the selected engine and
 *         wait for the end of the transfer.  @return 0, or -1 */
static int cc_dma_in(uintptr_t a, size_t n)
{
    uint32_t irr = 0u, i;

    CC_WR(HOSTRGFICR, CC_ICR_ALL);
    __DSB();
    CC_WR(SRCLLIWORD0, (uint32_t)a);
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
 * @brief Feed up to @p left bytes at @p p, a multiple of 64, to the selected
 *        engine; @p moved returns how many went.
 *
 * The engine reports no error for an address nothing answers, so memory other
 * than the DTCM, the shared SRAM and the MRAM goes through cc_bounce.
 *
 * @return 0, or -1 on a DMA error
 */
static int cc_feed(const uint8_t *p, size_t left, size_t *moved)
{
    uintptr_t a = CC_BUS(p);
    size_t n = left < CC_DMA_MAX ? left : CC_DMA_MAX;
    int rc;

    if (cc_within(a, n, TIKU_DEVICE_RAM_START, TIKU_DEVICE_RAM_SIZE)) {
        *moved = n;
        return cc_dma_in(a, n);
    }
    if (cc_within(a, n, TIKU_DEVICE_RAM2_START, TIKU_DEVICE_RAM2_SIZE)) {
        /* The data cache may hold newer bytes than the shared SRAM. */
        tiku_cpu_ambiq_dcache_clean(p, (unsigned long)n);
        *moved = n;
        return cc_dma_in(a, n);
    }
    if (cc_within(a, n, CC_MRAM_START, CC_MRAM_SIZE)) {
        /* An MRAM write during a burst read corrupts the data read (erratum
         * ERR043): with interrupts masked no other thread starts one. */
        n = n < CC_DMA_MRAM ? n : CC_DMA_MRAM;
        *moved = n;
        tiku_atomic_enter();
        rc = cc_dma_in(a, n);
        tiku_atomic_exit();
        return rc;
    }
    n = n < CC_BOUNCE ? n : CC_BOUNCE;
    memcpy(cc_bounce, p, n);
    *moved = n;
    return cc_dma_in(CC_BUS(cc_bounce), n);
}

/*---------------------------------------------------------------------------*/
/* HASH                                                                      */
/*---------------------------------------------------------------------------*/

/* HASHCONTROL algorithm values. */
#define CC_HASH_SHA1     1u
#define CC_HASH_SHA256   2u

/** @brief Write the chaining value; the engine takes H0 last. */
static void cc_hash_state(uint32_t control, const uint32_t s[8])
{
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

/** @brief Select the hash engine and load @p s. */
static void cc_hash_load(uint32_t control, const uint32_t s[8])
{
    CC_WR(DMACLKENABLE, 1u);
    CC_WR(HASHCLKENABLE, 1u);
    CC_WR(HOSTRGFENDIAN, 0u);
    CC_WR(HOSTRGFIMR, CC_IMR_DMA);
    CC_WR(CRYPTOCTL, CC_FLOW_HASH);
    CC_WR(HASHSELAESMAC, 0u);
    CC_WR(HASHPADEN, 1u);
    CC_WR(AUTOHWPADDING, 0u);          /* kernel/crypto pads the message */
    CC_WR(HASHCONTROL, control);
    CC_WR(HASHCURLEN0, 0u);
    CC_WR(HASHCURLEN1, 0u);
    cc_hash_state(control, s);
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
    static const uint32_t zero[8];
    const uint8_t *p = data;
    size_t left = blocks * TIKU_CRYPTO_ARCH_HASH_BLOCK, moved = 0u;
    uint32_t control, i;
    int rc;

    if (blocks == 0u) {
        return 0;
    }
    control = (alg == TIKU_CRYPTO_ARCH_SHA1) ? CC_HASH_SHA1 : CC_HASH_SHA256;
    rc = tiku_crypto_arch_hold();
    if (rc == 0) {
        cc_hash_load(control, state);
        for (; left != 0u && rc == 0; left -= moved, p += moved) {
            rc = cc_feed(p, left, &moved);
            tiku_watchdog_kick();
        }
        for (i = 0u; rc == 0 && CC_RD(HASHBUSY) != 0u; i++) {
            if (i >= CC_DMA_SPIN) {
                rc = -1;
            }
        }
        if (rc == 0) {
            cc_hash_store(control, state);
        }
        /* The chaining value of a keyed hash is secret: none stays in the
         * engine for the next holder. */
        cc_hash_state(control, zero);
        CC_WR(CRYPTOCTL, CC_FLOW_BYPASS);
        CC_WR(HASHCLKENABLE, 0u);
        CC_WR(DMACLKENABLE, 0u);
        if (rc != 0) {
            cc_recover();
        }
    }
    tiku_crypto_arch_release();
    return rc;
}
