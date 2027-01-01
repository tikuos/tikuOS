/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crt_early.h - ESP32-C3 startup and trap entry points.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_CRT_EARLY_H_
#define TIKU_ESP32C3_CRT_EARLY_H_

#include <stdint.h>

/* The trap frame, in words: every integer register but zero, sp, gp and tp,
 * then the CSRs mret depends on.  A thread switch resumes another frame. */
#define TIKU_ESP32C3_F_RA          0U
#define TIKU_ESP32C3_F_A0          6U
#define TIKU_ESP32C3_F_MEPC        28U
#define TIKU_ESP32C3_F_MSTATUS     29U
#define TIKU_ESP32C3_F_MCAUSE      30U
#define TIKU_ESP32C3_FRAME_WORDS   32U
#define TIKU_ESP32C3_FRAME_BYTES   (TIKU_ESP32C3_FRAME_WORDS * 4U)

/* Handlers never nest (MIE stays off in them), so one stack serves all. */
#define TIKU_ESP32C3_ISR_STACK_WORDS 512U

/** @brief Image entry the ROM jumps to (ENTRY in the linker script). */
void tiku_esp32c3_reset_handler(void);

/** @brief C half of the entry: .data, .bss, the trap table, the cycle
 *         counter, main(). */
void tiku_esp32c3_c_start(void) __attribute__((noreturn));

/** @brief The table mtvec points at: 32 jumps to the trap entry. */
void tiku_esp32c3_trap_table(void);

/** @brief The trap entry: saves the context, runs tiku_esp32c3_trap(). */
void tiku_esp32c3_trap_entry(void);

/**
 * @brief Handle one trap; exceptions print a [TM:FAULT] line, then go to
 *        tiku_esp32c3_fault().
 *
 * @param frame  The saved context
 * @return The frame to resume
 */
uint32_t *tiku_esp32c3_trap(uint32_t *frame);

/**
 * @brief Interrupt hook: tiku_irq_arch.c defines it, and a weak default in
 *        tiku_crt_early.c returns @p frame.
 *
 * @param line   Interrupt line from mcause, 1..31
 * @param frame  The saved context
 * @return The frame to resume
 */
uint32_t *tiku_esp32c3_irq_dispatch(uint32_t line, uint32_t *frame);

/** @brief Non-zero while a handler runs: the stack is the ISR stack. */
int tiku_esp32c3_in_isr(void);

/** @brief Called after an exception's dump: the weak default parks, and
 *         tiku_fault_arch.c's version records the fault and resets. */
void tiku_esp32c3_fault(uint32_t *frame, uint32_t cause)
    __attribute__((noreturn));

/**
 * @brief Initialize a worker slot's newlib state; call before the worker's
 *        first switch.
 *
 * Reclaims the state a previous worker in the slot left.  The first call
 * records the running state as the kernel's; from then on trap entry and
 * exit switch between interrupt, kernel and worker state.
 *
 * @param slot  Thread slot; a slot at or past TIKU_THREADS_MAX is ignored
 */
void tiku_esp32c3_reent_init(uint8_t slot);

#endif /* TIKU_ESP32C3_CRT_EARLY_H_ */
