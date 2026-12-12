/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 * tiku_touch_ready_arch.c - latch the panel's report indication on IRQ19.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_touch_ready_arch.h"
#include "tiku_ra8p1_regs.h"

void tiku_touch_ready_arch_open(void)
{
    TIKU_REG32(RA8P1_NVIC_ICER(0)) = 1UL << RA8P1_ICU_SLOT_TOUCH;
    TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_TOUCH)) = 0;
    TIKU_REG8(RA8P1_PWPR_S) = 0;
    TIKU_REG8(RA8P1_PWPR_S) = RA8P1_PWPR_PFSWE;
    TIKU_REG32(RA8P1_PFS(1, 11)) = RA8P1_PFS_PCR | RA8P1_PFS_ISEL;
    TIKU_REG8(RA8P1_PWPR_S) = RA8P1_PWPR_B0WI;
    TIKU_REG8(RA8P1_ICU_IRQCR_B(19)) = RA8P1_ICU_IRQCR_RISING;
    TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_TOUCH)) = RA8P1_EVENT_IRQ19;
}

int tiku_touch_ready_arch_take(void)
{
    if (!(TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_TOUCH)) & RA8P1_ICU_IELSR_IR)) {
        return 0;
    }
    TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_TOUCH)) = RA8P1_EVENT_IRQ19;
    (void)TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_TOUCH));
    TIKU_REG32(RA8P1_NVIC_ICPR(0)) = 1UL << RA8P1_ICU_SLOT_TOUCH;
    return 1;
}

void tiku_touch_ready_arch_close(void)
{
    TIKU_REG32(RA8P1_ICU_IELSR(RA8P1_ICU_SLOT_TOUCH)) = 0;
    TIKU_REG32(RA8P1_NVIC_ICPR(0)) = 1UL << RA8P1_ICU_SLOT_TOUCH;
}
