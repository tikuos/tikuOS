# ESP32-C3 port

The port runs the kernel, the VFS, the shell, the file store and optional
worker threads on the ESP32-C3, a single RV32IMC core at 160 MHz with 384 KB
of SRAM.  The board it is tested on is Espressif's ESP32-C3-LCDkit (chip
revision v0.4, 4 MB of flash in the package, a round display, a knob and an
RGB LED).

## Build and load

```bash
make MCU=esp32c3 TIKU_SHELL_ENABLE=1
make flash RAM=1 MCU=esp32c3 TIKU_SHELL_ENABLE=1 ESP_PORT=<port>
make flash MCU=esp32c3 TIKU_SHELL_ENABLE=1 ESP_PORT=<port>
```

`RAM=1` loads the image into SRAM through the ROM and runs it; the image at
flash offset 0 stays, and a reset starts it.  Without `RAM=1` the same image
is written at offset 0, where the ROM loads it from at every reset.  Run an
image from SRAM before writing it to flash: one that takes the USB port down
at its start can be replaced only by hand, with GPIO9 held low at a reset.

`TIKU_ESP32C3_XIP_CODE=1` runs the code of BASIC, the shell commands and the
kits from flash.  `make flash` then writes a second file, `xip.bin`, at 1 MB,
and the boot stops with a message when the two are not from one build.

The chip's own USB Serial/JTAG port loads the image and is the console.  Other
Espressif boards show the same USB identity (303a:1001), so name the port.
Open it with DTR and RTS asserted, as most programs do; the other order of the
two lines resets the chip.

## Memory

One SRAM has two addresses: the core fetches code from `0x40380000 + n` and
reads and writes data at `0x3FC80000 + n`, the same byte.  The linker script
(`devices/esp32c3.ld`) gives `.text` the code address of the first bytes and
starts everything else past them.  The loaded part of an image ends below
`0x3FCCAE00`, where the ROM keeps its download buffers; the link fails when it
does not.  The ROM's own data takes the top 6 KB.

Flash holds the image (1 MB from offset 0), `xip.bin` (1 MB from 1 MB), `/data`
(1984 KB from 2 MB) and the durable mirror (the last 32 KB).

The SRAM tier is what the image leaves of the SRAM.  BASIC keeps 256 program
lines here, and its arena of 79,216 bytes comes from that tier; a build with
BASIC asks the linker for 80 KB of it (`TIKU_TIER_SRAM_MIN`) and fails when
the image leaves less.

## What this chip lacks

- No `mcycle`.  The core has one counter of its own, which
  `ESP32C3_CYCLES()` reads; it stops in `wfi`.
- No atomic instructions.  The compiler calls `__atomic_fetch_add_4` for an
  atomic addition, and the port supplies it with interrupts off.
- No CLIC.  Interrupts arrive on 31 lines of the interrupt matrix, by level,
  and every one enters through the same handler.

## Starting from flash

The port starts the RTC watchdog and gives a start from flash 8 s to handle
its first events.  A start that resets or hangs before that is followed by the
ROM's download mode, where `make flash` can install another image without a
hand on the board (`tiku_start_arch.c`).  `reboot boot` in the shell enters
download mode as well.  The register that forces the mode outlives esptool's
reset, and so does the mark of a start that did not reach its first events, so
`make flash` clears both first.  A power cycle clears them too and starts the
image again.

An image whose tests reset the chip before the scheduler runs builds with
`EXTRA_CFLAGS=-DTIKU_ESP32C3_START_GUARD=0`.

## Sleep

Every idle mode is `wfi`.  Light and deep sleep stop the PLL, and the USB
console with it, so the chip enters them on request only: `power nap <ms>
[pin]` keeps all state and returns, and `power off <ms>` loses SRAM and wakes
by a reset (`tiku_sleep_arch.c`).  A wake that does not come is followed by a
reset of the whole chip, 2 s late.

A deep sleep forces the PLL off, and the setting outlasts the wake: the start
code powers the PLL up again before the core moves to it
(`tiku_cpu_freq_boot_arch.c`).  After a light sleep the chip sends the host an
empty packet before the console's next bytes.

Both sleeps take the radio's power away.  While the radio is on its driver
holds the chip awake (`tiku_esp32c3_sleep_hold()`), and `power nap` and
`power off` answer `refused: the radio is on`.

## Wi-Fi

`TIKU_DRV_WIFI_ESP_ENABLE=1` with `TIKU_THREADS_ENABLE=1` and
`TIKU_ESP32C3_XIP_CODE=1` builds the chip's Wi-Fi over Espressif's libraries,
which `sh drivers/wifi/esp/c3/fetch.sh` downloads; `wifi on` and `wifi scan`
have been run on the LCDkit.  `drivers/wifi/esp/c3/README.md` has the build,
the memory it takes and what has not been run.

## The LCDkit's knob, LED and display

`interfaces/knob` counts the knob's clicks from pin interrupts on its two turn
contacts (GPIO10, GPIO6) and its push button (GPIO9).  `/dev/knob` reads
`<clicks> <pushed>`, a clockwise click counts up, and the node takes a watch.
This knob rests with both contacts open at one click and both closed at the
next, which the board header states as `TIKU_BOARD_KNOB_CLICK_EDGES 2`.

`/dev/led0`, `/dev/led1` and `/dev/led2` are the red, green and blue channels
of the RGB LED on GPIO8.

The round panel (GC9A01, 240 by 240, on SPI2) is the backend of
`interfaces/display`, and the shell's `panel` command paints it: `panel text`,
`panel circle`, `panel red`.

## Not in this port

ADC, I2C and 1-Wire have stubs that return an error.  There is no Bluetooth,
and no IP over the radio: the network kit has no port to this chip.
The knob's push as the wake source of `power nap <ms> pin` has been run
against a model on the host; on the board the sleep has been seen refused with
the pin already low, and not ended by a push.
