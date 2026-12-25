/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_freq_boot_arch.h - nRF54L clock/power boot bring-up
 *
 * The boot clock bring-up and the clock queries the CPU HAL routes to on
 * Nordic parts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NORDIC_CPU_FREQ_BOOT_ARCH_H_
#define TIKU_NORDIC_CPU_FREQ_BOOT_ARCH_H_

/**
 * @brief Bring up the core clocks: set the core to the saved 64/128 MHz rate
 *        (the build default if none is saved), start the 32 MHz HFXO, then
 *        the cache and DC/DC.
 *
 * @note Call once at boot, before any high-frequency peripheral starts; the
 *       rate must not change on a running system.
 */
void tiku_cpu_boot_nordic_init(void);

/** @brief Peripheral clock in Hz: 16 MHz (PCLK16M), whatever the core rate. */
unsigned long tiku_cpu_nordic_smclk_get_hz(void);

/** @brief Non-zero if a clock source failed to start. */
int tiku_cpu_nordic_clock_has_fault(void);

/** @brief No-op: the core frequency is set at boot only. */
void tiku_cpu_freq_nordic_init(unsigned int cpu_freq);

/** @brief Main clock (MCLK) in Hz, read from the live hardware. */
unsigned long tiku_cpu_nordic_clock_get_hz(void);

/**
 * @brief Read the validated next-boot rate in Hz without initializing
 *        storage.
 *
 * @return The saved 64 or 128 MHz rate, or the build default
 *         (TIKU_NORDIC_CPU_MHZ) when no valid rate is saved or the image is
 *         MINIMAL=1
 * @note Callable before memory, timer and peripheral init.
 */
unsigned long tiku_cpu_nordic_target_hz(void);

/**
 * @brief Persist a 64/128 MHz rate in Hz; the running clock is unchanged.
 *
 * @return 0 when saved, -1 for any other rate, a failed write or a
 *         MINIMAL=1 image
 * @note Call from the running kernel, not from early boot.
 */
int tiku_cpu_nordic_target_set(unsigned long hz);

/** @brief Auxiliary clock (ACLK) in Hz == 32.768 kHz LFCLK. */
unsigned long tiku_cpu_nordic_aclk_get_hz(void);

/**
 * @brief Idle-mode hook: enter wait-for-interrupt (WFI).
 *
 * On a board with TIKU_BOARD_DEEP_IDLE it first requests the crystal and the
 * PLL again when a deep idle released them, and waits for both.
 */
void tiku_cpu_boot_nordic_power_wfi_enter(void);

/**
 * @brief The idle hook of `sleep deep`.
 *
 * With TIKU_BOARD_DEEP_IDLE: a sleep with the 32 MHz crystal and the PLL
 * released and an unarmed htimer stopped, or the WFI hook while the radio
 * wants the crystal (tiku_nordic_hf_want()) or is the coprocessor's.
 *
 * @note Released, the core, the UARTs and the htimer run from the internal
 *       oscillator, about 2 % off.
 * @return That hook, or tiku_cpu_boot_nordic_power_wfi_enter on a board
 *         without TIKU_BOARD_DEEP_IDLE
 */
void (*tiku_cpu_nordic_deep_hook(void))(void);

/**
 * @brief Say whether the radio wants the 32 MHz crystal.
 *
 * Nonzero @p on requests the crystal and the PLL again when a deep idle
 * released them, returns once the crystal is tuned, and keeps idle a WFI;
 * zero lets the next deep idle release them.
 */
void tiku_nordic_hf_want(int on);

/**
 * @brief Say that the coprocessor's radio session naps (@p on nonzero) or
 *        is awake again: while it naps, a radio that is the coprocessor's
 *        does not keep deep idle from releasing the crystal.
 */
void tiku_nordic_hf_nap(int on);

/**
 * @brief A driver's call before each deep idle, with interrupts masked: it
 *        disables its peripheral when nothing needs it.
 * @return 1 while the peripheral is busy and needs its clock through the
 *         sleep, else 0
 */
typedef int (*tiku_nordic_deep_rest_t)(void);

/**
 * @brief Add @p rest to the calls made before each deep idle; a call that
 *        returns 1 makes that sleep a plain WFI.
 * @return 0 (also for a call already added), or -1 when the table is full
 */
int tiku_nordic_deep_rest_add(tiku_nordic_deep_rest_t rest);

#endif /* TIKU_NORDIC_CPU_FREQ_BOOT_ARCH_H_ */
