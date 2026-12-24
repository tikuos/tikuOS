# services/console/

The console line (the UART, the USB CDC port on a native-USB build, or
SEGGER RTT over the debugger on a Nordic `TIKU_CONSOLE=rtt` build) carries
the shell's text and, between `0xC0` delimiters, SLIP-escaped frames whose
first byte names a channel.  `tiku_console.c` is the one
decoder and encoder: it un-escapes a frame once and hands it whole to the
channel registered for its first byte; bytes outside a frame are text.
Nothing here includes a kit header: a registrant brings its handler and
its own reassembly buffer.

- The SLIP command registers `(0x40, 0xF0, keep first byte)` with an MTU
  buffer while `slip` is on and hands frames to
  `tiku_kits_net_ipv4_input()`.
- The applications overlay registers `(0xF1, 0xFF, strip)` from
  `tiku_draw_init()`, called after a successful assembly by
  `tiku_boot_vfs_init()` (its one mainline hook, behind `TIKU_APPL_GUI`).

The shell reads keystrokes through `tiku_console_getc()`, which dispatches
every frame met on the way; a telnet client's bytes bypass it.
`tiku_console_inject()` feeds text ahead of the wire (the link-carried
shell uses it).

## Autonomous pumping

A build with `TIKU_SHELL_ENABLE=0` or `TIKU_IPC_CONSOLE_ENABLE=1` runs a `Console` process of the
console's own that calls `tiku_console_pump()` every
`TIKU_CONSOLE_POLL_TICKS` while a channel or a text sink is registered: the
first registrant starts it, the last removal ends it, so an image that
registers nothing runs no process and arms no timer
(`tiku_console_pumping()` reports it). With a shell and the IPC console
carrier, the process services frames during a shell-owned nested wait.
Physical text is buffered in the injection ring with its physical origin;
GUI-injected text retains its separate origin. A full text ring stops the
pump until the shell consumes bytes.

On a port whose UART driver reports received bytes
(`TIKU_UART_HAS_RX_HOOK`: MSP430, and the nRF54L's UARTE), the driver polls
the `Console` process from an interrupt, so a frame is served when it
arrives and the timer is the fallback.  The nRF54L's driver reports a byte
queued into an empty ring.  The MSP430's, whose ring a DMA channel fills,
reports once a burst's last byte is in the ring, and at each start bit
while the ring is half full.  The process sets the hook when it starts and
clears it when it ends.  On the boot UART the fallback runs every
`TIKU_CONSOLE_IDLE_TICKS` (1 s); a wire a test installs reports nothing and
is drained every `TIKU_CONSOLE_POLL_TICKS`.

## Waking the reader

`tiku_console_wake_on_text()` names a process to poll when text arrives for
`tiku_console_getc()`: text the pump queues, text `tiku_console_inject()`
adds and, in a shell build without the `Console` process, each report of the
UART's hook.  `tiku_console_text_wakes()` says whether the wire reports its
text and no channel's frames wait for the reader's drain (a shell build
without the `Console` process), so the reader can stop polling the wire;
`tiku_console_rx_possible()` is
0 on an RTT console while no debugger is attached (`DHCSR.C_DEBUGEN`, set by
a J-Link when it attaches), since only a debugger writes RTT's input.

## Decoder rules that must not change

- An END is a delimiter, never a toggle.
- The byte after an END selects the channel or is text; a stray or doubled
  END costs only itself.
- A frame open longer than `TIKU_CONSOLE_FRAME_TTL` (30 s; TLS pauses the
  pump for seconds mid-frame) is abandoned.
- A frame that outgrows its buffer is dropped whole.
- When the boot UART's driver reports lost bytes (`TIKU_UART_HAS_RX_DROPS`
  and `tiku_uart_rx_drops()`; the MSP430 UART has them), the open frame is
  dropped and the bytes that follow are discarded, not read as text, up to
  the next END or until the line has been quiet for
  `TIKU_CONSOLE_CUT_QUIET` (an eighth of a second).  They are the rest of a
  frame, and a frame's bytes typed into a shell include Ctrl+C.
- A shell whose console line carries a peer's frames
  (`TIKU_PEER_ON_CONSOLE`) keeps its scheduled jobs and rules at Ctrl+C,
  which a damaged frame the driver did not report can still deliver; the
  line is dropped as elsewhere, and `jobs del all` deletes the jobs.

The `console` shell command prints the channel table and the stray,
oversize, phantom and cut counters; `console echo on` arms a loopback link on
`0xF2` for host suites.

## Proof

On-target `console` test category (`TikuBench/tests/kernel/console/`,
over a RAM wire); host suites `console` (text and frames interleaved on one
line) and `console-noshell` (a shell-less drawing-demo image over the port).
