/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2c_arch.h - Ambiq I2C master interface.
 *
 * A board that names an IOM (TIKU_BOARD_I2C_IOM_MODULE) gets an I2C master;
 * on every other board each call that returns a status returns
 * TIKU_I2C_ERR_PARAM and no call touches the hardware.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_AMBIQ_I2C_ARCH_H_
#define TIKU_AMBIQ_I2C_ARCH_H_

#include <interfaces/bus/tiku_i2c_bus.h>

/** @brief This port's I2C master offers TIKU_I2C_SPEED_FAST_PLUS. */
#define TIKU_I2C_ARCH_FAST_PLUS     1

/** @brief This port offers tiku_i2c_write_write(). */
#define TIKU_I2C_ARCH_WRITE_WRITE   1

/**
 * @brief Power the board's IOM and configure it as an I2C master.
 *
 * Routes TIKU_BOARD_I2C_SCL_PIN and TIKU_BOARD_I2C_SDA_PIN to the IOM as
 * open-drain pads; SCL runs at 100 kHz (standard), 375 kHz (fast) or 1 MHz
 * (Fast-mode Plus).
 *
 * @param config  Pointer to the I2C configuration structure.
 * @return TIKU_I2C_OK; TIKU_I2C_ERR_BUSY if the IOM does not go idle;
 *         TIKU_I2C_ERR_PARAM for NULL, a speed not named above, or on a
 *         board without an I2C IOM.
 */
int  tiku_i2c_arch_init(const tiku_i2c_config_t *config);

/**
 * @brief Stop the IOM's I2C master and power its domain down.
 */
void tiku_i2c_arch_close(void);

/**
 * @brief Write to an I2C device: START, address + W, the bytes, STOP.
 *
 * @param addr  7-bit I2C target address (unshifted).
 * @param buf   Data buffer to transmit.
 * @param len   Number of bytes to write, 1 to 4095.
 * @return TIKU_I2C_OK, TIKU_I2C_ERR_NACK, TIKU_I2C_ERR_TIMEOUT,
 *         TIKU_I2C_ERR_BUSY (arbitration or FIFO error), or
 *         TIKU_I2C_ERR_PARAM (bus closed, NULL, or a length out of range).
 */
int  tiku_i2c_arch_write(uint8_t addr, const uint8_t *buf, uint16_t len);

/**
 * @brief Read from an I2C device: START, address + R, the bytes, STOP.
 *
 * @param addr  7-bit I2C target address (unshifted).
 * @param buf   Destination buffer for received bytes.
 * @param len   Number of bytes to read, 1 to 4095.
 * @return As tiku_i2c_arch_write().
 */
int  tiku_i2c_arch_read(uint8_t addr, uint8_t *buf, uint16_t len);

/**
 * @brief Probe an I2C address for an acknowledge.
 *
 * The IOM issues no zero-byte transaction, so the probe is a 1-byte read
 * whose byte is discarded.
 *
 * @param addr  7-bit slave address (unshifted).
 * @return TIKU_I2C_OK if the device acknowledged, TIKU_I2C_ERR_NACK if none
 *         did, or another negative error code.
 */
int  tiku_i2c_arch_probe(uint8_t addr);

/**
 * @brief Write then read one device with a repeated START between them.
 *
 * @param addr    7-bit I2C target address (unshifted).
 * @param tx_buf  Data buffer to transmit in the write phase.
 * @param tx_len  Number of bytes to write, 1 to 4095.
 * @param rx_buf  Destination buffer for the read phase.
 * @param rx_len  Number of bytes to read, 1 to 4095.
 * @return As tiku_i2c_arch_write().
 */
int  tiku_i2c_arch_write_read(uint8_t addr,
                              const uint8_t *tx_buf, uint16_t tx_len,
                              uint8_t *rx_buf,       uint16_t rx_len);

/**
 * @brief Write @p len bytes to @p addr, then with a repeated START @p len2
 *        bytes to @p addr2: a command of no bytes sends the address alone.
 * @return As tiku_i2c_arch_write(); TIKU_I2C_ERR_PARAM also for @p len2
 *         above 4095 or a NULL @p buf2 with bytes to send.
 */
int  tiku_i2c_arch_write_write(uint8_t addr, const uint8_t *buf, uint16_t len,
                               uint8_t addr2, const uint8_t *buf2,
                               uint16_t len2);

#endif /* TIKU_AMBIQ_I2C_ARCH_H_ */
