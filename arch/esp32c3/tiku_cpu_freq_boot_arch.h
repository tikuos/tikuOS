/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_freq_boot_arch.h - ESP32-C3 boot: watchdogs and the core clock.
 *
 * The core clock is measured by counting core cycles against SYSTIMER, which
 * runs from the crystal whatever clocks the core.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_CPU_FREQ_BOOT_ARCH_H_
#define TIKU_ESP32C3_CPU_FREQ_BOOT_ARCH_H_

#include <stdint.h>

/* Core rate the boot sets, and the one reported before it has. */
#ifndef TIKU_ESP32C3_CPU_HZ
#define TIKU_ESP32C3_CPU_HZ        160000000UL
#endif

/* Which watchdogs were running when the image got control. */
#define TIKU_ESP32C3_WDT_MWDT0     0x01U
#define TIKU_ESP32C3_WDT_MWDT1     0x02U
#define TIKU_ESP32C3_WDT_RWDT      0x04U
#define TIKU_ESP32C3_WDT_SWD       0x08U

/**
 * @brief Boot bring-up: stop the watchdogs, unroute interrupts, set the core
 *        voltage and rate.
 *
 * A start that finds the PLL forced off, as a deep sleep leaves it, powers
 * it up first.
 *
 * @note Call once, before anything attaches an interrupt line: a second call
 *       detaches them all.
 */
void tiku_cpu_boot_esp32c3_init(void);

/**
 * @brief Power the PLL up at 480 MHz from the 40 MHz crystal and have it
 *        calibrate itself.
 *
 * @note The core must be on the crystal: the call rewrites the settings of
 *       a PLL that may be the core's clock otherwise.
 */
void tiku_cpu_esp32c3_pll_on(void);

/** @brief Idle until an interrupt: the scheduler's idle hook. */
void tiku_cpu_boot_esp32c3_power_wfi_enter(void);

/** @brief Core clock in Hz, measured at boot and at each rate change; a
 *         failed measurement leaves the rate the clock tree implies. */
unsigned long tiku_cpu_esp32c3_clock_get_hz(void);

/** @brief APB clock in Hz for the kernel's SMCLK figure: the core rate,
 *         capped at 80 MHz. */
unsigned long tiku_cpu_esp32c3_smclk_get_hz(void);

/** @brief 1 when the clock could not be measured and is assumed. */
int tiku_cpu_esp32c3_clock_has_fault(void);

/** @brief TIKU_ESP32C3_WDT_* bits for the watchdogs found armed at boot. */
uint8_t tiku_cpu_esp32c3_wdt_found(void);

/** @brief SYSTIMER unit 0 (52 bits, 16 MHz); 0 when it would not latch. */
uint64_t tiku_cpu_esp32c3_systimer(void);

/*---------------------------------------------------------------------------*/
/* CORE FREQUENCY                                                            */
/*---------------------------------------------------------------------------*/

/** @brief The clock tree as the registers hold it, for `freq probe`. */
typedef struct {
    uint8_t       root;         /**< 0 XTAL, 1 PLL, 2 RC_FAST */
    uint16_t      div;          /**< core = root / div, except from the PLL */
    unsigned long cpu_hz;       /**< implied by the tree */
    unsigned long apb_hz;
} tiku_esp32c3_clock_t;

/** @brief Read the clock tree into @p out. */
void tiku_cpu_esp32c3_clock_probe(tiku_esp32c3_clock_t *out);

/** @brief 1 when @p mhz is a core rate the tree makes exactly. */
int tiku_cpu_freq_esp32c3_supported(unsigned int mhz);

/**
 * @brief Move the core to @p mhz and re-measure it.
 *
 * 160 and 80 come from the PLL, with APB at 80 MHz; 40, 20 and 10 from the
 * crystal, with APB at the core's rate.  SYSTIMER runs from the crystal at
 * every rate, and the console's USB clock from the PLL.
 *
 * @return 0, or -1 for an unsupported rate (nothing is changed)
 */
int tiku_cpu_freq_esp32c3_set(unsigned int mhz);

#endif /* TIKU_ESP32C3_CPU_FREQ_BOOT_ARCH_H_ */
