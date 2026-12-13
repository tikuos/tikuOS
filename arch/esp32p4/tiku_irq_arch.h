/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_irq_arch.h - P4 machine interrupt state and non-nested CLIC dispatch.
 *
 * CPU0 lines 0..31 each take one interrupt-matrix source and one handler.
 * The TIKU_P4_FRAME_* offsets give the trap frame tiku_crt_early.S builds.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32P4_IRQ_ARCH_H_
#define TIKU_ESP32P4_IRQ_ARCH_H_

#ifndef TIKU_P4_HWLOOP_ENABLE
#define TIKU_P4_HWLOOP_ENABLE 0
#endif
#if TIKU_P4_HWLOOP_ENABLE
#define TIKU_P4_FRAME_SIZE   544
#else
#define TIKU_P4_FRAME_SIZE   512
#endif
#define TIKU_P4_FRAME_PC     128
#define TIKU_P4_FRAME_STATUS 132
#define TIKU_P4_FRAME_CAUSE  136
#define TIKU_P4_FRAME_FPU    140    /* 1 when f0-f31 and fcsr follow */
#define TIKU_P4_FRAME_F0     144
#define TIKU_P4_FRAME_FCSR   272
#define TIKU_P4_FRAME_PIE    276    /* 1 when the PIE registers follow */
#define TIKU_P4_FRAME_PIE_STATE 280 /* CSR 0x7F2 at entry, written back */
#define TIKU_P4_FRAME_PIE_CFG 284   /* vector load/store configuration */
#define TIKU_P4_FRAME_PIE_REGS 288  /* q0-q7, qacc, ua_state, xacc: 216 B */
#define TIKU_P4_PIE_STATE_CSR 0x7F2 /* 0 off, 1 initial, 2 clean, 3 dirty */
#define TIKU_P4_FRAME_HWLOOP_STATE 512
#define TIKU_P4_FRAME_HWLOOP_REGS 516 /* start, end, count for loops 0 and 1 */
#define TIKU_P4_HWLOOP_STATE_CSR 0x7F1
#define TIKU_P4_HWLOOP_START0_CSR 0x7C6
#define TIKU_P4_HWLOOP_END0_CSR   0x7C7
#define TIKU_P4_HWLOOP_COUNT0_CSR 0x7C8
#define TIKU_P4_HWLOOP_START1_CSR 0x7C9
#define TIKU_P4_HWLOOP_END1_CSR   0x7CA
#define TIKU_P4_HWLOOP_COUNT1_CSR 0x7CB
#define TIKU_P4_MSTATUS_FS   0x6000u    /* 1 initial, 2 clean, 3 dirty */
#define TIKU_P4_MSTATUS_FS_INITIAL 0x2000u

#ifndef __ASSEMBLER__
#include <stdint.h>

typedef void (*tiku_p4_isr_t)(void);
typedef uint32_t *(*tiku_p4_switch_t)(uint32_t *frame);

/** @brief Save mstatus and mask interrupts; nested calls require LIFO restores.
 */
#ifndef TIKU_P4_IRQ_SAVE
static inline uint32_t tiku_p4_irq_save(void)
{
    uint32_t state;
    __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(state)::"memory");
    return state;
}
#define TIKU_P4_IRQ_SAVE() tiku_p4_irq_save()
#endif

/** @brief Restore the saved MIE bit without modifying other mstatus bits. */
#ifndef TIKU_P4_IRQ_RESTORE
static inline void tiku_p4_irq_restore(uint32_t state)
{
    if (state & 8u) {
        __asm__ volatile("csrsi mstatus, 8" ::: "memory");
    } else {
        __asm__ volatile("csrci mstatus, 8" ::: "memory");
    }
}
#define TIKU_P4_IRQ_RESTORE(state) tiku_p4_irq_restore(state)
#endif

/** @brief Disable and unroute CLIC sources; leave machine interrupts masked. */
void tiku_p4_irq_init(void);
/** @brief Claim a disabled, level-triggered line; return -1 on invalid or busy
 * input. */
int tiku_p4_irq_attach(unsigned line, unsigned source, unsigned priority,
                       tiku_p4_isr_t handler);
/** @brief Enable an attached line, or disable a line; return -1 on invalid
 * input. */
int tiku_p4_irq_enable(unsigned line, int enabled);
/** @brief Return nonzero when a line still has the specified source and
 * handler. */
int tiku_p4_irq_owned(unsigned line, unsigned source, tiku_p4_isr_t handler);
/** @brief Disable and unroute a line, then release its handler and source. */
void tiku_p4_irq_detach(unsigned line);
/** @brief Dispatch an external CLIC ID or disable an unclaimed ID. */
void tiku_p4_irq_dispatch(uint32_t id);
/** @brief Return the number of interrupts received without a handler. */
uint32_t tiku_p4_irq_unclaimed(void);
/** @brief Whether the CPU is currently dispatching an interrupt handler. */
int tiku_p4_in_isr(void);
/** @brief Claim a frame-switching line at priority 1; return -1 if occupied. */
int tiku_p4_irq_attach_switch(unsigned line, unsigned source,
                              tiku_p4_switch_t handler);
/** @brief Dispatch an IRQ and return the context frame selected for resumption.
 */
uint32_t *tiku_p4_irq_dispatch_frame(uint32_t id, uint32_t *frame);
#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
/**
 * @brief On an additional core: clear its CLIC lines and matrix map and route
 *        @p source to switch line @p line, which core 0 claimed.
 * @return 0, or -1 on core 0 or for a line that is not the switch line
 * @note Leaves the calling core's interrupts masked.
 */
int tiku_p4_irq_core_init(unsigned line, unsigned source);
#endif

#endif
#endif
