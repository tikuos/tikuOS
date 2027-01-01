/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_usb_serial_jtag.h - polled ESP32-C3/C5/P4 USB Serial/JTAG byte transport.
 *
 * Declares the FIFO transport (tiku_usb_serial_jtag_*) and the buffered
 * console built on it (tiku_serial_jtag_*, in tiku_serial_jtag_io.c).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_USB_SERIAL_JTAG_H_
#define TIKU_USB_SERIAL_JTAG_H_

#include <stddef.h>
#include <stdint.h>

/** @brief Disable USB interrupts; retain the ROM's USB PHY configuration. */
void tiku_usb_serial_jtag_init(void);

/**
 * @brief Submit up to 64 bytes, returning the accepted count without waiting.
 * @note Serialize callers; retry the unaccepted suffix after zero/partial writes.
 * @return Bytes accepted; zero for a full FIFO, NULL data or zero length.  With
 *         no host collecting, the count asked for (at most 64), bytes dropped.
 */
size_t tiku_usb_serial_jtag_write(const uint8_t *data, size_t length);

/**
 * @brief Complete a full-packet transfer with a zero-length packet when writable.
 * @note Call when no payload remains queued; serialize with writes. Does not wait.
 */
void tiku_usb_serial_jtag_poll(void);

/** @brief Return one byte, or -1 when the USB receive FIFO is empty. */
int tiku_usb_serial_jtag_getc(void);

/** @brief Flush pending console bytes without waiting; foreground context only. */
void tiku_serial_jtag_poll(void);
/** @brief Queue a byte with a bounded wait when full; count dropped bytes on timeout. */
void tiku_serial_jtag_putc(char byte);
/** @brief Write queued bytes to the USB FIFO until none remain, waiting at most
 *         20 ms for the host; foreground context only. */
void tiku_serial_jtag_flush(void);
/** @brief Flush pending output and test whether the receive FIFO contains a byte. */
uint8_t tiku_serial_jtag_rx_ready(void);
/** @brief Return console bytes dropped because the host did not accept output. */
uint32_t tiku_serial_jtag_dropped(void);
/** @brief Bytes queued for the host and not yet in the USB FIFO. */
size_t tiku_serial_jtag_pending(void);

#endif
