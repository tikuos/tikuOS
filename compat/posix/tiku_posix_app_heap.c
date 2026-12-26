/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_posix_app_heap.c - per-program aligned C allocations in an owned span.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_posix_app_heap.h"
#include <hal/tiku_cpu.h>
#include <stddef.h>
#include <string.h>

#if defined(__has_include) && __has_include("tlsf.h")
#include "tlsf.h"

/*---------------------------------------------------------------------------*/
/* A TLSF POOL                                                               */
/*---------------------------------------------------------------------------*/

int tiku_posix_app_heap_init(tiku_posix_app_heap_t *h, void *storage, size_t bytes)
{
    if (!h || !storage || bytes < 4096 || bytes > PTRDIFF_MAX ||
        bytes > UINTPTR_MAX - (uintptr_t)storage || (uintptr_t)storage % _Alignof(max_align_t)) return -1;
    void *pool = tlsf_create(storage, bytes);
    if (!pool) return -1;
    size_t header = tlsf_size(pool);
    if (header + tlsf_pool_overhead() >= bytes ||
        !tlsf_add_pool(pool, (uint8_t *)storage + header, bytes - header)) return -1;
    *h = (tiku_posix_app_heap_t){.pool = pool, .base = (uintptr_t)storage, .capacity = bytes};
    return 0;
}

int tiku_posix_app_heap_contains(const tiku_posix_app_heap_t *h, const void *p)
{
    return h && h->pool && (uintptr_t)p >= h->base && (uintptr_t)p - h->base < h->capacity;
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

#else

/*---------------------------------------------------------------------------*/
/* A FIRST-FIT POOL, WHERE TLSF IS NOT IN THE BUILD                          */
/*---------------------------------------------------------------------------*/

enum {
    APP_HEAP_ALIGN = _Alignof(max_align_t),
    APP_HEAP_USED  = 1u
};

typedef struct app_block {
    size_t size;
    size_t prev_size;
    struct app_block *next_free;
    struct app_block *prev_free;
} app_block_t;

typedef struct {
    app_block_t *free_head;
    uintptr_t end;
} app_pool_t;

/** @brief @p n rounded up to a multiple of APP_HEAP_ALIGN, a power of two. */
static size_t align_up(size_t n)
{
    return (n + (size_t)APP_HEAP_ALIGN - 1u) & ~((size_t)APP_HEAP_ALIGN - 1u);
}

#define APP_HDR_SIZE  align_up(offsetof(app_block_t, next_free))
#define APP_MIN_BLOCK align_up(sizeof(app_block_t))
#define APP_POOL_HDR  align_up(sizeof(app_pool_t))

/** @brief Take @p b out of @p pool's free list.
 *  @note Inside an atomic section. */
static void free_unlink(app_pool_t *pool, app_block_t *b)
{
    if (b->prev_free) b->prev_free->next_free = b->next_free;
    else pool->free_head = b->next_free;
    if (b->next_free) b->next_free->prev_free = b->prev_free;
    b->next_free = b->prev_free = NULL;
}

/** @brief Put @p b at the head of @p pool's free list.
 *  @note Inside an atomic section. */
static void free_insert(app_pool_t *pool, app_block_t *b)
{
    b->prev_free = NULL;
    b->next_free = pool->free_head;
    if (pool->free_head) pool->free_head->prev_free = b;
    pool->free_head = b;
}

int tiku_posix_app_heap_init(tiku_posix_app_heap_t *h, void *storage, size_t bytes)
{
    if (!h || !storage || bytes < 4096 || bytes > PTRDIFF_MAX ||
        bytes > UINTPTR_MAX - (uintptr_t)storage || (uintptr_t)storage % (size_t)APP_HEAP_ALIGN) {
        return -1;
    }
    size_t usable = (bytes - APP_POOL_HDR) & ~((size_t)APP_HEAP_ALIGN - 1u);
    if (usable < APP_MIN_BLOCK) return -1;
    app_pool_t *pool = storage;
    app_block_t *first = (app_block_t *)((uint8_t *)storage + APP_POOL_HDR);
    first->size = usable;
    first->prev_size = 0;
    first->next_free = first->prev_free = NULL;
    pool->free_head = first;
    pool->end = (uintptr_t)first + usable;
    *h = (tiku_posix_app_heap_t){.pool = pool, .base = (uintptr_t)storage, .capacity = bytes};
    return 0;
}

int tiku_posix_app_heap_contains(const tiku_posix_app_heap_t *h, const void *p)
{
    return h && h->pool && (uintptr_t)p >= h->base && (uintptr_t)p - h->base < h->capacity;
}

void *tiku_posix_app_malloc(tiku_posix_app_heap_t *h, size_t bytes)
{
    if (!h || !h->pool || !bytes || bytes > h->capacity - APP_HDR_SIZE) return NULL;
    size_t need = align_up(APP_HDR_SIZE + bytes);
    if (need < APP_MIN_BLOCK) need = APP_MIN_BLOCK;
    if (need > h->capacity) return NULL;

    tiku_atomic_enter();
    app_pool_t *pool = h->pool;
    app_block_t *b = pool->free_head;
    while (b && b->size < need) b = b->next_free;
    if (!b) {
        tiku_atomic_exit();
        return NULL;
    }
    free_unlink(pool, b);
    if (b->size - need >= APP_MIN_BLOCK) {
        app_block_t *rem = (app_block_t *)((uint8_t *)b + need);
        rem->size = b->size - need;
        rem->prev_size = need;
        if ((uintptr_t)rem + rem->size < pool->end) {
            app_block_t *after = (app_block_t *)((uint8_t *)rem + rem->size);
            after->prev_size = rem->size;
        }
        b->size = need;
        free_insert(pool, rem);
    }
    size_t payload = b->size - APP_HDR_SIZE;
    b->size |= (size_t)APP_HEAP_USED;
    h->used += payload;
    if (h->used > h->peak) h->peak = h->used;
    tiku_atomic_exit();
    return (uint8_t *)b + APP_HDR_SIZE;
}

size_t tiku_posix_app_block_size(void *ptr)
{
    if (!ptr) return 0;
    tiku_atomic_enter();
    app_block_t *b = (app_block_t *)((uint8_t *)ptr - APP_HDR_SIZE);
    size_t size = (b->size & ~(size_t)APP_HEAP_USED) - APP_HDR_SIZE;
    tiku_atomic_exit();
    return size;
}

void tiku_posix_app_free(tiku_posix_app_heap_t *h, void *p)
{
    if (!h || !h->pool || !p) return;
    tiku_atomic_enter();
    app_pool_t *pool = h->pool;
    app_block_t *b = (app_block_t *)((uint8_t *)p - APP_HDR_SIZE);
    size_t sz = b->size & ~(size_t)APP_HEAP_USED;
    b->size = sz;
    h->used -= sz - APP_HDR_SIZE;
    if ((uintptr_t)b + sz < pool->end) {
        app_block_t *next = (app_block_t *)((uint8_t *)b + sz);
        if (!(next->size & (size_t)APP_HEAP_USED)) {
            free_unlink(pool, next);
            sz += next->size;
            b->size = sz;
        }
    }
    if (b->prev_size) {
        app_block_t *prev = (app_block_t *)((uint8_t *)b - b->prev_size);
        if (!(prev->size & (size_t)APP_HEAP_USED)) {
            free_unlink(pool, prev);
            sz += prev->size;
            prev->size = sz;
            b = prev;
        }
    }
    if ((uintptr_t)b + sz < pool->end) {
        app_block_t *after = (app_block_t *)((uint8_t *)b + sz);
        after->prev_size = sz;
    }
    free_insert(pool, b);
    tiku_atomic_exit();
}

#endif

/*---------------------------------------------------------------------------*/
/* CALLS OVER EITHER POOL                                                    */
/*---------------------------------------------------------------------------*/

void *tiku_posix_app_calloc(tiku_posix_app_heap_t *h, size_t count, size_t bytes)
{
    if (!count || bytes > SIZE_MAX / count) return NULL;
    void *p = tiku_posix_app_malloc(h, count * bytes);
    if (p) memset(p, 0, count * bytes);
    return p;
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
