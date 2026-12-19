/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_trng_arch.c - Ambiq CryptoCell-312 TRNG driver.
 *
 * A ring oscillator is sampled until 192 whitened bits fill the EHR; a failed
 * health test re-arms.  A collection powers the CRYPTO domain, and on the
 * Apollo510 the read that collected powers it down before it returns.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_trng_arch.h"
#include <kernel/cpu/tiku_watchdog.h>   /* liveness kick during the gather */

#if defined(TIKU_DEVICE_APOLLO510) || defined(TIKU_DEVICE_APOLLO510B)
#include "apollo510.h"
#else
#include "apollo4l.h"          /* apollo4l / apollo4p: register-compatible */
#endif

/*
 * TRNG private configuration.
 *
 * TRNG_ROSC_SEL selects the ring-oscillator length (TRNGCONFIG.RNDSRCSEL,
 * 0..3 = fastest..slowest).  Longer oscillators are better whitened and pass
 * autocorrelation more reliably, at the cost of fill latency.
 *
 * The slowest (3) with 1000-cycle sampling fills slowly enough to stall a
 * TLS handshake.  The von Neumann debiaser and the autocorrelation, CRNGT
 * and VN health tests run at every setting.
 *
 * TRNG_SAMPLE_COUNT is the rng_clk cycle count between bit samples
 * (SAMPLECNT1) -- higher means more decorrelation per bit.
 *
 * TRNG_CACHE_WORDS is the six EHR_DATA registers (192 bits per collection).
 * TRNG_SPIN_LIMIT bounds the wait for EHRVALID; TRNG_MAX_RETRIES bounds the
 * health-test re-arm loop.
 */
#define TRNG_ROSC_SEL        2u          /* RNDSRCSEL: second slowest        */
#define TRNG_SAMPLE_COUNT    500u        /* SAMPLECNT1 rng_clk cycles/sample */
#define TRNG_CACHE_WORDS     6u          /* EHR_DATA[0..5]                   */
#define TRNG_SPIN_LIMIT      4000000ul   /* EHRVALID polls per re-arm        */
#define TRNG_MAX_RETRIES     16u         /* health-test re-arm attempts      */
#define TRNG_PWRDN_SPIN      20000ul     /* idle / ready polls at power-down */

/* RNGISR bits this driver acts on. */
#define RNG_ISR_EHR_VALID    (1ul << 0)
#define RNG_ISR_AUTOCORRERR  (1ul << 1)
#define RNG_ISR_CRNGTERR     (1ul << 2)
#define RNG_ISR_VNERR        (1ul << 3)
#define RNG_ISR_ERRORS \
    (RNG_ISR_AUTOCORRERR | RNG_ISR_CRNGTERR | RNG_ISR_VNERR)

static uint32_t trng_cache[TRNG_CACHE_WORDS]; /**< drained EHR words      */
static uint8_t  trng_have;                    /**< words left in cache    */

void tiku_trng_arch_init(void)
{
    volatile uint32_t spin = 0;

    /* Bring the CryptoCell power domain up when it is off and wait for it to
     * settle. */
    if (PWRCTRL->DEVPWREN_b.PWRENCRYPTO == 0u ||
        PWRCTRL->DEVPWRSTATUS_b.PWRSTCRYPTO == 0u) {
        PWRCTRL->DEVPWREN_b.PWRENCRYPTO = 1u;
        while (PWRCTRL->DEVPWRSTATUS_b.PWRSTCRYPTO == 0u &&
               ++spin < TRNG_SPIN_LIMIT) {
        }
    }
}

/** @brief Fill the cache with one 192-bit EHR block; OK or ERR_TIMEOUT. */
static int trng_collect(void)
{
    unsigned retry;

    for (retry = 0u; retry < TRNG_MAX_RETRIES; retry++) {
        volatile uint32_t spin;
        uint32_t isr;

        /* Re-arm from a clean state. */
        CRYPTO->RNDSOURCEENABLE = 0u;
        CRYPTO->RNGICR          = 0xFFFFFFFFu;   /* clear status      */
        CRYPTO->RNGIMR          = 0xFFFFFFFFu;   /* mask IRQs (poll)  */
        CRYPTO->RNGCLKENABLE    = 1u;
        CRYPTO->RNGSWRESET      = 1u;            /* reset RNG core    */
        CRYPTO->RNGCLKENABLE    = 1u;            /* reset clears it   */
        CRYPTO->TRNGCONFIG      = TRNG_ROSC_SEL; /* ROSC; SOPSEL=TRNG */
        CRYPTO->SAMPLECNT1      = TRNG_SAMPLE_COUNT;
        CRYPTO->RNDSOURCEENABLE = 1u;            /* start sampling    */

        for (spin = 0u; spin < TRNG_SPIN_LIMIT; spin++) {
            /* The gather can block here for seconds.  A watchdog kick every
             * 64Ki spins, which also feeds the hang detector, keeps either
             * from resetting the board mid-gather. */
            if ((spin & 0xFFFFul) == 0ul) {
                tiku_watchdog_kick();
            }
            isr = CRYPTO->RNGISR;
            if (isr & RNG_ISR_EHR_VALID) {
                trng_cache[0] = CRYPTO->EHRDATA0;
                trng_cache[1] = CRYPTO->EHRDATA1;
                trng_cache[2] = CRYPTO->EHRDATA2;
                trng_cache[3] = CRYPTO->EHRDATA3;
                trng_cache[4] = CRYPTO->EHRDATA4;
                trng_cache[5] = CRYPTO->EHRDATA5;
                CRYPTO->RNDSOURCEENABLE = 0u;
                CRYPTO->RNGICR          = 0xFFFFFFFFu;
                trng_have = TRNG_CACHE_WORDS;
                return TIKU_TRNG_OK;
            }
            if (isr & RNG_ISR_ERRORS) {
                break;                            /* health fail: re-arm */
            }
        }
    }
    CRYPTO->RNDSOURCEENABLE = 0u;
    return TIKU_TRNG_ERR_TIMEOUT;
}

#if defined(TIKU_DEVICE_APOLLO510) || defined(TIKU_DEVICE_APOLLO510B)
/**
 * @brief Power the CRYPTO domain down, in the AmbiqSuite order: wait for the
 *        CryptoCell to go idle, set HOSTPOWERDOWN, wait for
 *        CRYPTOPWRDOWREADY, then clear PWRENCRYPTO.
 *
 * A powered CryptoCell adds about 0.5 mA to the Apollo510's idle current.
 * When CRYPTOPWRDOWREADY does not rise within TRNG_PWRDN_SPIN polls the
 * domain stays on.
 */
static void trng_power_down(void)
{
    volatile uint32_t spin = 0;

    while (CRYPTO->HOSTCCISIDLE_b.HOSTCCISIDLE == 0u &&
           ++spin < TRNG_PWRDN_SPIN) {
    }
    CRYPTO->HOSTPOWERDOWN_b.HOSTPOWERDOWN = 1u;
    spin = 0;
    while (MCUCTRL->MRAMCRYPTOPWRCTRL_b.CRYPTOPWRDOWREADY == 0u) {
        if (++spin >= TRNG_PWRDN_SPIN) {
            return;
        }
    }
    PWRCTRL->DEVPWREN_b.PWRENCRYPTO = 0u;
}
#define TRNG_POWER_DOWN() trng_power_down()
#else
/* The Apollo4 keeps the domain on. */
#define TRNG_POWER_DOWN() do { } while (0)
#endif

/**
 * @brief Take the next cached word into @p out, collecting first when the
 *        cache is empty; sets @p collected once a collection has run.
 */
static int trng_word(uint32_t *out, uint8_t *collected)
{
    if (trng_have == 0u) {
        int rc;

        tiku_trng_arch_init();
        *collected = 1u;
        rc = trng_collect();
        if (rc != TIKU_TRNG_OK) {
            return rc;
        }
    }
    *out = trng_cache[--trng_have];
    return TIKU_TRNG_OK;
}

int tiku_trng_arch_read_u32(uint32_t *out)
{
    uint8_t collected = 0u;
    int rc;

    if (out == (uint32_t *)0) {
        return TIKU_TRNG_ERR_INVALID;
    }
    rc = trng_word(out, &collected);
    if (collected) {
        TRNG_POWER_DOWN();
    }
    return rc;
}

int tiku_trng_arch_read_bytes(uint8_t *buf, size_t len)
{
    size_t i = 0u;
    uint8_t collected = 0u;
    int rc = TIKU_TRNG_OK;

    if (buf == (uint8_t *)0 && len != 0u) {
        return TIKU_TRNG_ERR_INVALID;
    }
    while (i < len) {
        uint32_t w;
        unsigned k;

        rc = trng_word(&w, &collected);
        if (rc != TIKU_TRNG_OK) {
            break;
        }
        for (k = 0u; k < 4u && i < len; k++) {
            buf[i++] = (uint8_t)(w >> (8u * k));
        }
    }
    if (collected) {
        TRNG_POWER_DOWN();
    }
    return rc;
}
