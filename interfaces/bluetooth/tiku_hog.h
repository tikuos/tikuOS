/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hog.h - HID over GATT client and input API.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_HOG_H_
#define TIKU_HOG_H_
#include <stdint.h>
#include <interfaces/input/tiku_hid_report.h>
enum { TIKU_HOG_LINKS = 2 };
typedef struct {
    uint8_t connected, buttons, keys[TIKU_HID_KEYS];
    int dx, dy, wheel;
} tiku_hog_input_t;
/** @brief Start input service after the Bluetooth host initializes. */
void tiku_hog_init(int bond_store_ready);
/** @brief Suppress automatic reconnection for the disconnected device until selected again. */
int tiku_hog_disconnect(uint16_t handle);
/** @brief Advance discovery and reconnection on the Bluetooth scheduler. */
void tiku_hog_poll(uint32_t now_ms);
/** @brief Scan for nearby devices for twelve seconds. */
int tiku_hog_scan(void);
/** @brief Connect to a device selected by its on-air address. */
int tiku_hog_connect(uint8_t type, const uint8_t address[6]);
/** @brief Remove the stored bond and disconnect its active link. */
int tiku_hog_forget(unsigned slot);
/** @brief Display name of a bonded input device, or the empty string. */
const char *tiku_hog_bond_name(unsigned slot);
int tiku_hog_clear_name(unsigned slot);
void tiku_hog_save_name(unsigned slot, const char *name);
/** @brief Return whether a saved bond has a discovered keyboard input report. */
int tiku_hog_keyboard_paired(void);
unsigned tiku_hog_mouse_reports(void);
unsigned tiku_hog_keyboard_reports(void);
const char *tiku_hog_status(void);
int tiku_hog_read(tiku_hog_input_t *out);
#endif
