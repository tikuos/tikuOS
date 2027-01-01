/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * mod_demo.c - a runtime-loadable native module.
 *
 * Compiled separately from the firmware at a fixed address with no firmware
 * symbols linked, it reaches the firmware only through the service table, which
 * module_init() and the handlers it adds are given.  It holds no state.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define TIKU_MODULE_BUILD 1
#include "../tiku_basic_module.h"
#include "../tiku_basic_config.h"     /* error categories */

/** @brief MODFIB(n): the nth Fibonacci number (MODFIB(10) = 55). */
static int
mod_fib(const long *args, int argc, long *out)
{
    long n = args[0], a = 0, b = 1, i;
    (void)argc;
    for (i = 0; i < n; i++) {
        long t = a + b;
        a = b;
        b = t;
    }
    *out = a;
    return 0;
}

/** @brief MODMUL(a, b): a * b, a second word registered by the same module. */
static int
mod_mul(const long *args, int argc, long *out)
{
    (void)argc;
    *out = args[0] * args[1];
    return 0;
}

/**
 * @brief MODDOT(n): the sum of the products of two rows of n made-up int8
 *        values, n up to 64 (MODDOT(64) = 14156).
 *
 * The firmware's compute service takes it where there is one, on the vector
 * unit of a chip that has one, and the loop below elsewhere.
 */
static int
mod_dot(const tiku_basic_syscalls_t *sys, const long *args, int argc, long *out)
{
    int8_t a[64], b[64];
    int64_t sum = 0;
    long n = args[0], i;
    (void)argc;
    if (n < 0 || n > 64) {
        sys->error(TIKU_BASIC_ERR_RANGE, "0 to 64");
        return -1;
    }
    for (i = 0; i < n; i++) {
        a[i] = (int8_t)(i * 7 % 101 - 50);
        b[i] = (int8_t)(i * 13 % 97 - 48);
    }
    if (sys->compute != 0) {
        if (sys->compute->dot_s8(a, b, (uint32_t)n, &sum) != TIKU_COMPUTE_OK) {
            sys->error(TIKU_BASIC_ERR_GENERAL, "dot product");
            return -1;
        }
    } else {
        for (i = 0; i < n; i++) {
            sum += a[i] * b[i];
        }
    }
    *out = (long)sum;
    return 0;
}

/** Image header (.modhdr, placed first by the module script); module_init
 *  follows it at offset 16, encoded with TIKU_MODULE_INIT_OFF(). */
__attribute__((section(".modhdr"), used))
const tiku_module_header_t mod_header = {
    TIKU_MODULE_MAGIC, TIKU_MODULE_ABI, TIKU_MODULE_INIT_OFF(16u), 0u
};

/**
 * @brief Entry point, placed at image offset 16 (.modinit) by the module
 *        script: registers MODFIB, MODMUL and MODDOT.
 */
__attribute__((section(".modinit"), used))
void
module_init(const tiku_basic_syscalls_t *sys)
{
    if (sys == 0 || sys->abi_version != TIKU_MODULE_ABI) {
        return;
    }
    sys->register_fn("MODFIB", 1u, mod_fib);
    sys->register_fn("MODMUL", 2u, mod_mul);
    sys->add_fn("MODDOT", 1u, mod_dot);
}
