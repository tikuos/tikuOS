/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_spi_arch.h - ESP32-C3 SPI contract.
 *
 * SPI2 on the board's TIKU_BOARD_SPI0_* pins.  The prescaler divides 80 MHz;
 * the caller drives chip select.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_SPI_ARCH_H_
#define TIKU_ESP32C3_SPI_ARCH_H_

#include <interfaces/bus/tiku_spi_bus.h>

/**
 * @brief Claim the pins and set the controller up.
 *
 * The divider used is the smallest the controller makes at or above the
 * prescaler, at most 1024.
 *
 * @param config  Mode, bit order, and prescaler 1 or more
 * @return TIKU_SPI_OK; TIKU_SPI_ERR_PARAM for a bad value, a pin in use or a
 *         board without SPI pins; TIKU_SPI_ERR_TIMEOUT
 */
int     tiku_spi_arch_init(const tiku_spi_config_t *config);

/** @brief Stop the controller and give the pins back as inputs. */
void    tiku_spi_arch_close(void);

/** @brief Exchange one byte. @param tx_byte  Sent @return Received, or 0xFF
 *         when the bus is closed or stuck */
uint8_t tiku_spi_arch_transfer(uint8_t tx_byte);

/** @brief Send @p len bytes. @return TIKU_SPI_OK or an error */
int     tiku_spi_arch_write(const uint8_t *buf, uint16_t len);

/** @brief Receive @p len bytes, sending 0xFF. @return TIKU_SPI_OK or an error */
int     tiku_spi_arch_read (uint8_t *buf, uint16_t len);

/** @brief Send and receive @p len bytes at once. @return TIKU_SPI_OK or an
 *         error */
int     tiku_spi_arch_write_read(const uint8_t *tx_buf, uint8_t *rx_buf,
                                 uint16_t len);

/**
 * @brief Send the first @p bytes, 1 to 64, of the controller's data buffer.
 *
 * For a driver that fills ESP32C3_SPI2_W() itself on an open bus.
 *
 * @return TIKU_SPI_OK or TIKU_SPI_ERR_TIMEOUT
 */
int     tiku_esp32c3_spi_run(uint32_t bytes);

#endif /* TIKU_ESP32C3_SPI_ARCH_H_ */
