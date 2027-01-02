/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_mem_hal.h - per-port memory functions and their platform routing.
 *
 * Includes the active platform's tiku_mem_arch.h and declares the memory
 * functions every port implements.  A build with no PLATFORM_* macro (host
 * tests) gets 4-byte alignment and a 32-bit size type.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_MEM_HAL_H_
#define TIKU_MEM_HAL_H_

#include <stddef.h>
#include <stdint.h>

/**
 * @def TIKU_MEM_ARCH_IN_EXCEPTION()
 * @brief Non-zero while an interrupt or exception handler runs.
 *
 * Cortex-M reads IPSR, C61/C5 read the CLIC level, and P4/S31 read their IRQ
 * dispatch state. MSP430 and host builds report 0.
 * @note A host test may define the macro first to supply its own check.
 */
#ifndef TIKU_MEM_ARCH_IN_EXCEPTION
#if defined(__arm__) || defined(__thumb__)
/** @brief Non-zero in an exception handler: IPSR holds its number. */
static inline int tiku_mem_arch_in_exception(void)
{
    uint32_t ipsr;
    __asm__ volatile ("mrs %0, ipsr" : "=r" (ipsr));
    return ipsr != 0u;
}
#define TIKU_MEM_ARCH_IN_EXCEPTION() tiku_mem_arch_in_exception()
#elif defined(PLATFORM_ESP32C6)
extern volatile uint8_t tiku_c6_in_trap;
#define TIKU_MEM_ARCH_IN_EXCEPTION() (tiku_c6_in_trap!=0)
#elif defined(PLATFORM_ESP32S31)
#include "arch/esp32s31/tiku_runtime_arch.h"
#define TIKU_MEM_ARCH_IN_EXCEPTION() (tiku_s31_in_trap != 0)
#elif defined(PLATFORM_ESP32P4)
#include "arch/esp32p4/tiku_irq_arch.h"
#define TIKU_MEM_ARCH_IN_EXCEPTION() tiku_p4_in_isr()
#elif defined(PLATFORM_ESP32C3)
#include "arch/esp32c3/tiku_crt_early.h"
#define TIKU_MEM_ARCH_IN_EXCEPTION() tiku_esp32c3_in_isr()
#elif defined(PLATFORM_ESP32C61) || defined(PLATFORM_ESP32C5)
/**
 * @brief Non-zero in an interrupt handler: mintstatus holds the CLIC level
 *        being served in its top byte, and zero outside every handler.
 *        Compiled for a host, where the CSR does not exist, it returns 0.
 */
static inline int tiku_mem_arch_in_exception(void)
{
#if defined(__riscv)
    uint32_t st;

    __asm__ volatile ("csrr %0, 0xFB1" : "=r" (st));
    return (st >> 24) != 0u;
#else
    return 0;
#endif
}
#define TIKU_MEM_ARCH_IN_EXCEPTION() tiku_mem_arch_in_exception()
#else
#define TIKU_MEM_ARCH_IN_EXCEPTION() 0
#endif
#endif

/*---------------------------------------------------------------------------*/
/* PLATFORM ROUTING                                                          */
/*---------------------------------------------------------------------------*/

#if defined(PLATFORM_MSP430)
#include "arch/msp430/tiku_mem_arch.h"
#elif defined(PLATFORM_RP2350)
#include "arch/arm-rp2350/tiku_mem_arch.h"
#elif defined(PLATFORM_AMBIQ)
#include "arch/ambiq/tiku_mem_arch.h"
#elif defined(PLATFORM_NORDIC)
#include "arch/nordic/tiku_mem_arch.h"
#elif defined(PLATFORM_STM32N6)
#include "arch/stm32n6/tiku_mem_arch.h"
#elif defined(PLATFORM_RA8P1)
#include "arch/ra8p1/tiku_mem_arch.h"
#elif defined(PLATFORM_ESP32C61)
#include "arch/esp32c61/tiku_mem_arch.h"
#elif defined(PLATFORM_ESP32C3)
#include "arch/esp32c3/tiku_mem_arch.h"
#elif defined(PLATFORM_ESP32C5)
#include "arch/esp32c5/tiku_mem_arch.h"
#elif defined(PLATFORM_ESP32P4)
#include "arch/esp32p4/tiku_mem_arch.h"
#elif defined(PLATFORM_ESP32S31)
#include "arch/esp32s31/tiku_mem_arch.h"
#endif

/*---------------------------------------------------------------------------*/
/* FALLBACK DEFAULTS (HOST OR UNKNOWN PLATFORM)                              */
/*---------------------------------------------------------------------------*/

#ifndef TIKU_MEM_ARCH_ALIGNMENT
/** Allocation alignment for a build with no port header (host tests) */
#define TIKU_MEM_ARCH_ALIGNMENT  4U
#endif

#ifndef TIKU_MEM_ARCH_SIZE_T_DEFINED
#define TIKU_MEM_ARCH_SIZE_T_DEFINED
/** Size type for arch memory calls in a build with no port header */
typedef uint32_t tiku_mem_arch_size_t;
#endif

#ifndef TIKU_MEM_ARCH_POWER_FAIL
/** 1 where the port has a supply warning tiku_mem_arch_power_fail_arm()
 *  arms; 0 here */
#define TIKU_MEM_ARCH_POWER_FAIL  0
#endif

/*---------------------------------------------------------------------------*/
/* REQUIRED PLATFORM FUNCTIONS                                               */
/*---------------------------------------------------------------------------*/

/**
 * @brief Initialize platform-specific memory hardware
 */
void tiku_mem_arch_init(void);

/**
 * @brief Zero a region through volatile writes the compiler cannot remove
 *
 * @param buf   Start of the region to wipe
 * @param len   Number of bytes to zero
 */
void tiku_mem_arch_secure_wipe(uint8_t *buf, tiku_mem_arch_size_t len);

/**
 * @brief Read from non-volatile memory into SRAM
 *
 * @param dst   SRAM destination buffer
 * @param src   NVM source address
 * @param len   Number of bytes to read
 */
void tiku_mem_arch_nvm_read(uint8_t *dst, const uint8_t *src,
                             tiku_mem_arch_size_t len);

/**
 * @brief Write from SRAM into non-volatile memory
 *
 * @param dst   NVM destination address
 * @param src   SRAM source buffer
 * @param len   Number of bytes to write
 */
void tiku_mem_arch_nvm_write(uint8_t *dst, const uint8_t *src,
                              tiku_mem_arch_size_t len);

#if !defined(PLATFORM_MSP430)
/**
 * @brief Make pending NVM writes durable (commit the mirror or write buffer).
 * @return 0 when done or nothing was pending, negative if completion was not
 *         established
 */
int tiku_mem_arch_nvm_flush_status(void);
/** @brief tiku_mem_arch_nvm_flush_status() with its result discarded. */
void tiku_mem_arch_nvm_flush(void);

/**
 * @brief The durable image as last persisted, read-only.
 *
 * A mirror port returns its mirror's image when that checks out; an in-place
 * port returns its persist partition.  NULL, with *len 0, when there is none.
 *
 * @param len  Out: image size in bytes
 */
const uint8_t *tiku_mem_arch_durable(size_t *len);

/**
 * @brief The working copy of the durable variables: .uninit on a mirror
 *        port, the persist partition's .persistent on an in-place one.
 * @param len  Out: its size in bytes
 */
uint8_t *tiku_mem_arch_durable_live(size_t *len);
#endif

#if TIKU_MEM_ARCH_POWER_FAIL
/**
 * @brief Arm the supply warning at the highest level below the supply, to
 *        call @p fn from its interrupt the first time the supply falls
 *        below it.
 *
 * The warning calls nothing when it interrupts a tiku_mem_arch_nvm_write():
 * a write @p fn makes would commit the line that one has half stored.
 *
 * @param fn  Called once a boot, in interrupt context
 * @return The level in mV; 0 when the supply is below every level and
 *         nothing is armed
 */
uint16_t tiku_mem_arch_power_fail_arm(void (*fn)(void));
#endif

#endif /* TIKU_MEM_HAL_H_ */
