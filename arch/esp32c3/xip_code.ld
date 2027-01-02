/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * xip_code.ld - ESP32-C3 kernel code that runs from flash.
 *
 * With TIKU_ESP32C3_XIP_CODE=1: code and constants of BASIC, the shell
 * commands, the crypto, IPv4, HTTP, MQTT and TLS kits, tinymcp, the /sys and
 * /sys/boot VFS nodes, and what a driver's fragments name; data is in SRAM.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* None of the kernel's code here runs in an interrupt or while a flash write
 * has the cache suspended, and the flash driver copies a write's source from
 * here to SRAM before programming it.  A driver whose code here runs in an
 * interrupt marks the line (tiku_esp32c3_irq_mark_flash()), which a flash
 * write then holds.  The SLIP kit stays in SRAM: its bytes may come from the
 * console.
 *
 * Code is fetched at 0x42000000 and constants are read at 0x3C000000, each
 * plus the flash offset, so the constants follow past a gap of the code's
 * size.  AT() gives both their flash offset, which makes xip.bin one piece. */

.xip.code ORIGIN(XIPCODE) + SIZEOF(.xip.head) :
    AT(ORIGIN(XIPCODE) + SIZEOF(.xip.head) - 0x42000000)
{
    __tiku_xip_code_start = .;
    *basic/*.o(.text .text.*)
    *shell/commands/*.o(.text .text.*)
    *tikukits/crypto/*.o(.text .text.*)
    *tikukits/net/ipv4/*.o(.text .text.*)
    *tikukits/net/http/*.o(.text .text.*)
    *tikukits/net/mqtt/*.o(.text .text.*)
    *tikukits/net/tls/*.o(.text .text.*)
    *tinymcp/*.o(.text .text.*)
    *shell/tiku_shell_vfs.o(.text .text.*)
    *kernel/vfs/tree/tiku_vfs_tree_sys.o(.text .text.*)
    *kernel/vfs/tree/tiku_vfs_tree_boot.o(.text .text.*)
    INCLUDE tiku_xip_code_more.ld
    . = ALIGN(16);
    __tiku_xip_code_end = .;
} > XIPCODE

.xip.code_bytes (NOLOAD) :
{
    . += SIZEOF(.xip.code);
} > XIPDATA

.xip.const : AT(ADDR(.xip.const) - 0x3C000000)
{
    *basic/*.o(.rodata .rodata.* .srodata .srodata.*)
    *shell/commands/*.o(.rodata .rodata.* .srodata .srodata.*)
    *tikukits/crypto/*.o(.rodata .rodata.* .srodata .srodata.*)
    *tikukits/net/ipv4/*.o(.rodata .rodata.* .srodata .srodata.*)
    *tikukits/net/http/*.o(.rodata .rodata.* .srodata .srodata.*)
    *tikukits/net/mqtt/*.o(.rodata .rodata.* .srodata .srodata.*)
    *tikukits/net/tls/*.o(.rodata .rodata.* .srodata .srodata.*)
    *tinymcp/*.o(.rodata .rodata.* .srodata .srodata.*)
    *shell/tiku_shell_vfs.o(.rodata .rodata.* .srodata .srodata.*)
    *kernel/vfs/tree/tiku_vfs_tree_sys.o(.rodata .rodata.*
                                         .srodata .srodata.*)
    *kernel/vfs/tree/tiku_vfs_tree_boot.o(.rodata .rodata.*
                                          .srodata .srodata.*)
    INCLUDE tiku_xip_const_more.ld
    . = ALIGN(16);
    __tiku_xip_const_end = .;
} > XIPDATA
__tiku_xip_bytes = __tiku_xip_const_end - ORIGIN(XIPDATA);
