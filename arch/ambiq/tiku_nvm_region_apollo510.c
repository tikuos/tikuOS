/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nvm_region_apollo510.c - Apollo510 carved-MRAM region backend.
 *
 * Reads dereference the memory-mapped region.  Writes stage 16-byte-aligned
 * chunks in SSRAM and program them through the bootrom; the M55 D-cache is
 * cleaned before each program and the programmed span invalidated after.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdint.h>
#include <stddef.h>

#include "kernel/memory/tiku_nvm_region.h"
#include "tiku_mem_arch.h"     /* tiku_nvm_mram_program prototype */
#include <hal/tiku_cpu.h>      /* tiku_cpu_dcache_clean / _invalidate */
#include "kernel/memory/tiku_nvm_meter.h"
#include "kernel/memory/tiku_nvm_media.h"

extern uint8_t __tiku_nvmfs_base;   /* region base (memory-mapped MRAM) */
extern uint8_t __tiku_nvmfs_size;   /* absolute symbol: address = size */

/* The region's bounds, the MRAM a byte address names and the bootrom
 * programmer; a host model defines these to its own. */
#ifndef TIKU_NVMFS_BASE
#define TIKU_NVMFS_BASE         (&__tiku_nvmfs_base)
#define TIKU_NVMFS_SIZE         ((size_t)(uintptr_t)&__tiku_nvmfs_size)
#endif
#ifndef TIKU_AMBIQ_MRAM_PTR
#define TIKU_AMBIQ_MRAM_PTR(addr) ((const void *)(addr))
#endif

#define AMBIQ_MRAM_BASE         0x00400000UL  /* AM_HAL_MRAM_ADDR origin */
#define AMBIQ_MRAM_PROGRAM_KEY  0x12344321UL
#define AMBIQ_MRAM_OP_PROGRAM   1U

/* Bootrom nv_program_main2(key, op, src_addr, dst_word_offset, num_words);
 * the +1 sets the Thumb bit of the entry address. */
typedef int (*nv_program_main2_t)(uint32_t, uint32_t, uint32_t,
                                  uint32_t, uint32_t);
#ifndef NV_PROGRAM_MAIN2
#define NV_PROGRAM_MAIN2  ((nv_program_main2_t)(0x0200ff20UL + 1UL))
#endif

/* 16-byte-aligned read-modify-program staging window, scratch in SSRAM
 * (.scratch: each program fills it first).  The M55 caches SSRAM, so it is
 * cleaned before each program. */
#define NVMR_STAGE_BYTES  256U
#ifndef TIKU_AMBIQ_NVMR_SECTION
#define TIKU_AMBIQ_NVMR_SECTION __attribute__((section(".scratch")))
#endif
static uint32_t nvmr_stage[NVMR_STAGE_BYTES / 4U]
    TIKU_AMBIQ_NVMR_SECTION __attribute__((aligned(16)));

/** @brief Program one staged 16-byte-aligned chunk; returns bootrom status. */
static int mram_program_span(uintptr_t dst_addr, const uint32_t *src16,
                             size_t len)
{
    uint32_t primask;
    uint32_t dst_word_off = (uint32_t)((dst_addr - AMBIQ_MRAM_BASE) >> 2);
    int rc;
    tiku_nvm_mark_t t0;

    /* Make the staging bytes visible to the bootrom's MRAM programmer. */
    tiku_cpu_dcache_clean((const void *)src16, len);

    t0 = tiku_nvm_meter_begin();
    __asm__ volatile ("mrs %0, primask" : "=r"(primask));
    __asm__ volatile ("cpsid i" ::: "memory");
    rc = NV_PROGRAM_MAIN2(AMBIQ_MRAM_PROGRAM_KEY, AMBIQ_MRAM_OP_PROGRAM,
                          (uint32_t)(uintptr_t)src16, dst_word_off,
                          (uint32_t)(len / 4U));
    __asm__ volatile ("msr primask, %0" : : "r"(primask) : "memory");
    tiku_nvm_meter_end(t0, (uint32_t)len,
                       (uint32_t)(len / TIKU_NVM_MEDIA_UNIT), 0u);

    /* Drop any cached copies of the programmed span. */
    tiku_cpu_dcache_invalidate((const void *)dst_addr, len);

    /* Bootrom status: 0 when the span is programmed. */
    return rc;
}

int tiku_nvm_mram_program(uintptr_t dst, const void *src, size_t len)
{
    const uint8_t *s = (const uint8_t *)src;
    uintptr_t span, aligned_start, aligned_end;

    /* The SBL and its vectors occupy 0x400000..0x410000; MRAM ends at
     * 0x800000 (4 MB). */
    if (dst < 0x00410000UL ||
        dst > 0x00800000UL || len > 0x00800000UL - dst) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }

    aligned_start = dst & ~((uintptr_t)15U);
    aligned_end   = (dst + len + 15U) & ~((uintptr_t)15U);

    for (span = aligned_start; span < aligned_end; ) {
        size_t chunk = aligned_end - span;
        uintptr_t ov_start, ov_end;

        if (chunk > NVMR_STAGE_BYTES) {
            chunk = NVMR_STAGE_BYTES;
        }
        /* Stage the existing MRAM bytes, then overlay the new ones. */
        memcpy(nvmr_stage, TIKU_AMBIQ_MRAM_PTR(span), chunk);

        ov_start = (dst > span) ? dst : span;
        ov_end   = (dst + len < span + chunk) ? (dst + len) : (span + chunk);
        if (ov_end > ov_start) {
            memcpy((uint8_t *)nvmr_stage + (ov_start - span),
                   s + (ov_start - dst), ov_end - ov_start);
        }
        if (mram_program_span(span, nvmr_stage, chunk) != 0) {
            return -1;
        }
        span += chunk;
    }
    return 0;
}

/** @brief Backend write: program @p len bytes at region offset @p off. */
static int region_write(tiku_nvm_backend_t *be, size_t off,
                        const void *src, size_t len)
{
    if (off > be->size || len > be->size - off) {
        return -1;
    }
    return tiku_nvm_mram_program((uintptr_t)(be->base + off), src, len);
}

static tiku_nvm_backend_t the_region;

const tiku_nvm_backend_t *tiku_nvm_backend_get(void)
{
    if (the_region.write == NULL) {
        the_region.base  = TIKU_NVMFS_BASE;
        the_region.size  = TIKU_NVMFS_SIZE;
        the_region.write = region_write;
        the_region.erase = NULL;
        the_region.ctx   = NULL;
    }
    return &the_region;
}
