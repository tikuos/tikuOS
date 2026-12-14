/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_rtt_arch.c - console over SEGGER RTT (nRF54L, TIKU_CONSOLE=rtt).
 *
 * Takes the place of tiku_uart_arch.c: the console's bytes pass through two
 * rings in SRAM that a J-Link reads and writes over SWD while the CPU runs.
 * No UARTE and no pins are used.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arch/nordic/tiku_uart_arch.h>
#include <stdarg.h>
#include <stdio.h>

#include <arch/common/tiku_rtt_console.inl>
