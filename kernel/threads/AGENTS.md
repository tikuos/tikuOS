# kernel/threads/

Preemptive worker threads beside the cooperative kernel (thread 0).
`tiku_thread.h/.c` hold the workers, their switch, waits, kernel calls,
budgets, the worker lock and the cores; `tiku_thread_cortexm.inl` is the
Cortex-M switch backend, and each RISC-V port has its own
(`arch/<port>/tiku_thread_arch.c`; the S31's is in
`arch/esp32s31/tiku_runtime_arch.c`). `tiku_thread_online.c` keeps the online
core count across boots. Builds with `TIKU_THREADS_ENABLE=1`; not on MSP430
or STM32N6.

## The worker contract

A worker may compute, post events and poll processes, wait and wake on wait
queues (`tiku_thread_wait()`, `tiku_thread_wake_one()`, `_all()`), take the
worker lock (`tiku_thread_lock()`), yield, exit, read the clock and call
`tiku_thread_call()`. Everything else, a driver call or a VFS operation
included, goes through `tiku_thread_call()`, which runs the function on the
kernel thread while the worker waits. Drivers refuse worker context through
`tiku_thread_in_kernel()`, which is true only on core 0 outside a worker.
`compat/posix` routes its VFS and store calls this way.

Kit code a worker runs that reaches hardware through the HAL holds the lock
between the cores around it: the P4's SHA and AES engines
(`arch/esp32p4/tiku_crypto_arch.c`) and SAR random source
(`arch/esp32p4/tiku_trng_arch.c`). Kernel code with static scratch that
workers call holds a worker lock of its own, as `kernel/crypto` does for
public-key operations.

## Floating-point and vector state on Cortex-M

A worker has floating-point state from its first floating-point or vector
instruction until it ends. The compute service has them, and on the Apollo510
so do ChaCha20 above 64 bytes, Poly1305 and a CRC-32 from 48 bytes. A switch
then saves 51 words (204 bytes) on its stack, against 17 words (68 bytes)
without that state; leave the difference in the worker's stack size. An
interrupt puts 26 words on the stack of a context that has the state and 8 on
one that has not.

The switch branches around the instructions that save and restore S16 to S31.
On the Apollo510 one that is only made conditional wakes the resting vector
unit, for 1.3 µs, even when its condition fails. Cycles there from
`tiku_thread_yield()` to the return of the next worker's:

| Workers with the state | 96 MHz | 250 MHz | Vector unit kept on |
|---|---|---|---|
| none | 340 | 340 | 340 |
| one of the two | 490 | 672 | 357 |
| both | 640 | 1,004 | 379 |

An interrupt whose handler leaves the unit alone takes 47 cycles from its
trigger to its return, over a context with the state or without: the state is
saved at the handler's first such instruction. With one vector instruction in
the handler it takes 188 cycles at 96 MHz and 370 at 250 MHz, 55 with the unit
on, and 25 more over a context with the state.

## Cores

`TIKU_THREADS_MAX` (`tiku_thread.h`) bounds concurrent worker slots (4 by
default, 1 to 31; wait-queue masks widen from `uint8_t` to `uint32_t` above 7).
The ESP32-S31 dual-core standard build and the ESP32-P4X `p4x-psram` dual-core
build default `TIKU_THREADS_MAX` to 16 so applications and background job pools
can keep more than four workers on CPU1 while CPU0 stays for cooperative
processes.

`TIKU_CPU_CORES` (`hal/tiku_cpu_cores.h`) counts the identical main cores a
build gives to workers: 1 unless a port sets 2. The P4 firmware, the P4X
`p4x-psram` build and the S31 standard build default to 2; their RAM kernel
tests take `TIKU_CPU_CORES=2` explicitly. With 1 no multi-core code is built
and the images are byte-identical to a build that never had it. On the P4,
CPU1 arms the locked PMP NULL guard (`tiku_p4_mpu_core_init()`) and mirrors
CPU0's durable-SRAM PMA entries only when CPU0 has armed the MPU. On the S31,
CPU1 mirrors CPU0's PSRAM PMA entry 0 (`tiku_s31_psram_core_init()`) and
durable-SRAM read-only PMA entries 1 and 2 (`tiku_s31_mpu_core_init()`) before
taking workers, so PSRAM stacks and buffers are writable on CPU1 while durable
SRAM stays read-only there.

- Core 0 runs the kernel thread, every interrupt and the pinned workers. An
  additional core runs free workers only and takes no peripheral interrupt.
- A worker is free unless `tiku_thread_pin_kernel()` pins it before it
  starts. While an additional core is online, core 0 runs only pinned
  workers; with core 0 alone online, every worker runs on it. A worker
  changes core only while off the CPU. The radio library's tasks
  (`drivers/wifi/esp/esp_osi.c`) and the Wi-Fi key worker are pinned.
- Additional cores start at the first `tiku_thread_start()`, to the count
  `tiku_thread_cores_set_online()` set before it (all cores by default, or
  the count `tiku_thread_online_boot()` restored).
- A worker that exits on an additional core stays `RUNNING` until the core's
  first switch on another stack makes it `DONE`, polls its waiter and signals
  core 0: a port's switch may run on the stack of the worker it takes off
  (the S31's does), and `DONE` lets core 0 reuse that stack.
- Core 0's tick signals an additional core that runs a worker: that switch
  charges its cycles, enforces budgets and rotates its workers. A wake of a
  worker signals an idle core that can take it; a kernel wake from an
  additional core signals core 0.

## The lock between the cores

On a multi-core build `tiku_atomic_enter()` masks the calling core's
interrupts and takes one lock (`hal/tiku_cpu_cores.c`); each core keeps its
own nesting count and saved state. Code correct because "nothing else runs
inside an atomic section" stays correct. An interrupt handler reaches state a
worker shares through calls that enter an atomic section. A raw interrupt
mask covers the calling core only, so state a free worker reaches takes the
lock instead: the P4 and S31 timer snapshots and wall-clock pairs do.

`tiku_atomic_idle()` gives the lock up around an idle wait and runs the hook
outside the section, so a section the hook opens takes the lock. The
scheduler's idle, `tiku_thread_join()` and the kernel's waits idle this way.

## Pausing the other cores

`tiku_cpu_cores_pause()` and `tiku_cpu_cores_resume()`, on core 0, hold
every other running core still for work that needs the chip to itself.
Pauses nest. A held core waits with interrupts masked in internal-RAM code at
the top of its switch or while it waits for the lock, so a pause works with
core 0 inside an atomic section. The ports pause around:

- P4: the MSPI flash session (`tiku_p4_mspi_flash_begin()`/`_end()`), memory
  map changes, clock switches (with the PSRAM timing that follows them), light
  sleep and deep sleep;
- S31: storage and settings flash access (their cache-suspend brackets), each
  slice of a polled flash operation (`tiku_s31_storage_slice()`) and
  `tiku_s31_clock_set()`.

P4 light idle stays in WFI while `tiku_thread_core_busy(1)`: a worker runs or
is ready for CPU1. A new path that writes flash, changes a cache, a memory map
or a clock, or sleeps, pauses first.

A fault on core 0 stalls the other core in hardware; a fault on an
additional core asks core 0 to halt at its next switch, since a hardware
stall of core 0 outlasts the reset a USB host gives the P4. The P4's fault
record names the hart.

## Settings and introspection

- `/sys/cpu/cores`: the cores built in. `/sys/cpu/online`: the count chosen
  for workers; writing 1 or 2 applies it (`tiku_thread_online_save()`) and
  keeps it for the next boot in a persist cell.
- `/sys/cpu/core1/state` (`off`, `idle`, `run`) and `/sys/cpu/core1/cycles`
  (cycles spent on workers).
- `/proc/threads`: `<slot> <state> <cycles> <switches>`, and with more than
  one core the core running the worker or `-`.
- `tiku_thread_sample()` returns 0 for a free worker another core may take.

## Adding a multi-core port

Implement the eight `tiku_cpu_core_` calls `hal/tiku_cpu_cores.h` declares
(id, signal, start, stop, quiet, interrupt save and restore, fatal), give
each core its own trap state, C-library state and in-trap flag, build
`hal/tiku_cpu_cores.c`, pause around the exclusive operations, and keep the
one-core images byte-identical.

## Proof

- Host (`TikuBench/tests/host/kernel`): `test_thread_model` and
  `test_thread_model_2core` (the scheduler's properties), `test_thread_cores`
  (two cores as two host threads under ThreadSanitizer: posts, calls, wait
  queues, the worker lock, budgets, online changes, stacks reused after an
  exit, pauses and idle hooks),
  `test_sched_model_threads`; and `test_thread_switch_fp`
  (`TikuBench/tests/host/python`): the Cortex-M switch issues no
  floating-point instruction for a worker without that state.
- Boards, from RAM: the P4 and S31 kernel tests with `TIKU_CPU_CORES=2`
  (`tools/esp32p4_ram.py --kernel-test [--fault-check]`,
  `tools/esp32s31_ram.py --kernel-test`).
- Boards, TikuBench: `threads-c`, `threads-cores` (CPU1 workers through
  online changes, durable flushes and clock changes or light sleeps) and
  `threads-bench` (one core against two).
