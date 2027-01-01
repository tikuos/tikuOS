# kernel/compute/nn/

The int8 operators of a neural network, on the compute service: a dense
layer, a two-dimensional convolution, a depthwise convolution, maximum and
average pooling, the sum of two tensors, and softmax. They run on every chip,
with the vector instructions the service has there, and give the same bytes on
each. Softmax is C on every chip.

```
tiku_nn_dense.h    status codes, the dense layer
tiku_nn_conv.h     image shapes, windows, convolution, pooling
tiku_nn_depthwise.h  convolution of each channel by itself
tiku_nn_add.h      the sum of two tensors
tiku_nn_softmax.h  the shares of a row of scores
tiku_nn_check.h    span and overlap checks, for operators and model runners
tiku_nn_window.h   what the image operators share: window parts, gathering
```

The operators come with the compute service (`sources.mk`) and need no
TikuKits checkout. They allocate nothing and keep no state: the caller owns
the weights, the input, the output, the scratch and a prepared layer. No vendor library is
called from here; TikuKits has adapters for two of them. TikuKits also has
the chain, the model runner and the model importer, and calls these
operators by names of its own (`tiku_kits_ml_dense_s8()` and the rest).

## Dense

`tiku_nn_dense_s8()` evaluates one layer with row-major weights. Weights are
symmetric, -127 through 127, with a stride of at least the input count;
padding between rows is skipped. The bias has one int32 for each output, or
is null for zeros. Zero points are in -128 through 127.

The sum for an output is `bias + sum(weight * (input - input_zero_point))`.
A layer has one scale for all outputs or one for each: a multiplier from 0
to 2^31 - 1, in units of 2^-31, and a power of two from -31 through 30. A
positive power applies to the sum first. The sum has to fit an int32 before
and after that. The product rounds to nearest with ties up; a negative power
then divides, to nearest with ties away from zero. The output zero point is
added and the result bounded by the activation interval.

`tiku_nn_dense_scratch_size()` is one byte for each output.
`tiku_nn_dense_check()` makes the checks the layer starts with, for a caller
that computes rows itself.

## A prepared layer

A layer that runs more than a few times is prepared once, when its model
loads:

```c
static int32_t constants[OUTPUTS];
static tiku_nn_dense_ready_t ready;
if (tiku_nn_dense_prepare(&ready, &model, constants, OUTPUTS) == TIKU_NN_OK) {
    status = tiku_nn_dense_run(&ready, input, output);
}
```

`tiku_nn_dense_prepare()` checks every weight and scale, and that no input
can make a sum that does not fit an int32. It folds the input zero point into
one constant for each output. `tiku_nn_dense_run()` then checks its pointers
and writes the outputs in place: the same bytes as `tiku_nn_dense_s8()`,
without scratch.

- The prepared layer points at the weights, the scales and the constants.
  They must not change while it is in use; `tiku_nn_dense_run()` does not
  look for a change.
- `TIKU_NN_ERR_RANGE` from `tiku_nn_dense_prepare()` means that some input
  could overflow a sum, not that yours does. `tiku_nn_dense_s8()` takes such
  a layer and checks each sum as it computes it. Weights of -127 or 127 need
  about 66,000 inputs to come near the limit; a large bias or a positive
  power of two gets there sooner.
- TikuKits prepares the layers of a whole model
  (`tiku_kits_ml_model_prepare()`).

A convolution is prepared the same way, with one constant for each output
channel: `tiku_nn_conv2d_prepare()`, then `tiku_nn_conv2d_run()`.

## Convolution and pooling

`tiku_nn_conv.h` works on one image of int8 values with channels inside width
inside height. Convolution weights use OHWI order: each output channel is a
dense row over the window, scaled as a dense output. The window has a size,
strides, dilation and padding for each side. Convolution pads with the
input's zero point.

Pooling keeps the scale and the zero point. It leaves padding out of the
maximum and out of the average's divisor; a window without an input sample
is refused. An average rounds to nearest with ties away from zero, and the
activation bounds apply after it.

A convolution gathers its windows side by side in the scratch and runs the
filters over them as a prepared layer with several inputs. Windows that are
one run of the input, as those of 1 by 1 filters, are read in place.

- `tiku_nn_conv2d_run()` needs scratch for one window, or none when they are
  read in place (`tiku_nn_conv2d_run_scratch_size()`). With room for more, up
  to a row of outputs, it gathers more at a time and is faster: a 3 by 3 by
  16 convolution takes about 12% longer with 1 KB than with 2.3 KB for all 16.
- `tiku_nn_conv2d_s8()` prepares the convolution in its scratch at every
  call. When some image could overflow a sum it runs each window as
  `tiku_nn_dense_s8()` instead, and checks every sum. It takes that path too
  when the output is too small for the constants to fit the scratch.

## Depthwise convolution

`tiku_nn_depthwise.h` gives every output channel a window of weights over one
input channel. The outputs are a multiple of the input channels, and output
`o` reads channel `o / (outputs / channels)`. The weights of a cell lie
together, `weights[cell * stride + o]`, the order of a TensorFlow Lite filter.
Scaling, bias, zero points and activation are those of a dense output.

It has the prepared pair, `tiku_nn_depthwise_prepare()` and
`tiku_nn_depthwise_run()`, and `tiku_nn_depthwise_s8()`, which prepares the
layer in its scratch at each call. There is no path for a layer that some
image could overflow: both refuse it with `TIKU_NN_ERR_RANGE`. A 3 by 3
window comes to at most 291,465, so that takes a bias near the end of an int32
or a large power of two.

Windows inside the image are read in place. Those that cross its edge are
gathered in the scratch, one at a time or as many as it holds.

## Sums

`tiku_nn_add_s8()` adds two tensors value by value. Each value less its zero
point is multiplied by 2^`left_shift` and scaled, the two are added, and the
sum is scaled to the output. The arithmetic is TensorFlow Lite's, which uses
a `left_shift` of 20. Scales have no positive power of two and the shift is
at most 22, so no sum leaves an int32 and there is no range error. The output
may be one of the inputs.

## Softmax

`tiku_nn_softmax_s8()` turns each row of scores into shares that sum to about
one: `exp(score)` over the sum of the row's. The output has a scale of 1/256
and a zero point of -128. The arithmetic is TensorFlow Lite Micro's, in
integers; the host test holds each output within 0.505 of the real share. A
row has at most 4,095 scores, so that the sum fits an int32. The scale of the
scores is given times 2^26, as a multiplier and a shift to the left. The
output may be the input.

## Limits

Sizes, strides, dilation and padding are at most 65,535, and the bytes of an
image fit a `uint32_t` and a `size_t`. The scratch of `tiku_nn_conv2d_s8()`
holds the output, one input patch and one row of outputs. Pooling needs no
scratch. A
size query returns zero for a window that does not fit its image.

## Errors

| Status | For |
|---|---|
| `TIKU_NN_ERR_PARAM` | a null or unaligned pointer, a dimension, a scale or a zero point out of range, a weight of -128 |
| `TIKU_NN_ERR_RANGE` | a sum that does not fit an int32; from `tiku_nn_dense_prepare()`, one that some input could make |
| `TIKU_NN_ERR_OVERLAP` | output or scratch over each other or over anything the operator reads |
| `TIKU_NN_ERR_SCRATCH` | scratch null or too short |

An output is written after every value of it is computed, so an error leaves
it as it was; the scratch may change. Calls from two threads need an output
and a scratch each.

## Checks

```bash
make -C TikuBench/tests/host/nonkernel nn compute-contract
```

The host tests hold hand-computed layers and images, 2,000 random layers
against rational arithmetic on both providers, prepared and not, 6,000
random convolutions, 5,000 depthwise ones and 6,000 poolings against ones
that look up each cell, sums of every pair of bytes, 20,000 rows of softmax
against the exponential function, and faults planted in the operators. The `nn` group of
the kernel suite runs the operators on a board, on the vector provider and
in C.

On the TikuComputer-Apollo's Apollo510 at 96 MHz, a dense layer of 256 inputs
and 64 outputs:

| | Helium | C |
|---|---|---|
| `tiku_nn_dense_s8()` | 77.6 µs, 1.74 µJ | 2,343 µs, 35.8 µJ |
| `tiku_nn_dense_run()` | 42.0 µs, 1.05 µJ | 1,300 µs, 22.0 µJ |

Preparing it takes 204 µs with Helium, which six runs save. Convolutions,
prepared, with a scale for each channel and scratch for a row of windows:

| Filters | Image, stride | Helium | C |
|---|---|---|---|
| 16 of 3 by 3 by 16 | 16 by 16, padded | 1.90 ms, 48.5 µJ | 51.5 ms, 866 µJ |
| 16 of 3 by 3 by 32 | 8 by 8, padded | 0.79 ms, 21.5 µJ | 24.0 ms, 405 µJ |
| 8 of 3 by 3 by 3 | 32 by 32, stride 2 | 0.59 ms, 11.7 µJ | 7.07 ms, 119 µJ |
| 64 of 1 by 1 by 64 | 8 by 8 | 1.00 ms, 23.3 µJ | 26.0 ms, 433 µJ |
| 32 of 1 by 1 by 16 | 16 by 8 | 0.67 ms, 12.4 µJ | 11.8 ms, 193 µJ |

`tiku_nn_conv2d_s8()` takes 3 to 18% longer than these with Helium. Depthwise
convolutions, prepared:

| Window | Image, stride | Helium | C |
|---|---|---|---|
| 3 by 3 | 16 by 16 by 16, padded | 1.31 ms | 12.3 ms |
| 3 by 3 | 25 by 5 by 64, padded | 2.03 ms | 24.0 ms |
| 3 by 3 | 16 by 16 by 24, stride 2, padded | 0.44 ms | 4.54 ms |
| 5 by 5 | 10 by 10 by 40, padded | 2.91 ms | 25.1 ms |
| 3 by 3, 8 outputs a channel | 48 by 48 by 1, stride 2, padded | 2.53 ms | 13.4 ms |

A sum of 4,096 values takes 0.51 ms with Helium and 6.89 ms in C. Pooling:

| Window, stride | Image | Helium | C |
|---|---|---|---|
| maximum of 2 by 2, 2 | 28 by 28 by 8 | 0.21 ms | 1.44 ms |
| maximum of 3 by 3, 1 | 16 by 16 by 32 | 0.51 ms | 9.43 ms |
| average of 2 by 2, 2 | 14 by 14 by 16 | 0.12 ms | 0.85 ms |
| average of 8 by 8 | 8 by 8 by 64 | 0.044 ms | 0.50 ms |
