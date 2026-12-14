/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_rtt_arch.c - console over SEGGER RTT (Apollo510, TIKU_CONSOLE=rtt).
 *
 * Takes the place of tiku_uart_arch.c: the console's bytes pass through two
 * rings in SRAM that a J-Link reads and writes over SWD while the CPU runs.
 * No UART and no pads are used.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arch/ambiq/tiku_uart_arch.h>
#include <stdarg.h>
#include <stdio.h>

/* The block is an ordinary static: the Apollo510 link has no section at a
 * fixed address for it, and a J-Link finds it by its ID. */
#define TIKU_RTT_SECTION

#include <arch/common/tiku_rtt_console.inl>

void tiku_uart_fault_putc(char c)
{
    tiku_uart_putc(c);
}

/* A byte is out once it is in the ring: there is nothing to wait for. */
void tiku_uart_fault_drain(void)
{
}

void tiku_uart_test_inject(uint8_t byte)
{
    tiku_rtt_ring_t *r = &tiku_rtt.cb.down;
    uint32_t wr = r->wr;
    uint32_t next = (wr + 1u == r->size) ? 0u : wr + 1u;

    if (tiku_rtt_ready == 0u || next == r->rd) {
        return;                                /* no ring yet, or full */
    }
    r->buf[wr] = byte;
    TIKU_RTT_DMB();
    r->wr = next;
}
