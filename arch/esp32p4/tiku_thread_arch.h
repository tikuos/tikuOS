/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_thread_arch.h - P4 integer worker frames and newlib state.
 *
 * Worker frames use the trap frame layout of tiku_irq_arch.h and hold no
 * floating-point state.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32P4_THREAD_ARCH_H_
#define TIKU_ESP32P4_THREAD_ARCH_H_
#include <stdint.h>
#include <hal/tiku_cpu_cores.h>
/** @brief Claim CPU0 software interrupt 0 for worker context switches. */
void tiku_thread_arch_boot(void);
/** @brief Pend a switch; callable with machine interrupts masked. */
void tiku_thread_arch_pend(void);
/** @brief Return the wrapping CPU cycle counter. */
uint32_t tiku_thread_arch_cycles(void);
/** @brief Initialize a 16-byte-aligned, integer-only machine-mode frame. */
uint32_t *tiku_thread_arch_frame_init(uint32_t *top, void (*entry)(void *),
                                      void *argument, void (*exit_fn)(void));
/** @brief Clear the C-library state of a worker slot before reuse. */
void tiku_p4_reent_init(uint8_t slot);
/** @brief Select the dedicated interrupt C-library state. */
void tiku_p4_reent_enter(void);
/** @brief Select the C-library state of the context about to resume. */
void tiku_p4_reent_leave(void);
#if TIKU_CPU_CORES > 1
/** @brief Core @p core's switch request: writing 1 raises "from CPU" source
 *         79 + @p core, writing 0 takes it back. */
#define TIKU_P4_CORE_REQUEST(core) (0x500e5010UL + 4u * (core))
/**
 * @brief On an additional core: its C-library states and its switch line.
 * @return 0, or -1 on core 0 or when the line cannot be claimed
 */
int tiku_p4_switch_core_init(void);
/** @brief Stop the other core for a fault report: CPU1 by a hardware stall,
 *         CPU0 by tiku_p4_halt_request, which its switch interrupt obeys. */
void tiku_p4_cores_stall_others(void);
/** @brief Nonzero once CPU1 has faulted: CPU0 halts at its next switch. */
extern volatile uint8_t tiku_p4_halt_request;
#endif
#endif
