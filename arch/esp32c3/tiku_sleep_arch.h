/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_sleep_arch.h - ESP32-C3 light sleep and deep sleep.
 *
 * Both stop the crystal and the PLL, and the USB port with them: the console
 * leaves the host's bus and comes back after the wake.  The RTC timer, on the
 * 136 kHz oscillator, keeps the time meanwhile.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_SLEEP_ARCH_H_
#define TIKU_ESP32C3_SLEEP_ARCH_H_

#include <stdint.h>

/* What ended a sleep, as tiku_esp32c3_light_sleep() and _wake_cause() give
 * it. */
#define TIKU_ESP32C3_WAKE_GPIO      (1UL << 2)
#define TIKU_ESP32C3_WAKE_TIMER     (1UL << 3)

/** @brief Light sleep may also end on GPIO9, the knob's button, held low. */
#define TIKU_ESP32C3_NAP_PIN        (1U << 0)

/** @brief The RTC timer's count: it runs through sleep and every reset but a
 *         power-on. */
uint64_t tiku_esp32c3_lp_ticks(void);

/** @brief The RTC timer's rate, measured against SYSTIMER at each sleep. */
uint32_t tiku_esp32c3_lp_hz(void);

/**
 * @brief Light sleep: all but the RTC block stops, and RAM and the registers
 *        are kept.
 *
 * Ends after @p us or, with TIKU_ESP32C3_NAP_PIN in @p flags, on the button.
 * SYSTIMER, which stops, is then moved on by the time that passed.
 *
 * @param us  Microseconds, 1000 or more
 * @return The wake cause, or 0 when a wake was already waiting or a hold is
 *         taken
 * @note A wake that never comes ends in a reset 2 s late.
 */
uint32_t tiku_esp32c3_light_sleep(uint64_t us, unsigned flags);

/**
 * @brief Deep sleep: SRAM is lost, and the wake, after @p us, is a reset.
 *
 * @param us  Microseconds; less than 1000 counts as 1000
 * @note The caller makes durable state safe first.
 */
void tiku_esp32c3_deep_sleep(uint64_t us) __attribute__((noreturn));

/**
 * @brief Take (@p on non-zero) or give back a hold that refuses the sleeps;
 *        holds are counted.
 *
 * The radio driver holds it while the modem needs the PLL and its power.
 */
void tiku_esp32c3_sleep_hold(int on);

/** @brief Non-zero while a hold is taken. */
int tiku_esp32c3_sleep_held(void);

/** @brief Record why this boot began.  @note Call once, early in a boot. */
void tiku_esp32c3_sleep_boot(void);

/** @brief The wake cause when this boot is a deep sleep's wake, else 0. */
uint32_t tiku_esp32c3_wake_cause(void);

/** @brief The RTC timer as this boot began: after a wake, when it woke. */
uint64_t tiku_esp32c3_boot_lp_ticks(void);

#endif /* TIKU_ESP32C3_SLEEP_ARCH_H_ */
