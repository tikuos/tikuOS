# kernel/compute/nn/

The int8 operators of a neural network, on the compute service: a dense
layer, a two-dimensional convolution, maximum and average pooling. They run
on every chip, with the vector instructions the service has there, and give
the same bytes on each.

```
tiku_nn_dense.h    status codes, the dense layer
tiku_nn_conv.h     image shapes, windows, convolution, pooling
tiku_nn_check.h    span and overlap checks, for operators and model runners
```

The operators come with the compute service (`sources.mk`) and need no
TikuKits checkout. They allocate nothing and keep no state: the caller owns
the weights, the input, the output and the scratch. No vendor library is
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

Sizes, strides, dilation and padding are at most 65,535, and the bytes of an
image fit a `uint32_t` and a `size_t`. Convolution scratch holds the output,
one input patch and one row of outputs; pooling scratch holds the output. A
size query returns zero for a window that does not fit its image.

## Errors

| Status | For |
|---|---|
| `TIKU_NN_ERR_PARAM` | a null or unaligned pointer, a dimension, a scale or a zero point out of range, a weight of -128 |
| `TIKU_NN_ERR_RANGE` | a sum that does not fit an int32 |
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
against rational arithmetic on both providers, and faults planted in the
operators. The `nn` group of the kernel suite runs dense, convolution and
pooling on a board, on the vector provider and in C.

On the TikuComputer-Apollo's Apollo510 at 96 MHz a dense layer of 256 inputs
and 64 outputs takes 89 µs and 2.14 µJ with Helium and 2,454 µs and 42.4 µJ
in C, checks included. Convolution copies each window into scratch and runs
it as a dense layer.
