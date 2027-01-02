/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_p4x_flash_layout.h - Flash ranges of the P4X desktop image from flash_layout_p4x.def.
 *
 * Each TIKU_P4_FLASH_RANGE(name, start, end) line of the file becomes
 * TIKU_P4X_FLASH_<name>_START and _END, the end exclusive.  Plain TikuOS on
 * this board uses flash_layout.def; tools/esp32p4_layout.py reads both.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_P4X_FLASH_LAYOUT_H_
#define TIKU_P4X_FLASH_LAYOUT_H_
#define TIKU_P4_FLASH_RANGE(name, start, end) \
    TIKU_P4X_FLASH_##name##_START = start, TIKU_P4X_FLASH_##name##_END = end,
enum {
#include "flash_layout_p4x.def"
};
#undef TIKU_P4_FLASH_RANGE
#endif
