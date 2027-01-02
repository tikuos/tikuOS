/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_panel.c - "panel" command: paint the board's display.
 *
 * All drawing goes through interfaces/display, the API a portable caller
 * uses; this file touches no register of a port.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_cmd_panel.h"

#include "../tiku_shell_config.h"

#if TIKU_SHELL_CMD_PANEL

#include "../tiku_shell_io.h"
#include <string.h>
#include <interfaces/display/tiku_display.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/timers/tiku_clock.h>

static tiku_display_t panel_disp;
static uint8_t        panel_up;

/** @brief Colours `panel <name>` accepts, as ARGB8888. */
static const struct { const char *name; uint32_t argb; } panel_colours[] = {
    { "red",   0x00FF0000u }, { "green", 0x0000FF00u },
    { "blue",  0x000000FFu }, { "white", 0x00FFFFFFu },
    { "black", 0x00000000u },
};

/*
 * An 8x8 cell per glyph, one bit per pixel, high bit leftmost.
 * panel_glyphs[i] draws panel_text[i]; no other letters are carried.
 */
static const char panel_text[] = "TikuOS";
static const uint8_t panel_glyphs[6][8] = {
    { 0xFF, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00 },  /* T */
    { 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x3C, 0x00 },  /* i */
    { 0x60, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0x00 },  /* k */
    { 0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x00 },  /* u */
    { 0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00 },  /* O */
    { 0x3E, 0x60, 0x60, 0x3C, 0x06, 0x06, 0x7C, 0x00 },  /* S */
};

/**
 * @brief Claim the framebuffer from SRAM span 0; later calls return it again.
 *
 * @return Base address, or NULL when the span has no room
 */
static void *
panel_claim(void)
{
    static tiku_arena_t arena;
    static void *fb;
    uint16_t w, h;
    uint32_t bytes;

    if (fb != 0) {
        return fb;
    }
    tiku_display_geometry(&w, &h);
    bytes = (uint32_t)w * h * tiku_display_bpp();

    if (tiku_tier_init() != TIKU_MEM_OK ||
        tiku_tier_arena_create_span(&arena, TIKU_MEM_SRAM, 0, bytes, 0, 70)
            != TIKU_MEM_OK) {
        return 0;
    }
    fb = tiku_arena_alloc(&arena, bytes);
    if (fb == NULL) (void)tiku_mem_workspace_close(&arena);
    return fb;
}

/**
 * @brief Bring the screen up once, on a framebuffer from the tier.
 *
 * @return Non-zero when the screen is ready to draw on
 */
static int
panel_ready(void)
{
    uint16_t w, h;
    void *fb;

    if (panel_up) {
        return 1;
    }
    fb = panel_claim();
    if (fb == 0) {
        return 0;
    }
    tiku_display_geometry(&w, &h);
    if (tiku_display_init(&panel_disp, fb, w, h) != TIKU_DISPLAY_OK) {
        return 0;
    }
    panel_up = 1u;
    return 1;
}

tiku_display_t *
tiku_shell_cmd_panel_display(void)
{
    return panel_ready() ? &panel_disp : (tiku_display_t *)0;
}

/**
 * @brief Draw the name in blocks, one rectangle per run of set bits.
 *
 * @param scale   Pixels per glyph bit
 * @param colour  Ink colour as ARGB8888
 * @return Rectangles drawn
 */
static uint32_t
panel_draw_name(uint16_t scale, uint32_t colour)
{
    const uint32_t nchar = sizeof panel_text - 1u;
    const uint32_t cell = 8u;
    uint32_t textw = nchar * cell * scale;
    uint32_t texth = cell * scale;
    int32_t ox = ((int32_t)panel_disp.w - (int32_t)textw) / 2;
    int32_t oy = ((int32_t)panel_disp.h - (int32_t)texth) / 2;
    uint32_t g, row, col, rects = 0u;

    for (g = 0u; g < nchar; g++) {
        for (row = 0u; row < cell; row++) {
            uint8_t bits = panel_glyphs[g][row];

            col = 0u;
            while (col < cell) {
                uint32_t run;

                if ((bits & (0x80u >> col)) == 0u) {
                    col++;
                    continue;
                }
                /* Each fill costs a register setup, so a horizontal run of
                 * set bits is drawn as one rectangle. */
                run = 0u;
                while ((col + run) < cell &&
                       (bits & (0x80u >> (col + run))) != 0u) {
                    run++;
                }
                (void)tiku_display_fill_rect(&panel_disp,
                        (int16_t)(ox + (int32_t)((g * cell + col) * scale)),
                        (int16_t)(oy + (int32_t)(row * scale)),
                        (uint16_t)(run * scale), scale, colour);
                rects++;
                col += run;
            }
        }
    }
    return rects;
}

void
tiku_shell_cmd_panel(uint8_t argc, const char *argv[])
{
    uint32_t colour = 0x00FF0000u;
    unsigned c;

    if (!panel_ready()) {
        SHELL_PRINTF("panel: no framebuffer\r\n");
        return;
    }

    if (argc > 1 && strcmp(argv[1], "text") == 0) {
        uint32_t rects;

        /* Ten pixels a glyph bit, or as many as the width has room for. */
        uint16_t scale = (uint16_t)(panel_disp.w /
                                    ((sizeof panel_text - 1u) * 8u));

        (void)tiku_display_clear(&panel_disp, 0x00101820u);
        rects = panel_draw_name(scale > 10u ? 10u : scale, 0x0000E0FFu);
        (void)tiku_display_flush(&panel_disp);
        SHELL_PRINTF("panel: \"%s\" in %lu rectangles\r\n",
                     panel_text, (unsigned long)rects);
        return;
    }
    if (argc > 1 && strcmp(argv[1], "circle") == 0) {
        /* Radius 200, or a third of the shorter side where that is less. */
        uint16_t side = panel_disp.w < panel_disp.h ? panel_disp.w
                                                    : panel_disp.h;

        (void)tiku_display_clear(&panel_disp, 0x00101820u);
        (void)tiku_display_fill_circle(&panel_disp,
                                       (int16_t)(panel_disp.w / 2u),
                                       (int16_t)(panel_disp.h / 2u),
                                       side / 3u > 200u ? 200u : side / 3u,
                                       0x00FF8000u);
        (void)tiku_display_flush(&panel_disp);
        SHELL_PRINTF("panel: circle\r\n");
        return;
    }
    if (argc > 1) {
        for (c = 0u; c < (sizeof panel_colours / sizeof panel_colours[0]);
             c++) {
            if (strcmp(argv[1], panel_colours[c].name) == 0) {
                colour = panel_colours[c].argb;
                break;
            }
        }
        if (c == (sizeof panel_colours / sizeof panel_colours[0])) {
            SHELL_PRINTF("panel: red green blue white black text circle\r\n");
            return;
        }
    }

    (void)tiku_display_clear(&panel_disp, colour);
    (void)tiku_display_flush(&panel_disp);
    SHELL_PRINTF("panel: %ux%u colour %06lx\r\n",
                 (unsigned)panel_disp.w, (unsigned)panel_disp.h,
                 (unsigned long)colour);
}

#endif /* TIKU_SHELL_CMD_PANEL */
