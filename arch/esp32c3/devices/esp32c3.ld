/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * esp32c3.ld - ESP32-C3 linker script.
 *
 * The image lives in SRAM, where the ROM loads it and jumps to the entry.
 * Flash is storage, and a window for the code an XIP fragment places there;
 * `make` writes that part as xip.bin.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Memory map.  One SRAM of 384 KB has two addresses: the core fetches code
 * from 0x40380000 + n and reads and writes data at 0x3FC80000 + n, the same
 * byte.  .text takes the code address of the first bytes; everything after it
 * takes the data address, past a gap of .text's size:
 *   0x3FC80000  .text (run from 0x40380000), .rodata, .data, .bss, .uninit,
 *               then the SRAM tier
 *   0x3FCDE700  __stack, growing down into a reserve the tier never takes
 *   0x3FCDE710  to the top: the ROM's data, which its delay and flash
 *               routines use; the image does not touch it
 *
 * Symbols the kernel expects:
 *   __stack, _end, _etext, __data_load, __data_start, __data_end,
 *   __bss_start, __bss_end, __sram_start, __sram_end, __uninit_start/end
 */

ENTRY(tiku_esp32c3_reset_handler)

MEMORY
{
    CODE (rx)  : ORIGIN = 0x40380000, LENGTH = 0x5E700
    SRAM (rw)  : ORIGIN = 0x3FC80000, LENGTH = 0x5E700
    /* Flash from offset 1 MB, below /data at 2 MB, through the cache's code
     * and data windows.  Empty unless a registered fragment places an .xip*
     * section here. */
    XIPCODE (rx) : ORIGIN = 0x42100000, LENGTH = 0xF0000
    XIPDATA (r)  : ORIGIN = 0x3C100000, LENGTH = 0xF0000
}

__sram_start = ORIGIN(SRAM);
__sram_end   = ORIGIN(SRAM) + LENGTH(SRAM);

SECTIONS
{
    /* The XIP fragments a build registered (TIKU_XIP_LDS), generated into the
     * build directory; first, so their patterns claim their sections. */
    INCLUDE tiku_xip.ld

    .text :
    {
        KEEP(*(.text.entry))
        *(.text .text.*)
        *(.iram1 .iram1.*)
        . = ALIGN(16);
        __tiku_text_end = .;
    } > CODE

    /* The bytes .text occupies, at their data address. */
    .text_bytes (NOLOAD) :
    {
        . += __tiku_text_end - ORIGIN(CODE);
    } > SRAM

    .rodata :
    {
        . = ALIGN(4);
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
        /* Persist-cell table: boot carries each cell by its key when an
         * update moves it (tiku_persist_move_boot, tiku_mem.h). */
        . = ALIGN(4);
        __tiku_cells_start = .;
        KEEP(*(.tiku_cells))
        __tiku_cells_end = .;
        . = ALIGN(4);
    } > SRAM

    /* End of code: /sys/mem/free reports image size from this. */
    _etext = .;

    .data :
    {
        . = ALIGN(4);
        __data_start = .;
        *(.data .data.*)
        *(.dram1 .dram1.*)
        /* gp sits 2 KB into the small data, so a signed 12-bit offset from
         * gp reaches its first 4 KB. */
        . = ALIGN(8);
        __global_pointer$ = . + 0x800;
        *(.sdata .sdata.*)
        . = ALIGN(4);
        __data_end = .;
    } > SRAM

    /* The ROM loads the image whole, so .data's load and run addresses
     * agree and the startup copy is skipped. */
    __data_load = LOADADDR(.data);
    __datastart = __data_start;
    /* Flash in use: what the ROM loads into SRAM, without image headers, and
     * the XIP image. */
    __tiku_flash_payload_bytes = SIZEOF(.text) + SIZEOF(.rodata) +
                                 SIZEOF(.data) +
        (DEFINED(__tiku_xip_bytes) ? __tiku_xip_bytes : 0);

    /* While it loads, the ROM keeps its download buffers from 0x3FCCAE00 and
     * its stack above them. */
    ASSERT(__data_end <= 0x3FCCAE00,
           "the loaded image reaches the buffers the ROM loads it through")

    .bss (NOLOAD) :
    {
        . = ALIGN(4);
        __bss_start = .;
        *(.sbss .sbss.*)
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > SRAM

    /* Durable cells. Outside .bss so the zero-fill skips them and a warm
     * reset keeps them. */
    .uninit (NOLOAD) : ALIGN(32)
    {
        __uninit_start = .;
        /* TIKU_DURABLE_FIRST: the layout record opens the durable image. */
        KEEP(*(.persistent.layout))
        *(.uninit*)
        *(.persistent)
        *(.retained)
        . = ALIGN(4);
        __uninit_end = .;
    } > SRAM

    _end = __uninit_end;
    PROVIDE(end = _end);

    __stack = __sram_end;

    /*
     * SRAM tier: the span between the end of the image and __stack, which
     * moves with the image.  The reserve below __stack is the stack's.
     */
    __tiku_tier_span_start      = ALIGN(__uninit_end, 32);
    __tiku_tier_span_limit      = __stack;
    __tiku_tier_reserve_default = 16K;
    __tiku_tier_floor_default   = 0x8000;
    INCLUDE arch/common/tiku_sram_layout.ld

    ASSERT((__uninit_end - __uninit_start) <= (4 * 4096 - 16),
           "durable .uninit exceeds the flash mirror; raise TIKU_FLASH_MIRROR_SECTORS in tiku_flash_arch.h AND the 4 in this ASSERT together")

    ASSERT((DEFINED(tiku_layout_pin) ? tiku_layout_pin : __uninit_start)
           == __uninit_start,
           "ERROR: tiku_layout_pin does not open .uninit (TIKU_DURABLE_FIRST holds one object)")
}
