/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_drw_arch.h - RA8P1 2D drawing engine.
 *
 * Fills shapes into a caller-owned RGB565 framebuffer in memory with the
 * D/AVE 2D engine; it does not need a panel.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_RA8P1_DRW_ARCH_H_
#define TIKU_RA8P1_DRW_ARCH_H_

#include <stdint.h>

#define TIKU_DRW_PENDING        1   /**< display list is still running      */
#define TIKU_DRW_OK             0    /**< success                           */
#define TIKU_DRW_ERR_STATE     -1   /**< engine absent or never initialised */
#define TIKU_DRW_ERR_INVALID   -2   /**< null buffer, or geometry off-buffer */
#define TIKU_DRW_ERR_TIMEOUT   -3   /**< the render never reported idle      */

/**
 * @brief Power the graphics domain, release the module stop and read the
 *        engine's ID.
 *
 * @return TIKU_DRW_OK, or TIKU_DRW_ERR_STATE when the ID register does not
 *         read back as a D/AVE revision word
 */
int tiku_drw_arch_init(void);

/**
 * @brief The engine's hardware revision and feature word.
 *
 * @return HWREVISION, or 0 before a successful init
 */
uint32_t tiku_drw_arch_id(void);

typedef enum {
    TIKU_DRW_XRGB8888,
    TIKU_DRW_RGB565,
} tiku_drw_format_t;

/** @brief One SDRAM rectangle. Both pointers address its first pixel. */
typedef struct {
    void *dst;
    const uint32_t *src;  /**< XRGB8888 source, or NULL for a solid fill */
    uint32_t color;
    unsigned width, height;
    unsigned dst_pitch, src_pitch;  /**< Row strides in pixels */
    tiku_drw_format_t format;
} tiku_drw_job_t;

/** @brief Start a bounded rectangle. @p wake runs from the completion IRQ.
 * @note Keep the source stable and the destination cache lines exclusive
 * until poll retires the job. */
int tiku_drw_arch_submit(const tiku_drw_job_t *job, void (*wake)(void));

/** @brief Poll the job. Its buffers stay owned by DRW while it returns PENDING. */
int tiku_drw_arch_poll(void);

/**
 * @brief Fill an axis-aligned rectangle with a solid colour.
 *
 * @note Blocks until the engine is idle.  The caller owns cache maintenance:
 *       the engine reads and writes memory, not the CPU's D-cache.
 *
 * @param fb     Framebuffer base, RGB565, 32-bit aligned
 * @param pitch  Framebuffer width in pixels
 * @param h      Framebuffer height in pixels
 * @param x      Rectangle left, in pixels
 * @param y      Rectangle top, in pixels
 * @param w      Rectangle width in pixels
 * @param rh     Rectangle height in pixels
 * @param rgb565 Fill colour
 * @return TIKU_DRW_OK, or a negative error
 */
int tiku_drw_arch_fill(void *fb, uint32_t pitch, uint32_t h,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t rh,
                       uint16_t rgb565);

/**
 * @brief Wait for the engine to finish, bounded.
 *
 * @return TIKU_DRW_OK once idle, or TIKU_DRW_ERR_TIMEOUT
 */
int tiku_drw_arch_wait(void);

/**
 * @brief Fill a circle with a solid colour.
 *
 * The edge is antialiased over one pixel.
 *
 * @note Blocks until the engine is idle.  The caller owns cache maintenance:
 *       the engine reads and writes memory, not the CPU's D-cache.
 *
 * @param fb     Framebuffer base, RGB565, 32-bit aligned
 * @param pitch  Framebuffer width in pixels
 * @param h      Framebuffer height in pixels
 * @param cx     Centre x, in pixels
 * @param cy     Centre y, in pixels
 * @param r      Radius in pixels, at least one
 * @param rgb565 Fill colour
 * @return TIKU_DRW_OK, or a negative error
 */
int tiku_drw_arch_fill_circle(void *fb, uint32_t pitch, uint32_t h,
                              int32_t cx, int32_t cy, uint32_t r,
                              uint16_t rgb565);

#endif /* TIKU_RA8P1_DRW_ARCH_H_ */
