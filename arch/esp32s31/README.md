# ESP32-S31 native port

The port runs native TikuOS on the ESP32-S31, silicon revision 0.0,
on two boards: the ESP32-S31-Korvo-1 (`BOARD=esp32s31_korvo1`, the default)
and the ESP32-S31-Function-CoreBoard-1 (`BOARD=esp32s31_function_coreboard1`,
[below](#esp32-s31-function-coreboard-1)). It builds for `rv32imafc_zicsr_zifencei` with the single-float ABI
`ilp32f`. CPU, memory, system and APB clocks initially use the 40 MHz crystal. HP1
(CPU1) is stalled until a two-core build's first worker start releases it, and LP
execution is disabled. The kernel-test linker uses 64 KiB of HP SRAM,
including a 4 KiB kernel stack; it rejects persistent and retained sections.

`S31_CPU_MHZ` sets the boot rate: 40 (the default, the crystal), or 80, 160
or 320 in the standard build with `S31_PSRAM_MHZ=40`, `80` or `200`, which run from the 320 MHz CPLL that PSRAM
initialization calibrates. A rate below three quarters of the PSRAM rate is
refused, so 80 MHz takes 40 or 80 MHz PSRAM. Memory initialization applies the
boot rate; a refused switch stops it.

`tiku_clock_arch.c` switches the CPU at run time, on the kernel thread, through
`tiku_cpu_freq_init()` and the shell's `freq <mhz>`; `freq probe` counts the CPU
against the system timer. Each rate sets the root and the CPU, memory, system
and APB dividers ESP-IDF's `rtc_clk.c` uses, and one update commits them:

| CPU | Root | Memory | System | APB |
| --- | --- | --- | --- | --- |
| 320 MHz | CPLL / 1 | 160 MHz | 106.7 MHz | 53.3 MHz |
| 160 MHz | CPLL / 2 | 160 MHz | 80 MHz | 40 MHz |
| 80 MHz | CPLL / 4 | 80 MHz | 80 MHz | 40 MHz |
| 40 MHz | crystal | 40 MHz | 40 MHz | 40 MHz |

A rate is offered only at or above three quarters of the PSRAM bus rate, so
40 MHz needs PSRAM at 40 MHz or less, 200 MHz PSRAM leaves 160 and 320 MHz,
and a CPLL rate needs the CPLL locked.
The switch masks interrupts, waits for the console to send what it holds,
commits, reads the dividers back and updates the ROM delay calibration; a
switch that does not read back restores the previous rate and sets
`tiku_cpu_clock_has_fault()`. `/sys/cpu/freq` gives the rate in force and
`freq_available` the rates offered; `freq_change_mode` is `fixed`, the next
boot running the build's rate. The system timer, UART, I2C, watchdog, display
and PSRAM keep their own clock sources and rates; the system clock drives the
DMA engines. Thread cycle counts and worker budgets count CPU cycles at the
rate in force.

The runtime provides non-nested CLIC interrupts, a 128 Hz kernel clock,
a 1 MHz hardware timer, processes, preemptible workers, integer/FPU context
preservation, per-context C-library state and a timer-group watchdog.
Startup disables the bootloader LP watchdog and its flash-boot mode before
the application selects its watchdog policy.
PIE and hardware-loop context are not supported. Faults print their cause
PC and fault address through UART0 and halt with machine interrupts masked.

UART0 uses GPIO58/59 at 115200 baud, 8N1, with an interrupt-fed receive queue
holding 1,023 bytes. I2C0 runs at configured rates of 100/400 kHz on the
board's pins: SDA GPIO0 and SCL GPIO1 with the Korvo-1's pull-ups, or SDA
GPIO51 and SCL GPIO50 with the pads' own pull-ups on the Function CoreBoard. Transfers preserve repeated START across
FIFO batches and use bounded waits. The receive batches hold at most 31
bytes so the final NACK can complete. Closing the bus restores its pin state.
On the Korvo-1, GPIO claims cover GPIO0/1, audio GPIO3..7, the 21 RGB-panel pads and card GPIO20..25/39. GPIO58/59 are reserved
for the console. The firmware namespace provides read-only GPIO inspection;
raw pad reconfiguration is refused.

The flash shell boots through the installed Korvo second-stage bootloader.
It maps constants and an identity routine in two flash regions and loads
the kernel into SRAM. The shell attaches PSRAM to the kernel memory tiers. The memory
qualification profiles test allocation and AHB DMA transfers; the PSRAM
profiles test the full device capacity. Display profiles exercise RGB scanout
and touch polling. The SD profile exercises SPI2 and read-only SDHC/SDXC probing.
The audio profile exercises stereo I2S and ES8389 capture into PSRAM.
The standard build ([below](#standard-build)) is the system: durable
`/data`, the VFS, the shell and BASIC, with native station/AP Wi-Fi, DHCP and
encrypted credentials in a reserved 8 KiB flash region, BLE, TCP and the
Korvo-1's SD card as build switches. RAM loading
and warm-reset tests do not qualify true cold boot. The peripheral profiles
do not write flash or an SD card; the host flash qualification tool
temporarily replaces application sectors and restores the supplied backup.

## ESP32-S31-Function-CoreBoard-1

`BOARD=esp32s31_function_coreboard1` builds for Espressif's Function
CoreBoard: the ESP32-S31-WROOM-3 module (16 MiB flash, 16 MiB octal PSRAM,
40 MHz crystal), UART0 on GPIO58/59 to a CP2102N bridge, and the ES8311 codec
on I2C0 at address 0x18 (SDA GPIO51, SCL GPIO50).  The board fits no pull-ups
on that bus (schematic V1.0, sheet 3: 0-ohm series resistors and 22 pF to
ground), so the board header sets `TIKU_BOARD_I2C_INTERNAL_PULLUP` and the
driver turns on the pads' pull-ups.  Images are
`build/esp32s31/esp32s31_function_coreboard1/<profile>/kernel.bin`.

The build refuses the profiles that drive Korvo-1 parts: `board-test`,
`display-test`, `flash-display-test`, `camera-test`, `sd-test`, `media-test`,
`audio-test`, and `S31_MIC=1`.  The kernel test's board check reads the
ES8311's identity registers (0xFD, 0xFE) and expects 0x83 and 0x11.

The board's second-stage bootloader (ESP-IDF v6.2) powers down the MSPI PLL,
which the PSRAM driver powers again, and records 2 MB of flash, which storage
startup raises to the chip's 16 MiB (see Durable storage).  A standard image
with the shell and Wi-Fi is 701 KiB, and 1,018 KiB with BLE as well; the
board's factory partition holds 1 MiB, the TikuOS layout's 4,032 KiB.

Checked on a silicon 0.0 board through its CP2102N.  Loaded into RAM by
`tools/esp32s31_ram.py`: `kernel-test` (18 of 18 checks in each of three
runs, codec identity 0x8311 at 100 and 400 kHz; 36 of 36 with
`TIKU_CPU_CORES=2`, the workers on CPU1), `shell`, `psram-test`,
`memory-test`, `watchdog-test` and `posix-test`.  From flash by
`tools/esp32s31_flash.py --baud 230400` (on macOS the CP2102N lost bytes at
higher rates), against a 16 MiB backup of the factory flash: `flash-shell` 5 of
5 boots; standard images with `S31_FLASH_LAYOUT=factory` under `--os-test`,
`--services-test` and `--settings-test` 2 of 2 boots, and under
`--firmware-test` 2 of 3, the third ending in a radio library abort while the
access point started with WPA2.

The board's WS2812 LED (GPIO60), BOOT button (GPIO61), codec audio path
(I2S GPIO52..56, amplifier enable GPIO57), Ethernet PHY (YT8531, RGMII on
GPIO5..19) and USB host port have no driver.

## Standard build

Without `S31_PROFILE`, `make MCU=esp32s31` builds TikuOS from `main.c` and the
shared source lists, as on the other ports, and accepts the `TIKU_*_ENABLE`
options. The image links the ROM address maps that
`drivers/wifi/esp/s31/fetch.py` downloads with the radio libraries, once per
clone:

```sh
python3 drivers/wifi/esp/s31/fetch.py
make MCU=esp32s31 BOARD=esp32s31_function_coreboard1 TIKU_SHELL_BASIC_ENABLE=1 \
    ESP_PYTHON=/path/to/venv/bin/python
```

The Makefile finds the Espressif RISC-V toolchain as for the other ESP32 ports;
`TOOLCHAIN_DIR=` names it. `ESP_PYTHON` is a Python with `esptool==5.6.0`. The
image is `build/esp32s31/main/<board>/main.bin`, an application for the
board's second-stage bootloader at `0x10000`, linked by `radio_flash.ld` unless
an application's manifest names another script. CPU0 boots at `S31_CPU_MHZ` and PSRAM runs at
`S31_PSRAM_MHZ`, 40 and 20 MHz by default. The kernel runs on CPU0 and worker
threads on CPU1 (`TIKU_CPU_CORES=2`, the default; `TIKU_CPU_CORES=1` builds the
CPU0-only image); storage writes and clock changes hold CPU1 still
(`tiku_cpu_cores_pause()`), the radio library's tasks stay on CPU0, and
`/sys/cpu/online` takes CPU1 out of use and back, across reboots. The image
contains worker threads, the shell on UART0, the VFS, durable `/data` and the
PSRAM tier; its application descriptor names the project `tikuos`. UART0 runs
at 115200 unless `UART_BAUD=` names another rate; the divisor comes from the
40 MHz crystal, and the bootloader's own lines stay at 115200. `TIKU_PRINTF`
writes to UART0, which carries the test runner's markers. The SRAM tier is the
gap `radio_flash.ld` leaves between the statics and the stack;
`TIKU_TIER_SRAM_MIN` (192 KiB by default, 144 KiB with Wi-Fi and 112 KiB with
BLE) is its floor, and a link that leaves less fails. `tiku_cpu_boot_init()` takes CPU0 over from the bootloader and
starts UART0; the boot sequence's memory stage registers the region table
(the image window as SRAM, the durable image as NVM), runs
`tiku_s31_memory_init()` and prints `memory_result` when it fails. Interrupts
are unmasked when boot completes. Every idle mode but `off` enters WFI. The
build refuses `TIKU_THREADS_ENABLE=0` and consoles other than the UART. The
shell has no `irq` or `adc` command, and `/dev` has no LED or ADC node.
`TIKU_DRV_WIFI_ESP_ENABLE=1` adds the native Wi-Fi driver with its access
point and saved profile, and IPv4 over it with the net kit;
`TIKU_DRV_BLE_ESP_ENABLE=1` adds the BLE controller beside it
([native radio adapter](../../drivers/wifi/esp/s31/README.md)). The Wi-Fi
driver supplies `_sbrk()`, `abort()` and `__assert_func()`, which
`tiku_libc_heap.c` supplies without it. `TIKU_KITS_NET_TCP_ENABLE=1` adds TCP,
and on the Korvo-1 `TIKU_MEDIA_FS_ENABLE=1` adds the SD card's media store
([SD card and media storage](#sd-card-and-media-storage)); with Wi-Fi, TCP,
media and BASIC its SRAM tier is 156 KiB. `S31_SERVICES_TEST=1` adds the
durable-guard probe that `tools/esp32s31_flash.py --services-test` requires.
At `S31_CPU_MHZ=160 S31_PSRAM_MHZ=80` the Function CoreBoard's shell suite
passes 117 of 117, `freq probe` measures 159,999,300 Hz, and the kernel's
timer, scheduler, critical-section, tier and persist categories pass.

`make flash` installs the image as the board's application in place of the
factory application, through `tools/esp32s31_install.py`. It requires a backup
of the board's whole flash, taken once before the first install:

```sh
python -m esptool --chip esp32s31 -p <port> -b 230400 read-flash 0 0x1000000 factory-flash.bin
shasum -a 256 factory-flash.bin > factory-flash.sha256
make flash MCU=esp32s31 BOARD=esp32s31_function_coreboard1 \
    S31_BACKUP=/path/to/factory-flash.bin ESP_PYTHON=/path/to/venv/bin/python
```

The image uses the TikuOS flash layout
([Durable storage](#durable-storage-and-desktop-services)) unless
`S31_FLASH_LAYOUT=factory` keeps the factory partition table; the build writes
the layout's `partition-table.bin` beside `main.bin`.

The installer refuses a backup that is not 16 MiB, whose SHA-256 differs from
`S31_BACKUP_SHA256` or from the `.sha256` file beside it, or whose partition
table has no factory application at `0x10000`. The board's bootloader must be
the backup's, as it is or with its header naming 16 MiB, and its partition
table the backup's or the TikuOS layout's. It installs only an image whose
descriptor names the project `tikuos`, in the application partition of the
image's layout. A TikuOS-layout image may fill that partition, `0x10000` to
`0x400000`; a factory-layout image is held to 2 MiB and to code that ends at or
below `0x40120000`. On a board already in that layout it writes and verifies the
image at `0x10000`, leaves `/data` as it is, resets the board and requires the
boot to reach the shell prompt.

A TikuOS-layout image on a board with the factory table first moves the board
to the TikuOS layout. The installer reads the board's NVS and PHY data, store,
durable mirrors and radio records into a copy of the backup, which it keeps
beside the backup as `<backup>.migration` until the move completes, and
`tools/esp32s31_layout.py` repacks the store. It then writes the bootloader with
its header naming 16 MiB (the Function CoreBoard's bootloader names 2 MB and
refuses partitions past it), the store, the image and, last, the partition
table. A repacked store is accepted from the shell after the first boot
(`layout recover nvm.tier=<bytes> --accept-layout`) and the board reboots, so
the move needs a shell image. While `<backup>.migration` exists, an install
runs the whole move again from it. On the Function CoreBoard the move kept the
files and the device name; reading the store took 83 s at 230400, and writing
the layout with both boots 73 s. An image without the shell, with the test runner
(`HAS_TESTS=1`) or with a console rate other than 115200 is reset and not
monitored (`--no-monitor`). The port is the only attached CP2102N unless `ESP_PORT=` names
one; `S31_BAUD` sets the transfer rate (230400 by default). The console output
after reset is in `build/esp32s31/main/<board>/flash.log`. The backup, with
its factory bootloader and partition table, goes back with:

```sh
python tools/esp32s31_install.py --restore --backup /path/to/factory-flash.bin
```

`make erase` is refused. `tools/esp32s31_flash.py --os-test` writes the image,
checks each boot and restores the factory flash (see
[Flash-boot qualification](#flash-boot-qualification)); it requires the factory
application and an erased storage reservation, so it runs on a board after
`--restore`. Checked on the Function CoreBoard: the shell image 3 of 3 boots
and the BASIC image 2 of 2 under `--os-test`, each boot reading the `/data`
file the previous one wrote; `make flash` installed the image, booted it to the
prompt and kept a `/data` file across a second install; `--restore` wrote the
backup back in 1 min 53 s at 230400 and the factory application started. The
Korvo-1 image builds and has not been booted.

TikuBench names the boards `esp32s31_function_coreboard1` and
`esp32s31_korvo1`; its `--flash` installs each image through `make flash`, with
`S31_BACKUP` taken from the environment (`TikuBench/docs/RUNNER.md`). On the
Function CoreBoard: the kernel sweep 1682 of 1686 assertions, the four
failures from one boot whose entropy start-up failed
(`memory_result=0xfffffff8`) and whose category, uart-stress, passed 8 of 8
alone; shell 117 of 117; BASIC 275 of 275; shell-c-cmds 24 of 24; vfs-c-core
71 of 71; vfs-c-tree 152 of 152; vfs-c-watch 103 of 103; filestore 16 of 16;
nvm-meter 10 of 10. That entropy failure occurred once in about 660 boots and
did not recur in 490 boots with the start-up's checks reported.

## Build profiles

`S31_PROFILE` selects one of the images below; they are built by
`arch/esp32s31/port.mk`, not `main.c`. Use the Espressif RISC-V toolchain and
a Python environment containing `esptool==5.6.0`:

```sh
make MCU=esp32s31 BOARD=esp32s31_korvo1 S31_PROFILE=kernel-test \
    CROSS_COMPILE=/path/to/toolchain/bin/riscv32-esp-elf- \
    PYTHON=/path/to/venv/bin/python
```

| `S31_PROFILE` | Contents |
| --- | --- |
| `kernel-test` | Process, worker, FPU, C-library, timer, interrupt-mask and populated-board I2C checks from TikuBench |
| `board-test` | Kernel checks plus the optional `drivers/input/gt1151` identity and touch-poll checks |
| `watchdog-test` | Feed, pause, resume and disable checks followed by an intentional 250 ms watchdog reset |
| `posix-test` | `compat/posix`'s time calls from a process and a worker while a timer moves the wall clock, with the monotonic interval timed against the host |
| `trng-test` | LP entropy-source health soak in SRAM, with passive monitoring or bounded random reads |
| `shell` | SRAM and PSRAM allocation, native shell with `help`, `ps`, `timer`, `queue`, `echo`, `calc`, `htimer` and `clear` |
| `flash-shell` | The shell with application metadata and two flash mappings for the factory bootloader |
| `psram-test` | Full-capacity patterns and physical cache-visibility checks with timer interrupts active |
| `flash-psram-test` | The PSRAM checks through the factory bootloader |
| `memory-test` | Tier allocation, AHB DMA cache handoff, context refusal and transfer recovery |
| `flash-memory-test` | The memory checks through the factory bootloader |
| `display-test` | RGB565 scanout, GPIO readback, drawing, touch and fault recovery |
| `flash-display-test` | The display checks through the factory bootloader |
| `camera-test` | SC101IOT frames beside RGB scanout, refusals, close and reopen, capture after the display closes, and a frame through the JPEG encoder |
| `sd-test` | SPI2 loopback, timeout recovery and read-only SDHC/SDXC inspection |
| `audio-test` | I2S loopback, queue recovery, ES8389 control and a minute of PSRAM capture |

Images are `build/esp32s31/<profile>/kernel.bin`. These profiles do not use
`main.elf`. The shell profile has no durable aliases or history and arms a
two-second watchdog, fed from its foreground dispatch loop. The other
profiles leave the watchdog off except during its explicit test.

The integer-only initial diagnostic remains available through
`make -f arch/esp32s31/diagnostic.mk`. Its output is
`build/esp32s31-diagnostic/diagnostic.bin`; it checks 4 KiB of SRAM,
100 ECALL returns, 100 software interrupts and 1,000 timer interrupts.

## Hardware runner

Select the CP2102N bridge by device path and serial identity. The Linux
runner checks port ownership, image target and SRAM segment bounds before
loading. It restores the installed flash firmware by reset on exit.

```sh
python tools/esp32s31_ram.py \
    --image build/esp32s31/board-test/kernel.bin \
    --port /dev/serial/by-id/<bridge> --serial <bridge-serial> \
    --board-test --runs 5 --seconds 6 --log /path/to/new-run.log
```

Use `--kernel-test`, `--shell-test`, `--watchdog-test`, `--psram-test` or
`--memory-test`, `--display-test`, `--sd-test`, `--audio-test` or
`--posix-test` for those profiles;
omit the profile flag for the integer diagnostic. `make ... ram-load`
selects the flag and takes `PORT`, `S31_SERIAL` and `LOG`. The shell runner
sends commands and checks 16 distinct echo replies from a queued burst.
The watchdog runner requires the S31 ROM's `HP_SYS_HP_WDT0_RESET` reason
within 150–400 ms of the expiry marker. Because RAM loading selects download
boot, this reset returns to the ROM loader; the runner then resets into the
installed firmware. Companion JSON and factory-boot logs accompany each run.

## Flash-boot qualification

Build with `S31_PROFILE=flash-shell`. This image requires the installed
second-stage bootloader and cannot be loaded by the RAM runner. The host
tool requires a 16 MiB factory backup and its SHA256, checks that the
application sectors and partition table match the board, then writes the
image and exercises the shell after each reset. It restores and verifies
the original sectors on exit, including after a failed test or partial
write. A disconnected board can prevent restoration; the companion JSON
records whether restoration completed and identifies the backup.

```sh
python tools/esp32s31_flash.py \
    --image build/esp32s31/flash-shell/kernel.bin \
    --backup /path/to/factory-flash.bin --backup-sha256 <sha256> \
    --port /dev/serial/by-id/<bridge> --serial <bridge-serial> \
    --runs 20 --log /path/to/new-flash-run.log
```

The runner accepts unencrypted, unsecured S31 revision 0.0 whose one
application partition is the factory partition at `0x10000` and holds the
image (8 MiB on the Korvo-1, 1 MiB on the Function CoreBoard). After the
restore it requires the factory application to start: the Korvo-1 demo's
ready line, or the application's project name as the backup records it. It
leaves the bootloader, partition table, NVS and asset partition in place.
`--baud` sets the flash transfer rate (115200, 230400, or 460800 by default);
the console stays at 115200. `--os-test` takes a standard-build image: each
boot must reach the `tikuOS:/>` prompt and answer `calc`, `ps`, `free`, `ls`,
`df`, `cat /sys/device/board`, an unknown command and sixteen `echo` lines,
then read the `/data` file the previous boot wrote and write its own. It
protects and restores the storage reservation as `--firmware-test` does and
cannot be combined with `--settings-test`. `--firmware-test`,
`--settings-test`, `--services-test` and `--ap-peer-test` take standard images
too, built with `S31_FLASH_LAYOUT=factory`, and require the same boot to the
prompt. Flash constants remain accessible
after TikuOS selects its 40 MHz clocks. Firmware flash writes, cache-off
interrupts and booting through a TikuOS-owned bootloader require separate
qualification.

`--application-test /path/to/provider.py` selects a local Python qualification
provider for a standard image with an application, built with
`S31_FLASH_LAYOUT=factory`. The module exports
`ApplicationQualification`: `project` is the descriptor name as bytes;
`capture(wire, seconds, run)` returns console bytes and a secondary result;
`passed()` reports the latest run; `results` holds JSON-serializable records;
`console` retains raw bytes, including a failed capture. The runner records the
provider's source hash and requires the image's project to be the provider's,
one boot whose application started (`Application started: 1`) and no fatal
marker.

Application mode protects the general storage reservation and the settings
tail as well as application sectors. Both reservations must be erased in the
backup and on the board. The runner restores and verifies these regions after
qualification or failure. Select this mode without `--firmware-test` or
`--settings-test`; it enables both protections itself. Provider execution uses
the runner's already-open UART. Board access requires an explicit request.

## PSRAM ownership

The PSRAM backend initializes the Korvo's AP octal 16 MiB device with its
1.8 V supply. `S31_PSRAM_MHZ` selects a 20, 40, 80 or 200 MHz double-rate
bus. The display and camera profiles and a standard build with an application
select 200 MHz; other builds default to 20 MHz. The 20 MHz setting uses the 40 MHz crystal. The
40/80 MHz settings calibrate the 320 MHz CPLL and divide it for the mapped
controller. The 200 MHz setting also calibrates the CPLL for the CPU, then
powers the MSPI PLL, locks it at 400 MHz through the analog I2C master as
ESP-IDF's `clk_ll_mpll_set_config()` does, and clocks the controller from it
undivided. It sets the device's read latency code 4 and write latency code
1 with the controller's matching dummy cycles, and tunes reads as ESP-IDF's
DQS scheme does: PIO round trips of a 128-byte pattern at the bus rate pick
the first DQS phase of the longest passing run of four, then the middle of
the longest passing run of 31 pad delay settings. `tiku_s31_psram_tuning()`
reports the choice; the Korvo passes 20 settings at the first DQS phase. PIO commands
remain at 20 MHz. At 80 MHz, RGB scanout underruns while the camera streams
and the desktop converts pictures; at 200 MHz it does not.
With `S31_CPU_MHZ=40`, CPU, system and APB clocks remain at 40 MHz. CPLL configuration belongs to
boot initialization and must not overlap another PLL user. The backend verifies
mode registers, a physical transfer and 256 mapped 64 KiB pages. PMA entry
0 grants cached read/write access to `0x50000000..0x50ffffff`; execution is
disabled for that span. Initialization requires CPU0 boot with interrupts
masked, HP1 parked and no existing PSRAM or DMA users. The first 64 bytes
hold its startup test pattern before capacity is published.

`tiku_s31_psram_sync()` writes back owned, aligned 64-byte cache lines and
optionally invalidates them. It applies the S31 two-command writeback
sequence with bounded waits. A timeout removes published capacity and
requires reset before further PSRAM access. Power-management integration is
absent. `tiku_s31_psram_invalidate()` discards lines after a DMA write without
writing stale CPU contents back to the device.

`tiku_s31_memory_init()` runs at boot with interrupts masked. It attaches
PSRAM to `TIKU_MEM_PSRAM` and initializes a 64-byte-aligned SRAM backing span
between the linked statics and the kernel stack. Firmware reserves a 16 KiB
stack; the SRAM shell reserves 4 KiB. Repeated calls preserve
live reservations. Portable callers request PSRAM explicitly or permit it
with `TIKU_MEM_ALLOW_EXTERNAL`; ordinary AUTO requests stay in internal memory.
An allocation intended for DMA needs 64-byte-aligned backing and whole cache
lines. The NVM tier remains absent.

`tiku_s31_dma_copy()` reserves AHB DMA pair zero and runs bounded foreground
copies between internal SRAM and PSRAM, up to 1 MiB per call. It rejects
workers, interrupt context, overlapping spans and partial cache lines. The
caller owns both spans and their allocation backing through return. Source
writeback precedes DMA; destination writeback/invalidation precedes DMA and
invalidation follows completion. Eight SRAM descriptors per direction cover
32,256 bytes per batch. Both channels must finish and return RX descriptors
before a batch succeeds. Errors and a 100 ms batch timeout stop and reset the
pair. Failure to establish parked links halts execution.

`tiku_s31_dma_fill()` writes a repeated 32-bit word into an owned span with
the same size, alignment and context requirements. Each TX descriptor reads
a 4,032-byte SRAM pattern; RX descriptors advance through the destination.
The complete overwrite discards destination cache lines before DMA and
invalidates them after DMA. Dirty data outside the requested lines is retained.
Copy and fill share the pair-zero reservation and failure handling.

The AHB bus master uses TEE master 48 in trusted mode; initialization refuses
a locked incompatible mode. Memory-region filters remain enabled. This
privileged driver does not provide DMA isolation for untrusted callers.
The transfer path polls completion with timer interrupts enabled and does not
provide asynchronous peripheral queues.

Run `memory-test` with `--memory-test --seconds 30`, or use
`flash-memory-test` and the same options with the flash runner. Its workload
covers four source/destination memory combinations, descriptor boundaries,
1 MiB transfers, canaries, worker/interrupt refusal, descriptor errors,
timeout recovery and 32 repeated 800×480 RGB565-sized transfers. Fill tests
cover SRAM and PSRAM, dirty guard lines, batch boundaries and fault recovery.
The test verifies
memory contents; it does not drive a display.

The qualification test writes two complementary address-dependent patterns
across 16 MiB, invalidates after writeback and verifies the full span. It
also checks physical contents through SPI3, observing stale words before
writeback and updated words afterward. Run with `--psram-test --seconds 12`.
Use `flash-psram-test` and add `--psram-test --seconds 12` to the flash tool
to check initialization through the installed bootloader. Flash qualification
defaults to 15-second windows and rejects a second ROM boot within a window.

## RGB display

The display backend implements the portable `interfaces/display` API for
800×480 RGB565, with 1,600-byte rows and a 64-byte-aligned PSRAM framebuffer.
Initialization requires attached memory tiers and kernel foreground context.
It reserves AXI DMA TX channel zero, the LCDCAM block and 21 Korvo pads:
data on GPIO8..19 and GPIO33..36, PCLK on GPIO40, DE on GPIO43, HSYNC on
GPIO44, VSYNC on GPIO45 and display enable on GPIO38. The display build
sets `TIKU_GPIO_CLAIM_LIMIT=32` so I2C and LCD claims coexist.

The pixel clock is 16 MHz from the crystal with a fractional divider of
2.5. Horizontal sync/back/front intervals are 40/40/48 clocks; vertical
intervals are 23/32/13 lines. The 928×548 total frame gives 31.46 Hz scanout.
The backend requires the 80 MHz PSRAM setting. GPIO38 has no brightness
control through this backend.

The caller retains its framebuffers and display structure until
`tiku_s31_display_close()`. Initialization reserves a 768,000-byte PSRAM
scanout surface and two rings of 191 SRAM descriptors, 6,112 bytes in total.
Full-width rectangles and clears use AHB DMA fills. Other rectangles use
paired RGB565 word stores with halfword edges and eight-word groups.
In single-buffer mode, drawing writes the caller's buffer. Present stops scanout and copies the cache-line-expanded span from the first
damaged pixel to the last through AHB DMA, including intervening rows. It
restarts at the ring's beginning and waits for two frame boundaries with a
300 ms deadline. Single-buffer updates interrupt refresh.

The backend advertises `TIKU_DISPLAY_CAP_FLIP`. Use
`tiku_display_set_buffers()` with two disjoint, 64-byte-aligned, complete
PSRAM surfaces. Drawing targets the back buffer; flushing records no
scanout change. `tiku_display_flip()` publishes the back buffer's cache lines
in 4,096-byte batches and redirects the current descriptor ring at its frame
boundary. It requests the AXI DMA link-switch event and verifies that the
current descriptor belongs to the new ring before returning the old front
buffer for drawing. The old frame's final pixels can remain in the LCD
pipeline after ownership returns. Scanout stays active during publication
and handoff.
The wait has a 500 ms deadline; a failed handoff stops DMA and requires close
and reopen. Calls that draw into the current scanned surface are refused.
Direct caller writes must obey the same ownership rule. The private surface
remains reserved until close, including in paired mode. Circle and
rounded-rectangle acceleration are absent.

The backend also advertises `TIKU_DISPLAY_CAP_ASYNC`. With a paired display,
`tiku_display_submit()` retains the buffers under a nonzero, increasing token.
Keep the display structure and both buffers unchanged until
`tiku_display_poll()` returns a terminal result for that token. Tokens remain
increasing across close and reopen. Pixels outside the submitted rectangle
must already be correct in the back buffer.

Each publication poll writes back at most 4,096 bytes. Dirty columns expand
to 64-byte cache lines within each dirty row; full-stride rows coalesce into
one span. Later polls request handoff and check both the switch event and
the current descriptor's membership in the new ring. From the poll that
requests the handoff until the terminal result `tiku_display_queued()`
returns 1 for the token: every row is published and the polls left wait for
the switch. Completion swaps the
public front/back pointers. Synchronous drawing and flipping are refused
while a submission is pending. Existing synchronous clients retain their API.

Publication errors and a 500 ms handoff timeout begin polled retirement.
Buffers remain retained until both TX and its link report stopped.
`TIKU_DISPLAY_ERR_RETIRED` reports that failure with stopped DMA and requires
close and reopen. Other negative poll results refuse the call without
changing ownership. Failure to prove retirement within 500 ms
halts execution with storage retained. Close retains its synchronous stop
contract. Batch size limits work per poll; board timing remains a separate
qualification requirement.

GPIO33/34 carry RGB data and also connect to the USB Serial/JTAG PHY.
Initialization disables that PHY's pads and overrides its pull resistors
while LCD owns the pins. Close restores the saved USB pad configuration.
The UART0 console uses GPIO58/59.

An application profile links paired presentation when its manifest adds the
display sources. The manifest's linker script places the application's
display code in IROM while DMA descriptors remain in SRAM. Touch is selected
separately. Physical timing and resource qualification are separate from
target-link checks.

Poll `tiku_s31_display_poll()` from the foreground more often than one frame
period to collect VSYNC, DMA EOF, underrun and DMA-error observations.
Polling can coalesce events when delayed; the counts are observations, not
hardware cumulative counters. An error stays latched until close and reopen.
Close stops requests and establishes a parked DMA link before releasing
storage and restoring pad state. Initialization reserves the driver's own
768,000-byte scanout buffer in the PSRAM tier; the first handoff to paired
buffers returns it, since scanout then reads only the pair. Failure to
establish stopped DMA or to release its owned reservation halts execution. Memory-tier resets, forced
detach and direct access to the private scanout surface are forbidden while
open. Calls from workers or interrupt handlers are refused.

AXI DMA uses trusted mode through TEE entry 64. SRAM descriptor faults from
TX0 report bus ID 72. A locked incompatible mode is refused; memory-region
filters remain enabled. The display owns the LCDCAM block's LCD half and
AXI TX0; the camera owns its camera half and AXI RX0. The block's bus clocks,
reset and 40 MHz core clock are shared through `tiku_lcdcam_arch.c`: the
first of the two to open ungates and resets the block, and the last to close
gates it. The AXI internal-memory window covers the complete descriptor array at
its linked SRAM address; PSRAM pixels use the separately configured
external-memory window. General DMA-channel allocation is absent.

Run `display-test` with `--display-test --seconds 35`. The test requires the
optional Goodix driver checkout and exercises 100 Hz touch polling during a
ten-second scanout interval. It reads VSYNC, enable and RGB data through
GPIO inputs, verifies copied framebuffer contents with scanout stopped,
and checks 16 paired solid-color frames with touch polls between flips.
The new color must appear within 33 ms of a handoff, followed by 64 matching
active RGB samples. Each GPIO snapshot masks interrupts and must finish
within the eight-microsecond horizontal blanking interval. A 1 kHz timer
samples VSYNC across blocking handoffs.
The test reports fill, flip and complete-redraw timings; its complete-redraw
mean must remain within 33,333 microseconds. Tests also cover odd/even
rectangle edges, zero width, full-width row guards, clipped drawing,
full-screen clear, ownership conflicts, worker/interrupt
refusal and recovery after injected descriptor, handoff and underrun faults.
Use `flash-display-test` and the same runner options with the flash tool
for bootloader qualification.

## DVP camera

`tiku_camera_arch.c` drives the SmartSens SC101IOT on the J4 socket. Its
supplies come from regulators enabled by pull-ups, RESET is pulled high and
PWDN low, so the module runs whenever the board does. Open claims GPIO46-57
and CPU0 interrupt line 30, puts the sensor clock on GPIO55 (the 40 MHz
crystal divided by 2 to 5), reads the sensor ID `0xDA4A` at I2C address 0x68
on the bus shared with the touch controller, writes Espressif's 1280x720
UYVY register table and starts the sensor streaming. At a 20 MHz sensor
clock the table gives a 38 MHz pixel clock and 10.4 frames a second, with
the LCD_CAM core on the 40 MHz crystal; a 3-minute stream on the board
dropped no frame and kept the lines in place.

The receiver runs from AXI RX0's end-of-frame interrupt (source 48, the
matrix map register at 0xc0). A capture receives one 1,843,200-byte frame
into a 64-byte aligned PSRAM buffer the caller owns through 458 descriptors.
A stream receives pictures, every other line of a frame (1280x360, 921,600
bytes), into the buffer's two halves in turn through a ring of one
descriptor a line; the odd lines land in a spare PSRAM line, since the AXI
DMA does not reach internal SRAM. The interrupt records each whole picture
and calls the stream's notifier; a picture or frame that started inside a
frame is dropped and the receiver re-armed at that frame's end. A capture
asked while streaming starts at the next frame. The descriptors and the
spare line sit in a PSRAM tier arena. Calls are refused outside kernel
context.

Run `camera-test` with `--camera-test --seconds 60`. It checks refusals, six
whole frames while the display scans out with no display underrun, a luma
range of at least 16, a 3-second stream (pictures, halves in turn, the
notifier, no underrun), a streamed picture against the next whole frame's
even lines, a capture taken while streaming, close and reopen, and a
capture after the display closes under the open camera. The runner writes a
160x90 luma thumbnail beside the log as `<log>.1.pgm`.

For a timed run, build `display-test` with `S31_DISPLAY_SOAK_SECONDS=1800`
and run the RAM tool with `--display-test --display-soak-seconds 1800
--seconds 1835`. The runner streams UART output to its log and requires both
host and firmware duration evidence. The firmware repeats full-frame colors
and pad checks, polls touch between flips, and reports progress each minute.
These checks do not establish visible color order, panel image quality,
touch-coordinate alignment or touch latency. They do not qualify true cold
boot or simultaneous audio, SD and radio traffic.

## Pixel Processing Accelerator

`tiku_ppa_arch.c` converts a block of an ARGB8888 picture into a block of an
RGB565 picture through the PPA's scale-rotate-mirror engine at scale 1, fed
by 2D-DMA TX channel 3 and RX channel 2. Each channel keeps its top bits, as
the CPU conversion `((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) &
0x001f)` does. `tiku_s31_ppa_convert()` starts a job and `tiku_s31_ppa_poll()`
reports it; one job runs at a time, from the kernel thread. Pictures lie in
internal SRAM or PSRAM, and an output in PSRAM starts on a 64-byte line.

The same driver provides a 32-bit rectangle fill through the blend engine
and a 32-bit rectangle copy through the scaler at scale one. Both use RX2
and share the conversion job slot. Source and destination strides are in
pixels. Destinations use whole cache lines. A strided operation writes
dirty pixels between rows back before giving the span to DMA. A fill
covering consecutive complete lines discards the old contents. The fill
engine uses TEE master 82. A locked incompatible mode refuses the fill.

The first job brings the 2D-DMA up through `tiku_dma2d_arch.c`, which the
JPEG encoder shares and which runs once: it puts TEE master 81, the 2D-DMA's
master for the PPA, in trusted mode, enables and resets the 2D-DMA's clock,
leaves its memory's power to the PMU and resets its AXI FIFOs. In the mode
the boot leaves master 81, the channels read no descriptor from SRAM or
PSRAM and report descriptor errors. A mode the boot locked is refused. The
job then enables and resets the PPA's clock and leaves its memory to the
PMU. The descriptors are statics in internal SRAM, which the S31 does not
cache.

Before a job, the input block's PSRAM lines are written back and the
output's written back and dropped, in commands of at most 16 KiB with
interrupts masked; after it, the output's lines are dropped again. Neither
picture changes until the poll reports the end. A job ends with the in
channel's end of frame, a descriptor or FIFO fault, the scaler's parameter
error, whose flags `tiku_s31_ppa_errors()` returns, or a timeout of 20 ms and
1 µs for every 8 output bytes.

`tiku_s31_ppa_notify()` sets a function the in channel's interrupt calls
when a job ends with its end of frame or a descriptor error; the next poll
still ends the job. The first call claims CPU0 line 31, the last line the
BLE driver takes, for source 107, the 2D-DMA's RX channel 2 at matrix map
register `0x1AC`; ESP-IDF's `interrupts.h` numbers that source 99. A taken
line leaves jobs to the poll. A scaler parameter error raises no interrupt;
the poll finds it.

The channels move 128-byte bursts. At 320 MHz with 80 MHz PSRAM a full
800×480 frame takes 28 ms on the engine and 46 ms in the CPU loop; starting
the job, the cache commands among it, takes 0.3 ms. Build
the standard image with
`TIKU_APPLICATION_MANIFEST=TikuBench/tests/esp32s31/ppa_app/ppa_app.mk`, install
it with `make flash` and judge its console log with
`TikuBench/tests/esp32s31/ppa_app/check.py`: it compares the engine's output
with the CPU conversion over full frames, odd blocks, single pixels and rows,
an SRAM input and dirty or cached lines, checks the refusals, and times the
interrupt at a full frame's end, 28.5 ms after the start. The host
model is `TikuBench/tests/host/kernel/test_esp32s31_ppa.c`.

## JPEG encoder

`tiku_jpeg_arch.c` encodes a UYVY picture at 4:2:2 into a baseline JFIF
with the standard tables, the P4 port's encoder with the S31's differences:

- The codec's configuration register has no linked-list mode bit, so the
  quantisation FIFO enable, the two table selects and the colour space sit
  one bit lower than on the P4, and the colour space has three bits.
- With `JPEG_PIXEL_REV` clear the codec reads U, Y, V, Y; the manual's
  table lists that order for the bit set.
- The 2D-DMA's transfers for the codec run as TEE master 80, a different
  master from the PPA's 81. Left in the boot's mode, both channels report
  descriptor errors and the codec raises nothing. The first job puts it in
  trusted mode and refuses a locked mode.

Out channel 0, the one that reorders macro blocks, reads the picture in
64 × 8 blocks for 16 × 8 macro blocks; in channel 1 writes the scan into a
1D descriptor after a 640-byte header the CPU writes, whole cache lines.
`tiku_s31_jpeg_encode()` writes the input's and the header's PSRAM lines
back, drops the scan area's and starts the job; `tiku_s31_jpeg_poll()` ends
it with the in channel's end of frame, a full output (`ERR_ROOM`), a codec
or DMA fault, or a timeout of 50 ms and 1 µs for every 4 input bytes. A
1280 × 720 camera frame at quality 80 is about 64 KB and takes 56 ms from
the start to the end, the cache commands on its 1.8 MB included.

The camera test encodes a captured frame and prints it in base64; the
runner checks its markers, frame header and stuffing and saves it beside
the log as `<log>.1.jpg`. The host model is
`TikuBench/tests/host/kernel/test_esp32s31_jpeg.c`.

## Register sources

Register definitions and clock behavior were checked against ESP-IDF
[`4d59230`](https://github.com/espressif/esp-idf/tree/4d59230ddff16327812782151ef0afef202dc6d7):
S31 `hp_sys_clkrst_reg.h`, `interrupt_core0_reg.h`, `gpio_reg.h`,
`io_mux_reg.h`, `uart_reg.h`, `i2c_reg.h`, `timer_group_reg.h`,
`cpu_utility_ll.h`, `systimer_ll.h`, `i2c_ll.h`, `mwdt_ll.h`,
`ahb_dma_reg.h`, `ahb_dma_ll.h`, `axi_dma_reg.h`, `axi_dma_ll.h`,
`lcd_cam_reg.h`, `lcd_ll.h`, `gpio_ll.h`, `usb_serial_jtag_reg.h`, `tee_reg.h` and `hp_mem_apm_reg.h`.
The board wiring is described in the
[Korvo-1 guide](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s31/esp32-s31-korvo-1/user_guide.html).
The S31 radio archives use the same single-float ABI. `phy-test` links the
PHY archive; `flash-wifi-test` and a standard build with
`TIKU_DRV_WIFI_ESP_ENABLE=1` link the Wi-Fi and PHY archives. The other
profiles do not link radio archives. A Wi-Fi build maps vendor radio code from
flash; its idle loop yields to radio workers before sleeping.

Build Wi-Fi into the standard build with `S31_WIFI_COUNTRY=SG`, substituting
the installed country's code
([Standard build](#standard-build), [native radio adapter](../../drivers/wifi/esp/s31/README.md)).
The TikuBench `wifi` suite starts the access point with WPA2 and with SAE and
saves, locks, unlocks and forgets a profile on an installed board. On a board
restored to its factory flash, a `S31_FLASH_LAYOUT=factory` Wi-Fi image runs
under the guarded flash runner's `--firmware-test` option, which exercises
shell scanning, WPA2/SAE AP startup and the AP IP service and restores the
factory application and storage reservation afterward. This smoke test does
not write settings or establish client authentication. Add `--settings-test --runs 2` to save a fixture profile, verify locked reboot and wrong-key
refusal, unlock and forget it. This mode requires erased settings sectors
matching the backup and restores and verifies those sectors afterward.
Credential operations
reserve 0xffe000..0xffffff; preserve those sectors when backing up or replacing
firmware. See the
[native radio adapter](../../drivers/wifi/esp/s31/README.md) for asset
verification, ownership and radio qualification commands.


## Durable storage and desktop services

The standard build, with or without an application, builds for the 16 MiB
TikuOS flash layout, with its
`partition-table.bin`.

| Flash offsets (end excluded) | Use |
| --- | --- |
| `0x000000..0x008000` | Factory bootloader, its header naming 16 MiB |
| `0x008000..0x009000` | Partition table |
| `0x009000..0x00f000` | NVS |
| `0x00f000..0x010000` | PHY data |
| `0x010000..0x400000` | TikuOS application, 4,032 KiB |
| `0x400000..0xff6000` | NVM tier and `/data`, 12,248 KiB |
| `0xff6000..0xffe000` | Two 16 KiB durable-SRAM mirrors |
| `0xffe000..0x1000000` | Encrypted radio profiles |

The default 32 KiB NVM tier puts `/data` at `0x408000`. The flash MMU
maps the region at `0x41000000` and the two mirrors occupy the first
32 KiB of PSRAM. Firmware checks the partition geometry before
mounting storage. Startup also requires 16 MiB of flash. The ROM refuses
addresses past the size the second-stage bootloader recorded from its image
header; where that is smaller (the Function CoreBoard's bootloader records
2 MB), startup raises it to the capacity the chip's JEDEC ID reports, and
refuses storage below 16 MiB.

`S31_FLASH_LAYOUT=factory` builds for the factory partition table, which the
qualification runner requires. Its region starts at `0xe40000`, the mirrors
start at `0xff0000`, and `0x1b8000` bytes of PSRAM shadow both.

`make flash` moves a board to the TikuOS layout (see the standard build
above). To prepare the layout from a complete dump of a Korvo-1 or a Function
CoreBoard-1 with its factory partition table, run:

```sh
python3 tools/esp32s31_layout.py migrate --backup board-flash.bin \
    --app build/esp32s31/main/<board>/main.bin --output tikuos-flash.bin
```

The image preserves the source NVS, PHY data and radio profiles, and its
bootloader with the header naming 16 MiB. A populated TikuOS store is repacked with its files and NVM
tier at the previous tier boundary. The tool replays any validated
pending sector undo in the dump and carries over the current
durable-SRAM mirror. For a populated store it prints the
`layout recover nvm.tier=<bytes> --accept-layout` command to run on
first boot. Reboot after recovery to publish `/data`. Keep the dump
with the board it came from.

PMA entries 1 and 2 guard the durable SRAM span, with 4 KiB-aligned bounds.
`tiku_mpu_unlock_nvm()` opens its write window; relock commits changed state
to the alternate flash mirror and restores read-only access. A store outside
the window faults. The mirror checksum covers generation, length and data;
the commit word is programmed last. The fixed recovery record occupies
4,112 bytes at durable offset 256; ordinary durable objects start at offset
8,192. The linker bounds the complete durable span to 16,368 bytes.

Region writes preserve the old sector before erase and clear its undo
record after verified programming. Boot replays a pending undo before
mounting the store. Flash I/O runs in kernel foreground context. The
cache-disabled routines and staging buffers reside in SRAM. In the
TikuOS layout the polled writer serves metadata from the undo sector
until the rewrite commits. File writes use a free run and publish it
through the directory at commit. The layout service holds unknown
nonblank media.

These commands exercise the TikuOS store:

```text
write /data/hello.txt hello
cat /data/hello.txt
df
basic
10 PRINT 6 * 7
SAVE
BYE
reboot
basic
LOAD
RUN
```

`recv` and `send` transfer binary files using the shell's length and chunk
handshake. `/data/basic` is the BASIC program bridge. The desktop storage
kit mounts the serial namespace and supports file values and BASIC
execution through its existing board backend. The optional window/BASIC
channel is selected with `TIKU_APPL_GUI=1`; it requires the applications
overlay. `S31_GUI_KITS=/path/to/Stomme/kits` selects the shared kit sources
when the overlay's kits have moved to a separate checkout. With the overlay
absent, a build that leaves application flags unset has no application sources.

For service qualification, build the standard image with
`TIKU_SHELL_BASIC_ENABLE=1 S31_FLASH_LAYOUT=factory S31_SERVICES_TEST=1` and
run `tools/esp32s31_flash.py --services-test --runs 2` with the same
port, serial, image, backup, SHA256 and log arguments as flash qualification.
The probe requires a guarded store fault and an unlocked store to complete.
The runner creates a file, saves and runs BASIC, transfers an 8,193-byte
binary file, and verifies them across EN and software resets. Retained SRAM
is checked across software reset within the same linked image; EN restart
and power loss are excluded from its retention contract.

`--desktop-test /path/to/executable` runs an opt-in host test with `-p PORT`
after releasing the serial handle, then reopens it for restoration. It can
be repeated for the desktop's `test_boardbasic` and TikuBench's host-side
`tests/esp32s31/desktop_services.c`, linked against the desktop storage,
device, support and application libraries. A skipped host test fails the run.
Every firmware qualification requires an erased general-storage reservation
matching the backup and restores and verifies it afterward. The runner
records restoration status before and after mutation.


## SD card and media storage

The `sd-test` profile uses SPI2 at 400 kHz from the 40 MHz crystal. Its pins
are GPIO24 SCK, GPIO25 MOSI, GPIO20 MISO and GPIO23 software CS. GPIO21/22
remain inputs with pull-ups; GPIO39 drives the active-low card power enable.
Opening the card claims these pads, cycles card power and sends the initial
clocks before CMD0. The SPI backend refuses an active dedicated SDIO pad
route. Close restores the saved clock and pin configuration and releases
its GPIO claims. Calls require serialized kernel foreground execution.

`tiku_s31_sdcard_open()` accepts 3.3 V SDHC/SDXC cards with CSD version 2.
It checks CMD8, OCR, CID and CSD and enables SPI CRC. Commands carry CRC7;
register and sector payloads require CRC16. Capacity uses a 64-bit sector
count, including cards with 2^32 sectors. `tiku_s31_sdcard_read()` checks the
LBA and copies a 512-byte sector to the caller after CRC validation.
Transfer failures leave caller data intact and require close and reopen.
After identification, `tiku_s31_sdcard_clock()` selects 400 kHz..20 MHz,
rounding down to a supported divider of the crystal clock. Writes require
`tiku_s31_sdcard_write_enable()` to select an extent within the identified
card. Each single-sector write sends CRC16, checks the data-response token,
waits for programming completion and checks both CMD13 status bytes. The
sync operation completes prior programming; no optional card cache is
enabled. An I/O failure freezes transfers until close and reopen. Close
retains ownership when pending programming cannot be quiesced.
Native four-bit SDMMC and its MPLL clock are outside this SPI backend.

`TIKU_S31_SD_ASYNC_ENABLE=1` adds caller-owned open, clock and read operations.
`tiku_s31_sd_open_begin()` claims the card and starts SPI configuration;
`tiku_s31_sd_poll()` advances one phase without a hardware wait or delay.
The two power intervals use elapsed-clock checks. Command responses and data
tokens advance through polled FIFO requests of at most 64 bytes. CRC checks
precede copying a sector to the caller. Successful operations retain the open
card for another operation. Errors close the read-only session; invalid-call
refusals retain ownership. `tiku_s31_sd_cancel()` resets a pending SPI transfer
and releases the pads before releasing borrowed buffers. Synchronous card
operations are refused while an asynchronous operation owns the transport.

`tiku_s31_mfs_async_acquire/read/poll/close` bind that transport to the observed
CID and an explicitly selected block extent. Acquisition verifies card identity
and capacity before selecting the requested clock. Reads accept 1..8 sectors,
retain the session across calls, and never enable a write extent. Caller output
can contain completed sectors if a later sector fails. The caller serializes
the session with filesystem work and supplies its state storage. The existing
queued store and block API remain synchronous; their clients must use a
resumable filesystem operation to benefit from the asynchronous transport.
The feature defaults off. An application manifest can enable it;
host transport fixtures do not establish board timing or service throughput.

`tiku_s31_mfs_async_park()` ends an idle, CID-checked read-only session
without closing the card. The next acquire on the backend reads the CID again
with `tiku_s31_sd_verify_begin()` instead of power-cycling the card; a card
that refuses or fails that read is power-cycled and identified afresh.
`tiku_s31_mfs_async_expire()` closes a session parked for a given number of
`tiku_s31_time()` ticks, and the synchronous acquire and the card mount close
a parked session first. The media card service parks its read sessions when
`TIKU_S31_SD_PARK_MS` is nonzero, and its owner calls
`tiku_media_card_park_expire()` on idle turns; the default, 0, closes the card
after every request.

`TIKU_MEDIA_FS_ENABLE=1` adds the card service to a Korvo-1 standard build;
the build refuses it on the other boards, which have no card slot. An
application that reads the card sets it in its manifest. The S31 block adapter validates CID and the
selected extent each time it acquires the card. Completed sector transfers
feed the watchdog during synchronous media requests; bounded error waits
do not feed it. The shared media service
allocates its two volume bitmaps in PSRAM and mounts the native filesystem
without formatting. In the TikuOS shell:

```text
media mount 20000000
media info
ls /media
cat /media/notes/hello.txt
```

`media mount` defaults to 4 MHz. `media begin`, `append`, `sync`, `finish`,
`release`, `resume` and `rm` use the shared serialized media service.
The VFS view supports listing and reads; mutation uses the media commands
or transfer protocol. Formatting remains an explicit CID/UUID-bound
operation. The media transfer staging arena also uses PSRAM on S31.

`S31_PROFILE=media-test` mounts the existing volume at 20 MHz and reads
complete objects, comparing SHA-256 against their catalog digests. Its
default is read-only. An explicit `S31_MEDIA_TEST_HEADER` can define
`TIKU_S31_MEDIA_TEST_PHASE` as 1 to create a 131,089-byte test object or 2
to verify and delete it after another boot. That header must bind
`TIKU_S31_MEDIA_TEST_CID` to four least-significant-word-first SD register
words; `TIKU_S31_MEDIA_TEST_NAME` selects the test name. Creation refuses
an occupied name. Both write phases audit the other complete files before
and after the operation. Creation exercises synced-prefix release, remount
and resume. The runner requires `--media-test --media-phase 1` or `2` to
match a write image; phase zero is read-only. Captures can use
`--seconds 240` for complete-file audits. The profile uses 128 KiB of low
SRAM and PSRAM buffers; it does not initialize radios.

Computer transfers use the UART bridge identity:

```sh
python3 tools/tiku_media_transfer.py --serial /dev/ttyUSB0 \
    --bridge-serial BRIDGE_SERIAL ls
```

Replace `BRIDGE_SERIAL` with the CP2102N serial from host enumeration.
The tool opens at 115200 baud with DTR and RTS asserted together and checks
port ownership. This avoids a sequential deassertion pulse on the board reset circuit.
The bridge transport uses 256-byte payloads to bound escaped UART frames. Mount from the TikuOS shell first, then close that terminal.
`put` and `get` share the protocol documented in
[computer transfers](../../services/storage/media-transfer.md).
`TIKU_KITS_NET_TCP_ENABLE=1` adds TCP with receive and retransmission buffers
in SRAM. Media staging remains in PSRAM. Filesystem, network and radio-control
foreground code executes from flash to leave SRAM for the shared radio heap.
After Wi-Fi association and DHCP, provision a listener from the computer:

```sh
python3 tools/tiku_media_transfer.py --serial /dev/ttyUSB0 \
    --bridge-serial BRIDGE_SERIAL --key-file media.key serve --port 7331
python3 tools/tiku_media_transfer.py --tcp BOARD_IP:7331 \
    --key-file media.key put recording.opus audio/recording.opus
python3 tools/tiku_media_transfer.py --tcp BOARD_IP:7331 \
    --key-file media.key get audio/recording.opus downloaded.opus
```

Replace `BOARD_IP` with the address reported by `ip` in the TikuOS shell.
`media off` stops the listener. The access key and files travel over plain
TCP; use a secured, trusted Wi-Fi network. Listener keys reside in RAM and
must be provisioned again after reboot.

Run the RAM tool with `--sd-test --seconds 8`. Success requires card
identification, partition/filesystem probing through `tiku_media_probe()`
and reads of the first and last sectors. The SPI checks hold card CS high
while routing MISO to the MOSI pad, exercise 1..257-byte transfers and
require timeout recovery and worker-context refusal.

`--allow-no-card-response` accepts a diagnostic run that passes SPI checks
but receives no CMD0 response. Its journal records `card_qualified: false`.
This result does not establish that the slot is empty or qualify card reads.
The default runner rejects it. The controller waits and card polling loops
have time and iteration bounds.


## Stereo audio

`tiku_audio_arch` uses I2S0 and AHB DMA pair one with eight private 1,024-byte
SRAM blocks per direction. It supports interleaved left/right signed PCM16
at 16 kHz. GPIO3 is BCLK, GPIO4 is WS, GPIO5 is codec input, GPIO6 is codec
output and GPIO7 enables the amplifier. The 40 MHz crystal and fractional
divider generate 512 kHz BCLK; the board has no MCLK wire. The backend enables
trusted DMA bus master 33 for the I2S request. Memory copies retain pair zero.

Open claims the pads, keeps the amplifier off and runs clocks. The caller
then opens `drivers/audio/es8389`, starts the audio rings and drains available
blocks through `tiku_s31_audio_poll()`. Each successful poll returns 256 stereo
frames and a sequence number. It copies caller playback into the released TX
block, eight blocks ahead of that capture sequence; NULL playback queues
silence. DMA never references caller buffers. Drain ready blocks before
yielding, keep pauses below 100 ms and sustain one poll per 16 ms.

Descriptor ownership prevents reuse of a block held by DMA. DMA errors,
I2S hangs, descriptor mismatches and a 200 ms progress timeout stop the
stream, disable the amplifier and latch failure. Close/reopen is required.
Status includes delivered blocks, RX/TX fault counts, timeout count and a
16 MHz start timestamp. Calls require serialized kernel foreground context;
workers and interrupt handlers are refused. Shutdown closes the codec while
clocks run, then closes the audio backend. DMA must park before buffers can
be reused; inability to stop it halts the CPU.

Build `audio-test` and run the RAM tool with `--audio-test --seconds 95`.
The profile checks changing loopback patterns across ring generations,
worker/interrupt refusals, queue exhaustion and reopen. It discards codec
startup transients, records 60 seconds of stereo PCM into a 3,840,000-byte
PSRAM allocation and compares the input hash with a reread hash. It exports
a one-second excerpt after stopping capture. The host checks the excerpt
checksum and writes a 16 kHz stereo WAV beside the log. Audio runs accept
80..120 seconds of capture time and one run per log.

The profile requires the optional ES8389 driver repository. It provides no
SD recording, compression, shell recording command or normal UI integration.
Its GPIO amplifier test does not establish acoustic playback, and digital
loopback does not establish microphone position or analog fidelity.

### The microphone service

`S31_MIC=1` in an application profile adds this backend, the ES8389
driver and `services/audio`'s microphone service, which publishes
`/dev/mic` and `/sys/audio/mic` (`services/audio/AGENTS.md`).
`tiku_mic_s31.c` opens I2S0 and the codec, starts the rings with silence
on the output and the amplifier off, sets both microphone inputs' PGA to
`/sys/audio/mic/gain` (30 dB at boot; the codec opens at 0 dB, where a
quiet room reads one or two counts), and averages each stereo frame into
one mono sample. Writing `1` to `/sys/audio/mic/enable` claims GPIO3..7
and the codec until `0` is written; the codec shares I2C0 with touch and
the camera. The selection requires the optional ES8389 driver checkout.

## Independent AP client qualification

The flash runner's `--ap-peer-test --runs 1 --peer-interface IFACE` uses
NetworkManager on Linux to associate a host Wi-Fi adapter with the S31's
WPA2 AP, then its SAE AP with required PMF. Each phase requires a DHCP
lease and eight ICMP replies from 192.168.4.1. The fixture profiles are
transient and have autoconnect and default routes disabled. The radio must
report the expected AP security and IPv4 service before host association.

Use a spare disconnected Wi-Fi adapter when available. Using a connected
adapter requires `--allow-uplink-interruption`; that adapter temporarily
leaves its current network. The runner saves its connection UUID and
restores and verifies it after each phase, including association, DHCP or
ICMP failure. A separate process restores the connection on parent exit
or after a 120-second deadline. Successful restoration removes the fixture
profiles. The test journal records the peer results and host restoration
alongside the board flash restoration. A failed host restoration retains
the transient profile for diagnosis.

The client requires SAE with PMF on the WPA3 leg. Successful association
and traffic test that admission policy; the fixture does not capture
management frames or qualify every PMF exchange and attack scenario.

## Optional native BLE

A Wi-Fi standard build accepts `TIKU_DRV_BLE_ESP_ENABLE=1` with the pinned
external SDK and Bluetooth controller assets described in the
[radio adapter contract](../../drivers/wifi/esp/s31/README.md#ble-controller-and-host).
This enables the `bt` shell commands, central/peripheral GATT access,
1M/2M/Coded PHYs and LE Secure Connections. The default build gives the PHY
to one radio at a time; `wifi off` releases it for `bt on`, and `bt off`
releases it for Wi-Fi. Add `S31_RADIO_COEX=1` to share an 88 KiB SRAM radio
heap and the SDK coexistence arbiter. Each radio retains ownership through
shutdown; the final owner restores shared clocks and DMA permissions.
The controller archives are supplied separately.

Software ECDH services native controller workers during scalar multiplication
to maintain connections with short supervision timeouts. The host enables
Encryption Key Refresh Complete events so a refreshed link releases its
pairing state before another peer starts pairing. Hardware entropy health
faults remain latched until reset. Hardware error code 5 has been observed
both during BLE operation and with the radios inactive. It also reproduces
under ESP-IDF with its matching bootloader, without TikuOS or radio traffic.
The cause remains under investigation in
[issue 79](https://github.com/tikuos/tikuOS/issues/79).
See the radio adapter contract for the per-mode qualification limits.

## Local application manifest

The standard build takes an application kept outside this tree:
`TIKU_APPLICATION_MANIFEST` names its make fragment, which the Makefile reads
before the platform blocks, so the manifest's own settings (`TIKU_POSIX_ENABLE`,
`TIKU_MEDIA_FS_ENABLE`, `S31_MIC`, `TIKU_TIER_SRAM_MIN`) apply as if given on
the command line. The manifest sets `APPL_SRCS` and `APPL_CFLAGS`;
`APPL_LINKER` replaces `radio_flash.ld`, `APPL_EXTRA_OBJS` adds objects built
by the manifest's own rules, `APPL_LINK_DEPS` link prerequisites and
`APPL_CHECK_ELF` a command run on the linked ELF. `APPL_CFLAGS` defines
`TIKU_APPLICATION_HEADER`, the header that declares `tiku_application_start()`
and `tiku_application_vfs_get()`, and `TIKU_APPLICATION_PROJECT`, the project
name in the image descriptor, which `make flash` then installs in place of
`tikuos`. With an application the image may claim 48 GPIO pads, the compiler
writes stack-usage files, and PSRAM runs at 80 or 200 MHz, 200 unless
`S31_PSRAM_MHZ` says otherwise. `S31_UI_LTO` is refused without an application
and read by the manifest. `S31_PROFILE=s31-local` and `s31-connected`, and
`S31_APPLICATION_MANIFEST`, are refused with the standard-build command.

`main.c` starts the application after the drivers, so with Wi-Fi the radio
driver is initialised first; the radio stays off until a command or the
application turns it on. The build selects no LCD or touch driver of its own;
the manifest adds the drivers its application uses. The TikuBench applications
in `TikuBench/tests/esp32s31/` (`posix_app`, `ppa_app`, `posix_media`) are
built this way. On the Function CoreBoard `posix_app` passes its `check.py`
against the boot before it, and `ppa_app` passes 39 of 39 checks, also beside
Wi-Fi, whose access point then serves 192.168.4.1.

A manifest may place zero-initialized statics in a section ending at the top
of PSRAM and define `__tiku_s31_psram_statics_start` at its start; the PSRAM
tier is then attached below that address.
An explicitly selected missing manifest fails configuration.


## Polled region writes

`TIKU_S31_STORAGE_ASYNC_ENABLE=1` adds the caller-owned operations in
`tiku_storage_async.h`. The default is zero. Begin accepts a mapped region
view and immutable input, requires an established durable mirror and reserves
region writes and mirror flushes. Calls run in the serialized kernel owner.
Pending operations retain their context and input until poll reports terminal
completion; a caller cancellation must drain accepted work.

The writer advances undo copying and CRC work in 256-byte pieces, programs
at most 64 bytes within a page, verifies the program on a later poll and
commits the mirror magic after its body. Region shadow publication follows
the durable mirror that clears the undo record. Boot uses the existing mirror
selection and undo replay. A backend failure latches storage unavailable until
boot recovery. The durable layout is unchanged.

The radio flash linker exports `__tiku_s31_irom_start` and
`__tiku_s31_irom_end` around the linked code segment. The driver option
`TIKU_S31_RADIO_IMAGE_BOUNDS_ENABLE` checks station code against that mapped
segment; it is disabled by default.

The flash implementation checks JEDEC ID `46 40 18` and the SFDP basic-parameter
suspend profile. SPI1 programs and erases with automatic suspension for SPI0
cached reads. Automatic resume is disabled; the storage owner resumes a suspended
operation on its next poll. It uses a command clock of at most 20 MHz, saves the
controller configuration and restores it after retirement. Admission limits
the SFDP program/erase resume intervals to 64/512 us and suspend latency to
50 us. At 20 MHz the controller waits 64 us after program resume, 512 us after
erase resume and 51.2 us after suspend; slower clocks lengthen these delays. A
cached read waits for the suspend, which the resume interval may hold off,
up to 562 us; the core's instruction- and data-bus timeouts of 65,535 cycles
are shorter above 116 MHz, so they are off while an operation owns the
controller and restored when it retires. In a two-core image each slice holds
CPU1 (`tiku_cpu_cores_pause()`) while it reads and writes the controller's
registers and sends its commands; between slices CPU1 runs, and its cached
reads suspend the operation as CPU0's do.
Short command and
progress deadlines halt on failure. A progress deadline is 100 ms for a
program and 5 s for an erase and counts at most 1 ms of the time between two
polls of the operation, so the time the storage owner spends elsewhere is not
counted against the flash. Cached reads must stay outside the region
being programmed or erased; DMA reads from flash during these operations are
not part of this contract. Product code, constants and transaction state may
remain in mapped memory. The synchronous storage busy check remains resident. Both general-storage and
encrypted Wi-Fi-settings ROM access refuse a pending automatic operation before
changing caches.

Program/erase submissions charge the NVM operation counters once. Their busy
time sample covers submission, excluding pending wall time and cache arbitration.
Target timing, concurrent service behavior and physical flash interruption
require qualification on the selected image and board.

## Entropy-source diagnostic

The `trng-test` profile runs the native LP entropy driver in SRAM without
initializing Wi-Fi, BLE, PSRAM or flash storage. It checks source health
once per second and reports the control registers, hardware error flags,
elapsed seconds and successful read count. It does not print random data.
`S31_TRNG_SOAK_SECONDS` accepts 1..3600 seconds and defaults to 600.
`S31_TRNG_READ_BYTES` accepts 0..4096 bytes per second and defaults to zero:
after the driver's startup checks, zero monitors status without reading
random data. A nonzero value exercises the read path as well.

```sh
make ram-load MCU=esp32s31 S31_PROFILE=trng-test \
    S31_TRNG_SOAK_SECONDS=600 S31_TRNG_READ_BYTES=0 \
    CROSS_COMPILE=/path/to/toolchain/bin/riscv32-esp-elf- \
    PYTHON=/path/to/venv/bin/python \
    PORT=/dev/serial/by-id/your-korvo-uart S31_SERIAL=your-uart-serial \
    LOG=/path/to/trng-soak.log
```

The runner checks the board identity and port ownership, loads SRAM, and
requires healthy final registers, complete counts and independent host
timing for a pass. A source fault ends the run with a failure. The runner
resets the board afterward and captures its installed firmware's boot.
It does not write flash. A passing soak covers its duration and read load;
it does not establish entropy quality or resolve an intermittent fault.
