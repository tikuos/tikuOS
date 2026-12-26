/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2c_arch.c - RA8P1 I2C master.
 *
 * Polled master on IIC channel 1, the bus the camera and touch controller
 * share on the expansion boards.  It uses no interrupts and has no slave
 * mode.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_i2c_arch.h"

#include "tiku_ra8p1_regs.h"
#include "tiku_cpu_common.h"
#include "tiku_gpio_arch.h"

#if TIKU_RA8P1_I2C_COMBINED_GPIO
#include <kernel/timers/tiku_htimer.h>
#endif

/** @brief The channel wired to the expansion connectors. */
#define I2C_CH          1U

/** @brief SCL1 is P512 and SDA1 is P511, per the board manual. */
#define I2C_SCL_PORT    5U
#define I2C_SCL_PIN     12U
#define I2C_SDA_PORT    5U
#define I2C_SDA_PIN     11U

/*
 * Bit rate.  IICphi = PCLKB / 2^CKS feeds the counters and BRH/BRL set the
 * high and low periods.  PCLKB is 60 MHz at the 240 and 480 MHz rungs (62.5
 * at 1000). CKS = 2 gives about 370 kHz and CKS = 4 gives about 93 kHz
 * with these counts. Both rates scale with PCLKB.
 * BRH and BRL read back with bits 7:5 set, so the values carry 0xE0 and are
 * written whole.
 */
#define I2C_CKS_FAST    2U
#define I2C_CKS_STD     4U
#define I2C_BRH_FAST    0xEDU   /* 0xE0 | 13 high counts */
#define I2C_BRL_FAST    0xF4U   /* 0xE0 | 20 low counts  */

/** @brief Iteration cap on every flag wait, so a stuck bus times out. */
#define I2C_SPINS       200000UL

static uint8_t i2c_up;
static uint8_t i2c_cks;

/**
 * @brief Whether the last byte went unacknowledged.
 *
 * @return Non-zero when the NACK flag is set
 */
static int
i2c_nacked(void)
{
    return (TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) & RA8P1_IIC_SR2_NACKF) != 0U;
}

/**
 * @brief Wait for a status flag, bounded.
 *
 * @param mask  Flag to wait for in ICSR2
 * @return Non-zero when it appeared; zero on NACK or timeout
 */
static int
i2c_wait(uint8_t mask)
{
    uint32_t spins;

    for (spins = 0U; spins < I2C_SPINS; spins++) {
        uint8_t sr = TIKU_REG8(RA8P1_IIC_SR2(I2C_CH));

        if ((sr & mask) != 0U) {
            return 1;
        }
        if ((sr & RA8P1_IIC_SR2_NACKF) != 0U) {
            return 0;               /* nobody answered; stop waiting */
        }
    }
    return 0;
}

/**
 * @brief Wait for the stop condition to reach the bus, bounded.
 *
 * Ignores NACKF, which a read sets by NACKing its last byte; returning on it
 * would leave BBSY set, and the next transfer would fail.
 */
static void
i2c_wait_stop(void)
{
    uint32_t spins;

    for (spins = 0U; spins < I2C_SPINS; spins++) {
        if ((TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) & RA8P1_IIC_SR2_STOP) != 0U) {
            return;
        }
    }
}

/** @brief Release the bus with a stop condition and clear the flags. */
static void
i2c_stop(void)
{
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) &= (uint8_t)~RA8P1_IIC_SR2_STOP;
    TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) = (uint8_t)RA8P1_IIC_CCR2_SP;
    i2c_wait_stop();
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) = 0U;
}

/**
 * @brief Put a start condition on the bus and send the addressing byte.
 *
 * @param addr  7-bit device address
 * @param read  Non-zero for a read transfer
 * @return TIKU_I2C_OK, or TIKU_I2C_ERR_BUSY, _TIMEOUT or _NACK
 */
static int
i2c_address(uint8_t addr, int read)
{
    if ((TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) & RA8P1_IIC_CCR2_BBSY) != 0U) {
        return TIKU_I2C_ERR_BUSY;
    }
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) = 0U;
    TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) |= (uint8_t)RA8P1_IIC_CCR2_ST;

    if (!i2c_wait(RA8P1_IIC_SR2_TDRE)) {
        i2c_stop();
        return TIKU_I2C_ERR_TIMEOUT;
    }
    TIKU_REG8(RA8P1_IIC_DRT(I2C_CH)) =
        (uint8_t)((addr << 1) | (read ? 1U : 0U));

    /*
     * TEND rises whether or not the device acknowledged, so NACKF is checked
     * too; TEND alone would report a device at every address.
     */
    if (!i2c_wait(RA8P1_IIC_SR2_TEND) || i2c_nacked()) {
        i2c_stop();
        return TIKU_I2C_ERR_NACK;
    }
    return TIKU_I2C_OK;
}

/** @brief Route SCL1/SDA1 to the IIC peripheral, open-drain. */
static void
i2c_pins_iic(void)
{
    TIKU_REG8(RA8P1_PWPR_S) = 0U;
    TIKU_REG8(RA8P1_PWPR_S) = (uint8_t)RA8P1_PWPR_PFSWE;
    TIKU_REG32(RA8P1_PFS(I2C_SCL_PORT, I2C_SCL_PIN)) =
        (RA8P1_PFS_PSEL_IIC << RA8P1_PFS_PSEL_SHIFT) |
        RA8P1_PFS_PMR | RA8P1_PFS_NCODR;
    TIKU_REG32(RA8P1_PFS(I2C_SDA_PORT, I2C_SDA_PIN)) =
        (RA8P1_PFS_PSEL_IIC << RA8P1_PFS_PSEL_SHIFT) |
        RA8P1_PFS_PMR | RA8P1_PFS_NCODR;
    TIKU_REG8(RA8P1_PWPR_S) = (uint8_t)RA8P1_PWPR_B0WI;
}

/**
 * @brief Read the SDA line level through the input register.
 *
 * @return Non-zero when SDA is high (released), zero when a slave holds it low
 */
static int
i2c_sda_high(void)
{
    return (int)((TIKU_REG32(RA8P1_PORT_PCNTR2(I2C_SDA_PORT))
                  >> I2C_SDA_PIN) & 1U);
}

/**
 * @brief Clock a slave off the bus and leave the pins as idle IIC.
 *
 * A slave left mid-read can hold SDA low, which latches BBSY and fails every
 * transfer.  SCL is pulsed by hand, up to 16 times, until SDA is released;
 * then a stop is driven and the pins go back to the IIC unit.
 */
static void
i2c_bus_recover(void)
{
    unsigned i;

    /* SDA stays an input while SCL is clocked, so a slave holding it low can
     * release it; driven high, SDA would contend with the slave. */
    tiku_ra8p1_gpio_init_output(I2C_SCL_PORT, I2C_SCL_PIN);
    tiku_ra8p1_gpio_init_input(I2C_SDA_PORT, I2C_SDA_PIN);
    tiku_ra8p1_gpio_set(I2C_SCL_PORT, I2C_SCL_PIN, 1);
    tiku_cpu_ra8p1_delay_us(5U);
    for (i = 0U; i < 16U && !i2c_sda_high(); i++) {
        tiku_ra8p1_gpio_set(I2C_SCL_PORT, I2C_SCL_PIN, 0);
        tiku_cpu_ra8p1_delay_us(5U);
        tiku_ra8p1_gpio_set(I2C_SCL_PORT, I2C_SCL_PIN, 1);
        tiku_cpu_ra8p1_delay_us(5U);
    }
    /* Stop condition: pull SDA low with SCL high, then release it high. */
    tiku_ra8p1_gpio_init_output(I2C_SDA_PORT, I2C_SDA_PIN);
    tiku_ra8p1_gpio_set(I2C_SDA_PORT, I2C_SDA_PIN, 0);
    tiku_cpu_ra8p1_delay_us(5U);
    tiku_ra8p1_gpio_set(I2C_SCL_PORT, I2C_SCL_PIN, 1);
    tiku_cpu_ra8p1_delay_us(5U);
    tiku_ra8p1_gpio_set(I2C_SDA_PORT, I2C_SDA_PIN, 1);
    tiku_cpu_ra8p1_delay_us(5U);
    i2c_pins_iic();
}

/**
 * @brief Write the mode and bit-rate registers.
 *
 * @note Call with IICRST asserted: most of these registers ignore writes
 *       otherwise.  tiku_i2c_arch_init() and i2c_reset() both do.
 */
static void
i2c_configure(void)
{
    TIKU_REG8(RA8P1_IIC_MR1(I2C_CH)) = (uint8_t)(0x08U | (i2c_cks << 4));
    TIKU_REG8(RA8P1_IIC_BRH(I2C_CH)) = I2C_BRH_FAST;
    TIKU_REG8(RA8P1_IIC_BRL(I2C_CH)) = I2C_BRL_FAST;
    TIKU_REG8(RA8P1_IIC_SER(I2C_CH)) = 0U;       /* no slave addresses      */
    TIKU_REG8(RA8P1_IIC_MR2(I2C_CH)) = 0x04U;    /* TMOH: count SCL high    */
    TIKU_REG8(RA8P1_IIC_MR3(I2C_CH)) = 0U;
    /* 0x77: timeout detection, master and NACK arbitration-loss detection,
     * NACK suspension, noise filter and SCL sync. */
    TIKU_REG8(RA8P1_IIC_FER(I2C_CH)) = 0x77U;
    TIKU_REG8(RA8P1_IIC_IER(I2C_CH)) = 0U;       /* polled                  */
}

/**
 * @brief Return the peripheral to an idle master through an internal reset.
 *
 * After a WAIT-held receive this RIIC leaves SP requested and BBSY set, and
 * the next transfer fails; IICRST clears both.  i2c_receive() calls this
 * after every read.
 */
static void
i2c_reset(void)
{
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = (uint8_t)(RA8P1_IIC_CCR1_ICE |
                                                  RA8P1_IIC_CCR1_IICRST);
    i2c_configure();
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = (uint8_t)RA8P1_IIC_CCR1_ICE;
}

#if TIKU_RA8P1_I2C_COMBINED_GPIO
/** @brief Preload released open-drain levels before giving the pins to GPIO. */
static void
i2c_pins_open_drain(void)
{
    const uint32_t released = RA8P1_PFS_PDR | RA8P1_PFS_NCODR | RA8P1_PFS_PODR;

    TIKU_REG8(RA8P1_PWPR_S) = 0U;
    TIKU_REG8(RA8P1_PWPR_S) = RA8P1_PWPR_PFSWE;
    TIKU_REG32(RA8P1_PFS(I2C_SCL_PORT, I2C_SCL_PIN)) = released;
    TIKU_REG32(RA8P1_PFS(I2C_SDA_PORT, I2C_SDA_PIN)) = released;
    TIKU_REG8(RA8P1_PWPR_S) = RA8P1_PWPR_B0WI;
}

/** @brief Hold a bus level for at least five microseconds. */
static void
i2c_gpio_delay(void)
{
    tiku_htimer_clock_t start = tiku_htimer_arch_now();

    while ((tiku_htimer_clock_t)(tiku_htimer_arch_now() - start) < 6U) {
    }
}

/** @brief Release SCL and wait up to 50 samples for the line to rise. */
static int
i2c_gpio_clock_high(void)
{
    tiku_ra8p1_gpio_set(I2C_SCL_PORT, I2C_SCL_PIN, 1);
    for (unsigned i = 0; i < 50U; ++i) {
        i2c_gpio_delay();
        if (TIKU_REG32(RA8P1_PORT_PCNTR2(I2C_SCL_PORT)) & (1UL << I2C_SCL_PIN))
            return TIKU_I2C_OK;
    }
    return TIKU_I2C_ERR_TIMEOUT;
}

/** @brief Drive SCL low, without a delay. */
static void
i2c_gpio_clock_low(void)
{
    tiku_ra8p1_gpio_set(I2C_SCL_PORT, I2C_SCL_PIN, 0);
}

/** @brief Release SDA (@p high) or drive it low, then hold it for
 *         i2c_gpio_delay(). */
static void
i2c_gpio_data(unsigned high)
{
    tiku_ra8p1_gpio_set(I2C_SDA_PORT, I2C_SDA_PIN, high);
    i2c_gpio_delay();
}

/** @brief Send a start with SDA released and SCL high. */
static int
i2c_gpio_start(void)
{
    i2c_gpio_data(1);
    int rc = i2c_gpio_clock_high();
    if (rc != TIKU_I2C_OK) return rc;
    if (!i2c_sda_high()) return TIKU_I2C_ERR_BUSY;
    i2c_gpio_data(0);
    i2c_gpio_clock_low();
    return TIKU_I2C_OK;
}

/** @brief Send one byte, the high bit first, and read the acknowledge.
 *  @return TIKU_I2C_OK, TIKU_I2C_ERR_NACK, or TIKU_I2C_ERR_TIMEOUT with SCL
 *          held low by a device */
static int
i2c_gpio_write(uint8_t byte)
{
    for (unsigned bit = 0; bit < 8U; ++bit) {
        i2c_gpio_data((byte & 0x80U) != 0U);
        int rc = i2c_gpio_clock_high();
        if (rc != TIKU_I2C_OK) return rc;
        i2c_gpio_clock_low();
        byte <<= 1;
    }
    i2c_gpio_data(1);
    int rc = i2c_gpio_clock_high();
    if (rc == TIKU_I2C_OK && i2c_sda_high()) rc = TIKU_I2C_ERR_NACK;
    i2c_gpio_clock_low();
    return rc;
}

/** @brief Receive one byte, the high bit first, and acknowledge it unless it
 *         is the @p last.
 *  @return TIKU_I2C_OK, or TIKU_I2C_ERR_TIMEOUT with @p byte unchanged */
static int
i2c_gpio_read(uint8_t *byte, unsigned last)
{
    uint8_t value = 0;
    for (unsigned bit = 0; bit < 8U; ++bit) {
        i2c_gpio_data(1);
        int rc = i2c_gpio_clock_high();
        if (rc != TIKU_I2C_OK) return rc;
        value = (uint8_t)((value << 1) | i2c_sda_high());
        i2c_gpio_clock_low();
    }
    i2c_gpio_data(last);
    int rc = i2c_gpio_clock_high();
    i2c_gpio_clock_low();
    if (rc == TIKU_I2C_OK) *byte = value;
    return rc;
}

/** @brief A write, a repeated start and a read, bit by bit as GPIO: the IIC
 *         block is off meanwhile, and gets the pins back, reset, at the end.
 *  @return TIKU_I2C_OK or the first TIKU_I2C_ERR_*; a stop is sent either way */
static int
i2c_gpio_write_read(uint8_t addr, const uint8_t *tx, uint16_t tx_len,
                   uint8_t *rx, uint16_t rx_len)
{
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = 0U;
    i2c_pins_open_drain();
    int rc = i2c_gpio_start();
    if (rc == TIKU_I2C_OK) rc = i2c_gpio_write((uint8_t)(addr << 1));
    for (unsigned i = 0; i < tx_len && rc == TIKU_I2C_OK; ++i)
        rc = i2c_gpio_write(tx[i]);
    if (rc == TIKU_I2C_OK) rc = i2c_gpio_start();
    if (rc == TIKU_I2C_OK) rc = i2c_gpio_write((uint8_t)((addr << 1) | 1U));
    for (unsigned i = 0; i < rx_len && rc == TIKU_I2C_OK; ++i)
        rc = i2c_gpio_read(&rx[i], i + 1U == rx_len);
    i2c_gpio_clock_low();
    i2c_gpio_data(0);
    int stop = i2c_gpio_clock_high();
    i2c_gpio_data(1);
    i2c_pins_iic();
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = RA8P1_IIC_CCR1_IICRST;
    i2c_reset();
    return rc == TIKU_I2C_OK ? stop : rc;
}
#endif

int
tiku_i2c_arch_init(const tiku_i2c_config_t *config)
{
    if (i2c_up) {
        return TIKU_I2C_OK;
    }
    i2c_cks = config && config->speed == TIKU_I2C_SPEED_STANDARD ?
              I2C_CKS_STD : I2C_CKS_FAST;
    TIKU_REG32(RA8P1_MSTPCRB) &= ~RA8P1_MSTPCRB_IIC1;
    (void)TIKU_REG32(RA8P1_MSTPCRB);
    tiku_cpu_ra8p1_delay_us(30U);

    /* Clock any mid-byte slave off the bus and leave both pins as open-drain
     * IIC; a push-pull pin driving high would hold the line against a slave
     * pulling it low. */
    i2c_bus_recover();

    /* Reset with the unit disabled, configure, then enable and release --
     * the order the manual prescribes for the mode registers. */
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = (uint8_t)RA8P1_IIC_CCR1_IICRST;
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = (uint8_t)(RA8P1_IIC_CCR1_ICE |
                                                  RA8P1_IIC_CCR1_IICRST);
    i2c_configure();
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = (uint8_t)RA8P1_IIC_CCR1_ICE;

    i2c_up = 1U;
    return TIKU_I2C_OK;
}

void
tiku_i2c_arch_close(void)
{
    if (!i2c_up) {
        return;
    }
    TIKU_REG8(RA8P1_IIC_CCR1(I2C_CH)) = 0U;
    i2c_up = 0U;
}

int
tiku_i2c_arch_write(uint8_t addr, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    int rc;

    if (!i2c_up || buf == 0) {
        return TIKU_I2C_ERR_PARAM;
    }
    rc = i2c_address(addr, 0);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    for (i = 0U; i < len; i++) {
        TIKU_REG8(RA8P1_IIC_DRT(I2C_CH)) = buf[i];
        if (!i2c_wait(RA8P1_IIC_SR2_TEND) || i2c_nacked()) {
            i2c_stop();
            return TIKU_I2C_ERR_NACK;
        }
    }
    i2c_stop();
    return TIKU_I2C_OK;
}

int
tiku_i2c_arch_probe(uint8_t addr)
{
    int rc;

    if (!i2c_up) {
        return TIKU_I2C_ERR_PARAM;
    }
    /* Send the address and stop: TIKU_I2C_OK means a device acknowledged,
     * TIKU_I2C_ERR_NACK that none did. */
    rc = i2c_address(addr, 0);
    if (rc == TIKU_I2C_OK) {
        i2c_stop();
    }
    return rc;
}

/**
 * @brief Clock in @p len bytes after the read address, per UM 40.3.4.
 *
 * The dummy read of ICDRR starts the data clock.  WAIT holds the last byte at
 * its ninth clock so the acknowledge can be forced to NACK and the stop armed
 * before the read that releases it; a single byte needs both set up front.
 *
 * @param buf  Destination
 * @param len  Byte count, at least one; RDRF for the dummy must already be up
 * @return TIKU_I2C_OK, or TIKU_I2C_ERR_TIMEOUT
 */
static int
i2c_receive(uint8_t *buf, uint16_t len)
{
    uint16_t i;

    /*
     * UM 40.3.4, Figure 40.10, with RDRFS = 0.  A single byte is also the
     * last byte, so WAIT and the NACK are both set before the dummy read
     * clocks it in.
     */
    TIKU_REG8(RA8P1_IIC_MR3(I2C_CH)) |= (uint8_t)RA8P1_IIC_MR3_WAIT;
    if (len == 1U) {
        TIKU_REG8(RA8P1_IIC_MR3(I2C_CH)) |=
            (uint8_t)(RA8P1_IIC_MR3_ACKWP | RA8P1_IIC_MR3_ACKBT);
    }
    (void)TIKU_REG8(RA8P1_IIC_DRR(I2C_CH));   /* dummy read starts the data */

    for (i = 0U; i < len; i++) {
        if (!i2c_wait(RA8P1_IIC_SR2_RDRF)) {
            TIKU_REG8(RA8P1_IIC_MR3(I2C_CH)) &=
                (uint8_t)~(RA8P1_IIC_MR3_WAIT | RA8P1_IIC_MR3_ACKBT);
            i2c_stop();
            i2c_reset();
            if (!i2c_sda_high()) {
                i2c_bus_recover();
                i2c_reset();
            }
            return TIKU_I2C_ERR_TIMEOUT;
        }
        /* Arm the NACK after reading the second-to-last byte, so it applies
         * to the final byte's ninth clock. */
        if (len > 1U && i == (uint16_t)(len - 2U)) {
            TIKU_REG8(RA8P1_IIC_MR3(I2C_CH)) |=
                (uint8_t)(RA8P1_IIC_MR3_ACKWP | RA8P1_IIC_MR3_ACKBT);
        }
        if (i == (uint16_t)(len - 1U)) {
            /* Arm the stop before reading the last byte.  With SP pending
             * that read issues the stop; without it, the read clocks a
             * further byte and the slave holds SDA low.  CCR2 is written
             * whole (= SP), so MST and any stale RS are written 0. */
            TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) &= (uint8_t)~RA8P1_IIC_SR2_STOP;
            TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) = (uint8_t)RA8P1_IIC_CCR2_SP;
        }
        buf[i] = TIKU_REG8(RA8P1_IIC_DRR(I2C_CH));
    }
    /* Reading the last byte released the WAIT low-hold, letting the armed stop
     * reach the bus. */
    TIKU_REG8(RA8P1_IIC_MR3(I2C_CH)) &=
        (uint8_t)~(RA8P1_IIC_MR3_WAIT | RA8P1_IIC_MR3_ACKBT);
    i2c_wait_stop();
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) = 0U;
    /*
     * After a WAIT-held receive this RIIC leaves SP requested, and the slave
     * can be left mid-byte holding SDA low.  The internal reset clears the
     * RIIC's latched state; if SDA is still low, the bus is recovered by hand
     * and the RIIC reset again.
     */
    i2c_reset();
    if (!i2c_sda_high()) {
        i2c_bus_recover();
        i2c_reset();
    }
    return TIKU_I2C_OK;
}

int
tiku_i2c_arch_read(uint8_t addr, uint8_t *buf, uint16_t len)
{
    uint32_t spins;

    if (!i2c_up || buf == 0 || len == 0U) {
        return TIKU_I2C_ERR_PARAM;
    }
    if ((TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) & RA8P1_IIC_CCR2_BBSY) != 0U) {
        return TIKU_I2C_ERR_BUSY;
    }

    /*
     * Master reception (UM 40.3.4).  The address byte waits on TDRE like a
     * transmit, but a read address switches the RIIC to receive, and RDRF
     * reports it, not TEND; i2c_address() waits on TEND and would time out.
     */
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) = 0U;
    TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) |= (uint8_t)RA8P1_IIC_CCR2_ST;

    if (!i2c_wait(RA8P1_IIC_SR2_TDRE)) {
        i2c_stop();
        return TIKU_I2C_ERR_TIMEOUT;
    }
    TIKU_REG8(RA8P1_IIC_DRT(I2C_CH)) = (uint8_t)((addr << 1) | 1U);

    /* Wait for RDRF (the device acknowledged) or NACKF (no device). */
    for (spins = 0U; spins < I2C_SPINS; spins++) {
        uint8_t sr = TIKU_REG8(RA8P1_IIC_SR2(I2C_CH));

        if ((sr & RA8P1_IIC_SR2_NACKF) != 0U) {
            i2c_stop();
            return TIKU_I2C_ERR_NACK;
        }
        if ((sr & RA8P1_IIC_SR2_RDRF) != 0U) {
            break;
        }
    }
    if (spins == I2C_SPINS) {
        i2c_stop();
        return TIKU_I2C_ERR_TIMEOUT;
    }

    return i2c_receive(buf, len);
}
int
tiku_i2c_arch_write_read(uint8_t addr, const uint8_t *tx_buf, uint16_t tx_len,
                         uint8_t *rx_buf, uint16_t rx_len)
{
    if (!i2c_up || tx_buf == 0 || rx_buf == 0 || rx_len == 0U) {
        return TIKU_I2C_ERR_PARAM;
    }
#if TIKU_RA8P1_I2C_COMBINED_GPIO
    if ((TIKU_REG32(RA8P1_MSTPCRE) & RA8P1_MSTPE_GPT0) == 0U &&
        (TIKU_REG32(RA8P1_GPT_GTCR(0)) & RA8P1_GPT_GTCR_CST) != 0U) {
        return i2c_gpio_write_read(addr, tx_buf, tx_len, rx_buf, rx_len);
    }
#endif
    int rc = i2c_address(addr, 0);
    if (rc != TIKU_I2C_OK) {
        return rc;
    }
    for (uint16_t i = 0U; i < tx_len; i++) {
        TIKU_REG8(RA8P1_IIC_DRT(I2C_CH)) = tx_buf[i];
        if (!i2c_wait(RA8P1_IIC_SR2_TEND) || i2c_nacked()) {
            i2c_stop();
            return TIKU_I2C_ERR_NACK;
        }
    }
    /*
     * A repeated start keeps the bus between the register address and the
     * read: a stop would let another master in, and some devices reset their
     * register pointer on a stop.  TDRE is still set from the last transmit,
     * so the read address waits for START, which rises once the repeated
     * start is on the bus.
     */
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) &=
        (uint8_t)~(RA8P1_IIC_SR2_START | RA8P1_IIC_SR2_STOP);
    TIKU_REG8(RA8P1_IIC_CCR2(I2C_CH)) |= (uint8_t)RA8P1_IIC_CCR2_RS;
    if (!i2c_wait(RA8P1_IIC_SR2_START)) {
        i2c_stop();
        return TIKU_I2C_ERR_TIMEOUT;
    }
    TIKU_REG8(RA8P1_IIC_SR2(I2C_CH)) &= (uint8_t)~RA8P1_IIC_SR2_START;
    TIKU_REG8(RA8P1_IIC_DRT(I2C_CH)) = (uint8_t)((addr << 1) | 1U);
    /*
     * The read address switches the RIIC to receive, so RDRF reports it; TEND
     * does not rise, and a wait on it would time out.
     */
    {
        uint32_t spins;

        for (spins = 0U; spins < I2C_SPINS; spins++) {
            uint8_t sr = TIKU_REG8(RA8P1_IIC_SR2(I2C_CH));

            if ((sr & RA8P1_IIC_SR2_NACKF) != 0U) {
                i2c_stop();
                return TIKU_I2C_ERR_NACK;
            }
            if ((sr & RA8P1_IIC_SR2_RDRF) != 0U) {
                break;
            }
        }
        if (spins == I2C_SPINS) {
            i2c_stop();
            return TIKU_I2C_ERR_TIMEOUT;
        }
    }

    return i2c_receive(rx_buf, rx_len);
}
