/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hid_report.h - HID input report descriptions.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_HID_REPORT_H_
#define TIKU_HID_REPORT_H_
#include <stdint.h>
#include <stddef.h>

enum { TIKU_HID_FIELDS = 96, TIKU_HID_REPORT_IDS = 16, TIKU_HID_KEYS = 32 };
typedef struct {
    uint16_t bit, count, page, usage, last;
    uint8_t width, flags, signed_value;
} tiku_hid_field_t;
typedef struct {
    uint16_t bits;
    uint8_t id, mouse, keyboard;
} tiku_hid_format_t;
typedef struct {
    tiku_hid_format_t formats[TIKU_HID_REPORT_IDS];
    tiku_hid_field_t fields[TIKU_HID_FIELDS];
    uint8_t owner[TIKU_HID_FIELDS], formats_used, fields_used;
} tiku_hid_map_t;
typedef struct {
    int dx, dy, wheel;
    uint8_t buttons, mouse, keyboard, keys[TIKU_HID_KEYS];
} tiku_hid_input_t;

/** @brief Parse the Input items in a HID Report Map. Returns zero on success. */
int tiku_hid_parse(tiku_hid_map_t *map, const uint8_t *bytes, size_t count);
/** @brief Decode the report selected by its GATT Report Reference ID. */
int tiku_hid_decode(const tiku_hid_map_t *map, unsigned id, const uint8_t *data, size_t length,
                    tiku_hid_input_t *out);
#endif
