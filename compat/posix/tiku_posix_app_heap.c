/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 * tiku_posix_app_heap.c - per-program TLSF metadata and aligned C allocations.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_posix_app_heap.h"
#include "tlsf.h"
#include <hal/tiku_cpu.h>
#include <string.h>

int tiku_posix_app_heap_init(tiku_posix_app_heap_t *h, void *storage, size_t bytes)
{
    if (!h || !storage || bytes < 4096 || bytes > PTRDIFF_MAX ||
        bytes > UINTPTR_MAX-(uintptr_t)storage || (uintptr_t)storage % _Alignof(max_align_t)) return -1;
    void *pool = tlsf_create(storage, bytes);
    if (!pool) return -1;
    size_t header = tlsf_size(pool);
    if (header + tlsf_pool_overhead() >= bytes ||
        !tlsf_add_pool(pool, (uint8_t *)storage+header, bytes-header)) return -1;
    *h = (tiku_posix_app_heap_t){.pool=pool, .base=(uintptr_t)storage, .capacity=bytes};
    return 0;
}

int tiku_posix_app_heap_contains(const tiku_posix_app_heap_t *h, const void *p)
{
    return h && h->pool && (uintptr_t)p >= h->base && (uintptr_t)p-h->base < h->capacity;
}

void *tiku_posix_app_malloc(tiku_posix_app_heap_t *h, size_t bytes)
{
    if (!h || !h->pool || !bytes || bytes > h->capacity) return NULL;
    tiku_atomic_enter();
    void *p = tlsf_memalign(h->pool, _Alignof(max_align_t), bytes);
    if (p) {
        h->used += tlsf_block_size(p);
        if (h->used > h->peak) h->peak = h->used;
    }
    tiku_atomic_exit();
    return p;
}

void *tiku_posix_app_calloc(tiku_posix_app_heap_t *h, size_t count, size_t bytes)
{
    if (!count || bytes > SIZE_MAX/count) return NULL;
    void *p = tiku_posix_app_malloc(h, count*bytes);
    if (p) memset(p, 0, count*bytes);
    return p;
}

size_t tiku_posix_app_block_size(void *ptr)
{
    tiku_atomic_enter();
    size_t size = tlsf_block_size(ptr);
    tiku_atomic_exit();
    return size;
}

void tiku_posix_app_free(tiku_posix_app_heap_t *h, void *p)
{
    if (p) {
        tiku_atomic_enter();
        h->used -= tlsf_block_size(p);
        tlsf_free(h->pool, p);
        tiku_atomic_exit();
    }
}

void *tiku_posix_app_realloc(tiku_posix_app_heap_t *h, void *p, size_t bytes)
{
    if (!p) return tiku_posix_app_malloc(h, bytes);
    if (!bytes) {
        tiku_posix_app_free(h, p);
        return NULL;
    }
    size_t old = tiku_posix_app_block_size(p);
    if (bytes <= old) return p;
    void *next = tiku_posix_app_malloc(h, bytes);
    if (next) {
        memcpy(next, p, old);
        tiku_posix_app_free(h, p);
    }
    return next;
}
