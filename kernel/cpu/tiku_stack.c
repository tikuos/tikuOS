/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_stack.c - stack high-water measurement by painting.
 *
 * tiku_stack_paint() and tiku_stack_free() read and write only inside
 * [tiku_stack_arch_bottom(), SP), the stack region the port declares; the
 * test hooks take their range from the caller.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_stack.h"
#include "tiku.h"
#include <hal/tiku_compiler.h>   /* TIKU_WEAK */

/* Word sentinel the unused stack is filled with. */
#define TIKU_STACK_PAINT    0xC5C5C5C5u

/* Bytes left unpainted below the live SP: the painter's own frame and an
 * interrupt that arrives mid-paint. */
#define TIKU_STACK_MARGIN   128u

/** @brief Current stack pointer; 0 on a port this file has no reader for. */
static uintptr_t stack_sp(void)
{
#if defined(PLATFORM_RP2350) || defined(PLATFORM_AMBIQ) || \
    defined(PLATFORM_NORDIC) || defined(PLATFORM_RA8P1)
    uintptr_t sp;
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    return sp;
#elif defined(PLATFORM_MSP430)
    uint16_t sp;
    __asm__ volatile ("mov r1, %0" : "=r"(sp));
    return (uintptr_t)sp;
#elif defined(PLATFORM_ESP32C61) || defined(PLATFORM_ESP32C5) || \
      defined(PLATFORM_ESP32P4) || defined(PLATFORM_ESP32C6) || \
      defined(PLATFORM_ESP32S31) || defined(PLATFORM_ESP32C3)
    uintptr_t sp;
    __asm__ volatile ("mv %0, sp" : "=r"(sp));
    return sp;
#else
    return 0u;
#endif
}

/* Weak default for a port that declares no stack bottom: nothing is painted
 * and tiku_stack_free() returns 0. */
TIKU_WEAK uint32_t tiku_stack_arch_bottom(void)
{
    return 0u;
}

/** @brief Fill [bottom, sp - margin) with the sentinel, word-aligned. */
static void stack_paint_between(uintptr_t bottom, uintptr_t sp, uint32_t margin)
{
    uint32_t *lo, *hi;

    if (bottom == 0u || sp <= bottom + margin) {
        return;   /* no stack bottom, or no room to paint */
    }

    lo = (uint32_t *)((bottom + 3u) & ~(uintptr_t)3u);
    hi = (uint32_t *)((sp - (uintptr_t)margin) & ~(uintptr_t)3u);
    while (lo < hi) {
        *lo++ = TIKU_STACK_PAINT;
    }
}

/** @brief Bytes of intact sentinel from @p bottom up, scanning below @p sp. */
static uint32_t stack_free_between(uintptr_t bottom, uintptr_t sp)
{
    const uint32_t *p, *hi;
    uint32_t  n = 0u;

    if (bottom == 0u || sp <= bottom) {
        return 0u;
    }

    /* Count intact sentinels upward from the stack bottom; the first
     * overwritten word is the deepest the stack has ever reached.  The scan
     * is capped at the live SP, so it never reads outside the stack. */
    p  = (const uint32_t *)((bottom + 3u) & ~(uintptr_t)3u);
    hi = (const uint32_t *)(sp & ~(uintptr_t)3u);
    while (p < hi && *p == TIKU_STACK_PAINT) {
        p++;
        n += 4u;
    }
    return n;
}

void tiku_stack_paint(void)
{
    stack_paint_between((uintptr_t)tiku_stack_arch_bottom(), stack_sp(),
                        TIKU_STACK_MARGIN);
}

uint32_t tiku_stack_free(void)
{
    return stack_free_between((uintptr_t)tiku_stack_arch_bottom(), stack_sp());
}

#if defined(TIKU_STACK_TEST_HOOKS) && TIKU_STACK_TEST_HOOKS
void tiku_stack_test_paint(uintptr_t bottom, uintptr_t sp, uint32_t margin)
{
    stack_paint_between(bottom, sp, margin);
}

uint32_t tiku_stack_test_free(uintptr_t bottom, uintptr_t sp)
{
    return stack_free_between(bottom, sp);
}
#endif
