/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_drw_arch.c - RA8P1 2D drawing engine.
 *
 * Blocking primitives use register mode. The asynchronous path starts a
 * display list and releases its buffers after the pipeline flush.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_drw_arch.h"

#include "tiku_ra8p1_regs.h"
#include "tiku_cpu_common.h"
#include "tiku_cache_arch.h"
#include "tiku_fault_arch.h"
#include "tiku_sdram_arch.h"
#include <kernel/memory/tiku_mem.h>
#include <kernel/timers/tiku_clock.h>
#include <string.h>

/*
 * Limiter decision values are 16.16 fixed point.  A rectangle edge adds a
 * whole DRW_ONE per pixel, so every inside pixel saturates at full coverage
 * and the edges are hard.
 */
#define DRW_ONE                 (1L << 16)

/** @brief Iteration cap on the idle poll. */
#define DRW_WAIT_SPINS          2000000UL

/** @brief HWREVISION read at init; 0 until tiku_drw_arch_init() succeeds. */
static uint32_t drw_id;

#define DRW_DIMENSION_MAX 1024u
#define DRW_PITCH_MAX 0x7fffu
#define DRW_V_MASK_MAX 0x1fffffu
#define DRW_TIMEOUT_US 250000u
#define DRW_FAULT_MAGIC 0x44525746u
#define DRW_BUSY_BITS (RA8P1_DRW_ST_BUSYENUM | RA8P1_DRW_ST_BUSYWRITE | \
                       RA8P1_DRW_ST_CACHEDIRTY | RA8P1_DRW_ST_DLISTACTIVE)
#define DRW_IRQ_BIT (1UL << (RA8P1_ICU_SLOT_DRW % 32u))
#define DRW_IRQ_WORD (RA8P1_ICU_SLOT_DRW / 32u)

static TIKU_RETAINED uint32_t drw_fault;
static _Alignas(32) uint32_t display_list[48];
static tiku_drw_job_t active;
static unsigned active_bpp;
static uint64_t started;
static volatile uint32_t irq_status;
static void (*notify)(void);


int
tiku_drw_arch_wait(void)
{
    uint32_t spins;

    for (spins = 0U; spins < DRW_WAIT_SPINS; spins++) {
        uint32_t st = TIKU_REG32(RA8P1_DRW_STATUS);

        if ((st & DRW_BUSY_BITS) == 0U) {
            return TIKU_DRW_OK;
        }
    }
    return TIKU_DRW_ERR_TIMEOUT;
}

/**
 * @brief Open or close the write protection over the power-domain control.
 *
 * @param unlock  Non-zero to allow writes, zero to protect again
 */
static void
drw_protect(int unlock)
{
    TIKU_REG16(RA8P1_PRCR_S) = (uint16_t)(RA8P1_PRCR_KEY |
                                          (unlock ? RA8P1_PRCR_PRC1 : 0U));
}

int
tiku_drw_arch_init(void)
{
    uint32_t id;
    uint32_t spins;

    if (drw_id != 0U) {
        return TIKU_DRW_OK;
    }

    /* Power the graphics domain before releasing the module stop: with the
     * domain off the block reads back zero and raises no fault.  PDCTRGD is
     * written whole; a write that feeds back its read-only status bits
     * (PDCSF, PDPGSF) is refused. */
    drw_protect(1);
    TIKU_REG8(RA8P1_PDCTRGD) = 0U;
    drw_protect(0);

    for (spins = 0U; spins < DRW_WAIT_SPINS; spins++) {
        uint8_t pd = TIKU_REG8(RA8P1_PDCTRGD);

        if ((pd & (RA8P1_PDCTRGD_PDCSF | RA8P1_PDCTRGD_PDPGSF)) == 0U) {
            break;
        }
    }
    if (spins == DRW_WAIT_SPINS) {
        return TIKU_DRW_ERR_STATE;
    }

    /* Then the module stop, by read-modify-write: reserved bits read as one,
     * and a write that clears them is refused. */
    TIKU_REG32(RA8P1_MSTPCRC) &= ~RA8P1_MSTPCRC_DRW;
    (void)TIKU_REG32(RA8P1_MSTPCRC);
    tiku_cpu_ra8p1_delay_us(30U);

    id = TIKU_REG32(RA8P1_DRW_HWREVISION);
    if (id == 0U || id == 0xFFFFFFFFUL) {
        return TIKU_DRW_ERR_STATE;
    }
    drw_id = id;
    return TIKU_DRW_OK;
}

uint32_t
tiku_drw_arch_id(void)
{
    return drw_id;
}

/**
 * @brief Expand an RGB565 colour to the opaque ARGB8888 that COLOR1 takes.
 *
 * @param c  RGB565 source
 * @return ARGB8888 with alpha fully opaque
 */
static uint32_t
drw_argb_from_565(uint16_t c)
{
    uint32_t r = (uint32_t)((c >> 11) & 0x1FU);
    uint32_t g = (uint32_t)((c >> 5) & 0x3FU);
    uint32_t b = (uint32_t)(c & 0x1FU);

    /* Replicate the high bits into the low ones so full-scale stays full. */
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return 0xFF000000UL | (r << 16) | (g << 8) | b;
}

int
tiku_drw_arch_fill(void *fb, uint32_t pitch, uint32_t h,
                   uint32_t x, uint32_t y, uint32_t w, uint32_t rh,
                   uint16_t rgb565)
{
    uint32_t origin;

    if (drw_id == 0U || active.dst || drw_fault == DRW_FAULT_MAGIC) {
        return TIKU_DRW_ERR_STATE;
    }
    if (fb == 0 || w == 0U || rh == 0U) {
        return TIKU_DRW_ERR_INVALID;
    }
    /* Refuse geometry the engine would write outside the buffer; it has no
     * clipping of its own and a bad rectangle corrupts whatever follows. */
    if (x + w > pitch || y + rh > h) {
        return TIKU_DRW_ERR_INVALID;
    }
    if (tiku_drw_arch_wait() != TIKU_DRW_OK) {
        return TIKU_DRW_ERR_TIMEOUT;
    }

    TIKU_REG32(RA8P1_DRW_CACHECTL) = 0;
    /*
     * Four half planes, one per edge, in the bounding box's coordinates.  The
     * box is the rectangle, so each value starts at or above the ceiling and
     * drops below it only outside the box.
     */
    TIKU_REG32(RA8P1_DRW_LSTART(0)) = (uint32_t)DRW_ONE;          /* left   */
    TIKU_REG32(RA8P1_DRW_LXADD(0))  = (uint32_t)DRW_ONE;
    TIKU_REG32(RA8P1_DRW_LYADD(0))  = 0U;

    TIKU_REG32(RA8P1_DRW_LSTART(1)) = (uint32_t)((long)w * DRW_ONE); /* right */
    TIKU_REG32(RA8P1_DRW_LXADD(1))  = (uint32_t)(-DRW_ONE);
    TIKU_REG32(RA8P1_DRW_LYADD(1))  = 0U;

    TIKU_REG32(RA8P1_DRW_LSTART(2)) = (uint32_t)DRW_ONE;          /* top    */
    TIKU_REG32(RA8P1_DRW_LXADD(2))  = 0U;
    TIKU_REG32(RA8P1_DRW_LYADD(2))  = (uint32_t)DRW_ONE;

    TIKU_REG32(RA8P1_DRW_LSTART(3)) = (uint32_t)((long)rh * DRW_ONE); /* bot */
    TIKU_REG32(RA8P1_DRW_LXADD(3))  = 0U;
    TIKU_REG32(RA8P1_DRW_LYADD(3))  = (uint32_t)(-DRW_ONE);

    /* COLOR1 is ARGB8888 whatever the framebuffer format; a raw 565 word
     * has alpha 0 and fills nothing. */
    TIKU_REG32(RA8P1_DRW_COLOR1)   = drw_argb_from_565(rgb565);
    TIKU_REG32(RA8P1_DRW_SIZE)     = (w & 0xFFFFU) | (rh << 16);
    TIKU_REG32(RA8P1_DRW_PITCH)    = pitch & 0xFFFFU;
    TIKU_REG32(RA8P1_DRW_CONTROL2) = RA8P1_DRW_CTL2_WRFMT_RGB565 |
                                     RA8P1_DRW_CTL2_OVER;
    TIKU_REG32(RA8P1_DRW_CONTROL)  = RA8P1_DRW_CTL_LIMEN(0) |
                                     RA8P1_DRW_CTL_LIMEN(1) |
                                     RA8P1_DRW_CTL_LIMEN(2) |
                                     RA8P1_DRW_CTL_LIMEN(3);

    /* ORIGIN is the box's top-left pixel; the engine walks SIZE pixels from
     * it. */
    origin = (uint32_t)(uintptr_t)fb + ((y * pitch) + x) * 2U;

    __asm__ volatile ("dsb" ::: "memory");
    TIKU_REG32(RA8P1_DRW_ORIGIN) = origin;      /* starts the render */

    return tiku_drw_arch_wait();
}

int
tiku_drw_arch_fill_circle(void *fb, uint32_t pitch, uint32_t h,
                          int32_t cx, int32_t cy, uint32_t r,
                          uint16_t rgb565)
{
    int32_t  bx, by, side;
    long     k, s2;
    uint32_t origin;

    if (drw_id == 0U || active.dst || drw_fault == DRW_FAULT_MAGIC) {
        return TIKU_DRW_ERR_STATE;
    }
    if (fb == 0 || r == 0U) {
        return TIKU_DRW_ERR_INVALID;
    }
    bx   = cx - (int32_t)r;
    by   = cy - (int32_t)r;
    side = (int32_t)(r * 2U);
    /* The engine does not clip, so the whole bounding square has to fit. */
    if (bx < 0 || by < 0 ||
        (uint32_t)(bx + side) > pitch || (uint32_t)(by + side) > h) {
        return TIKU_DRW_ERR_INVALID;
    }
    if (tiku_drw_arch_wait() != TIKU_DRW_OK) {
        return TIKU_DRW_ERR_TIMEOUT;
    }

    TIKU_REG32(RA8P1_DRW_CACHECTL) = 0;
    /*
     * A quadratic limiter evaluates a*x^2 + b*y^2 + c*x + d*y + f over the
     * bounding box (UM 63.6.2.2).  With the circle equation negated the value
     * is positive inside, the opaque side; the box is the circle's square, so
     * the centre is at (r, r): a = b = -1, c = d = 2r, f = -r^2.
     *
     * Near the edge the value grows by about 2r per pixel, so the scale
     * k = DRW_ONE / 2r reaches full coverage one pixel inside the edge.
     */
    k  = (long)DRW_ONE / (long)(r * 2U);
    s2 = (long)r * (long)r;

    TIKU_REG32(RA8P1_DRW_LSTART(0)) = (uint32_t)(-(k * s2));
    TIKU_REG32(RA8P1_DRW_LXADD(0))  = (uint32_t)(k * (long)(r * 2U - 1U));
    TIKU_REG32(RA8P1_DRW_LYADD(0))  = (uint32_t)(k * (long)(r * 2U - 1U));

    TIKU_REG32(RA8P1_DRW_LSTART(1)) = (uint32_t)(k * (long)(r * 2U - 1U));
    TIKU_REG32(RA8P1_DRW_LXADD(1))  = (uint32_t)(-(2L * k));
    TIKU_REG32(RA8P1_DRW_LYADD(1))  = (uint32_t)(-(2L * k));

    TIKU_REG32(RA8P1_DRW_COLOR1)   = drw_argb_from_565(rgb565);
    TIKU_REG32(RA8P1_DRW_SIZE)     = ((uint32_t)side & 0xFFFFU) |
                                     ((uint32_t)side << 16);
    TIKU_REG32(RA8P1_DRW_PITCH)    = pitch & 0xFFFFU;
    TIKU_REG32(RA8P1_DRW_CONTROL2) = RA8P1_DRW_CTL2_WRFMT_RGB565 |
                                     RA8P1_DRW_CTL2_OVER;
    TIKU_REG32(RA8P1_DRW_CONTROL)  = RA8P1_DRW_CTL_LIMEN(0) |
                                     RA8P1_DRW_CTL_QUAD1;

    origin = (uint32_t)(uintptr_t)fb +
             (((uint32_t)by * pitch) + (uint32_t)bx) * 2U;

    __asm__ volatile ("dsb" ::: "memory");
    TIKU_REG32(RA8P1_DRW_ORIGIN) = origin;      /* starts the render */

    return tiku_drw_arch_wait();
}

/** @brief Acknowledge the ICU latch and schedule the owner from the DRW IRQ. */
void
tiku_ra8p1_drw_handler(void)
{
    TIKU_REG32(RA8P1_NVIC_ICER(DRW_IRQ_WORD)) = DRW_IRQ_BIT;
    irq_status = TIKU_REG32(RA8P1_DRW_STATUS);
    TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_DRW)) = RA8P1_EVENT_DRW_IRQ;
    (void)TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_DRW));
    if (notify) notify();
}

#define DRW_INDEX(reg) (((reg) - RA8P1_DRW_BASE) / 4u)
#define DRW_REGS(a, b, c, d) \
    (DRW_INDEX(a) | (DRW_INDEX(b) << 8) | (DRW_INDEX(c) << 16) | (DRW_INDEX(d) << 24))
#define DRW_LIST_GAP      (RA8P1_DRW_BASE + 4u * 0x80u)
#define DRW_LIST_FLUSH    0x000002ffu
#define DRW_LIST_END      0x000001ffu

/** @brief Build the register writes for a solid or textured rectangle. */
static size_t
build_list(const tiku_drw_job_t *j)
{
    uint32_t color1 = j->src ? 0 : j->color;
    uint32_t color2 = j->src ? UINT32_MAX : j->color;
    uint32_t control2 = RA8P1_DRW_CTL2_BDI;
    uint32_t cachectl = 0;

    if (j->format == TIKU_DRW_XRGB8888) {
        control2 |= RA8P1_DRW_CTL2_WRFMT_ARGB8888;
        if (j->src) control2 |= RA8P1_DRW_CTL2_USEACB | RA8P1_DRW_CTL2_BDIA;
    } else {
        control2 |= RA8P1_DRW_CTL2_WRFMT_RGB565;
    }
    if (j->src) {
        control2 |= RA8P1_DRW_CTL2_TEXTURE | RA8P1_DRW_CTL2_CLAMP_U |
                    RA8P1_DRW_CTL2_CLAMP_V | RA8P1_DRW_CTL2_RDFMT_ARGB8888;
        if (drw_id & RA8P1_DRW_HW_TEX_CACHE) {
            cachectl |= RA8P1_DRW_CACHE_TEX | RA8P1_DRW_CACHE_FLUSH_TEX;
        }
    }
    if (drw_id & RA8P1_DRW_HW_FB_CACHE) {
        cachectl |= RA8P1_DRW_CACHE_FB | RA8P1_DRW_CACHE_FLUSH_FB;
    }
    const uint32_t words[] = {
        DRW_REGS(RA8P1_DRW_LSTART(0), RA8P1_DRW_LSTART(1),
                 RA8P1_DRW_LSTART(2), RA8P1_DRW_LSTART(3)),
        DRW_ONE, j->width * DRW_ONE, DRW_ONE, j->height * DRW_ONE,
        DRW_REGS(RA8P1_DRW_LXADD(0), RA8P1_DRW_LXADD(1),
                 RA8P1_DRW_LXADD(2), RA8P1_DRW_LXADD(3)),
        DRW_ONE, (uint32_t)-DRW_ONE, 0, 0,
        DRW_REGS(RA8P1_DRW_LYADD(0), RA8P1_DRW_LYADD(1),
                 RA8P1_DRW_LYADD(2), RA8P1_DRW_LYADD(3)),
        0, 0, DRW_ONE, (uint32_t)-DRW_ONE,
        DRW_REGS(RA8P1_DRW_LUSTART, RA8P1_DRW_LUXADD,
                 RA8P1_DRW_LUYADD, RA8P1_DRW_LVSTARTI),
        0, DRW_ONE, 0, 0,
        DRW_REGS(RA8P1_DRW_LVSTARTF, RA8P1_DRW_LVXADDI,
                 RA8P1_DRW_LVYADDI, RA8P1_DRW_LVYXADDF),
        0, 0, j->src_pitch, 0,
        DRW_REGS(RA8P1_DRW_TEXORIGIN, RA8P1_DRW_TEXPITCH,
                 RA8P1_DRW_TEXMASK, RA8P1_DRW_CACHECTL),
        (uint32_t)(uintptr_t)j->src, j->src_pitch,
        (((j->height - 1u) * j->src_pitch) << 11) | (j->width - 1u), cachectl,
        DRW_REGS(RA8P1_DRW_COLOR1, RA8P1_DRW_COLOR2, RA8P1_DRW_CONTROL2, RA8P1_DRW_CONTROL),
        color1, color2, control2, 0x0fu,
        DRW_REGS(RA8P1_DRW_SIZE, RA8P1_DRW_PITCH, RA8P1_DRW_ORIGIN, DRW_LIST_GAP),
        j->width | (j->height << 16), j->dst_pitch, (uint32_t)(uintptr_t)j->dst,
        DRW_LIST_FLUSH, DRW_LIST_END
    };
    _Static_assert(sizeof words <= sizeof display_list, "DRW list fits its buffer");
    memcpy(display_list, words, sizeof words);
    return sizeof words;
}

/** @brief Check that an aligned rectangle stays inside the SDRAM window. */
static int
sdram_span(const void *p, unsigned pitch, unsigned w, unsigned h, unsigned bpp)
{
    uintptr_t offset = (uintptr_t)p - TIKU_RA8P1_SDRAM_ADDR;
    size_t bytes = ((size_t)(h - 1u) * pitch + w) * bpp;
    return !(offset & (bpp - 1u)) && offset < TIKU_RA8P1_SDRAM_BYTES &&
           bytes <= TIKU_RA8P1_SDRAM_BYTES - offset;
}

/** @brief Maintain CPU cache lines for a rectangle and its row edges. */
static void
sync_rows(const void *p, unsigned pitch, unsigned w, unsigned h, unsigned bpp,
          void (*sync)(const void *, size_t))
{
    const uint8_t *row = p;
    size_t bytes = (size_t)w * bpp;
    if (pitch == w) {
        sync(row, bytes * h);
        return;
    }
    for (unsigned y = 0; y < h; y++) {
        sync(row + (size_t)y * pitch * bpp, bytes);
    }
}

int
tiku_drw_arch_submit(const tiku_drw_job_t *j, void (*wake)(void))
{
    if (!(drw_id & RA8P1_DRW_HW_DLIST) || active.dst ||
        drw_fault == DRW_FAULT_MAGIC || (TIKU_REG32(RA8P1_DRW_STATUS) & DRW_BUSY_BITS)) {
        return TIKU_DRW_ERR_STATE;
    }
    if (!j || !j->width || !j->height ||
        j->width > DRW_DIMENSION_MAX || j->height > DRW_DIMENSION_MAX ||
        j->dst_pitch < j->width || j->dst_pitch > DRW_PITCH_MAX ||
        (j->format != TIKU_DRW_RGB565 && j->format != TIKU_DRW_XRGB8888)) {
        return TIKU_DRW_ERR_INVALID;
    }
    unsigned bpp = j->format == TIKU_DRW_RGB565 ? 2u : 4u;
    if (!sdram_span(j->dst, j->dst_pitch, j->width, j->height, bpp)) {
        return TIKU_DRW_ERR_INVALID;
    }
    if (j->src) {
        if (j->src_pitch < j->width || j->src_pitch > DRW_PITCH_MAX ||
            (j->height - 1u) * j->src_pitch > DRW_V_MASK_MAX ||
            !sdram_span(j->src, j->src_pitch, j->width, j->height, 4u) ||
            (j->format == TIKU_DRW_XRGB8888 && !(drw_id & RA8P1_DRW_HW_ACBLEND))) {
            return TIKU_DRW_ERR_INVALID;
        }
        uintptr_t src = (uintptr_t)j->src, dst = (uintptr_t)j->dst;
        size_t src_bytes = ((size_t)(j->height - 1u) * j->src_pitch + j->width) * 4u;
        size_t dst_bytes = ((size_t)(j->height - 1u) * j->dst_pitch + j->width) * bpp;
        if (src < dst + dst_bytes && dst < src + src_bytes) return TIKU_DRW_ERR_INVALID;
        sync_rows(j->src, j->src_pitch, j->width, j->height, 4u, tiku_ra8p1_dcache_clean);
    }
    uintptr_t row_alignment = (uintptr_t)j->dst | j->dst_pitch * bpp | j->width * bpp;
    sync_rows(j->dst, j->dst_pitch, j->width, j->height, bpp,
              (row_alignment & (RA8P1_CACHE_LINE - 1u)) ? tiku_ra8p1_dcache_clean_invalidate
                                                       : tiku_ra8p1_dcache_invalidate);
    size_t list_bytes = build_list(j);
    tiku_ra8p1_dcache_clean(display_list, list_bytes);
    active = *j;
    active_bpp = bpp;
    notify = wake;
    started = tiku_clock_usec();
    irq_status = 0;

    TIKU_REG32(RA8P1_DRW_IRQCTL) = RA8P1_DRW_IRQ_CLEAR |
        RA8P1_DRW_IRQ_DLIST_EN | RA8P1_DRW_IRQ_BUS_EN;
    TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_DRW)) = RA8P1_EVENT_DRW_IRQ;
    (void)TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_DRW));
    TIKU_REG32(RA8P1_NVIC_ICPR(DRW_IRQ_WORD)) = DRW_IRQ_BIT;
    TIKU_REG32(RA8P1_NVIC_ISER(DRW_IRQ_WORD)) = DRW_IRQ_BIT;
    __asm__ volatile ("dsb" ::: "memory");
    TIKU_REG32(RA8P1_DRW_DLISTSTART) = (uint32_t)(uintptr_t)display_list;
    return TIKU_DRW_OK;
}

int
tiku_drw_arch_poll(void)
{
    if (!active.dst) return TIKU_DRW_ERR_STATE;
    uint32_t status = TIKU_REG32(RA8P1_DRW_STATUS) | irq_status;
    int expired = tiku_clock_usec() - started >= DRW_TIMEOUT_US;
    if (TIKU_REG32(RA8P1_DRW_STATUS) & DRW_BUSY_BITS) {
        if (!expired) return TIKU_DRW_PENDING;
        /* A stalled bus master still owns its buffers. Reset before they can
         * be used again and keep software drawing on the next warm boot. */
        drw_fault = DRW_FAULT_MAGIC;
        tiku_ra8p1_dcache_clean(&drw_fault, sizeof drw_fault);
        tiku_ra8p1_fault_body(NULL, TIKU_RA8P1_FAULT_BUS, 0);
    }
    if (!(status & (RA8P1_DRW_ST_DLISTIRQ | RA8P1_DRW_ST_BUSIRQ)) && !expired) {
        return TIKU_DRW_PENDING;
    }
    TIKU_REG32(RA8P1_NVIC_ICER(DRW_IRQ_WORD)) = DRW_IRQ_BIT;
    TIKU_REG32(RA8P1_DRW_IRQCTL) = RA8P1_DRW_IRQ_CLEAR;
    sync_rows(active.dst, active.dst_pitch, active.width, active.height, active_bpp,
              tiku_ra8p1_dcache_invalidate);
    active.dst = NULL;
    notify = NULL;
    if ((status & (RA8P1_DRW_ST_DLISTIRQ | RA8P1_DRW_ST_BUSIRQ)) == RA8P1_DRW_ST_DLISTIRQ) {
        return TIKU_DRW_OK;
    }
    drw_fault = DRW_FAULT_MAGIC;
    return status & RA8P1_DRW_ST_BUSIRQ ? TIKU_DRW_ERR_STATE : TIKU_DRW_ERR_TIMEOUT;
}
