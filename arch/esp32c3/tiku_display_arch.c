/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_display_arch.c - round 240x240 GC9A01 panel on the ESP32-C3's SPI2.
 *
 * The framebuffer is RGB565 in SRAM; a present sends one rectangle of it to
 * the controller's own memory, which keeps showing it without the chip.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#include "tiku.h"
#include <interfaces/bus/tiku_spi_bus.h>
#include <interfaces/display/tiku_display_arch.h>
#include <interfaces/gpio/tiku_gpio_owner.h>
#include "tiku_cpu_common.h"
#include "tiku_esp32c3_regs.h"
#include "tiku_gpio_arch.h"
#include "tiku_spi_arch.h"

/* The bus at 40 MHz: a full frame of 115,200 bytes takes 23 ms on the wire. */
#define LCD_PRESCALER   2U

#define LCD_SLEEP_OUT   0x11U
#define LCD_INVERT_ON   0x21U
#define LCD_ON          0x29U
#define LCD_COLUMNS     0x2AU
#define LCD_ROWS        0x2BU
#define LCD_WRITE       0x2CU
#define LCD_ORIENT      0x36U
#define LCD_ORIENT_KIT  0x48U       /* mirrored in x, blue first */
#define LCD_FORMAT      0x3AU
#define LCD_FORMAT_565  0x55U

static const char lcd_owner[] = "display";
static uint8_t lcd_up;

/* The panel's power, gate and gamma settings, as this board's maker sends
 * them: a command, the count of its bytes, the bytes; a zero count ends a
 * command that has none, and command 0 the list. */
static const uint8_t lcd_setup[] = {
    0xFE, 0, 0xEF, 0, 0xEB, 1, 0x14, 0x84, 1, 0x60, 0x85, 1, 0xFF,
    0x86, 1, 0xFF, 0x87, 1, 0xFF, 0x8E, 1, 0xFF, 0x8F, 1, 0xFF,
    0x88, 1, 0x0A, 0x89, 1, 0x23, 0x8A, 1, 0x00, 0x8B, 1, 0x80,
    0x8C, 1, 0x01, 0x8D, 1, 0x03, 0x90, 4, 0x08, 0x08, 0x08, 0x08,
    0xFF, 3, 0x60, 0x01, 0x04, 0xC3, 1, 0x13, 0xC4, 1, 0x13,
    0xC9, 1, 0x30, 0xBE, 1, 0x11, 0xE1, 2, 0x10, 0x0E,
    0xDF, 3, 0x21, 0x0C, 0x02,
    0xF0, 6, 0x45, 0x09, 0x08, 0x08, 0x26, 0x2A,
    0xF1, 6, 0x43, 0x70, 0x72, 0x36, 0x37, 0x6F,
    0xF2, 6, 0x45, 0x09, 0x08, 0x08, 0x26, 0x2A,
    0xF3, 6, 0x43, 0x70, 0x72, 0x36, 0x37, 0x6F,
    0xED, 2, 0x1B, 0x0B, 0xAE, 1, 0x77, 0xCD, 1, 0x63,
    0x70, 9, 0x07, 0x07, 0x04, 0x0E, 0x0F, 0x09, 0x07, 0x08, 0x03,
    0xE8, 1, 0x34,
    0x60, 8, 0x38, 0x0B, 0x6D, 0x6D, 0x39, 0xF0, 0x6D, 0x6D,
    0x61, 8, 0x38, 0xF4, 0x6D, 0x6D, 0x38, 0xF7, 0x6D, 0x6D,
    0x62, 12, 0x38, 0x0D, 0x71, 0xED, 0x70, 0x70, 0x38, 0x0F, 0x71, 0xEF,
              0x70, 0x70,
    0x63, 12, 0x38, 0x11, 0x71, 0xF1, 0x70, 0x70, 0x38, 0x13, 0x71, 0xF3,
              0x70, 0x70,
    0x64, 7, 0x28, 0x29, 0xF1, 0x01, 0xF1, 0x00, 0x07,
    0x66, 10, 0x3C, 0x00, 0xCD, 0x67, 0x45, 0x45, 0x10, 0x00, 0x00, 0x00,
    0x67, 10, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x01, 0x54, 0x10, 0x32, 0x98,
    0x74, 7, 0x10, 0x45, 0x80, 0x00, 0x00, 0x4E, 0x00,
    0x98, 2, 0x3E, 0x07, 0x99, 2, 0x3E, 0x07, 0
};

/** @brief Send one command and its parameters. @return TIKU_SPI_OK or an
 *         error */
static int lcd_command(uint8_t cmd, const uint8_t *arg, uint16_t n) {
    int rc;

    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_CS_GPIO, 0U);
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_DC_GPIO, 0U);
    rc = tiku_spi_arch_write(&cmd, 1U);
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_DC_GPIO, 1U);
    if (rc == TIKU_SPI_OK && n > 0U) {
        rc = tiku_spi_arch_write(arg, n);
    }
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_CS_GPIO, 1U);
    return rc;
}

/** @brief Select columns or rows @p first to @p last. */
static int lcd_range(uint8_t cmd, uint16_t first, uint16_t last) {
    uint8_t b[4] = {(uint8_t)(first >> 8), (uint8_t)first,
                    (uint8_t)(last >> 8), (uint8_t)last};

    return lcd_command(cmd, b, sizeof b);
}

/** @brief Claim the command, select and light pins and drive them idle. */
static int lcd_pins(void) {
    static const uint8_t pin[3] = {TIKU_BOARD_LCD_CS_GPIO,
                                   TIKU_BOARD_LCD_DC_GPIO,
                                   TIKU_BOARD_LCD_LIGHT_GPIO};

    for (unsigned i = 0U; i < 3U; i++) {
        if (tiku_gpio_claim(pin[i] / 8U + 1U, pin[i] % 8U, lcd_owner) != 0) {
            return -1;
        }
        tiku_esp32c3_gpio_init_output(pin[i]);
    }
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_CS_GPIO, 1U);
    return 0;
}

int tiku_display_arch_init(tiku_display_t *d) {
    const tiku_spi_config_t bus = {TIKU_SPI_MODE_0, TIKU_SPI_MSB_FIRST,
                                   LCD_PRESCALER};
    static const uint8_t orient = LCD_ORIENT_KIT, format = LCD_FORMAT_565;
    const uint8_t *p = lcd_setup;
    int rc = TIKU_SPI_OK;

    if (d->w != TIKU_BOARD_LCD_WIDTH || d->h != TIKU_BOARD_LCD_HEIGHT ||
        ((uintptr_t)d->fb & 3U) != 0U) {
        return TIKU_DISPLAY_ERR_INVALID;
    }
    if (lcd_up) {
        return TIKU_DISPLAY_OK;
    }
    if (lcd_pins() != 0 || tiku_spi_arch_init(&bus) != TIKU_SPI_OK) {
        return TIKU_DISPLAY_ERR_STATE;
    }
    rc |= lcd_command(LCD_SLEEP_OUT, NULL, 0U);
    tiku_cpu_esp32c3_delay_ms(120U);
    rc |= lcd_command(LCD_ORIENT, &orient, 1U);
    rc |= lcd_command(LCD_FORMAT, &format, 1U);
    while (*p != 0U) {
        rc |= lcd_command(p[0], &p[2], p[1]);
        p += 2U + p[1];
    }
    rc |= lcd_command(LCD_INVERT_ON, NULL, 0U);
    if (rc != TIKU_SPI_OK) {
        return TIKU_DISPLAY_ERR_STATE;
    }
    lcd_up = 1U;
    return TIKU_DISPLAY_OK;
}

uint32_t tiku_display_arch_caps(void) {
    return TIKU_DISPLAY_CAP_CIRCLE | TIKU_DISPLAY_CAP_ROUNDED;
}

tiku_display_fmt_t tiku_display_arch_format(void) {
    return TIKU_DISPLAY_FMT_RGB565;
}

void tiku_display_arch_geometry(uint16_t *w, uint16_t *h) {
    if (w != NULL) {
        *w = TIKU_BOARD_LCD_WIDTH;
    }
    if (h != NULL) {
        *h = TIKU_BOARD_LCD_HEIGHT;
    }
}

/** @brief ARGB8888 to RGB565. */
static uint16_t rgb565(uint32_t c) {
    return (uint16_t)(((c >> 8) & 0xF800U) | ((c >> 5) & 0x07E0U) |
                      ((c >> 3) & 0x001FU));
}

/** @brief Fill pixels [x0, x1) of row @p y, clipped to the screen. */
static void span(tiku_display_t *d, int32_t y, int32_t x0, int32_t x1,
                 uint16_t c) {
    uint16_t *row;

    x0 = (x0 < 0) ? 0 : x0;
    x1 = (x1 > (int32_t)d->w) ? (int32_t)d->w : x1;
    if (y < 0 || y >= (int32_t)d->h || x0 >= x1) {
        return;
    }
    row = (uint16_t *)(void *)((uint8_t *)d->fb + (uint32_t)y * d->stride);
    if (x0 & 1) {
        row[x0++] = c;
    }
    for (; x0 + 1 < x1; x0 += 2) {
        *(uint32_t *)(void *)&row[x0] = ((uint32_t)c << 16) | c;
    }
    if (x0 < x1) {
        row[x0] = c;
    }
}

int tiku_display_arch_fill_rect(tiku_display_t *d, uint16_t x, uint16_t y,
                                uint16_t w, uint16_t h, uint32_t colour) {
    uint16_t c = rgb565(colour);

    for (uint16_t i = 0U; i < h; i++) {
        span(d, (int32_t)y + i, x, (int32_t)x + w, c);
    }
    return TIKU_DISPLAY_OK;
}

/** @brief The widest @p dx whose square with @p dy's fits in @p r's. */
static int32_t chord(int32_t r, int32_t dy, int32_t dx) {
    while (dx > 0 && dx * dx + dy * dy > r * r) {
        dx--;
    }
    return dx;
}

int tiku_display_arch_fill_circle(tiku_display_t *d, int16_t cx, int16_t cy,
                                  uint16_t r, uint32_t colour) {
    uint16_t c = rgb565(colour);
    int32_t dx = r;

    for (int32_t dy = 0; dy <= (int32_t)r; dy++) {
        dx = chord(r, dy, dx);
        span(d, cy - dy, cx - dx, cx + dx + 1, c);
        if (dy > 0) {
            span(d, cy + dy, cx - dx, cx + dx + 1, c);
        }
    }
    return TIKU_DISPLAY_OK;
}

int tiku_display_arch_fill_rounded_rect(tiku_display_t *d,
                                        int16_t x, int16_t y,
                                        uint16_t w, uint16_t h, uint16_t r,
                                        uint32_t colour) {
    uint16_t c = rgb565(colour);
    int32_t dx;

    if (2U * r > w || 2U * r > h) {
        return TIKU_DISPLAY_ERR_INVALID;
    }
    dx = r;
    for (int32_t i = r; i < (int32_t)h - (int32_t)r; i++) {
        span(d, y + i, x, (int32_t)x + w, c);
    }
    for (int32_t dy = 0; dy < (int32_t)r; dy++) {
        dx = chord(r, dy, dx);
        span(d, (int32_t)y + r - 1 - dy, (int32_t)x + r - dx,
             (int32_t)x + w - r + dx, c);
        span(d, (int32_t)y + h - r + dy, (int32_t)x + r - dx,
             (int32_t)x + w - r + dx, c);
    }
    return TIKU_DISPLAY_OK;
}

int tiku_display_arch_set_scanout(tiku_display_t *d, void *fb) {
    (void)d;
    (void)fb;
    return TIKU_DISPLAY_ERR_UNSUPPORTED;
}

/**
 * @brief Send @p h rows of @p w pixels to the controller's memory.
 *
 * The controller takes each pixel's high byte first, and its data buffer
 * sends a word's low byte first, so each half-word is swapped.
 */
static int pixels_send(const uint8_t *row, uint16_t stride, uint16_t w,
                       uint16_t h) {
    uint32_t word = 0UL;
    unsigned n = 0U;            /* pixels in the batch, 32 to a full one */

    for (uint16_t y = 0U; y < h; y++, row += stride) {
        const uint16_t *px = (const uint16_t *)(const void *)row;

        for (uint16_t x = 0U; x < w; x++) {
            uint32_t v = __builtin_bswap16(px[x]);

            if ((n & 1U) == 0U) {
                word = v;
            } else {
                TIKU_REG32(ESP32C3_SPI2_W(n / 2U)) = word | (v << 16);
            }
            if (++n == 32U) {
                if (tiku_esp32c3_spi_run(64U) != TIKU_SPI_OK) {
                    return TIKU_SPI_ERR_TIMEOUT;
                }
                n = 0U;
            }
        }
    }
    if (n & 1U) {
        TIKU_REG32(ESP32C3_SPI2_W(n / 2U)) = word;
    }
    return (n > 0U) ? tiku_esp32c3_spi_run(2UL * n) : TIKU_SPI_OK;
}

int tiku_display_arch_present(tiku_display_t *d, uint16_t x, uint16_t y,
                              uint16_t w, uint16_t h) {
    const uint8_t cmd = LCD_WRITE;
    static uint8_t shown;
    int rc;

    if (!lcd_up) {
        return TIKU_DISPLAY_ERR_STATE;
    }
    rc = lcd_range(LCD_COLUMNS, x, (uint16_t)(x + w - 1U));
    rc |= lcd_range(LCD_ROWS, y, (uint16_t)(y + h - 1U));
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_CS_GPIO, 0U);
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_DC_GPIO, 0U);
    rc |= tiku_spi_arch_write(&cmd, 1U);
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_DC_GPIO, 1U);
    rc |= pixels_send((const uint8_t *)d->fb + (uint32_t)y * d->stride + 2U * x,
                      d->stride, w, h);
    tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_CS_GPIO, 1U);
    if (!shown && rc == TIKU_SPI_OK) {
        /* The panel and its light come on with the first picture in place,
         * not with what its memory held at power-on. */
        rc = lcd_command(LCD_ON, NULL, 0U);
        tiku_esp32c3_gpio_set(TIKU_BOARD_LCD_LIGHT_GPIO, 1U);
        shown = 1U;
    }
    return (rc == TIKU_SPI_OK) ? TIKU_DISPLAY_OK : TIKU_DISPLAY_ERR_STATE;
}
