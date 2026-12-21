/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_fram.c - external serial FRAM on the SPI or I2C bus.
 *
 * A closed bus is opened here: SPI in mode 0 at TIKU_FRAM_SPI_PRESCALER, I2C
 * at TIKU_BOARD_FRAM_I2C_SPEED, else standard mode.  An open bus is kept,
 * except SPI in mode 1 or 2, which the FM25V lacks: it is reopened in mode 0.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_fram.h"
#include "tiku.h"            /* the board header: TIKU_BOARD_FRAM_I2C_SPEED */
#include <interfaces/bus/tiku_spi_bus.h>
#include <interfaces/bus/tiku_i2c_bus.h>
#include <interfaces/gpio/tiku_gpio.h>
#include <kernel/cpu/tiku_common.h>    /* tiku_common_delay_us() */

/*---------------------------------------------------------------------------*/
/* CONFIG                                                                    */
/*---------------------------------------------------------------------------*/

/** @brief Prescaler of an SPI bus opened here; its meaning is the port's
 *         (500 kHz from the MSP430's 8 MHz SMCLK, 1 MHz on the nRF54L). */
#ifndef TIKU_FRAM_SPI_PRESCALER
#define TIKU_FRAM_SPI_PRESCALER   16u
#endif

/** @brief Speed of an I2C bus opened here. */
#ifdef TIKU_BOARD_FRAM_I2C_SPEED
#define FRAM_I2C_SPEED            TIKU_BOARD_FRAM_I2C_SPEED
#else
#define FRAM_I2C_SPEED            TIKU_I2C_SPEED_STANDARD
#endif

/** @brief Data bytes in one I2C write transaction. */
#define FRAM_I2C_CHUNK            16u

/** @brief Microseconds between probes of an I2C part that does not answer:
 *         one asleep answers within tREC (400 us), one just powered within
 *         tPU (250 us) of its supply. */
#define FRAM_I2C_WAKE_POLL_US     100u

/** @brief Probes before an I2C part counts as absent: 200 span 20 ms, room
 *         for its supply to come up as well. */
#define FRAM_I2C_WAKE_POLLS       200u

/*---------------------------------------------------------------------------*/
/* FM25V OPCODES                                                             */
/*---------------------------------------------------------------------------*/

#define FRAM_OP_WREN   0x06u
#define FRAM_OP_READ   0x03u
#define FRAM_OP_WRITE  0x02u
#define FRAM_OP_RDID   0x9Fu
#define FRAM_OP_RDSR   0x05u
#define FRAM_OP_SLEEP  0xB9u

/** @brief Microseconds an FM25V asleep is given after its select falls: it
 *         answers no opcode until tREC, 400 us at most, has passed. */
#define FRAM_SPI_WAKE_US  450u

/** @brief Reserved 7-bit address of the I2C device-ID read (0xF8 >> 1). */
#define FRAM_I2C_ID_ADDR  0x7Cu

/** @brief The FM24V sleep command 86h as the 7-bit address it goes out as. */
#define FRAM_I2C_SLEEP_ADDR  0x43u

/*---------------------------------------------------------------------------*/
/* THE BOARD'S PARTS                                                         */
/*---------------------------------------------------------------------------*/

#if (TIKU_BOARD_HAS_FRAM_SPI + 0)
const tiku_fram_t tiku_fram_board_spi = {
    TIKU_BOARD_FRAM_SPI_SIZE, TIKU_FRAM_BUS_SPI, TIKU_BOARD_FRAM_SPI_ADDR_BYTES,
    TIKU_BOARD_FRAM_SPI_CS_PORT, TIKU_BOARD_FRAM_SPI_CS_PIN, 0u
};
#endif

#if (TIKU_BOARD_HAS_FRAM_I2C + 0)
const tiku_fram_t tiku_fram_board_i2c = {
    TIKU_BOARD_FRAM_I2C_SIZE, TIKU_FRAM_BUS_I2C, 2u, 0u, 0u,
    TIKU_BOARD_FRAM_I2C_ADDR
};
#endif

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief The SPI part known awake: the one this side last woke and has not
 *         sent to sleep since; NULL after a start and after a sleep. */
static const tiku_fram_t *fram_spi_awake;

/** @brief Store the low @p n bytes of @p addr in @p out, most significant first. */
static void
fram_put_addr(uint8_t *out, uint32_t addr, uint8_t n)
{
    uint8_t i;

    for (i = 0; i < n; i++) {
        out[i] = (uint8_t)(addr >> (8u * (uint8_t)(n - 1u - i)));
    }
}

/**
 * @brief Check @p f and the span @p addr .. @p addr + @p len.
 * @return TIKU_FRAM_OK or a negative TIKU_FRAM_ERR_*
 */
static int
fram_check(const tiku_fram_t *f, uint32_t addr, const void *buf, uint16_t len)
{
    if (f == (const tiku_fram_t *)0 || buf == (const void *)0 || len == 0u ||
        (f->addr_bytes != 2u && f->addr_bytes != 3u)) {
        return TIKU_FRAM_ERR_PARAM;
    }
    if (addr >= f->size || (uint32_t)len > f->size - addr) {
        return TIKU_FRAM_ERR_RANGE;
    }
    return TIKU_FRAM_OK;
}

/**
 * @brief One SPI command: the select low, @p hdr out, then @p out written or
 *        @p in read (one of them non-NULL), the select high.
 * @return TIKU_FRAM_OK or TIKU_FRAM_ERR_BUS
 */
static int
fram_spi_cmd(const tiku_fram_t *f, const uint8_t *hdr, uint16_t hdr_len,
             const uint8_t *out, uint8_t *in, uint16_t len)
{
    int rc;

    (void)tiku_gpio_clear(f->cs_port, f->cs_pin);
    rc = tiku_spi_write(hdr, hdr_len);
    if (rc == TIKU_SPI_OK && len != 0u) {
        rc = (out != (const uint8_t *)0) ? tiku_spi_write(out, len)
                                         : tiku_spi_read(in, len);
    }
    (void)tiku_gpio_set(f->cs_port, f->cs_pin);
    return (rc == TIKU_SPI_OK) ? TIKU_FRAM_OK : TIKU_FRAM_ERR_BUS;
}

/**
 * @brief Open the SPI bus if it is closed or in a mode the FM25V lacks, drive
 *        the chip select high as an output, and wake a part not known awake.
 *
 * The part may be asleep after a start or a tiku_fram_sleep() on either side
 * of a shared bus.  A status read drops its select, which starts the wake;
 * the part is then given FRAM_SPI_WAKE_US.
 *
 * @return TIKU_FRAM_OK or TIKU_FRAM_ERR_BUS
 */
static int
fram_spi_begin(const tiku_fram_t *f)
{
    const tiku_spi_config_t *cur = tiku_spi_get_config();

    if (cur == (const tiku_spi_config_t *)0 ||
        cur->mode == TIKU_SPI_MODE_1 || cur->mode == TIKU_SPI_MODE_2) {
        tiku_spi_config_t cfg;

        cfg.mode      = TIKU_SPI_MODE_0;
        cfg.bit_order = TIKU_SPI_MSB_FIRST;
        cfg.prescaler = TIKU_FRAM_SPI_PRESCALER;
        if (tiku_spi_init(&cfg) != TIKU_SPI_OK) {
            return TIKU_FRAM_ERR_BUS;
        }
    }
    /* High before it turns output, so the select does not glitch low. */
    if (tiku_gpio_set(f->cs_port, f->cs_pin) != 0 ||
        tiku_gpio_dir_out(f->cs_port, f->cs_pin) != 0) {
        return TIKU_FRAM_ERR_BUS;
    }
    if (fram_spi_awake != f) {
        static const uint8_t op = FRAM_OP_RDSR;
        uint8_t status;

        if (fram_spi_cmd(f, &op, 1u, (const uint8_t *)0, &status, 1u) !=
            TIKU_FRAM_OK) {
            return TIKU_FRAM_ERR_BUS;
        }
        tiku_common_delay_us(FRAM_SPI_WAKE_US);
        fram_spi_awake = f;
    }
    return TIKU_FRAM_OK;
}

/** @brief Open the I2C bus at FRAM_I2C_SPEED if it is closed, then probe
 *         @p f until it answers: asleep, or just powered, it refuses its
 *         address until it is ready.
 *  @return TIKU_FRAM_OK, or TIKU_FRAM_ERR_BUS after FRAM_I2C_WAKE_POLLS */
static int
fram_i2c_begin(const tiku_fram_t *f)
{
    uint16_t n;

    if (tiku_i2c_get_config() == (const tiku_i2c_config_t *)0) {
        tiku_i2c_config_t cfg;

        cfg.speed = FRAM_I2C_SPEED;
        if (tiku_i2c_init(&cfg) != TIKU_I2C_OK) {
            return TIKU_FRAM_ERR_BUS;
        }
    }
    for (n = 0; n < FRAM_I2C_WAKE_POLLS; n++) {
        if (tiku_i2c_probe(f->i2c_addr) == TIKU_I2C_OK) {
            return TIKU_FRAM_OK;
        }
        tiku_common_delay_us(FRAM_I2C_WAKE_POLL_US);
    }
    return TIKU_FRAM_ERR_BUS;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

int
tiku_fram_id(const tiku_fram_t *f, uint8_t *id, uint8_t len)
{
    uint8_t buf[TIKU_FRAM_SPI_ID_BYTES];
    uint8_t n, i;
    int rc;

    if (f == (const tiku_fram_t *)0 || id == (uint8_t *)0 || len == 0u) {
        return TIKU_FRAM_ERR_PARAM;
    }
    if (f->bus == TIKU_FRAM_BUS_SPI) {
        static const uint8_t op = FRAM_OP_RDID;

        n = TIKU_FRAM_SPI_ID_BYTES;
        rc = fram_spi_begin(f);
        if (rc == TIKU_FRAM_OK) {
            rc = fram_spi_cmd(f, &op, 1u, (const uint8_t *)0, buf, n);
        }
    } else if (f->bus == TIKU_FRAM_BUS_I2C) {
        uint8_t dev = (uint8_t)(f->i2c_addr << 1);

        n = TIKU_FRAM_I2C_ID_BYTES;
        rc = fram_i2c_begin(f);
        if (rc == TIKU_FRAM_OK &&
            tiku_i2c_write_read(FRAM_I2C_ID_ADDR, &dev, 1u, buf, n) !=
                TIKU_I2C_OK) {
            rc = TIKU_FRAM_ERR_BUS;
        }
    } else {
        return TIKU_FRAM_ERR_PARAM;
    }
    if (rc != TIKU_FRAM_OK) {
        return rc;
    }
    if (n > len) {
        n = len;
    }
    for (i = 0; i < n; i++) {
        id[i] = buf[i];
    }
    return (int)n;
}

int
tiku_fram_read(const tiku_fram_t *f, uint32_t addr, uint8_t *buf,
               uint16_t len)
{
    uint8_t hdr[4];
    int rc = fram_check(f, addr, buf, len);

    if (rc != TIKU_FRAM_OK) {
        return rc;
    }
    if (f->bus == TIKU_FRAM_BUS_SPI) {
        rc = fram_spi_begin(f);
        if (rc != TIKU_FRAM_OK) {
            return rc;
        }
        hdr[0] = FRAM_OP_READ;
        fram_put_addr(&hdr[1], addr, f->addr_bytes);
        return fram_spi_cmd(f, hdr, (uint16_t)(1u + f->addr_bytes),
                            (const uint8_t *)0, buf, len);
    }
    if (f->bus == TIKU_FRAM_BUS_I2C) {
        rc = fram_i2c_begin(f);
        if (rc != TIKU_FRAM_OK) {
            return rc;
        }
        fram_put_addr(hdr, addr, f->addr_bytes);
        return (tiku_i2c_write_read(f->i2c_addr, hdr, f->addr_bytes,
                                    buf, len) == TIKU_I2C_OK)
               ? TIKU_FRAM_OK : TIKU_FRAM_ERR_BUS;
    }
    return TIKU_FRAM_ERR_PARAM;
}

int
tiku_fram_write(const tiku_fram_t *f, uint32_t addr, const uint8_t *buf,
                uint16_t len)
{
    uint8_t hdr[3u + FRAM_I2C_CHUNK];
    int rc = fram_check(f, addr, buf, len);

    if (rc != TIKU_FRAM_OK) {
        return rc;
    }
    if (f->bus == TIKU_FRAM_BUS_SPI) {
        rc = fram_spi_begin(f);
        if (rc != TIKU_FRAM_OK) {
            return rc;
        }
        hdr[0] = FRAM_OP_WREN;
        rc = fram_spi_cmd(f, hdr, 1u, (const uint8_t *)0, (uint8_t *)0, 0u);
        if (rc != TIKU_FRAM_OK) {
            return rc;
        }
        hdr[0] = FRAM_OP_WRITE;
        fram_put_addr(&hdr[1], addr, f->addr_bytes);
        return fram_spi_cmd(f, hdr, (uint16_t)(1u + f->addr_bytes),
                            buf, (uint8_t *)0, len);
    }
    if (f->bus == TIKU_FRAM_BUS_I2C) {
        rc = fram_i2c_begin(f);
        while (rc == TIKU_FRAM_OK && len != 0u) {
            uint16_t n = (len > FRAM_I2C_CHUNK) ? FRAM_I2C_CHUNK : len;
            uint16_t i;

            fram_put_addr(hdr, addr, f->addr_bytes);
            for (i = 0; i < n; i++) {
                hdr[f->addr_bytes + i] = buf[i];
            }
            if (tiku_i2c_write(f->i2c_addr, hdr,
                               (uint16_t)(f->addr_bytes + n)) != TIKU_I2C_OK) {
                rc = TIKU_FRAM_ERR_BUS;
            }
            addr += n;
            buf  += n;
            len  = (uint16_t)(len - n);
        }
        return rc;
    }
    return TIKU_FRAM_ERR_PARAM;
}

int
tiku_fram_sleep(const tiku_fram_t *f)
{
    uint8_t dev;
    int rc;

    if (f == (const tiku_fram_t *)0) {
        return TIKU_FRAM_ERR_PARAM;
    }
    if (f->bus == TIKU_FRAM_BUS_SPI) {
        static const uint8_t op = FRAM_OP_SLEEP;

        /* Awake first: a part asleep takes the select's fall as its wake
         * and may miss the opcode. */
        rc = fram_spi_begin(f);
        if (rc != TIKU_FRAM_OK) {
            return rc;
        }
        fram_spi_awake = (const tiku_fram_t *)0;
        return fram_spi_cmd(f, &op, 1u, (const uint8_t *)0, (uint8_t *)0, 0u);
    }
    if (f->bus != TIKU_FRAM_BUS_I2C) {
        return TIKU_FRAM_ERR_PARAM;
    }
    /* Awake first: a sleeping part does not answer F8h. */
    rc = fram_i2c_begin(f);
    if (rc != TIKU_FRAM_OK) {
        return rc;
    }
    /* F8h, the part's own address, a repeated START and 86h. */
    dev = (uint8_t)(f->i2c_addr << 1);
    rc = tiku_i2c_write_write(FRAM_I2C_ID_ADDR, &dev, 1u,
                              FRAM_I2C_SLEEP_ADDR, (const uint8_t *)0, 0u);
    if (rc == TIKU_I2C_OK) {
        return TIKU_FRAM_OK;
    }
    return (rc == TIKU_I2C_ERR_PARAM) ? TIKU_FRAM_ERR_PARAM : TIKU_FRAM_ERR_BUS;
}
