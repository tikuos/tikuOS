/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 * tiku_posix_app_heap.h - C allocation within a program-owned memory span.
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_POSIX_APP_HEAP_H
#define TIKU_POSIX_APP_HEAP_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *pool;
    uintptr_t base;
    size_t capacity, used, peak;
} tiku_posix_app_heap_t;

/** Initialize over aligned storage of at least 4096 bytes. Initialize before sharing and retain storage through the last free. */
int tiku_posix_app_heap_init(tiku_posix_app_heap_t *heap, void *storage, size_t bytes);
int tiku_posix_app_heap_contains(const tiku_posix_app_heap_t *heap, const void *ptr);
void *tiku_posix_app_malloc(tiku_posix_app_heap_t *heap, size_t bytes);
void *tiku_posix_app_calloc(tiku_posix_app_heap_t *heap, size_t count, size_t bytes);
void *tiku_posix_app_realloc(tiku_posix_app_heap_t *heap, void *ptr, size_t bytes);
size_t tiku_posix_app_block_size(void *ptr);
void tiku_posix_app_free(tiku_posix_app_heap_t *heap, void *ptr);
#endif
