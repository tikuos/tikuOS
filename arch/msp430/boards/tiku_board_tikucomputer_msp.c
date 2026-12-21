/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_board_tikucomputer_msp.c - TikuComputer board controls (MSP430).
 *
 * interfaces/board/tiku_board_ctl.h on the control lines of the TikuComputer-nRF
 * and the TikuComputer-Apollo, which the LINES block lists.  The state is read
 * back from the pin registers, never cached.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <interfaces/board/tiku_board_ctl.h>
#include <interfaces/gpio/tiku_gpio_owner.h>
#if (TIKU_BOARD_HAS_FRAM_I2C + 0) || (TIKU_BOARD_HAS_FRAM_SPI + 0)
#include <interfaces/bus/tiku_i2c_bus.h>
#include <interfaces/bus/tiku_spi_bus.h>
#include <interfaces/fram/tiku_fram.h>
#endif
#include "tiku.h"

/*---------------------------------------------------------------------------*/
/* LINES                                                                     */
/*---------------------------------------------------------------------------*/

#define CTL_RAIL      BIT3              /* P3.3 SENS_EN */
#define CTL_PWR       BIT4              /* P3.4 coprocessor supply enable */
#define CTL_RST       BIT5              /* P3.5 coprocessor reset */
#define CTL_WAKE_IN   BIT6              /* P3.6 wake from the coprocessor */
#define CTL_WAKE_OUT  BIT7              /* P3.7 wake to the coprocessor */
#define CTL_SEL       BIT2              /* P4.2 MUX_SEL: 1 = coprocessor */
#define CTL_EN_N      BIT3              /* P4.3 MUX_EN_N: 1 = switches open */
#define CTL_LINK_TX   BIT5              /* P2.5 UCA1TXD to the coprocessor */
#define CTL_LINK_RX   BIT6              /* P2.6 UCA1RXD from the coprocessor */
#define CTL_LINK      (CTL_LINK_TX | CTL_LINK_RX)
#define CTL_I2C       (BIT0 | BIT1)     /* P7.0 SDA, P7.1 SCL, behind the switches */

/** @brief Microseconds from switching the rail on to an F-RAM that answers:
 *         the TPS22917 turns on in 3.8 ms (3.8 us/pF typical at 3.6 V, 1 nF
 *         on CT) and the FM24V02A needs 250 us after that. */
#define CTL_RAIL_READY_US 6000u
#define CTL_SPI       (BIT0 | BIT1 | BIT2)  /* P5.0 SIMO, P5.1 SOMI, P5.2 CLK */
#define CTL_FCS       BIT0              /* P4.0 FRAM chip select */
#define CTL_CS        BIT3              /* P5.3 sensor chip select */

/* P3.5's level while it asserts the reset: low into the nRF54L's nRESET, or
 * high with TIKU_BOARD_CTL_RESET_HIGH, where Q1 pulls the Apollo510's RSTN
 * low.  Released, P3.5 is an input. */
#if (TIKU_BOARD_CTL_RESET_HIGH + 0)
#define CTL_RST_ASSERTED  CTL_RST
#else
#define CTL_RST_ASSERTED  0u
#endif

/** @brief Length of the reset pulse, in microseconds. */
#define CTL_RESET_US  100u

/** @brief Microseconds a raised request settles before the busy line is
 *         read: longer than the trip through both pins, so the two sides
 *         never both read the other's line low. */
#define CTL_SETTLE_US 2u

/** @brief Microseconds between reads of the busy line. */
#define CTL_POLL_US   10u

/** @brief Owner name of the claimed control pins. */
static const char ctl_owner[] = "board";

/** @brief Port 2 settings of the link pins at the last coprocessor off. */
static struct {
    uint8_t sel0, sel1, dir, ren, out;
    uint8_t valid;
} link_saved;

/** @brief Port 5 function select of the SPI pins at the last rail off. */
static struct {
    uint8_t sel0, sel1;
    uint8_t valid;
} spi_saved;

/** @brief The owner the bus goes back to, and 1 while a borrow holds it. */
static uint8_t bus_default = TIKU_BOARD_BUS_HOST;
static uint8_t borrowed;

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief Claim the control pins for "board" once, so the gpio command
 *         leaves them alone. */
static void
ctl_claim(void)
{
    static const uint8_t pins[][2] = {
        {3u, 3u}, {3u, 4u}, {3u, 5u}, {3u, 6u}, {3u, 7u}, {4u, 2u}, {4u, 3u}
    };
    static uint8_t claimed;
    uint8_t i;

    if (claimed != 0u) {
        return;
    }
    claimed = 1u;
    for (i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        (void)tiku_gpio_claim(pins[i][0], pins[i][1], ctl_owner);
    }
}

/** @brief 1 while the sensor rail is driven on. */
static uint8_t
ctl_rail_on(void)
{
    return ((P3DIR & P3OUT & CTL_RAIL) != 0u) ? 1u : 0u;
}

/** @brief 1 while the nRF supply is driven on. */
static uint8_t
ctl_power_on(void)
{
    return ((P3DIR & P3OUT & CTL_PWR) != 0u) ? 1u : 0u;
}

/** @brief The bus owner the switch control lines select. */
static uint8_t
ctl_bus_now(void)
{
    if ((P4OUT & CTL_EN_N) != 0u) {
        return TIKU_BOARD_BUS_OFF;
    }
    return ((P4OUT & CTL_SEL) != 0u) ? TIKU_BOARD_BUS_COPROC
                                     : TIKU_BOARD_BUS_HOST;
}

/**
 * @brief Set the I2C pins for the bus as it stands: inputs while the rail is
 *        on and the switches connect them to the bus, whose pull-ups hold
 *        them high; GPIO outputs driven low otherwise.
 *
 * Driven low on the powered bus, each pin sinks its 4.7 kohm pull-up's
 * current.  An I2C user opens the bus (tiku_i2c_init()) after it has the
 * switches and closes it before it gives them back.
 */
static void
ctl_i2c_pins(void)
{
    if (ctl_rail_on() != 0u && ctl_bus_now() == TIKU_BOARD_BUS_HOST) {
        P7DIR &= (uint8_t)~CTL_I2C;
        return;
    }
    P7SEL0 &= (uint8_t)~CTL_I2C;
    P7SEL1 &= (uint8_t)~CTL_I2C;
    P7OUT  &= (uint8_t)~CTL_I2C;
    P7DIR  |= CTL_I2C;
}

/**
 * @brief While this side holds the bus, send the rail's F-RAMs to sleep:
 *        they power up in standby.  A bus this opened is closed again.
 */
static void
ctl_fram_sleep(void)
{
#if (TIKU_BOARD_HAS_FRAM_I2C + 0) || (TIKU_BOARD_HAS_FRAM_SPI + 0)
    uint8_t was_open;

    if (ctl_bus_now() != TIKU_BOARD_BUS_HOST) {
        return;
    }
    /* The bus's pull-ups and the parts come up with the rail. */
    tiku_cpu_msp430_delay_us(CTL_RAIL_READY_US);
#if (TIKU_BOARD_HAS_FRAM_I2C + 0)
    was_open = (tiku_i2c_get_config() != (const tiku_i2c_config_t *)0)
               ? 1u : 0u;
    (void)tiku_fram_sleep(&tiku_fram_board_i2c);
    if (was_open == 0u) {
        tiku_i2c_close();
    }
#endif
#if (TIKU_BOARD_HAS_FRAM_SPI + 0)
    was_open = (tiku_spi_get_config() != (const tiku_spi_config_t *)0)
               ? 1u : 0u;
    (void)tiku_fram_sleep(&tiku_fram_board_spi);
    if (was_open == 0u) {
        /* Its pins back to the outputs, driven low, they were. */
        tiku_spi_close();
        P5SEL0 &= (uint8_t)~CTL_SPI;
        P5SEL1 &= (uint8_t)~CTL_SPI;
    }
#endif
#endif
}

/**
 * @brief Set the switch control lines for @p owner: open the switches, move
 *        the select line, then close them unless @p owner is OFF.
 */
static void
ctl_bus_set(uint8_t owner)
{
    P4DIR |= CTL_SEL | CTL_EN_N;
    P4OUT |= CTL_EN_N;
    if (owner != TIKU_BOARD_BUS_OFF) {
        if (owner == TIKU_BOARD_BUS_COPROC) {
            P4OUT |= CTL_SEL;
        } else {
            P4OUT &= (uint8_t)~CTL_SEL;
        }
        P4OUT &= (uint8_t)~CTL_EN_N;
    }
    ctl_i2c_pins();
}

/** @brief Give the bus to the coprocessor when it is the default owner and
 *         the rail, its supply and no borrow are in the way. */
static void
ctl_bus_settle(void)
{
    if (bus_default == TIKU_BOARD_BUS_COPROC && borrowed == 0u &&
        ctl_rail_on() != 0u && ctl_power_on() != 0u &&
        ctl_bus_now() != TIKU_BOARD_BUS_COPROC) {
        ctl_bus_set(TIKU_BOARD_BUS_COPROC);
    }
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

int
tiku_board_ctl_rail(uint8_t on)
{
    ctl_claim();
    if (on != 0u) {
        /* Both chip selects idle high before the parts get power, and the
         * SPI pins go back to the function they had. */
        P4OUT |= CTL_FCS;
        P4DIR |= CTL_FCS;
        P5OUT |= CTL_CS;
        P5DIR |= CTL_CS;
        if (spi_saved.valid != 0u) {
            P5SEL1 |= spi_saved.sel1;
            P5SEL0 |= spi_saved.sel0;
            spi_saved.valid = 0u;
        }
        /* SOMI gets a pull-down: nothing drives it while the FRAM is
         * deselected or the switches are turned away. */
        P5OUT &= (uint8_t)~BIT1;
        P5REN |= BIT1;
        P3DIR |= CTL_RAIL;
        P3OUT |= CTL_RAIL;
        ctl_fram_sleep();
        ctl_bus_settle();
        ctl_i2c_pins();
        return TIKU_BOARD_CTL_OK;
    }
    /* The switch controls go low with the rail: the bus back to the MSP430,
     * and no level driven into the unpowered switches. */
    P4DIR |= CTL_SEL | CTL_EN_N;
    P4OUT &= (uint8_t)~CTL_SEL;
    P4OUT &= (uint8_t)~CTL_EN_N;
    P3DIR |= CTL_RAIL;
    P3OUT &= (uint8_t)~CTL_RAIL;
    /* Every pin that reaches the unpowered parts goes low: a chip select or
     * an SPI pin left high feeds the rail through the part's input, and the
     * rail's discharge path sinks about 18 mA from it.  SIMO rests high
     * after a read. */
    P4OUT &= (uint8_t)~CTL_FCS;
    P4DIR |= CTL_FCS;
    if (spi_saved.valid == 0u) {
        spi_saved.sel0 = (uint8_t)(P5SEL0 & CTL_SPI);
        spi_saved.sel1 = (uint8_t)(P5SEL1 & CTL_SPI);
        spi_saved.valid = 1u;
    }
    P5SEL0 &= (uint8_t)~CTL_SPI;
    P5SEL1 &= (uint8_t)~CTL_SPI;
    P5OUT  &= (uint8_t)~(CTL_SPI | CTL_CS);
    P5DIR  |= CTL_SPI | CTL_CS;
    ctl_i2c_pins();
    return TIKU_BOARD_CTL_OK;
}

int
tiku_board_ctl_bus(uint8_t owner)
{
    ctl_claim();
    if (owner > TIKU_BOARD_BUS_COPROC) {
        return TIKU_BOARD_CTL_ERR_PARAM;
    }
    if (owner != TIKU_BOARD_BUS_HOST && ctl_rail_on() == 0u) {
        return TIKU_BOARD_CTL_ERR_ORDER;   /* switches unpowered */
    }
    if (owner == TIKU_BOARD_BUS_COPROC && ctl_power_on() == 0u) {
        return TIKU_BOARD_CTL_ERR_ORDER;
    }
    if (owner != ctl_bus_now()) {
        ctl_bus_set(owner);
    }
    return TIKU_BOARD_CTL_OK;
}

int
tiku_board_ctl_coproc_power(uint8_t on)
{
    ctl_claim();
    if (on != 0u) {
        if (ctl_power_on() != 0u) {
            return TIKU_BOARD_CTL_OK;
        }
        P3REN &= (uint8_t)~CTL_RST;
        P3DIR &= (uint8_t)~CTL_RST;          /* reset released */
        P3DIR |= CTL_PWR;
        P3OUT |= CTL_PWR;
        if (link_saved.valid != 0u) {
            P2OUT  = (uint8_t)((P2OUT  & ~CTL_LINK) | link_saved.out);
            P2REN  = (uint8_t)((P2REN  & ~CTL_LINK) | link_saved.ren);
            P2DIR  = (uint8_t)((P2DIR  & ~CTL_LINK) | link_saved.dir);
            P2SEL1 = (uint8_t)((P2SEL1 & ~CTL_LINK) | link_saved.sel1);
            P2SEL0 = (uint8_t)((P2SEL0 & ~CTL_LINK) | link_saved.sel0);
            link_saved.valid = 0u;
        }
        ctl_bus_settle();
        return TIKU_BOARD_CTL_OK;
    }
    if (ctl_bus_now() == TIKU_BOARD_BUS_COPROC) {
        ctl_bus_set(TIKU_BOARD_BUS_HOST);
    }
    if (ctl_power_on() != 0u && link_saved.valid == 0u) {
        link_saved.out  = (uint8_t)(P2OUT  & CTL_LINK);
        link_saved.ren  = (uint8_t)(P2REN  & CTL_LINK);
        link_saved.dir  = (uint8_t)(P2DIR  & CTL_LINK);
        link_saved.sel1 = (uint8_t)(P2SEL1 & CTL_LINK);
        link_saved.sel0 = (uint8_t)(P2SEL0 & CTL_LINK);
        link_saved.valid = 1u;
    }
    /* Link outputs low and the link input pulled down, as GPIO. */
    P2OUT  &= (uint8_t)~CTL_LINK;
    P2SEL0 &= (uint8_t)~CTL_LINK;
    P2SEL1 &= (uint8_t)~CTL_LINK;
    P2DIR  |= CTL_LINK_TX;
    P2DIR  &= (uint8_t)~CTL_LINK_RX;
    P2REN  |= CTL_LINK_RX;
    P3OUT  &= (uint8_t)~CTL_WAKE_OUT;
    P3DIR  |= CTL_WAKE_OUT;
    P3REN  &= (uint8_t)~CTL_RST;
    P3DIR  &= (uint8_t)~CTL_RST;
    P3DIR  |= CTL_PWR;
    P3OUT  &= (uint8_t)~CTL_PWR;
    return TIKU_BOARD_CTL_OK;
}

int
tiku_board_ctl_coproc_reset(void)
{
    ctl_claim();
    if (ctl_power_on() == 0u) {
        return TIKU_BOARD_CTL_ERR_ORDER;
    }
    if (ctl_bus_now() == TIKU_BOARD_BUS_COPROC) {
        ctl_bus_set(TIKU_BOARD_BUS_HOST);
    }
#if (TIKU_BOARD_CTL_RESET_HIGH + 0)
    P3OUT |= CTL_RST;
#else
    P3OUT &= (uint8_t)~CTL_RST;
#endif
    P3DIR |= CTL_RST;
    tiku_cpu_msp430_delay_us(CTL_RESET_US);
    P3DIR &= (uint8_t)~CTL_RST;
#if (TIKU_BOARD_CTL_RESET_HIGH + 0)
    P3OUT &= (uint8_t)~CTL_RST;          /* an input, its output latch low */
#endif
    ctl_bus_settle();
    return TIKU_BOARD_CTL_OK;
}

int
tiku_board_ctl_wake(uint8_t level)
{
    ctl_claim();
    if (level != 0u && ctl_power_on() == 0u) {
        return TIKU_BOARD_CTL_ERR_ORDER;
    }
    P3DIR |= CTL_WAKE_OUT;
    if (level != 0u) {
        P3OUT |= CTL_WAKE_OUT;
    } else {
        P3OUT &= (uint8_t)~CTL_WAKE_OUT;
    }
    return TIKU_BOARD_CTL_OK;
}

int
tiku_board_ctl_bus_default(uint8_t owner)
{
    ctl_claim();
    if (owner != TIKU_BOARD_BUS_HOST && owner != TIKU_BOARD_BUS_COPROC) {
        return TIKU_BOARD_CTL_ERR_PARAM;
    }
    bus_default = owner;
    if (owner == TIKU_BOARD_BUS_HOST && borrowed == 0u &&
        ctl_bus_now() == TIKU_BOARD_BUS_COPROC) {
        ctl_bus_set(TIKU_BOARD_BUS_HOST);
    }
    ctl_bus_settle();
    return TIKU_BOARD_CTL_OK;
}

int
tiku_board_ctl_borrow(void)
{
    uint32_t waited = 0UL;

    ctl_claim();
    if (ctl_rail_on() == 0u) {
        return TIKU_BOARD_CTL_ERR_ORDER;
    }
    if (ctl_bus_now() == TIKU_BOARD_BUS_COPROC && ctl_power_on() != 0u) {
        P3OUT |= CTL_WAKE_OUT;                  /* request */
        P3DIR |= CTL_WAKE_OUT;
        tiku_cpu_msp430_delay_us(CTL_SETTLE_US);
        while ((P3IN & CTL_WAKE_IN) != 0u) {    /* the coprocessor is busy */
            if (waited >= TIKU_BOARD_CTL_BORROW_US) {
                P3OUT &= (uint8_t)~CTL_WAKE_OUT;
                return TIKU_BOARD_CTL_ERR_BUSY;
            }
            tiku_cpu_msp430_delay_us(CTL_POLL_US);
            waited += CTL_POLL_US;
        }
    }
    if (ctl_bus_now() != TIKU_BOARD_BUS_HOST) {
        ctl_bus_set(TIKU_BOARD_BUS_HOST);
    }
    borrowed = 1u;
    return TIKU_BOARD_CTL_OK;
}

void
tiku_board_ctl_borrow_end(void)
{
    if (borrowed == 0u) {
        return;
    }
    borrowed = 0u;
    ctl_bus_settle();
    P3OUT &= (uint8_t)~CTL_WAKE_OUT;
}

void
tiku_board_ctl_state(tiku_board_ctl_state_t *s)
{
    if (s == (tiku_board_ctl_state_t *)0) {
        return;
    }
    s->rail         = ctl_rail_on();
    s->bus          = ctl_bus_now();
    s->coproc_power = ctl_power_on();
    s->coproc_reset = ((P3DIR & CTL_RST) != 0u &&
                       (P3OUT & CTL_RST) == CTL_RST_ASSERTED) ? 1u : 0u;
    s->wake_out     = ((P3OUT & CTL_WAKE_OUT) != 0u) ? 1u : 0u;
    s->wake_in      = ((P3IN & CTL_WAKE_IN) != 0u) ? 1u : 0u;
}
