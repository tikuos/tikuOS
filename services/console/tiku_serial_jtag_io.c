/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_serial_jtag_io.c - C3/C5/P4 buffered console output over native USB.
 *
 * Queues shell and debug-HAL output in a 1 KB ring drained into the USB
 * Serial/JTAG FIFO; foreground only.  A full ring waits 20 ms for the host,
 * then drops bytes without waiting until the host takes output again.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_usb_serial_jtag.h"
#if defined(PLATFORM_ESP32P4)
#include <arch/esp32p4/tiku_debug_arch.h>
#include <arch/esp32p4/tiku_esp32p4_regs.h>
#include <hal/tiku_cpu.h>
#define console_mhz() (tiku_cpu_mclk_hz() / 1000000u)
#define console_rx_ready() \
    ((TIKU_P4_REG_READ(TIKU_P4_USB_EP1_CONF) & TIKU_P4_USB_RX_AVAIL) != 0)
#elif defined(PLATFORM_ESP32C3)
#include <arch/esp32c3/tiku_cpu_freq_boot_arch.h>
#include <arch/esp32c3/tiku_debug_arch.h>
#include <arch/esp32c3/tiku_esp32c3_regs.h>
#define console_mhz() (tiku_cpu_esp32c3_clock_get_hz() / 1000000u)
#define console_rx_ready() \
    ((TIKU_REG32(ESP32C3_USB_EP1_CONF) & ESP32C3_USB_RX_AVAIL) != 0)
/* The core has no mcycle. */
#define TIKU_JTAG_CONSOLE_CYCLES() ESP32C3_CYCLES()
#else
#include <arch/esp32c5/tiku_debug_arch.h>
#include <arch/esp32c5/tiku_esp32c5_regs.h>
#include <arch/esp32c5/tiku_rom_arch.h>
#define console_mhz() tiku_c5_rom_cpu_frequency()
#define console_rx_ready() \
    ((TIKU_C5_REG_READ(TIKU_C5_USB_EP1_CONF) & TIKU_C5_USB_RX_AVAIL) != 0)
#endif
#include <stdarg.h>
#include <stdio.h>

static uint8_t output[1024];
static size_t head, count;
static uint32_t dropped;
static uint8_t stalled;

/** @brief Read the wrapping CPU cycle counter for a bounded transmit wait. */
#ifndef TIKU_JTAG_CONSOLE_CYCLES
static uint32_t cycles(void)
{
    uint32_t value;
    __asm__ volatile("csrr %0, mcycle" : "=r"(value));
    return value;
}
#define TIKU_JTAG_CONSOLE_CYCLES() cycles()
#endif
void tiku_serial_jtag_poll(void)
{
    size_t contiguous, accepted;
    if (count == 0) {
        tiku_usb_serial_jtag_poll();
        return;
    }
    contiguous = sizeof(output) - head;
    if (contiguous > count) {
        contiguous = count;
    }
    accepted = tiku_usb_serial_jtag_write(output + head, contiguous);
    head = (head + accepted) % sizeof(output);
    count -= accepted;
    if (accepted) {
        stalled = 0;
    }
    if (count == 0) {
        tiku_usb_serial_jtag_poll();
    }
}
void tiku_serial_jtag_putc(char byte)
{
    uint32_t start = TIKU_JTAG_CONSOLE_CYCLES();
    if (count == sizeof(output)) {
        do {
            tiku_serial_jtag_poll();
        } while (!stalled && count == sizeof(output) &&
                 (uint32_t)(TIKU_JTAG_CONSOLE_CYCLES() - start) <
                     console_mhz() * 20000u);
        if (count == sizeof(output)) {
            dropped++;
            stalled = 1;
            return;
        }
    }
    output[(head + count) % sizeof(output)] = (uint8_t)byte;
    count++;
    if (byte == '\n' || count >= 64) {
        tiku_serial_jtag_poll();
    }
}
void tiku_serial_jtag_flush(void)
{
    uint32_t start = TIKU_JTAG_CONSOLE_CYCLES();
    do {
        tiku_serial_jtag_poll();
    } while (count && !stalled &&
             (uint32_t)(TIKU_JTAG_CONSOLE_CYCLES() - start) <
                 console_mhz() * 20000u);
}
uint8_t tiku_serial_jtag_rx_ready(void)
{
    tiku_serial_jtag_poll();
    return console_rx_ready();
}
size_t tiku_serial_jtag_pending(void)
{
    return count;
}
uint32_t tiku_serial_jtag_dropped(void)
{
    return dropped;
}
void tiku_debug_arch_putc(char byte)
{
    tiku_serial_jtag_putc(byte);
}
int tiku_debug_arch_getc(void)
{
    return tiku_usb_serial_jtag_getc();
}
uint8_t tiku_debug_arch_rx_ready(void)
{
    return tiku_serial_jtag_rx_ready();
}
uint32_t tiku_debug_arch_dropped(void)
{
    return dropped;
}
void tiku_debug_arch_poll(void)
{
    tiku_serial_jtag_poll();
}
void tiku_debug_arch_printf(const char *format, ...)
{
    char text[512];
    va_list args;
    unsigned i;
    va_start(args, format);
    (void)vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    for (i = 0; text[i]; i++) {
        if (text[i] == '\n') {
            tiku_serial_jtag_putc('\r');
        }
        tiku_serial_jtag_putc(text[i]);
    }
    tiku_serial_jtag_flush();
}
