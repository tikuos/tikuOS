/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2c_arch.c - Ambiq I2C master on an IOM, polled.
 *
 * A board that names an IOM (TIKU_BOARD_I2C_IOM_MODULE) gets a 7-bit-address
 * I2C master on its SCL and SDA pads; on every other board each call returns
 * TIKU_I2C_ERR_PARAM and touches no hardware.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_i2c_arch.h"
#include "tiku.h"            /* the board header: TIKU_BOARD_I2C_* */

#if defined(TIKU_BOARD_I2C_IOM_MODULE)

#include "apollo510.h"       /* CMSIS register map (IOM / PWRCTRL / GPIO) */
#include "tiku_cpu_common.h" /* tiku_cpu_ambiq_delay_us() */
#include <stddef.h>
#if (TIKU_BOARD_I2C_REST + 0)
#include "tiku_cpu_freq_boot_arch.h"   /* tiku_ambiq_deep_rest_add() */
#endif

/**
 * @name The board's IOM instance and its PWRCTRL field names
 * @{
 */
#if TIKU_BOARD_I2C_IOM_MODULE == 5
#define I2C_IOM                 IOM5
#define I2C_PWREN               PWRENIOM5
#define I2C_PWRST               PWRSTIOM5
#else
#error "tiku_i2c_arch (IOM): TIKU_BOARD_I2C_IOM_MODULE must be 5"
#endif
/** @} */

/** PADKEY unlock value required before writing any GPIO PINCFG register. */
#define I2C_PADKEY_UNLOCK       0x73u

/** @brief Pad setting: the board's FUNCSEL, input on, open-drain output. */
#define I2C_PAD(funcsel)  (((uint32_t)(funcsel) << GPIO_PINCFG0_FNCSEL0_Pos) | \
                           (1u << GPIO_PINCFG0_INPEN0_Pos) |                  \
                           ((uint32_t)GPIO_PINCFG0_OUTCFG0_OD <<              \
                            GPIO_PINCFG0_OUTCFG0_Pos))

/*
 * The IOM's I2C master drives SCL at the 12 MHz HFRC tap divided by
 * 2 x (TOTPER + 1), with equal high and low halves whatever LOWPER holds; it
 * is set to half of TOTPER.  Standard mode runs at 100 kHz, Fast mode at
 * 375 kHz and Fast-mode Plus at 1 MHz: the fastest rates the tap gives at or
 * under each mode's limit whose low half lasts the mode's minimum low time
 * (4.7, 1.3 and 0.5 us).
 */
#define I2C_CLKCFG(totper)                                               \
    (((uint32_t)(totper) << IOM0_CLKCFG_TOTPER_Pos) |                    \
     ((uint32_t)(totper) / 2u << IOM0_CLKCFG_LOWPER_Pos) |               \
     (1u << IOM0_CLKCFG_DIVEN_Pos) |                                     \
     ((uint32_t)IOM0_CLKCFG_FSEL_HFRC_12MHZ << IOM0_CLKCFG_FSEL_Pos) |   \
     (1u << IOM0_CLKCFG_IOCLKEN_Pos))
#define I2C_CLKCFG_100K         I2C_CLKCFG(59u)
#define I2C_CLKCFG_375K         I2C_CLKCFG(15u)
#define I2C_CLKCFG_1M           I2C_CLKCFG(5u)

/*
 * Master settings: 7-bit addresses, MSB first, no multi-master arbitration,
 * the longest SDA output delay (SDADLY 3), and 3 base clocks before SCL is
 * sampled for a device stretching it (SMPCNT).
 */
#define I2C_MI2CCFG   ((3u << IOM0_MI2CCFG_SMPCNT_Pos) | \
                       (3u << IOM0_MI2CCFG_SDADLY_Pos))

/** Most bytes one IOM command moves (CMD.TSIZE is 12 bits). */
#define I2C_MAX_BYTES           4095u

/** Polls without progress before a command is declared stuck. */
#define I2C_STALL_LIMIT         2000000u

/** INTSTAT bits that end a command with an error other than a NAK. */
#define I2C_ERR_BITS  (IOM0_INTSTAT_ARB_Msk | IOM0_INTSTAT_ICMD_Msk |  \
                       IOM0_INTSTAT_IACC_Msk | IOM0_INTSTAT_FOVFL_Msk | \
                       IOM0_INTSTAT_FUNDFL_Msk)

/*---------------------------------------------------------------------------*/
/* PRIVATE STATE                                                             */
/*---------------------------------------------------------------------------*/

static uint32_t s_clkcfg;      /* CLKCFG of the last successful init */
static uint32_t s_smod_en;     /* SUBMODCTRL value that enables the I2C master */
static uint32_t s_reset_us;    /* FIFORSTN low time: 12 SCL periods */
static uint8_t  s_inited;
#if (TIKU_BOARD_I2C_REST + 0)
static uint8_t  s_powered;     /* the IOM powered and programmed */
#endif

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief Write one pad's PINCFG under the PADKEY unlock. */
static void
i2c_pad(uint32_t pad, uint32_t cfg)
{
    GPIO->PADKEY = I2C_PADKEY_UNLOCK;
    (&GPIO->PINCFG0)[pad] = cfg;
    GPIO->PADKEY = 0u;
}

/** @brief Spin until the IOM is idle (IDLEST set, CMDACT clear); 0 or -1. */
static int
i2c_wait_idle(void)
{
    uint32_t guard = 0;

    while ((I2C_IOM->STATUS &
            (IOM0_STATUS_IDLEST_Msk | IOM0_STATUS_CMDACT_Msk)) !=
           IOM0_STATUS_IDLEST_Msk) {
        if (++guard >= I2C_STALL_LIMIT) {
            return -1;
        }
    }
    return 0;
}

/**
 * @brief Reset the I2C master: with the submodule off, which ends any
 *        transaction it holds, empty both FIFOs and clear the status.
 *
 * FIFORSTN stays low for 12 SCL periods.  A reset of a few microseconds
 * after a NAK leaves the FIFO pointers inconsistent (FIFOPTR counts that add
 * to more than the FIFO), and later commands send stale bytes.
 */
static void
i2c_recover(void)
{
    (void)i2c_wait_idle();
    I2C_IOM->SUBMODCTRL = 0u;
    I2C_IOM->FIFOCTRL &= ~IOM0_FIFOCTRL_FIFORSTN_Msk;
    tiku_cpu_ambiq_delay_us(s_reset_us);
    I2C_IOM->FIFOCTRL |= IOM0_FIFOCTRL_FIFORSTN_Msk;
    I2C_IOM->INTCLR = 0xFFFFFFFFu;
    I2C_IOM->SUBMODCTRL = s_smod_en;
}

/**
 * @brief Power the IOM, route its pads and program it from s_clkcfg: the I2C
 *        master, polled, its FIFOs reset.
 *
 * IOM4 and IOM5 share a power domain: with IOM4 powered, IOM5 keeps its
 * registers and its status bit while its enable is clear, so every register
 * is written here whatever the domain held.
 */
static void
i2c_configure(void)
{
    PWRCTRL->DEVPWREN_b.I2C_PWREN = 1u;
    while (PWRCTRL->DEVPWRSTATUS_b.I2C_PWRST == 0u) {
        /* wait for the power domain */
    }
    i2c_pad(TIKU_BOARD_I2C_SCL_PIN, I2C_PAD(TIKU_BOARD_I2C_SCL_FUNCSEL));
    i2c_pad(TIKU_BOARD_I2C_SDA_PIN, I2C_PAD(TIKU_BOARD_I2C_SDA_FUNCSEL));

    I2C_IOM->SUBMODCTRL = 0u;
    I2C_IOM->MI2CCFG = I2C_MI2CCFG;
    I2C_IOM->CLKCFG = s_clkcfg;
    s_smod_en = (I2C_IOM->SUBMODCTRL_b.SMOD0TYPE ==
                 IOM0_SUBMODCTRL_SMOD0TYPE_MI2C)
                    ? (1u << IOM0_SUBMODCTRL_SMOD0EN_Pos)
                    : (1u << IOM0_SUBMODCTRL_SMOD1EN_Pos);
    I2C_IOM->INTEN = 0u;
    I2C_IOM->DMACFG_b.DMAEN = 0u;
    i2c_recover();
#if (TIKU_BOARD_I2C_REST + 0)
    s_powered = 1u;
#endif
}

#if (TIKU_BOARD_I2C_REST + 0)
/** @brief A pad parked: GPIO, input and output off, no pull; the bus's own
 *         pull-ups hold SCL and SDA high. */
#define I2C_PAD_PARKED  3u

/** @brief Park SCL and SDA released. */
static void
i2c_pads_park(void)
{
    i2c_pad(TIKU_BOARD_I2C_SCL_PIN, I2C_PAD_PARKED);
    i2c_pad(TIKU_BOARD_I2C_SDA_PIN, I2C_PAD_PARKED);
}

/**
 * @brief Before a deep sleep: power an open, idle IOM down with its pads
 *        parked; the next command powers it again (i2c_wake()).
 * @return 1 while a command is under way, else 0
 */
static int
i2c_rest(void)
{
    if (!s_inited || !s_powered) {
        return 0;
    }
    if ((I2C_IOM->STATUS & (IOM0_STATUS_IDLEST_Msk | IOM0_STATUS_CMDACT_Msk)) !=
        IOM0_STATUS_IDLEST_Msk) {
        return 1;
    }
    i2c_pads_park();
    I2C_IOM->SUBMODCTRL = 0u;
    PWRCTRL->DEVPWREN_b.I2C_PWREN = 0u;
    s_powered = 0u;
    return 0;
}

/** @brief Power and program a rested IOM again. */
static void
i2c_wake(void)
{
    if (!s_powered) {
        i2c_configure();
    }
}
#define I2C_WAKE()  i2c_wake()
#else
#define I2C_WAKE()  ((void)0)
#endif

/**
 * @brief One IOM command to @p addr: write @p len bytes from @p tx, or read
 *        @p len bytes into @p rx when @p tx is NULL.
 *
 * @p cont keeps the bus after the command, so the next one starts with a
 * repeated START.  The FIFOs move 32-bit words, first byte lowest.
 *
 * @return TIKU_I2C_OK, TIKU_I2C_ERR_NACK, TIKU_I2C_ERR_TIMEOUT or
 *         TIKU_I2C_ERR_BUSY (arbitration or FIFO error)
 */
static int
i2c_cmd(uint8_t addr, const uint8_t *tx, uint8_t *rx, uint16_t len,
        uint8_t cont)
{
    uint32_t left = len;       /* bytes still to push (write) or pop (read) */
    uint32_t guard = 0;
    uint32_t st;

    I2C_WAKE();
    if (i2c_wait_idle() != 0) {
        i2c_recover();
        return TIKU_I2C_ERR_BUSY;
    }
    I2C_IOM->INTCLR = 0xFFFFFFFFu;
    I2C_IOM->DEVCFG = addr;
    I2C_IOM->OFFSETHI = 0u;
    I2C_IOM->CMD = ((uint32_t)len << IOM0_CMD_TSIZE_Pos) |
                   ((uint32_t)(cont ? 1u : 0u) << IOM0_CMD_CONT_Pos) |
                   ((uint32_t)(tx ? IOM0_CMD_CMD_WRITE : IOM0_CMD_CMD_READ)
                    << IOM0_CMD_CMD_Pos);

    for (;;) {
        uint8_t moved = 0;

        st = I2C_IOM->INTSTAT;
        if (st & IOM0_INTSTAT_NAK_Msk) {
            i2c_recover();
            return TIKU_I2C_ERR_NACK;
        }
        if (st & I2C_ERR_BITS) {
            i2c_recover();
            return TIKU_I2C_ERR_BUSY;
        }
        if (tx) {
            while (left && I2C_IOM->FIFOPTR_b.FIFO0REM >= 4u) {
                uint32_t w = 0, k;
                for (k = 0; k < 4u && k < left; k++) {
                    w |= (uint32_t)tx[k] << (8u * k);
                }
                I2C_IOM->FIFOPUSH = w;
                tx += k;
                left -= k;
                moved = 1;
            }
        } else {
            /* A last word of fewer than 4 bytes is popped once the command
             * has completed. */
            uint32_t siz = I2C_IOM->FIFOPTR_b.FIFO1SIZ;
            while (left && (siz >= 4u ||
                            (siz && (st & IOM0_INTSTAT_CMDCMP_Msk)))) {
                uint32_t w = I2C_IOM->FIFOPOP, k;
                for (k = 0; k < 4u && k < left; k++) {
                    *rx++ = (uint8_t)(w >> (8u * k));
                }
                left -= k;
                siz = (siz >= 4u) ? siz - 4u : 0u;
                moved = 1;
            }
        }
        if (left == 0u && (st & IOM0_INTSTAT_CMDCMP_Msk)) {
            break;
        }
        guard = moved ? 0u : guard + 1u;
        if (guard >= I2C_STALL_LIMIT) {
            i2c_recover();
            return TIKU_I2C_ERR_TIMEOUT;
        }
    }
    if (!cont && i2c_wait_idle() != 0) {
        i2c_recover();
        return TIKU_I2C_ERR_TIMEOUT;
    }
    return TIKU_I2C_OK;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

int
tiku_i2c_arch_init(const tiku_i2c_config_t *config)
{
    if (config == NULL) {
        return TIKU_I2C_ERR_PARAM;
    }
    if (config->speed == TIKU_I2C_SPEED_STANDARD) {
        s_clkcfg = I2C_CLKCFG_100K;
        s_reset_us = 120u;
    } else if (config->speed == TIKU_I2C_SPEED_FAST) {
        s_clkcfg = I2C_CLKCFG_375K;
        s_reset_us = 32u;
    } else if (config->speed == TIKU_I2C_SPEED_FAST_PLUS) {
        s_clkcfg = I2C_CLKCFG_1M;
        s_reset_us = 12u;
    } else {
        return TIKU_I2C_ERR_PARAM;
    }

    i2c_configure();

    s_inited = 1u;
#if (TIKU_BOARD_I2C_REST + 0)
    (void)tiku_ambiq_deep_rest_add(i2c_rest);
#endif
    if (i2c_wait_idle() != 0) {
        tiku_i2c_arch_close();
        return TIKU_I2C_ERR_BUSY;
    }
    return TIKU_I2C_OK;
}

void
tiku_i2c_arch_close(void)
{
    if (!s_inited) {
        return;
    }
#if (TIKU_BOARD_I2C_REST + 0)
    if (s_powered) {
        I2C_IOM->SUBMODCTRL = 0u;
        I2C_IOM->CLKCFG = 0u;
        PWRCTRL->DEVPWREN_b.I2C_PWREN = 0u;
        s_powered = 0u;
    }
    i2c_pads_park();
#else
    I2C_IOM->SUBMODCTRL = 0u;
    I2C_IOM->CLKCFG = 0u;
    PWRCTRL->DEVPWREN_b.I2C_PWREN = 0u;
#endif
    s_inited = 0u;
}

int
tiku_i2c_arch_write(uint8_t addr, const uint8_t *buf, uint16_t len)
{
    if (!s_inited || buf == NULL || len == 0u || len > I2C_MAX_BYTES) {
        return TIKU_I2C_ERR_PARAM;
    }
    return i2c_cmd(addr, buf, NULL, len, 0u);
}

int
tiku_i2c_arch_read(uint8_t addr, uint8_t *buf, uint16_t len)
{
    if (!s_inited || buf == NULL || len == 0u || len > I2C_MAX_BYTES) {
        return TIKU_I2C_ERR_PARAM;
    }
    return i2c_cmd(addr, NULL, buf, len, 0u);
}

int
tiku_i2c_arch_probe(uint8_t addr)
{
    uint8_t b;

    if (!s_inited) {
        return TIKU_I2C_ERR_PARAM;
    }
    return i2c_cmd(addr, NULL, &b, 1u, 0u);
}

int
tiku_i2c_arch_write_read(uint8_t addr,
                         const uint8_t *tx_buf, uint16_t tx_len,
                         uint8_t *rx_buf, uint16_t rx_len)
{
    int rc;

    if (!s_inited || tx_buf == NULL || rx_buf == NULL || tx_len == 0u ||
        rx_len == 0u || tx_len > I2C_MAX_BYTES || rx_len > I2C_MAX_BYTES) {
        return TIKU_I2C_ERR_PARAM;
    }
    rc = i2c_cmd(addr, tx_buf, NULL, tx_len, 1u);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    return i2c_cmd(addr, NULL, rx_buf, rx_len, 0u);
}

int
tiku_i2c_arch_write_write(uint8_t addr, const uint8_t *buf, uint16_t len,
                          uint8_t addr2, const uint8_t *buf2, uint16_t len2)
{
    int rc;

    if (!s_inited || buf == NULL || len == 0u || len > I2C_MAX_BYTES ||
        (len2 != 0u && buf2 == NULL) || len2 > I2C_MAX_BYTES) {
        return TIKU_I2C_ERR_PARAM;
    }
    rc = i2c_cmd(addr, buf, NULL, len, 1u);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    /* A write command of no bytes sends the address alone. */
    return i2c_cmd(addr2, (len2 != 0u) ? buf2 : buf, NULL, len2, 0u);
}

#else  /* !TIKU_BOARD_I2C_IOM_MODULE: no I2C wired */

int
tiku_i2c_arch_init(const tiku_i2c_config_t *config)
{
    (void)config;
    return TIKU_I2C_ERR_PARAM;
}

void
tiku_i2c_arch_close(void)
{
}

int
tiku_i2c_arch_write(uint8_t addr, const uint8_t *buf, uint16_t len)
{
    (void)addr; (void)buf; (void)len;
    return TIKU_I2C_ERR_PARAM;
}

int
tiku_i2c_arch_read(uint8_t addr, uint8_t *buf, uint16_t len)
{
    (void)addr; (void)buf; (void)len;
    return TIKU_I2C_ERR_PARAM;
}

int
tiku_i2c_arch_probe(uint8_t addr)
{
    (void)addr;
    return TIKU_I2C_ERR_PARAM;
}

int
tiku_i2c_arch_write_read(uint8_t addr,
                         const uint8_t *tx_buf, uint16_t tx_len,
                         uint8_t *rx_buf, uint16_t rx_len)
{
    (void)addr; (void)tx_buf; (void)tx_len; (void)rx_buf; (void)rx_len;
    return TIKU_I2C_ERR_PARAM;
}

int
tiku_i2c_arch_write_write(uint8_t addr, const uint8_t *buf, uint16_t len,
                          uint8_t addr2, const uint8_t *buf2, uint16_t len2)
{
    (void)addr; (void)buf; (void)len; (void)addr2; (void)buf2; (void)len2;
    return TIKU_I2C_ERR_PARAM;
}

#endif /* TIKU_BOARD_I2C_IOM_MODULE */
