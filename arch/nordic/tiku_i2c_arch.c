/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2c_arch.c - nRF54L I2C master (TWIM, EasyDMA).
 *
 * Blocking polled master on the DMA.TX/DMA.RX EasyDMA model: SHORTS wire the
 * STOP, so EVENTS_STOPPED ends a transfer that succeeded or was NACKed.
 * RAM buffers go to EasyDMA directly; short RRAM writes use a RAM buffer.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <arch/nordic/tiku_i2c_arch.h>
#include <arch/nordic/tiku_device_select.h>  /* board pins, MDK TWIM/GPIO */
#include <arch/nordic/tiku_gpio_arch.h>      /* the lines as GPIO          */
#include <arch/nordic/tiku_cpu_common.h>     /* tiku_cpu_nordic_delay_us() */

/*---------------------------------------------------------------------------*/
/* Instance + pin selection (board-overridable)                              */
/*---------------------------------------------------------------------------*/

/*
 * TWIM instance: TWIM22 (SERIAL22, peripheral power domain), secure alias
 * because TikuOS runs All-Secure.  Each SERIAL2x base is one of UARTE, SPIM
 * or TWIM at a time; SERIAL20 is the nRF54L15-DK console (UARTE20) and
 * SERIAL21 the SPI driver (SPIM21).  PERI-domain instances route to P1 pins.
 * A board header can name another instance: the nRF54LV10A has no SERIAL22,
 * and its DK header sets TWIM20.
 */
#ifndef TIKU_BOARD_I2C_TWIM
#define TIKU_BOARD_I2C_TWIM         NRF_TWIM22_S
#endif

/*
 * SDA / SCL as (physical port, pin): P1.11 / P1.12, adjacent pins free on the
 * nRF54L15-DK (P1 carries .04/.05 console, .08/.09/.13 buttons, .10/.14
 * LEDs).  They are not matched to a DK connector; a board header overrides
 * them with TIKU_BOARD_I2C0_{SDA,SCL}_{PORT,PIN}.  Ports are physical:
 * 0=P0, 1=P1, 2=P2.
 */
#ifndef TIKU_BOARD_I2C0_SDA_PORT
#define TIKU_BOARD_I2C0_SDA_PORT    1u
#endif
#ifndef TIKU_BOARD_I2C0_SDA_PIN
#define TIKU_BOARD_I2C0_SDA_PIN     11u
#endif
#ifndef TIKU_BOARD_I2C0_SCL_PORT
#define TIKU_BOARD_I2C0_SCL_PORT    1u
#endif
#ifndef TIKU_BOARD_I2C0_SCL_PIN
#define TIKU_BOARD_I2C0_SCL_PIN     12u
#endif

/** @brief Shorthand for the selected TWIM register block. */
#define TIKU_TWIM                   TIKU_BOARD_I2C_TWIM

/*---------------------------------------------------------------------------*/
/* Register-level constants                                                  */
/*---------------------------------------------------------------------------*/

/**
 * @brief Encode a (port, pin) into a TWIM PSEL value.
 *
 * bits[4:0] = pin, bits[7:5] = port, bit31 = CONNECT (0 = connected), the
 * same encoding as the console UARTE driver.
 */
#define TIKU_PSEL(port, pin) \
    (((uint32_t)(port) << 5) | ((uint32_t)(pin)))

/** @brief PSEL reset/disconnect value (CONNECT = 1). */
#define TIKU_PSEL_DISCONNECTED      0xFFFFFFFFUL

/** @brief ENABLE register values (ENABLE field: 0x6 = on, 0x0 = off). */
#define TIKU_TWIM_ENABLE_ON \
    ((uint32_t)TWIM_ENABLE_ENABLE_Enabled << TWIM_ENABLE_ENABLE_Pos)
#define TIKU_TWIM_ENABLE_OFF \
    ((uint32_t)TWIM_ENABLE_ENABLE_Disabled << TWIM_ENABLE_ENABLE_Pos)

/** @brief Transaction shortcuts that generate the closing bus conditions. */
#define TIKU_TWIM_SH_TX_STOP        TWIM_SHORTS_LASTTX_STOP_Msk
#define TIKU_TWIM_SH_RX_STOP        TWIM_SHORTS_LASTRX_STOP_Msk
#define TIKU_TWIM_SH_TX_STARTRX     TWIM_SHORTS_LASTTX_DMA_RX_START_Msk

/** @brief All defined ERRORSRC bits, for clearing the W1C register. */
#define TIKU_TWIM_ERR_ALL           (TWIM_ERRORSRC_OVERRUN_Msk | \
                                     TWIM_ERRORSRC_ANACK_Msk   | \
                                     TWIM_ERRORSRC_DNACK_Msk)

/** @brief NACK bits (address or data) that map to TIKU_I2C_ERR_NACK. */
#define TIKU_TWIM_ERR_NACK_BITS     (TWIM_ERRORSRC_ANACK_Msk | \
                                     TWIM_ERRORSRC_DNACK_Msk)

/**
 * @brief Upper bound on the completion spin, in loop iterations.
 *
 * A backstop for a wedged bus (SDA held low, no clock), not a calibrated
 * timeout: a completed transfer leaves the loop when EVENTS_STOPPED asserts,
 * so the bound only sets how long a broken bus takes to fail.
 */
#define TIKU_TWIM_SPIN_LIMIT        100000UL

/*---------------------------------------------------------------------------*/
/* State                                                                     */
/*---------------------------------------------------------------------------*/

/** @brief Non-zero once tiku_i2c_arch_init() has completed successfully. */
static uint8_t i2c_initialised;

/**
 * @brief One-byte RAM source for the probe transfer.
 *
 * EasyDMA fetches only from RAM, so the probe's dummy write byte lives in
 * .bss.  Its value does not matter: a probe reads only the address ACK.
 */
static uint8_t twim_probe_byte;

/*---------------------------------------------------------------------------*/
/* Pin configuration                                                         */
/*---------------------------------------------------------------------------*/

/** @brief The GPIO block of physical port @p port, or NULL. */
static NRF_GPIO_Type *twim_port(uint8_t port)
{
    switch (port) {
    case 0u:  return NRF_P0_S;
    case 1u:  return NRF_P1_S;
#if TIKU_DEVICE_HAS_PORT3
    case 2u:  return NRF_P2_S;
#endif
    default:  return (NRF_GPIO_Type *)0;
    }
}

/**
 * @brief Configure one SDA/SCL pin as open-drain input-with-pull-up.
 *
 * As nrfx's TWIM_PIN_INIT: DIR = Input, input buffer Connected so the
 * peripheral can sample the line, PULL = Pull-up, DRIVE = S0D1 so the pin is
 * only driven low, the open-drain behaviour I2C needs.
 *
 * @note The TWIM drives the pin through its PSEL connection; PIN_CNF supplies
 *       the electrical characteristics.  External 4.7 kohm pull-ups are
 *       recommended, the internal one being weak.
 * @param port  Physical port (0 = P0, 1 = P1, 2 = P2 on devices that have it).
 * @param pin   Pin number within the port (0..31).
 * @param out   1: an output the GPIO OUT bit drives, for the bit-banged
 *              transfer; 0: an input, for the TWIM
 */
static void twim_cfg_pin(uint8_t port, uint8_t pin, uint8_t out)
{
    NRF_GPIO_Type *g = twim_port(port);

    if (g == (NRF_GPIO_Type *)0) {
        return;
    }

    g->PIN_CNF[pin & 0x1Fu] =
        ((uint32_t)(out ? GPIO_PIN_CNF_DIR_Output : GPIO_PIN_CNF_DIR_Input)
                                              << GPIO_PIN_CNF_DIR_Pos)    |
        ((uint32_t)GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos)  |
        ((uint32_t)GPIO_PIN_CNF_PULL_Pullup   << GPIO_PIN_CNF_PULL_Pos)   |
        ((uint32_t)GPIO_PIN_CNF_DRIVE0_S0     << GPIO_PIN_CNF_DRIVE0_Pos) |
        ((uint32_t)GPIO_PIN_CNF_DRIVE1_D1     << GPIO_PIN_CNF_DRIVE1_Pos);
}

/*---------------------------------------------------------------------------*/
/* Core transfer engine                                                      */
/*---------------------------------------------------------------------------*/

/** @brief RAM staging capacity for a non-RAM transmit buffer. */
static uint8_t twim_txbuf[256] __attribute__((aligned(4)));

/** @brief Whether the whole range is inside the DMA RAM window. */
static int twim_addr_is_ram(const void *ptr, uint16_t len)
{
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base = TIKU_DEVICE_RAM_START;
    return p >= base && p - base <= TIKU_DEVICE_RAM_SIZE &&
           len <= TIKU_DEVICE_RAM_SIZE - (p - base);
}

/** @brief Stage a short non-RAM write, or reject an oversized one. */
static int twim_prepare_tx(const uint8_t **ptr, uint16_t len)
{
    uint16_t i;
    if (len == 0u || twim_addr_is_ram(*ptr, len)) {
        return TIKU_I2C_OK;
    }
    if (*ptr == NULL || len > sizeof(twim_txbuf)) {
        return TIKU_I2C_ERR_PARAM;
    }
    for (i = 0; i < len; i++) {
        twim_txbuf[i] = (*ptr)[i];
    }
    *ptr = twim_txbuf;
    return TIKU_I2C_OK;
}

/**
 * @brief Run one blocking TWIM transaction (write, read, or write-then-read).
 *
 * Programs ADDRESS, the requested SHORTS and the TX/RX EasyDMA descriptors,
 * starts the transfer (STARTTX when there are bytes to send, else STARTRX),
 * then spins on EVENTS_STOPPED, forcing a STOP on a wedged bus.
 *
 * @param addr     7-bit slave address (unshifted).
 * @param shorts   SHORTS bitmask selecting the closing bus condition(s).
 * @param tx       TX buffer, or NULL when @p txlen is 0.
 * @param txlen    Bytes to transmit (0 for a pure read).
 * @param rx       RX buffer, or NULL when @p rxlen is 0.
 * @param rxlen    Bytes to receive (0 for a pure write).
 * @param err_out  Receives the raw ERRORSRC bits, cleared here (may be NULL),
 *                 so the caller can classify address and data NACKs.
 * @return TIKU_I2C_OK once the bus reached STOP, TIKU_I2C_ERR_TIMEOUT if it
 *         never did.
 */
static int twim_run(uint8_t addr, uint32_t shorts,
                    const uint8_t *tx, uint16_t txlen,
                    uint8_t *rx, uint16_t rxlen,
                    uint32_t *err_out)
{
    uint32_t spin;
    uint32_t err;

    if (twim_prepare_tx(&tx, txlen) != TIKU_I2C_OK ||
        (rxlen && !twim_addr_is_ram(rx, rxlen))) {
        return TIKU_I2C_ERR_PARAM;
    }
    TIKU_TWIM->ADDRESS = (uint32_t)(addr & 0x7Fu);
    TIKU_TWIM->SHORTS  = shorts;

    /* Clear any stale completion / error state from a prior transaction. */
    TIKU_TWIM->EVENTS_STOPPED = 0UL;
    TIKU_TWIM->EVENTS_ERROR   = 0UL;
    TIKU_TWIM->ERRORSRC       = TIKU_TWIM_ERR_ALL;   /* W1C */
    (void)TIKU_TWIM->EVENTS_STOPPED;                 /* flush the clears */

    if (txlen > 0u) {
        TIKU_TWIM->DMA.TX.PTR    = (uint32_t)tx;
        TIKU_TWIM->DMA.TX.MAXCNT = (uint32_t)txlen;
    }
    if (rxlen > 0u) {
        TIKU_TWIM->DMA.RX.PTR    = (uint32_t)rx;
        TIKU_TWIM->DMA.RX.MAXCNT = (uint32_t)rxlen;
    }

    /* A write (or write-then-read) begins with STARTTX; the LASTTX->STARTRX
     * short then chains into the read phase.  A pure read begins with
     * STARTRX. */
    if (txlen > 0u) {
        TIKU_TWIM->TASKS_DMA.TX.START = 1UL;
    } else {
        TIKU_TWIM->TASKS_DMA.RX.START = 1UL;
    }

    for (spin = 0UL; spin < TIKU_TWIM_SPIN_LIMIT; spin++) {
        if (TIKU_TWIM->EVENTS_STOPPED != 0UL) {
            break;
        }
    }

    if (TIKU_TWIM->EVENTS_STOPPED == 0UL) {
        /* Bus never reached STOP -- force one and report a timeout. */
        TIKU_TWIM->TASKS_STOP = 1UL;
        for (spin = 0UL; spin < TIKU_TWIM_SPIN_LIMIT; spin++) {
            if (TIKU_TWIM->EVENTS_STOPPED != 0UL) {
                break;
            }
        }
        TIKU_TWIM->EVENTS_STOPPED = 0UL;
        if (err_out != (uint32_t *)0) {
            *err_out = 0UL;
        }
        return TIKU_I2C_ERR_TIMEOUT;
    }

    TIKU_TWIM->EVENTS_STOPPED = 0UL;

    err = TIKU_TWIM->ERRORSRC;
    TIKU_TWIM->ERRORSRC = err;                        /* W1C: clear for next */
    if (err_out != (uint32_t *)0) {
        *err_out = err;
    }
    return TIKU_I2C_OK;
}

/*---------------------------------------------------------------------------*/
/* Public API                                                                */
/*---------------------------------------------------------------------------*/

int tiku_i2c_arch_init(const tiku_i2c_config_t *config)
{
    if (config == (const tiku_i2c_config_t *)0) {
        return TIKU_I2C_ERR_PARAM;
    }

    /* Disable while (re)configuring. */
    TIKU_TWIM->ENABLE = TIKU_TWIM_ENABLE_OFF;

    /* Electrical setup of the pins before the peripheral takes them. */
    twim_cfg_pin(TIKU_BOARD_I2C0_SCL_PORT, TIKU_BOARD_I2C0_SCL_PIN, 0u);
    twim_cfg_pin(TIKU_BOARD_I2C0_SDA_PORT, TIKU_BOARD_I2C0_SDA_PIN, 0u);

    TIKU_TWIM->PSEL.SCL = TIKU_PSEL(TIKU_BOARD_I2C0_SCL_PORT,
                                    TIKU_BOARD_I2C0_SCL_PIN);
    TIKU_TWIM->PSEL.SDA = TIKU_PSEL(TIKU_BOARD_I2C0_SDA_PORT,
                                    TIKU_BOARD_I2C0_SDA_PIN);

    TIKU_TWIM->FREQUENCY = (config->speed == TIKU_I2C_SPEED_FAST)
                         ? TWIM_FREQUENCY_FREQUENCY_K400
                         : TWIM_FREQUENCY_FREQUENCY_K100;

    TIKU_TWIM->SHORTS = 0UL;
    TIKU_TWIM->ENABLE = TIKU_TWIM_ENABLE_ON;

    i2c_initialised = 1u;
    return TIKU_I2C_OK;
}

void tiku_i2c_arch_close(void)
{
    TIKU_TWIM->ENABLE   = TIKU_TWIM_ENABLE_OFF;
    TIKU_TWIM->PSEL.SCL = TIKU_PSEL_DISCONNECTED;
    TIKU_TWIM->PSEL.SDA = TIKU_PSEL_DISCONNECTED;
    i2c_initialised = 0u;
}

int tiku_i2c_arch_write(uint8_t addr, const uint8_t *buf, uint16_t len)
{
    uint32_t err;
    int rc;

    if (i2c_initialised == 0u || (buf == (const uint8_t *)0 && len > 0u)) {
        return TIKU_I2C_ERR_PARAM;
    }
    if (len == 0u) {
        return TIKU_I2C_OK;
    }

    rc = twim_run(addr, TIKU_TWIM_SH_TX_STOP, buf, len,
                  (uint8_t *)0, 0u, &err);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    if ((err & TIKU_TWIM_ERR_NACK_BITS) != 0u) {
        return TIKU_I2C_ERR_NACK;
    }
    return TIKU_I2C_OK;
}

int tiku_i2c_arch_read(uint8_t addr, uint8_t *buf, uint16_t len)
{
    uint32_t err;
    int rc;

    if (i2c_initialised == 0u || buf == (uint8_t *)0) {
        return TIKU_I2C_ERR_PARAM;
    }
    if (len == 0u) {
        return TIKU_I2C_OK;
    }

    rc = twim_run(addr, TIKU_TWIM_SH_RX_STOP, (const uint8_t *)0, 0u,
                  buf, len, &err);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    if ((err & TIKU_TWIM_ERR_NACK_BITS) != 0u) {
        return TIKU_I2C_ERR_NACK;
    }
    return TIKU_I2C_OK;
}

int tiku_i2c_arch_probe(uint8_t addr)
{
    uint32_t err;
    int rc;

    if (i2c_initialised == 0u) {
        return TIKU_I2C_ERR_PARAM;
    }

    twim_probe_byte = 0u;
    rc = twim_run(addr, TIKU_TWIM_SH_TX_STOP, &twim_probe_byte, 1u,
                  (uint8_t *)0, 0u, &err);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    if ((err & TWIM_ERRORSRC_ANACK_Msk) != 0u) {
        return TIKU_I2C_ERR_NACK;
    }
    return TIKU_I2C_OK;
}

int tiku_i2c_arch_write_read(uint8_t addr,
                             const uint8_t *tx_buf, uint16_t tx_len,
                             uint8_t *rx_buf, uint16_t rx_len)
{
    uint32_t err;
    int rc;

    if (i2c_initialised == 0u) {
        return TIKU_I2C_ERR_PARAM;
    }
    if (tx_len > 0u && tx_buf == (const uint8_t *)0) {
        return TIKU_I2C_ERR_PARAM;
    }
    if (rx_len > 0u && rx_buf == (uint8_t *)0) {
        return TIKU_I2C_ERR_PARAM;
    }
    if (tx_len == 0u && rx_len == 0u) {
        return TIKU_I2C_OK;
    }
    /* Pure write or pure read -- delegate. */
    if (rx_len == 0u) {
        return tiku_i2c_arch_write(addr, tx_buf, tx_len);
    }
    if (tx_len == 0u) {
        return tiku_i2c_arch_read(addr, rx_buf, rx_len);
    }

    rc = twim_run(addr, TIKU_TWIM_SH_TX_STARTRX | TIKU_TWIM_SH_RX_STOP,
                  tx_buf, tx_len, rx_buf, rx_len, &err);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    if ((err & TIKU_TWIM_ERR_NACK_BITS) != 0u) {
        return TIKU_I2C_ERR_NACK;
    }
    return TIKU_I2C_OK;
}

/*---------------------------------------------------------------------------*/
/* Two writes joined by a repeated START                                     */
/*---------------------------------------------------------------------------*/

/** @brief Half an SCL period of the bit-banged transfer, in us: 100 kHz. */
#define TWIM_BB_HALF_US  5u

/** @brief Drive SCL (@p scl = 1) or SDA low, or release it for its pull-up. */
static void twim_bb_line(uint8_t scl, uint8_t high)
{
    if (scl != 0u) {
        tiku_nordic_gpio_set(TIKU_BOARD_I2C0_SCL_PORT,
                             TIKU_BOARD_I2C0_SCL_PIN, high);
    } else {
        tiku_nordic_gpio_set(TIKU_BOARD_I2C0_SDA_PORT,
                             TIKU_BOARD_I2C0_SDA_PIN, high);
    }
    tiku_cpu_nordic_delay_us(TWIM_BB_HALF_US);
}

/** @brief A START, or with SCL low a repeated START; SCL is left low. */
static void twim_bb_start(void)
{
    twim_bb_line(0u, 1u);
    twim_bb_line(1u, 1u);
    twim_bb_line(0u, 0u);
    twim_bb_line(1u, 0u);
}

/** @brief Clock @p byte out, MSB first; 1 when the ninth bit is an ACK. */
static int twim_bb_byte(uint8_t byte)
{
    uint8_t i;
    int ack;

    for (i = 0u; i < 8u; i++) {
        twim_bb_line(0u, (uint8_t)((byte & 0x80u) != 0u));
        twim_bb_line(1u, 1u);
        twim_bb_line(1u, 0u);
        byte = (uint8_t)(byte << 1);
    }
    twim_bb_line(0u, 1u);
    twim_bb_line(1u, 1u);
    /* The pin's level, not the OUT bit tiku_nordic_gpio_read() gives for an
     * output. */
    ack = ((twim_port(TIKU_BOARD_I2C0_SDA_PORT)->IN >>
            TIKU_BOARD_I2C0_SDA_PIN) & 1UL) == 0UL;
    twim_bb_line(1u, 0u);
    return ack;
}

int tiku_i2c_arch_write_write(uint8_t addr, const uint8_t *buf, uint16_t len,
                              uint8_t addr2, const uint8_t *buf2,
                              uint16_t len2)
{
    uint16_t i;
    int ok;

    if (i2c_initialised == 0u) {
        return TIKU_I2C_ERR_PARAM;
    }
    /* With the TWIM off the pins are GPIO: open-drain outputs, released. */
    TIKU_TWIM->ENABLE = TIKU_TWIM_ENABLE_OFF;
    tiku_nordic_gpio_set(TIKU_BOARD_I2C0_SCL_PORT, TIKU_BOARD_I2C0_SCL_PIN,
                         1u);
    tiku_nordic_gpio_set(TIKU_BOARD_I2C0_SDA_PORT, TIKU_BOARD_I2C0_SDA_PIN,
                         1u);
    twim_cfg_pin(TIKU_BOARD_I2C0_SCL_PORT, TIKU_BOARD_I2C0_SCL_PIN, 1u);
    twim_cfg_pin(TIKU_BOARD_I2C0_SDA_PORT, TIKU_BOARD_I2C0_SDA_PIN, 1u);

    twim_bb_start();
    ok = twim_bb_byte((uint8_t)(addr << 1));
    for (i = 0u; ok && i < len; i++) {
        ok = twim_bb_byte(buf[i]);
    }
    if (ok) {
        twim_bb_start();
        ok = twim_bb_byte((uint8_t)(addr2 << 1));
        for (i = 0u; ok && i < len2; i++) {
            ok = twim_bb_byte(buf2[i]);
        }
    }
    /* STOP: SDA rises while SCL is high. */
    twim_bb_line(0u, 0u);
    twim_bb_line(1u, 1u);
    twim_bb_line(0u, 1u);

    twim_cfg_pin(TIKU_BOARD_I2C0_SCL_PORT, TIKU_BOARD_I2C0_SCL_PIN, 0u);
    twim_cfg_pin(TIKU_BOARD_I2C0_SDA_PORT, TIKU_BOARD_I2C0_SDA_PIN, 0u);
    TIKU_TWIM->ENABLE = TIKU_TWIM_ENABLE_ON;
    return ok ? TIKU_I2C_OK : TIKU_I2C_ERR_NACK;
}
