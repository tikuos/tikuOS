# kernel/compute/

The compute service: signed dot products, saturating vector addition and
signed matrix-vector multiplication. Kernel and library callers use the
same contracts. The implementation requires standard C headers and has no
dependency on TikuKits or TikuOS initialization.

## Layout

```
tiku_compute.h           status types, the provider, the mode, call counts
tiku_compute_dot.h       int8 and int16 dot products
tiku_compute_vector.h    saturating int32 addition
tiku_compute_matrix.h    int8 matrix times vector
tiku_compute.c           the calls: argument checks, then the provider
tiku_compute_ref.c       reference C for every operation
tiku_compute_internal.h  what a provider implements; programs do not include it
sources.mk               the source list, for firmware and host builds
arch/common/compute/     the Helium provider, for Cortex-M55 and Cortex-M85
arch/esp32p4/compute/    the ESP32-P4 provider
```

## Build and provider

`TIKU_COMPUTE_ENABLE=1` includes the sources listed in `sources.mk`. It is
the default on the Apollo510, Apollo510B, STM32N6 and RA8P1. `MINIMAL=1`
excludes compute sources. The linker removes unreferenced functions. Host
builds can compile `tiku_compute.c` and `tiku_compute_ref.c` with a C11
compiler. `TIKU_KIT_ML_DENSE_ENABLE=1` includes the sources on a board
where the service is off, without `/sys/compute`.

The build picks the provider; no option names one. Every build has
reference C beside it, and a run-time mode chooses between the two. A
vector provider can execute scalar tails or fallbacks.

| Provider | Built when |
|---|---|
| MVE (Helium) | The compiler's target has integer MVE (`__ARM_FEATURE_MVE`), as on Cortex-M55 and Cortex-M85. Uses Arm intrinsics. |
| P4 | `TIKU_COMPUTE_P4_REV=1` on the ESP32-P4 firmware platform. Uses v1.x PIE instruction encodings. |
| Reference | Neither of the above. Standard integer C arithmetic. |

An MVE instruction faults until CPACR grants access to CP10 and CP11, so
the start-up code of each port with MVE grants it.

The P4 provider checks the complete operands against the PIE-accessible
0x40000000–0x4fffffff window. Operands outside it, including LP SRAM,
and calls with PIE disabled use reference arithmetic. Unaligned operands
are copied elementwise into aligned stack buffers before vector work;
this reads no surrounding bytes. Dot staging uses 256 bytes for int8
and 512 bytes for int16, plus the compiler's frame. Aligned operands go
directly to PIE. Int16 reductions use at most 504 products per 40-bit
accumulator; int8 reductions use at most 33,554,416. The entry vector
state is restored unless it was already dirty.

MVE int8 reductions use at most 131,056 products per int32 accumulator
and combine chunks in int64. Int16 reductions accumulate in int64.
Both accelerated providers handle incomplete vectors with scalar code.
No hardware-loop instruction encoding is added by the P4 provider.

## Mode and counts

| Node | Call | Holds |
|---|---|---|
| `/sys/compute/provider` | `tiku_compute_provider_name()` | what `auto` uses: `helium`, `pie` or `reference` |
| `/sys/compute/mode` | `tiku_compute_mode()`, `tiku_compute_mode_set()` | `auto`, or `reference` to leave the vector provider out; `auto` after boot |
| `/sys/compute/ops` | `tiku_compute_stats()` | calls that did arithmetic since boot, by the provider that ran |
| `/sys/cpu/vector` | | on a Cortex-M33, M55 or M85, what the chip's MVFR1 register reports: `none`, `helium int` or `helium int float` |

`write /sys/compute/mode reference` compares both providers in one image.
The mode is read once a call: a matrix call finishes on the provider it
started with. Rejected calls, and matrix calls without rows or columns, are
not counted.
`tiku_compute_provider(op)` reports the provider that runs an operation in
the present mode, and `TIKU_COMPUTE_PROVIDER_UNKNOWN` for an unknown
operation. The counts are atomic additions, from threads and interrupts.

## Numerical contract

| Operation | Result |
|---|---|
| `tiku_compute_dot_s8` | Exact sum of signed int8 products in int64 storage. |
| `tiku_compute_dot_s16` | Exact sum of signed int16 products in int64 storage. |
| `tiku_compute_add_s32` | Elementwise addition clamped to `INT32_MIN` through `INT32_MAX`. |
| `tiku_compute_matvec_s8` | An int64 result for each signed int8 row dot product. |

Lengths and dimensions are `uint32_t`. Even `UINT32_MAX` products of
`INT16_MIN` squared fit in int64; the public span checks further restrict
the usable length to the target's address space. Matrix row stride counts
int8 elements. It must be at least the column count for nonempty work.
Row padding contributes to the input span but is not read by arithmetic.
The last row needs its column elements, without trailing padding.

## Buffers and errors

Callers provide live readable input buffers and writable output buffers
of the declared extent. Types require natural C alignment, without a
vector alignment requirement. The implementation checks null pointers,
alignment, byte counts against `SIZE_MAX`, and address extents against
`UINTPTR_MAX` before accessing operands. It does not inspect allocation
ownership or memory permissions. The exclusive end address must be
representable. Inputs and outputs must be ordinary memory, not volatile
device registers.

Dot-result storage and matrix output are disjoint from input spans.
Matrix overlap checks include row padding. Vector addition permits output
to equal an input exactly, and rejects partial output/input overlap.
Inputs may overlap one another. The provider does not read outside the
specified element spans.

Zero-length dots require valid result storage and write zero; their input
pointers may be null. Zero-length addition accesses no buffers. A matrix
with zero rows accesses nothing and ignores the other arguments. With
nonzero rows and zero columns, it validates output and fills it with
zeros, ignoring input pointers and stride.

Calls return `TIKU_COMPUTE_OK`, `TIKU_COMPUTE_ERR_PARAM` for null pointers,
alignment or stride, `TIKU_COMPUTE_ERR_RANGE` for unrepresentable extents,
or `TIKU_COMPUTE_ERR_OVERLAP` for prohibited output aliasing. Errors leave
output unchanged. When several arguments are invalid, the validation
order determines the reported error.

## Execution and ownership

Calls are synchronous and reentrant for callers with independent outputs.
They allocate no heap memory and require no caller scratch. They retain
no pointers. Task and worker contexts rely on the port's processor-state
preservation. Callers synchronize buffers shared with a writer. P4 tests
exercise shared calls in the foreground, two yielding workers and a 1 kHz
timer interrupt. P4 traps do not nest. The Apollo510 `compute-mve` test
keeps Q4–Q7 live across worker yields and checks Q0–Q7 and P0 across an
SVC nested inside the timer callback. The foreground, workers and both
exception levels call the shared API.

`TIKU_COMPUTE_TRACE=1` includes per-operation vector and scalar element
counters. These counters are test instrumentation with mutable global
state: callers must serialize traced calls and counter access. Disable
counting with `tiku_compute_trace_enable(0)` before concurrent tests.
Production builds default to tracing disabled; the mode and the call
counts are their mutable globals. Counters measure executed element paths,
not elapsed time.

Public headers and reference sources include standard C and compute
headers. Architecture providers may use port headers; the shared layer
does not include architecture headers. Compute implementations cannot
depend on optional services, TikuKits or neural-network vendor libraries.
`tools/check_kernel_dependencies.py` checks includes and known symbol
prefixes in the compute directories.

## Host checks

```bash
make -C TikuBench/tests/host/nonkernel compute dense compute-contract
make -C TikuBench/tests/host/nonkernel BUILD=build/compute-asan \
    EXTRA_CFLAGS='-fsanitize=address -fno-omit-frame-pointer' compute
make -C TikuBench/tests/host/nonkernel BUILD=build/compute-ubsan \
    EXTRA_CFLAGS='-fsanitize=undefined -fno-sanitize-recover=all' compute
```

The contract tests copy the compute sources into a directory without
TikuKits or kernel headers. Closed-form expectations and Python integer
sums check numerical results. Mutated providers exercise the tests for
tails, result width, saturation, stride and overlap errors.

Host PIE and MVE instruction models exercise the production provider
control flow. They do not execute the target instructions. TikuBench's
`compute-p4`, `compute-mve`, `ml-dense` and `ml-chain` categories provide
board tests. The P4 compute, dense and model categories pass on the
FireBeetle 2. `compute-mve` passes on the Apollo510 of the
TikuComputer-Apollo, and `ml-dense`, `ml-chain` and `ml-cnn` pass there
with the MVE and the reference provider. The MVE provider has not run on
the STM32N657 or the RA8P1.

At 360 MHz, a batch of 64 aligned SRAM int16 reductions of 4,096 elements
averaged 10.4 µs per shared PIE call and 159.4 µs per raw C reference call.
An offset of one int16 increased the shared call to 129.6 µs because of
staging. These timings include scalar tails and shared-wrapper checks where
applicable, with counter updates disabled. They are workload measurements,
not a guarantee for other lengths, alignments or memory locations.

On the Apollo510 at 96 MHz, an int8 reduction of 16,384 SRAM elements
took 79.5 µs through the shared MVE call and 1,198 µs through the shared
reference call. A 64-row matrix of 256 columns took 235 µs and 1,217 µs.
Measured at the board's 5 V input, the energy above idle fell from
20.1 µJ to 1.77 µJ for the reduction and from 20.4 µJ to 3.52 µJ for the
matrix. The MVE provider adds 304 bytes of code.
