/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2c_bus.h - platform-independent I2C bus interface.
 *
 * A blocking I2C master API: standard (100 kHz) and fast (400 kHz) modes,
 * and Fast-mode Plus (1 MHz) where the port defines TIKU_I2C_ARCH_FAST_PLUS.
 * Without TIKU_BOARD_I2C_BRW_100K every call returns TIKU_I2C_ERR_PARAM.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_I2C_BUS_H_
#define TIKU_I2C_BUS_H_

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include <stdint.h>

/*---------------------------------------------------------------------------*/
/* CONSTANTS AND MACROS                                                      */
/*---------------------------------------------------------------------------*/

/** @defgroup TIKU_I2C_SPEED I2C Speed Modes
 * @{ */
#define TIKU_I2C_SPEED_STANDARD     0   /**< Standard mode, SCL 100 kHz at most */
#define TIKU_I2C_SPEED_FAST         1   /**< Fast mode, SCL 400 kHz at most */
#define TIKU_I2C_SPEED_FAST_PLUS    2   /**< Fast-mode Plus, SCL 1 MHz at most */
/** @} */

/** @defgroup TIKU_I2C_STATUS I2C Status Codes
 * @{ */
#define TIKU_I2C_OK                 0   /**< Operation succeeded */
#define TIKU_I2C_ERR_NACK         (-1)  /**< Slave did not acknowledge */
#define TIKU_I2C_ERR_TIMEOUT      (-2)  /**< Bus operation timed out */
#define TIKU_I2C_ERR_BUSY         (-3)  /**< Bus is busy */
#define TIKU_I2C_ERR_PARAM        (-4)  /**< Invalid parameter */
/** @} */

/*---------------------------------------------------------------------------*/
/* TYPE DEFINITIONS                                                          */
/*---------------------------------------------------------------------------*/

/**
 * @brief I2C bus configuration.
 */
typedef struct tiku_i2c_config {
    uint8_t speed;  /**< A TIKU_I2C_SPEED_* value */
} tiku_i2c_config_t;

/*---------------------------------------------------------------------------*/
/* FUNCTION PROTOTYPES                                                       */
/*---------------------------------------------------------------------------*/

/**
 * @brief Initialize the I2C bus in master mode.
 *
 * Configures the underlying hardware peripheral (eUSCI_B on MSP430)
 * for I2C master operation at the requested clock speed.
 *
 * @param config  Pointer to configuration structure
 * @return TIKU_I2C_OK on success, negative error code on failure;
 *         TIKU_I2C_ERR_PARAM for a speed this port does not offer
 */
int tiku_i2c_init(const tiku_i2c_config_t *config);

/**
 * @brief Get the active I2C configuration, without bus traffic.
 * @return Pointer to the settings of the last successful init, or NULL
 *         while the bus is closed, after a failed init, or without I2C
 */
const tiku_i2c_config_t *tiku_i2c_get_config(void);

/**
 * @brief Shut down the I2C bus.
 *
 * Places the peripheral in reset and releases the I/O pins.
 */
void tiku_i2c_close(void);

/**
 * @brief Write bytes to an I2C slave.
 *
 * Sends START, slave address + W, data bytes, then STOP.
 *
 * @param addr  7-bit slave address (unshifted)
 * @param buf   Data to transmit
 * @param len   Number of bytes to transmit (must be >= 1)
 * @return TIKU_I2C_OK on success, negative error code on failure
 */
int tiku_i2c_write(uint8_t addr, const uint8_t *buf, uint16_t len);

/**
 * @brief Read bytes from an I2C slave.
 *
 * Sends START, slave address + R, clocks in data bytes, then STOP.
 * A NACK is sent before STOP to signal end of transfer.
 *
 * @param addr  7-bit slave address (unshifted)
 * @param buf   Buffer to store received data
 * @param len   Number of bytes to read (must be >= 1)
 * @return TIKU_I2C_OK on success, negative error code on failure
 */
int tiku_i2c_read(uint8_t addr, uint8_t *buf, uint16_t len);

/**
 * @brief Probe an I2C address (presence check for a bus scan).
 *
 * Checks whether a device acknowledges @p addr without transferring data.  A
 * scan must use this: tiku_i2c_write() rejects a zero-length write.  A backend
 * that cannot issue a zero-byte transaction probes with a 1-byte read.
 *
 * @param addr  7-bit slave address (unshifted)
 * @return TIKU_I2C_OK if the device acknowledged, TIKU_I2C_ERR_NACK if no
 *         device answered, or another negative error code.
 */
int tiku_i2c_probe(uint8_t addr);

/**
 * @brief Combined write-then-read (repeated START) transaction.
 *
 * Performs: START, addr+W, tx_buf, repeated-START, addr+R, rx_buf, STOP.
 * This is the standard pattern for reading registers from I2C devices.
 *
 * @param addr    7-bit slave address (unshifted)
 * @param tx_buf  Data to transmit (e.g. register address)
 * @param tx_len  Number of bytes to transmit (must be >= 1)
 * @param rx_buf  Buffer to store received data
 * @param rx_len  Number of bytes to read (must be >= 1)
 * @return TIKU_I2C_OK on success, negative error code on failure
 */
int tiku_i2c_write_read(uint8_t addr,
                         const uint8_t *tx_buf, uint16_t tx_len,
                         uint8_t *rx_buf, uint16_t rx_len);

/**
 * @brief Two writes joined by a repeated START.
 *
 * Performs: START, addr+W, buf, repeated START, addr2+W, buf2, STOP.  A second
 * write of no bytes sends addr2 alone, or with one 00h after it on the MSP430,
 * as an FM24V F-RAM's sleep command (F8h, its own address, Sr, 86h) allows.
 *
 * @param addr   7-bit address of the first write (unshifted)
 * @param buf    Data of the first write
 * @param len    Its length (must be >= 1)
 * @param addr2  7-bit address of the second write (unshifted)
 * @param buf2   Data of the second write; NULL when @p len2 is 0
 * @param len2   Its length, 0 or more
 * @return TIKU_I2C_OK on success, negative error code on failure;
 *         TIKU_I2C_ERR_PARAM on a port without TIKU_I2C_ARCH_WRITE_WRITE
 */
int tiku_i2c_write_write(uint8_t addr, const uint8_t *buf, uint16_t len,
                         uint8_t addr2, const uint8_t *buf2, uint16_t len2);

/** @brief Start a shared transaction deadline, in microseconds; zero succeeds.
 * @note Serialized foreground only. The P4 and S31 budget-enabled providers support
 * 1..50000 us; unsupported ports refuse. End the budget after the last operation.
 */
int tiku_i2c_budget_begin(uint32_t microseconds);
/** @brief End the caller's active transaction budget without changing bus ownership. */
void tiku_i2c_budget_end(void);

#endif /* TIKU_I2C_BUS_H_ */
