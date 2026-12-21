/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_spi_arch.c - Ambiq SPI master (IOM, bare-metal).
 *
 * With TIKU_SPI_IOM_ENABLE: a blocking full-duplex master on the board's IOM,
 * polled through the FIFOs; chip select is a GPIO the caller drives.  Without
 * it, init and the buffer calls return -1, a byte transfer 0xFF.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_spi_arch.h"

#if defined(TIKU_SPI_IOM_ENABLE)

#include "tiku.h"            /* board pin macros via the device-select router */
#include "apollo510.h"       /* CMSIS register map (IOM / PWRCTRL / GPIO)     */
#include <stddef.h>
#include <string.h>
#if (TIKU_BOARD_SPI_REST + 0)
#include "tiku_cpu_freq_boot_arch.h"   /* tiku_ambiq_deep_rest_add() */
#endif

/**
 * @name The board's IOM instance and its PWRCTRL field names
 * TIKU_BOARD_SPI_IOM_MODULE is 6 on the Blue EVB (the radio) and 4 on the
 * TikuComputer-Apollo (the sensor port and the FRAM).
 * @{
 */
#if TIKU_BOARD_SPI_IOM_MODULE == 6
#define SPI_IOM                 IOM6
#define SPI_PWREN               PWRENIOM6
#define SPI_PWRST               PWRSTIOM6
#elif TIKU_BOARD_SPI_IOM_MODULE == 4
#define SPI_IOM                 IOM4
#define SPI_PWREN               PWRENIOM4
#define SPI_PWRST               PWRSTIOM4
#else
#error "tiku_spi_arch (IOM): TIKU_BOARD_SPI_IOM_MODULE must be 4 or 6"
#endif
/** @} */

/** PADKEY unlock value required before writing any GPIO PINCFG register. */
#define TIKU_GPIO_PADKEY_UNLOCK 0x73u

/** @brief SPI clock in Hz: the board's TIKU_BOARD_SPI_HZ, 16 MHz without it. */
#ifndef TIKU_BOARD_SPI_HZ
#define TIKU_BOARD_SPI_HZ   16000000UL
#endif

/**
 * @brief HFRC tap (FSEL) and the /3 prescaler (DIV3) that give the SPI
 *        clock: 24 MHz is the 24 MHz tap undivided, every other rate a tap
 *        three times the clock.
 */
#if TIKU_BOARD_SPI_HZ == 24000000UL
#define SPI_FSEL            IOM0_CLKCFG_FSEL_HFRC_24MHZ
#define SPI_DIV3            0u
#elif TIKU_BOARD_SPI_HZ == 16000000UL
#define SPI_FSEL            IOM0_CLKCFG_FSEL_HFRC_48MHZ
#define SPI_DIV3            1u
#elif TIKU_BOARD_SPI_HZ == 8000000UL
#define SPI_FSEL            IOM0_CLKCFG_FSEL_HFRC_24MHZ
#define SPI_DIV3            1u
#elif TIKU_BOARD_SPI_HZ == 4000000UL
#define SPI_FSEL            IOM0_CLKCFG_FSEL_HFRC_12MHZ
#define SPI_DIV3            1u
#elif TIKU_BOARD_SPI_HZ == 2000000UL
#define SPI_FSEL            IOM0_CLKCFG_FSEL_HFRC_6MHZ
#define SPI_DIV3            1u
#elif TIKU_BOARD_SPI_HZ == 1000000UL
#define SPI_FSEL            IOM0_CLKCFG_FSEL_HFRC_3MHZ
#define SPI_DIV3            1u
#else
#error "tiku_spi_arch (IOM): TIKU_BOARD_SPI_HZ must be 1, 2, 4, 8, 16 or 24 MHz"
#endif

/**
 * @brief The SPI clock: the HFRC tap, through the /3 prescaler when DIV3 is
 *        set; IOCLKEN turns the generated clock on.
 */
#define SPI_CLKCFG          ( ((uint32_t)SPI_FSEL << IOM0_CLKCFG_FSEL_Pos) | \
                              ((uint32_t)SPI_DIV3 << IOM0_CLKCFG_DIV3_Pos) | \
                              (1u << IOM0_CLKCFG_IOCLKEN_Pos) )

/** Max bytes per single IOM command; word-aligned scratch below sizes to it.
 *  HCI-over-SPI frames to the EM9305 are small; larger callers are chunked. */
#define SPI_CHUNK_BYTES     256u

/** Loose upper bound on FIFO poll spins before a transfer is declared stuck. */
#define SPI_POLL_LIMIT      2000000u

/*---------------------------------------------------------------------------*/
/* State                                                                     */
/*---------------------------------------------------------------------------*/

static tiku_spi_config_t s_cfg;
static uint8_t           s_inited;
#if (TIKU_BOARD_SPI_REST + 0)
/** @brief 1 while the IOM's domain is powered and programmed from s_cfg. */
static uint8_t           s_powered;
#endif

/* Word-aligned marshalling scratch: the IOM FIFOs move 32-bit words, so byte
 * buffers of any alignment/length are copied through these. */
static uint32_t s_txw[SPI_CHUNK_BYTES / 4];
static uint32_t s_rxw[SPI_CHUNK_BYTES / 4];

/*---------------------------------------------------------------------------*/
/* Helpers                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief Route a GPIO pad to a function (PADKEY-guarded PINCFG write). */
static void spi_pad_funcsel(uint32_t pad, uint32_t funcsel) {
    GPIO->PADKEY = TIKU_GPIO_PADKEY_UNLOCK;
    (&GPIO->PINCFG0)[pad] = funcsel;
    GPIO->PADKEY = 0u;
}

/** @brief Spin until the IOM is idle (IDLEST set, CMDACT clear), bounded. */
static int spi_wait_idle(void) {
    uint32_t guard = 0;
    while (((SPI_IOM->STATUS &
             (IOM0_STATUS_IDLEST_Msk | IOM0_STATUS_CMDACT_Msk)) !=
            IOM0_STATUS_IDLEST_Msk) && (++guard < SPI_POLL_LIMIT)) {
        /* wait */
    }
    return (guard < SPI_POLL_LIMIT) ? 0 : -1;
}

/*---------------------------------------------------------------------------*/
/* Core full-duplex transfer (word-marshalled, polled)                       */
/*---------------------------------------------------------------------------*/

/**
 * @brief One IOM full-duplex command of up to SPI_CHUNK_BYTES bytes.
 *
 * Sends @p len bytes from @p tx (or 0xFF filler when @p tx is NULL) while
 * capturing @p len bytes into @p rx (discarded when @p rx is NULL). Chip select
 * is the caller's responsibility. Returns 0 on success, -1 on a stuck FIFO.
 */
static int spi_xfer_chunk(const uint8_t *tx, uint8_t *rx, uint16_t len) {
    if (len == 0u) {
        return 0;
    }

    /* Marshal TX into the word scratch (0xFF idle bytes for read-only). The
     * final partial word's padding is never clocked out -- TSIZE bounds it. */
    if (tx) {
        memcpy(s_txw, tx, len);
    } else {
        memset(s_txw, 0xFF, ((len + 3u) & ~3u));
    }

    if (spi_wait_idle() != 0) {
        tiku_spi_arch_close();
        return -1;
    }
    SPI_IOM->INTCLR = 0xFFFFFFFFu;
    SPI_IOM->OFFSETHI = 0u;

    /* CMD: WRITE (full-duplex reads MISO simultaneously via MSPICFG.FULLDUP),
     * chip-select channel 0, no offset bytes, TSIZE = len. */
    SPI_IOM->CMD = ((uint32_t)len << IOM0_CMD_TSIZE_Pos) |
                   ((uint32_t)IOM0_CMD_CMD_WRITE << IOM0_CMD_CMD_Pos);

    {
        const uint32_t *txp = s_txw;
        uint32_t       *rxp = s_rxw;
        uint32_t txbytes = len, rxbytes = len;
        uint32_t guard = 0;

        while ((txbytes || rxbytes) && (++guard < SPI_POLL_LIMIT)) {
            uint32_t rem = SPI_IOM->FIFOPTR_b.FIFO0REM;  /* TX space (bytes)  */
            uint32_t siz = SPI_IOM->FIFOPTR_b.FIFO1SIZ;  /* RX ready (bytes)  */

            /* Nothing movable yet: spin until space/data appears or the
             * command completes with no further RX pending. */
            if (rem < 4u && siz < 4u) {
                if (SPI_IOM->INTSTAT_b.CMDCMP && (rxbytes > siz)) {
                    break;   /* no more data will arrive */
                }
                continue;
            }

            while (rem >= 4u && txbytes) {
                SPI_IOM->FIFOPUSH = *txp++;
                rem -= 4u;
                txbytes = (txbytes >= 4u) ? (txbytes - 4u) : 0u;
            }
            /* FIFO1SIZ is word-granular (a partial final word counts as 4), so
             * pop whole words; exact byte count is copied out below. */
            while (siz >= 4u && rxbytes) {
                *rxp++ = SPI_IOM->FIFOPOP;
                siz -= 4u;
                rxbytes = (rxbytes >= 4u) ? (rxbytes - 4u) : 0u;
            }
        }
        if (txbytes != 0u || rxbytes != 0u) {
            tiku_spi_arch_close();
            return -1;
        }
    }

    if (spi_wait_idle() != 0) {
        tiku_spi_arch_close();
        return -1;
    }

    if (rx) {
        memcpy(rx, s_rxw, len);
    }
    return 0;
}

/*---------------------------------------------------------------------------*/
/* Public API                                                                */
/*---------------------------------------------------------------------------*/

/**
 * @brief Power the IOM, route its pads and program it from s_cfg: SPI mode,
 *        full duplex, the board's clock, the MSPI submodule, polled.
 */
static void spi_configure(void) {
    uint32_t spol = (uint32_t)((s_cfg.mode >> 1) & 1u);
    uint32_t spha = (uint32_t)(s_cfg.mode & 1u);

    /* 1. Power up the IOM's peripheral domain. */
    PWRCTRL->DEVPWREN_b.SPI_PWREN = 1u;
    while (PWRCTRL->DEVPWRSTATUS_b.SPI_PWRST == 0u) {
        /* wait for the power domain */
    }

    /* 2. Route SCK/MOSI/MISO to the IOM. */
    spi_pad_funcsel(TIKU_BOARD_SPI_SCK_PIN,  TIKU_BOARD_SPI_SCK_FUNCSEL);
    spi_pad_funcsel(TIKU_BOARD_SPI_MOSI_PIN, TIKU_BOARD_SPI_MOSI_FUNCSEL);
    spi_pad_funcsel(TIKU_BOARD_SPI_MISO_PIN, TIKU_BOARD_SPI_MISO_FUNCSEL);

    /* 3. SPI config: CPOL -> SPOL, CPHA -> SPHA, plus always-on full-duplex
     *    (every EM9305 exchange clocks MOSI and MISO together). */
    SPI_IOM->MSPICFG = (spol << IOM0_MSPICFG_SPOL_Pos) |
                       (spha << IOM0_MSPICFG_SPHA_Pos) |
                       (1u   << IOM0_MSPICFG_FULLDUP_Pos);

    /* 4. Clock: the board's rate. */
    SPI_IOM->CLKCFG = SPI_CLKCFG;

    /* 5. Enable the MSPI submodule (the one whose TYPE reads MSPI). */
    if (SPI_IOM->SUBMODCTRL_b.SMOD0TYPE == IOM0_SUBMODCTRL_SMOD0TYPE_MSPI) {
        SPI_IOM->SUBMODCTRL = (1u << IOM0_SUBMODCTRL_SMOD0EN_Pos);
    } else {
        SPI_IOM->SUBMODCTRL = (1u << IOM0_SUBMODCTRL_SMOD1EN_Pos);
    }

    /* 6. Poll, not interrupt or DMA. */
    SPI_IOM->INTEN = 0u;
    SPI_IOM->DMACFG_b.DMAEN = 0u;
#if (TIKU_BOARD_SPI_REST + 0)
    s_powered = 1u;
#endif
}

#if (TIKU_BOARD_SPI_REST + 0)
/** @brief A pad parked: GPIO, input and output off, a 50k pull. */
#define SPI_PAD_PARKED(pull) (3u | ((uint32_t)(pull) << GPIO_PINCFG0_PULLCFG0_Pos))

/** @brief Park the three pads at the levels an idle bus has: SCK at its
 *         CPOL level, MOSI and MISO low. */
static void spi_pads_park(void) {
    uint32_t sck = ((s_cfg.mode >> 1) & 1u) ? GPIO_PINCFG0_PULLCFG0_PU50K
                                            : GPIO_PINCFG0_PULLCFG0_PD50K;

    spi_pad_funcsel(TIKU_BOARD_SPI_SCK_PIN,  SPI_PAD_PARKED(sck));
    spi_pad_funcsel(TIKU_BOARD_SPI_MOSI_PIN,
                    SPI_PAD_PARKED(GPIO_PINCFG0_PULLCFG0_PD50K));
    spi_pad_funcsel(TIKU_BOARD_SPI_MISO_PIN,
                    SPI_PAD_PARKED(GPIO_PINCFG0_PULLCFG0_PD50K));
}

/**
 * @brief Before a deep sleep: power an open, idle IOM down with its pads
 *        parked; the next transfer powers it again (spi_wake()).
 * @return 1 while a command is under way, else 0
 */
static int spi_rest(void) {
    if (!s_inited || !s_powered) {
        return 0;
    }
    if ((SPI_IOM->STATUS & (IOM0_STATUS_IDLEST_Msk | IOM0_STATUS_CMDACT_Msk)) !=
        IOM0_STATUS_IDLEST_Msk) {
        return 1;
    }
    spi_pads_park();
    PWRCTRL->DEVPWREN_b.SPI_PWREN = 0u;
    s_powered = 0u;
    return 0;
}

/** @brief Power and program a rested IOM again. */
static void spi_wake(void) {
    if (!s_powered) {
        spi_configure();
        (void)spi_wait_idle();
    }
}
#define SPI_WAKE()  spi_wake()
#else
#define SPI_WAKE()  ((void)0)
#endif

int tiku_spi_arch_init(const tiku_spi_config_t *config) {
    if (config == NULL) {
        return -1;
    }
    s_cfg = *config;
    spi_configure();

    s_inited = 1u;
#if (TIKU_BOARD_SPI_REST + 0)
    (void)tiku_ambiq_deep_rest_add(spi_rest);
#endif
    if (spi_wait_idle() != 0) {
        tiku_spi_arch_close();
        return -1;
    }
    return 0;
}

void tiku_spi_arch_close(void) {
    if (!s_inited) {
        return;
    }
#if (TIKU_BOARD_SPI_REST + 0)
    if (s_powered) {
        SPI_IOM->SUBMODCTRL = 0u;
        SPI_IOM->CLKCFG = 0u;
        PWRCTRL->DEVPWREN_b.SPI_PWREN = 0u;
        s_powered = 0u;
    }
    spi_pads_park();
#else
    SPI_IOM->SUBMODCTRL = 0u;
    SPI_IOM->CLKCFG = 0u;
    PWRCTRL->DEVPWREN_b.SPI_PWREN = 0u;
#endif
    s_inited = 0u;
}

uint8_t tiku_spi_arch_transfer(uint8_t tx_byte) {
    uint8_t rx = 0xFFu;
    if (!s_inited) {
        return 0xFFu;
    }
    SPI_WAKE();
    (void)spi_xfer_chunk(&tx_byte, &rx, 1u);
    return rx;
}

/** @brief Chunking loop shared by the write, read and write_read calls. */
static int spi_xfer(const uint8_t *tx, uint8_t *rx, uint16_t len) {
    if (!s_inited) {
        return -1;
    }
    SPI_WAKE();
    while (len) {
        uint16_t n = (len > SPI_CHUNK_BYTES) ? (uint16_t)SPI_CHUNK_BYTES : len;
        if (spi_xfer_chunk(tx, rx, n) != 0) {
            return -1;
        }
        if (tx) { tx += n; }
        if (rx) { rx += n; }
        len = (uint16_t)(len - n);
    }
    return 0;
}

int tiku_spi_arch_write(const uint8_t *buf, uint16_t len) {
    if (buf == NULL || len == 0u) {
        return -1;
    }
    return spi_xfer(buf, NULL, len);
}

int tiku_spi_arch_read(uint8_t *buf, uint16_t len) {
    if (buf == NULL || len == 0u) {
        return -1;
    }
    return spi_xfer(NULL, buf, len);
}

int tiku_spi_arch_write_read(const uint8_t *tx_buf, uint8_t *rx_buf,
                             uint16_t len) {
    if (tx_buf == NULL || rx_buf == NULL || len == 0u) {
        return -1;
    }
    return spi_xfer(tx_buf, rx_buf, len);
}

#else  /* !TIKU_SPI_IOM_ENABLE: stub, no SPI device wired */

int tiku_spi_arch_init(const tiku_spi_config_t *config) {
    (void)config;
    return -1;
}

void tiku_spi_arch_close(void) {
}

uint8_t tiku_spi_arch_transfer(uint8_t tx_byte) {
    (void)tx_byte;
    return 0xFF;
}

int tiku_spi_arch_write(const uint8_t *buf, uint16_t len) {
    (void)buf; (void)len;
    return -1;
}

int tiku_spi_arch_read(uint8_t *buf, uint16_t len) {
    (void)buf; (void)len;
    return -1;
}

int tiku_spi_arch_write_read(const uint8_t *tx_buf, uint8_t *rx_buf,
                             uint16_t len) {
    (void)tx_buf; (void)rx_buf; (void)len;
    return -1;
}

#endif /* TIKU_SPI_IOM_ENABLE */
