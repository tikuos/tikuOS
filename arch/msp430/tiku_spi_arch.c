/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_spi_arch.c - SPI master driver for MSP430 eUSCI modules.
 *
 * Blocking master transactions in 3-pin mode, with chip select left to the
 * application over GPIO.  The board header's TIKU_BOARD_SPI_MODULE selects
 * which eUSCI instance is driven.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_spi_arch.h"
#include "tiku.h"

/*---------------------------------------------------------------------------*/
/* MODULE SELECTION                                                          */
/*---------------------------------------------------------------------------*/

/*
 * The board header's TIKU_BOARD_SPI_MODULE picks the eUSCI module behind
 * the SPI bus: 0 (eUSCI_A1, the default) or 1 (eUSCI_B1).
 */
#ifndef TIKU_BOARD_SPI_MODULE
#define TIKU_BOARD_SPI_MODULE 0
#endif

#if TIKU_BOARD_SPI_MODULE == 0
/* eUSCI_A1 (FR5969 LaunchPad uses this on P2.5/P2.6/P2.7). */
#define TIKU_SPI_CTLW0   UCA1CTLW0
#define TIKU_SPI_BRW     UCA1BRW
#define TIKU_SPI_IFG     UCA1IFG
#define TIKU_SPI_STATW   UCA1STATW
#define TIKU_SPI_RXBUF   UCA1RXBUF
#define TIKU_SPI_TXBUF   UCA1TXBUF
#elif TIKU_BOARD_SPI_MODULE == 1
/* eUSCI_B1 (FR5994 LaunchPad exposes this on P5.0/P5.1/P5.2 via
 * the BoosterPack-standard SPI header). */
#define TIKU_SPI_CTLW0   UCB1CTLW0
#define TIKU_SPI_BRW     UCB1BRW
#define TIKU_SPI_IFG     UCB1IFG
#define TIKU_SPI_STATW   UCB1STATW
#define TIKU_SPI_RXBUF   UCB1RXBUF
#define TIKU_SPI_TXBUF   UCB1TXBUF
#else
#error "TIKU_BOARD_SPI_MODULE must be 0 (eUSCI_A1) or 1 (eUSCI_B1)"
#endif

/*---------------------------------------------------------------------------*/
/* CONSTANTS                                                                 */
/*---------------------------------------------------------------------------*/

/** Busy-wait iteration limit. */
#define SPI_TIMEOUT     10000U

/** Dummy byte sent during read operations. */
#define SPI_DUMMY_BYTE  0xFF

/*---------------------------------------------------------------------------*/
/* PRIVATE HELPERS                                                           */
/*---------------------------------------------------------------------------*/

/**
 * @brief Map standard SPI mode number to MSP430 UCCKPH | UCCKPL bits.
 *
 * MSP430's UCCKPH is inverted relative to the standard CPHA definition:
 *   UCCKPH=1 → sample on first edge (standard CPHA=0)
 *   UCCKPH=0 → sample on second edge (standard CPHA=1)
 *
 * @param mode  TIKU_SPI_MODE_0 .. TIKU_SPI_MODE_3
 * @return Bitmask for the module's CTLW0 register
 */
static uint16_t
spi_mode_to_bits(uint8_t mode)
{
    switch (mode) {
    case TIKU_SPI_MODE_0: return UCCKPH;             /* CPOL=0 CPHA=0 */
    case TIKU_SPI_MODE_1: return 0;                  /* CPOL=0 CPHA=1 */
    case TIKU_SPI_MODE_2: return UCCKPH | UCCKPL;    /* CPOL=1 CPHA=0 */
    case TIKU_SPI_MODE_3: return UCCKPL;             /* CPOL=1 CPHA=1 */
    default:              return UCCKPH;             /* fallback: mode 0 */
    }
}

/**
 * @brief Send one byte and wait for the one that comes back.
 *
 * No other byte is on the way when this is called, so the transmit buffer
 * is empty.
 *
 * @return The byte received, or -1 on timeout
 */
static inline int
spi_xfer_byte(uint8_t tx)
{
    uint16_t timeout = SPI_TIMEOUT;

    TIKU_SPI_TXBUF = tx;
    while (!(TIKU_SPI_IFG & UCRXIFG)) {
        if (--timeout == 0) {
            return -1;
        }
    }
    return (uint8_t)TIKU_SPI_RXBUF;          /* reading it clears UCRXIFG */
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

int
tiku_spi_arch_init(const tiku_spi_config_t *config)
{
    /* Select SPI function on board-specific SCLK/SIMO/SOMI pins */
    TIKU_BOARD_SPI_PINS_INIT();

    /* Hold the module in reset while it is configured */
    TIKU_SPI_CTLW0 = UCSWRST;

    /* SPI master, synchronous, 3-pin mode, SMCLK source */
    TIKU_SPI_CTLW0 |= UCMST | UCSYNC | UCMODE_0 | UCSSEL__SMCLK;

    /* Set clock polarity and phase for requested SPI mode */
    TIKU_SPI_CTLW0 |= spi_mode_to_bits(config->mode);

    /* Set bit order */
    if (config->bit_order == TIKU_SPI_MSB_FIRST) {
        TIKU_SPI_CTLW0 |= UCMSB;
    }

    /* Set clock prescaler */
    TIKU_SPI_BRW = config->prescaler;

    /* Release from reset — SPI is now active */
    TIKU_SPI_CTLW0 &= ~UCSWRST;

    SPI_PRINTF("init: mode=%u order=%s prescaler=%u\n",
               config->mode,
               config->bit_order == TIKU_SPI_MSB_FIRST ? "MSB" : "LSB",
               config->prescaler);

    return TIKU_SPI_OK;
}

void
tiku_spi_arch_close(void)
{
    TIKU_SPI_CTLW0 |= UCSWRST;
    SPI_PRINTF("close\n");
}

uint8_t
tiku_spi_arch_transfer(uint8_t tx_byte)
{
    int rx = spi_xfer_byte(tx_byte);

    return (rx < 0) ? 0u : (uint8_t)rx;
}

/*
 * The two loops below are in assembly to keep up with the wire, 16 cycles a
 * byte at the fastest clock.  They need no time limit: a master out of reset
 * makes its own clock, so its flags always come.
 */

int
tiku_spi_arch_write(const uint8_t *buf, uint16_t len)
{
    if (len == 0u) {
        return TIKU_SPI_OK;
    }
    if ((TIKU_SPI_CTLW0 & UCSWRST) != 0u) {
        return TIKU_SPI_ERR_TIMEOUT;
    }
    __asm__ volatile (
        "1: bit.w  %[txifg], 0(%[ifg])\n\t"
        "   jz     1b\n\t"
        "   mov.b  @%[buf]+, 0(%[txbuf])\n\t"
        "   dec.w  %[len]\n\t"
        "   jnz    1b"
        : [buf] "+r" (buf), [len] "+r" (len)
        : [ifg] "r" (&TIKU_SPI_IFG), [txbuf] "r" (&TIKU_SPI_TXBUF),
          [txifg] "i" (UCTXIFG)
        : "cc", "memory");
    while ((TIKU_SPI_STATW & UCBUSY) != 0u) {
    }
    /* What came in meanwhile: reading it clears UCRXIFG and the overrun. */
    (void)TIKU_SPI_RXBUF;
    return TIKU_SPI_OK;
}

int
tiku_spi_arch_read(uint8_t *buf, uint16_t len)
{
    uint16_t more = (uint16_t)(len - 1u);

    if (len == 0u) {
        return TIKU_SPI_OK;
    }
    if ((TIKU_SPI_CTLW0 & UCSWRST) != 0u) {
        return TIKU_SPI_ERR_TIMEOUT;
    }
    /* A byte is taken before the next one is asked for, so an interrupt
     * can come anywhere; the counting is done while the wire is busy. */
    TIKU_SPI_TXBUF = SPI_DUMMY_BYTE;
    __asm__ volatile (
        "   tst.w  %[more]\n\t"
        "   jz     2f\n\t"
        "1: bit.w  %[rxifg], 0(%[ifg])\n\t"
        "   jz     1b\n\t"
        "   mov.b  @%[rxbuf], 0(%[buf])\n\t"
        "   mov.w  %[dummy], 0(%[txbuf])\n\t"
        "   adda   #1, %[buf]\n\t"
        "   dec.w  %[more]\n\t"
        "   jnz    1b\n\t"
        "2: bit.w  %[rxifg], 0(%[ifg])\n\t"
        "   jz     2b\n\t"
        "   mov.b  @%[rxbuf], 0(%[buf])"
        : [buf] "+r" (buf), [more] "+r" (more)
        : [ifg] "r" (&TIKU_SPI_IFG), [rxbuf] "r" (&TIKU_SPI_RXBUF),
          [txbuf] "r" (&TIKU_SPI_TXBUF), [dummy] "r" (SPI_DUMMY_BYTE),
          [rxifg] "i" (UCRXIFG)
        : "cc", "memory");
    return TIKU_SPI_OK;
}

int
tiku_spi_arch_write_read(const uint8_t *tx_buf, uint8_t *rx_buf,
                          uint16_t len)
{
    int rx;

    for (; len != 0u; len--) {
        if ((rx = spi_xfer_byte(*tx_buf++)) < 0) {
            return TIKU_SPI_ERR_TIMEOUT;
        }
        *rx_buf++ = (uint8_t)rx;
    }
    return TIKU_SPI_OK;
}
