/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * xip_head.ld - ESP32-C3 XIP image header, first in xip.bin.
 *
 * tiku_esp32c3_xip_ok() reads it to tell an xip.bin left by another build
 * apart before any call into it.  The Makefile includes this fragment ahead
 * of every other XIP fragment.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

.xip.head : AT(ORIGIN(XIPDATA) - 0x3C000000)
{
    KEEP(*(.xip.header))
    . = ALIGN(16);
} > XIPDATA
