/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_start_arch.h - ESP32-C3 guard over a start from flash.
 *
 * A start that resets or hangs before the scheduler has handled its first
 * events is followed by the ROM's download mode, where the host can install
 * another image.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_START_ARCH_H_
#define TIKU_ESP32C3_START_ARCH_H_

/**
 * @brief Mark this start as unproven and give it 8 s, or enter download mode
 *        when the start before it was never proven.
 *
 * Does nothing for an image the ROM loaded in download mode.
 *
 * @note Call first after .bss is clear: it touches no clock, pin or USB
 *       register.
 */
void tiku_esp32c3_start_guard(void);

/** @brief The start is proven: drop the mark and stop the guard's watchdog. */
void tiku_esp32c3_start_proven(void);

/** @brief 1 while the guard's watchdog runs. */
int tiku_esp32c3_start_guarded(void);

/** @brief Reset into the ROM's download mode over USB. */
__attribute__((noreturn)) void tiku_esp32c3_download_mode(void);

#endif /* TIKU_ESP32C3_START_ARCH_H_ */
