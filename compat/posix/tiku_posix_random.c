/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_posix_random.c - random bytes for the C library: getentropy(), and
 * arc4random(), which newlib seeds from it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "tiku.h"
#include <kernel/threads/tiku_thread.h>
#if (TIKU_CRYPTO_ENABLE + 0)
#include <kernel/crypto/tiku_crypto.h>
#else
#include <hal/tiku_trng_hal.h>
#if !TIKU_TRNG_HAVE
#error "getentropy() needs the crypto service or a chip's entropy source"
#endif
#endif

/** @brief Most bytes one call gives, as POSIX sets it. */
#define ENTROPY_MAX  256u

typedef struct {
    uint8_t *out;
    size_t   len;
} request_t;

int _getentropy(void *buf, size_t len);

/** @brief Fill one request.  @return 0, or -1 without random bytes */
static int fill(void *arg)
{
    request_t *r = arg;

#if (TIKU_CRYPTO_ENABLE + 0)
    return tiku_crypto_random(r->out, r->len) == TIKU_CRYPTO_OK ? 0 : -1;
#else
    return tiku_trng_arch_read_bytes(r->out, r->len) == TIKU_TRNG_OK ? 0 : -1;
#endif
}

/**
 * @brief newlib's hook under getentropy(): @p len random bytes, on the
 *        kernel thread.
 * @return 0; -1 with EINVAL above 256 bytes, EFAULT for a NULL @p buf, or
 *         EIO when the source fails, and @p buf then zeroed
 */
int _getentropy(void *buf, size_t len)
{
    request_t r = { buf, len };

    if (len > ENTROPY_MAX || (buf == NULL && len != 0u)) {
        errno = len > ENTROPY_MAX ? EINVAL : EFAULT;
        return -1;
    }
    if (len != 0u && tiku_thread_call(fill, &r) != 0) {
        memset(buf, 0, len);
        errno = EIO;
        return -1;
    }
    return 0;
}
