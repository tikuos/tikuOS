# kernel/compute/

The compute service: signed dot products, saturating vector addition,
signed matrix-vector multiplication, and unsigned byte arithmetic (blends,
table lookup and sums). Kernel and library callers use the
same contracts. The implementation requires standard C headers and has no
dependency on TikuKits or TikuOS initialization.

## Layout

```
tiku_compute.h           status types, the provider, the mode, call counts
tiku_compute_dot.h       int8 and int16 dot products
tiku_compute_vector.h    saturating int32 addition
tiku_compute_matrix.h    int8 matrix times vector
tiku_compute_row.h       unchecked int8 rows and layers, for operators
tiku_compute_blend.h     unsigned bytes: add, multiply, scale, lookup, sums
tiku_compute.c           the signed calls, the mode and the counts
tiku_compute_blend.c     the unsigned byte calls
tiku_compute_calls.h/.c  the calls as a table, for loadable modules
tiku_compute_check.h     the argument checks every call starts with
tiku_compute_ref.c       reference C for every operation
tiku_compute_internal.h  what a provider implements; programs do not include it
sources.mk               the source list, for firmware and host builds
nn/                      int8 operators of a neural network (nn/AGENTS.md)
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
| MVE (Helium) | The chip has integer MVE: the Makefile sets `TIKU_COMPUTE_MVE=1` for Cortex-M55 and Cortex-M85, and a compiler target with `__ARM_FEATURE_MVE` does the same. Uses Arm intrinsics. |
| P4 | `TIKU_COMPUTE_P4_REV=1` on the ESP32-P4 firmware platform. Uses v1.x PIE instruction encodings. |
| Reference | Neither of the above. Standard integer C arithmetic. |

An MVE instruction faults until CPACR grants access to CP10 and CP11, so
the start-up code of each port with MVE grants it.

On the Apollo510 the vector unit rests in retention, and the core drops it
there as soon as it has no instruction; the next one then waits 133 cycles
at 96 MHz and 315 at 250 MHz, about 1.3 µs. A call on the MVE provider asks
the port to keep the unit on (`tiku_ambiq_vector_hold()`) and the kernel's
next idle ends that. While it is held the unit adds about 35 µA at the
TikuComputer-Apollo's 5 V input at 96 MHz and 90 µA at 250 MHz. Asking for
it to be off lowers the current no further, and its registers keep their
values then too, so nothing powers it on first use.

Only files with vector instructions are compiled for the vector extension,
with `TIKU_VECTOR_CFLAGS`; all others are compiled without it (`+nomve`). With
it GCC shifts 64-bit integers by `LSRL`, `LSLL` and `ASRL`. These work on core
registers and still wake a resting vector unit: one costs 135 cycles at 96 MHz,
and up to 212 when the unit went to rest shortly before. The plain shifts in
its place take about three. Poly1305 over 4 KB took 95,811 cycles
with them and takes 49,728 without. A new file with vector code needs a rule
that adds `$(TIKU_VECTOR_CFLAGS)`, as `arch/common/compute/` has;
`test_vector_flags` checks every file of a build.

The P4 provider checks the complete operands against the PIE-accessible
0x40000000–0x4fffffff window. Operands outside it, including LP SRAM,
and calls with PIE disabled use reference arithmetic. Unaligned operands
are copied elementwise into aligned stack buffers before vector work;
this reads no surrounding bytes. Dot staging uses 256 bytes for int8
and 512 bytes for int16, plus the compiler's frame. Aligned operands go
directly to PIE. Int16 reductions use at most 504 products per 40-bit
accumulator; int8 reductions use at most 33,554,416. The entry vector
state is restored unless it was already dirty. The P4 provider has no
unsigned byte calls: they run reference C there, are counted as such, and
`tiku_compute_provider(op)` says so.

MVE int8 reductions use at most 131,056 products per int32 accumulator
and combine chunks in int64. Int16 reductions accumulate in int64. The
last vector of an MVE loop runs under a predicate that leaves out the
lanes past the end, so a call of any length runs no scalar arithmetic. The
P4 provider handles incomplete vectors with scalar code. The Makefile
compiles the MVE provider at `-O2` without `ivopts`, where GCC 15 forms
tail-predicated hardware loops.

A loop may be written with a predicate only when its lanes keep one width.
GCC 15.2 turns a predicated byte loop that contains a widening multiply
into a `DLSTP.8` loop, whose byte predicate also drops the upper half of
the last 16-bit product when the length is odd. The calls that multiply
bytes therefore take whole vectors without a predicate and the rest in one
step after the loop. The host instruction model cannot show this; the
board tests run every length from 1 to 67.
No hardware-loop instruction encoding is added by the P4 provider.

## Loadable modules

A module is compiled without vector instructions and is linked apart from
the firmware. It reaches the service through `tiku_compute_calls_t`, the
public calls as function pointers, which the BASIC loader hands to modules
from version 2 of its interface (`basic/AGENTS.md`). A new call is added at
the end of the table. The linker drops the table where nothing refers to it.

## Mode and counts

| Node | Call | Holds |
|---|---|---|
| `/sys/compute/provider` | `tiku_compute_provider_name()` | what `auto` uses: `helium`, `pie` or `reference` |
| `/sys/compute/mode` | `tiku_compute_mode()`, `tiku_compute_mode_set()` | `auto`, or `reference` to leave the vector provider out; `auto` after boot |
| `/sys/compute/ops` | `tiku_compute_stats()` | calls that did arithmetic since boot, by the provider that ran |
| `/sys/cpu/vector` | | on a Cortex-M33, M55 or M85, what the chip's MVFR1 register reports: `none`, `helium int` or `helium int float` |

`write /sys/compute/mode reference` compares both providers in one image.
The mode is read once a call: a matrix call finishes on the provider it
started with, and a run of rows on the one `tiku_compute_rows_begin()`
returned. A run counts as one call. Rejected calls, and matrix calls without rows or columns, are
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
| `tiku_compute_add_u8` | `min(x + y, 255)` for each byte. |
| `tiku_compute_mul_u8` | `floor(x * y / 255)` for each byte. |
| `tiku_compute_scale_u8` | `floor(x * scale / 255)` for each byte. |
| `tiku_compute_scale_add_u8` | `min(floor(x * scale / 255) + y, 255)` for each byte. |
| `tiku_compute_affine_u8` | `min(floor(x * scale / 255) + offset, 255)` for each byte. |
| `tiku_compute_lut_u8` | `table[x]` for each byte, from a table of 256. |
| `tiku_compute_sum_u8`, `tiku_compute_dot_u8` | Exact sum of bytes, or of products of two, in uint64 storage. |

The byte arithmetic follows the Apollo510 GPU's blender, which rounds a
product to nearest where these calls round down: the two agree within 1.

Lengths and dimensions are `uint32_t`. Even `UINT32_MAX` products of
`INT16_MIN` squared fit in int64; the public span checks further restrict
the usable length to the target's address space. Matrix row stride counts
int8 elements. It must be at least the column count for nonempty work.
Row padding contributes to the input span but is not read by arithmetic.
The last row needs its column elements, without trailing padding.

## Rows and layers

`tiku_compute_row.h` has the calls without argument checks, for an operator
that has checked its whole tensor. The operator calls
`tiku_compute_rows_begin()` once and passes its result to every call.

- `tiku_compute_row_dot_s8()` is one int8 dot product.
- `tiku_compute_layer_s8()` takes rows of int8 weights to int8 outputs: the
  sum with the bias and the input's zero point, the scaling with double
  rounding, the output's zero point and its bounds. It returns the first
  row it cannot compute: a weight of -128, a scale out of range, or a sum
  that does not fit an int32. `tiku_nn_dense_s8()` is this call between
  its checks and its publication.
- A layer marked `ready` has its zero point folded into the bias and its
  values checked beforehand. No row of it is refused.
  `tiku_nn_dense_prepare()` makes one.
- `tiku_compute_row_extent_s8()` gives what that check needs of a row: the
  sum of its weights, the sum of their magnitudes, and the smallest.
- `tiku_compute_layer_inputs_s8()` runs a ready layer on several inputs, a
  fixed step apart: the windows of a convolution, or the vectors of a matrix
  product.
- `tiku_compute_runs_copy_s8()` and `tiku_compute_runs_fill_s8()` copy and
  fill runs of bytes at a step, to gather such windows.
- `tiku_compute_cells_max_s8()` and `tiku_compute_cells_mean_s8()` give the
  largest value and the mean of each channel over the cells of a window, for
  several windows in one call.
- `tiku_compute_layer_cells_s8()` runs a ready layer whose outputs each take
  one channel of a window: a depthwise convolution.
- `tiku_compute_sums_s8()` adds two tensors of different scales.

The MVE provider computes four rows a pass, so the input is read once for
all of them. For a layer that is not ready it folds the zero point into the
same accumulators as one more product, and a group that may hold a refused
row goes through the scalar rows, which find it. Rows of such a layer longer
than 65,792 elements take the scalar path too, with their products on the
provider.

A mean divides by a multiplication: the sums of up to 256 cells fit an int16,
and a 16-bit inverse gives the exact quotient for them. Larger windows take
the C path.

A load and a product of the vector unit run beside each other when they
alternate, so the loops are written in that order and compiled without GCC's
scheduling. A step of 16 inputs for four ready rows takes 10 cycles; in the
order GCC chose it took 16. An addition likewise takes one cycle after a load
or a product and two after another addition: a row of three depthwise cells
takes 24 cycles for eight channels, with the last products widened while the
next are formed, and 33 without. Loops are aligned to 8 bytes, without which the
place of a loop in the image changed that by a cycle.

At 96 MHz on the Apollo510 a row of 256 elements takes 113 cycles as a dot
product, 114 as part of a layer and 62 as part of a ready one; the checks of
`tiku_compute_dot_s8()` take about 90. The MVE provider is faster than reference C from 3 elements
when the vector unit is on and from 22 when it has to wake, so the service
has no length below which it uses C.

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
Matrix overlap checks include row padding. Vector addition and the
elementwise byte calls permit output to equal an input exactly, and reject
partial output/input overlap. A lookup's output is disjoint from its table.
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
make -C TikuBench/tests/host/nonkernel compute nn compute-contract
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
control flow, for MVE at every length from 0 to 67 elements. They do not
execute the target instructions. TikuBench's `compute-p4`, `compute-mve`,
`simd`, `ml-dense` and `ml-chain` categories provide board tests. The P4 compute, dense and model categories pass on the
FireBeetle 2. `compute-mve` and `simd` pass on the Apollo510 of the
TikuComputer-Apollo, and `ml-dense`, `ml-chain` and `ml-cnn` pass there
with the MVE and the reference provider. The MVE provider has not run on
the STM32N657 or the RA8P1.

At 360 MHz, a batch of 64 aligned SRAM int16 reductions of 4,096 elements
averaged 10.4 µs per shared PIE call and 159.4 µs per raw C reference call.
An offset of one int16 increased the shared call to 129.6 µs because of
staging. These timings include scalar tails and shared-wrapper checks where
applicable, with counter updates disabled. They are workload measurements,
not a guarantee for other lengths, alignments or memory locations.

On the TikuComputer-Apollo's Apollo510 at 96 MHz, with operands in tightly
coupled memory, both modes of one image, and energy above idle at the
board's 5 V input:

| Call | MVE | Reference |
|---|---|---|
| int8 dot, 16,384 elements | 45.3 µs, 1.29 µJ | 1,197 µs, 19.9 µJ |
| int8 dot, 256 elements | 2.48 µs, 0.048 µJ | 20.2 µs, 0.33 µJ |
| int8 matrix, 64 rows of 256 | 77.7 µs, 1.84 µJ | 1,221 µs, 20.2 µJ |
| int8 layer, 256 inputs to 64 outputs | 77.6 µs, 1.74 µJ | 2,343 µs, 35.8 µJ |
| the same, prepared | 42.0 µs, 1.05 µJ | 1,300 µs, 22.0 µJ |
| int8 layer, 32 inputs to 16 outputs | 12.5 µs, 0.21 µJ | 104 µs, 1.59 µJ |
| the same, prepared | 6.61 µs, 0.12 µJ | 67.0 µs, 1.12 µJ |
| int16 dot, 8,192 elements | 45.2 µs, 1.36 µJ | 600 µs, 10.1 µJ |
| int32 add, 4,096 elements | 77.1 µs, 1.96 µJ | 772 µs, 11.4 µJ |
| byte add, 16,384 elements | 77.1 µs, 1.95 µJ | 1,880 µs, 29.2 µJ |
| byte multiply, 16,384 elements | 301 µs, 5.05 µJ | 2,560 µs, 33.9 µJ |
| byte scale and add, 16,384 elements | 291 µs, 5.16 µJ | 3,058 µs, 41.2 µJ |
| byte lookup, 16,384 elements | 173 µs, 3.38 µJ | 1,368 µs, 22.5 µJ |
| byte sum, 16,384 elements | 24.0 µs, 0.71 µJ | 1,368 µs, 19.2 µJ |

The layer figures are those of `tiku_nn_dense_s8()`, its checks included,
and of `tiku_nn_dense_run()`. The MVE provider is about 260 bytes of code for
the signed calls, 2,050 for the layers, 2,700 for a depthwise layer, 570 for
the windows of a pooling, 190 for sums and 1,000 for the byte calls, of which
the linker keeps those a program uses. Figures of convolution, depthwise convolution and
pooling are in `nn/AGENTS.md`.

`power compute`, in an image built with `TIKU_AMBIQ_POWER_PROBE_COMPUTE=1`,
runs these windows: `add` queues a call, `run <ms>` runs each queued call in
both modes after 5 s asleep, and `show` prints passes and time. The cycle
counter stays off, since its debug domain draws about 0.5 mA at the board's
input. A window follows its setup without a sleep between them, so take its
current over its last `us` microseconds.
