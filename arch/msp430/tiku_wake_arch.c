/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_wake_arch.c - MSP430 backend for the wake-source HAL.
 *
 * Reports which wake sources are armed: the two timers, UART RX, the WDT
 * interval interrupt and GPIO edges.  Every register access is guarded by
 * its OFS_<reg> macro, as the note below explains.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The guards test OFS_<reg>, a macro defined exactly for the registers the
 * device has.  PxIE, UCxIE and SFRIE1 are sfr_b()/sfr_w() symbols, not
 * macros, so defined(P1IE) is false under msp430-elf-gcc even where the
 * register exists, and a guard on it drops that source from the query.
 */


#include <hal/tiku_wake_hal.h>
#include <tiku.h>
#include <msp430.h>
#include <string.h>

void
tiku_wake_arch_query(tiku_wake_sources_t *out)
{
    uint8_t armed;

    if (out == NULL) {
        return;
    }

    memset(out, 0, sizeof(*out));

    /* System tick (Timer A0, up mode) */
    if ((TA0CTL & MC__UP) != 0) {
        out->sources |= TIKU_WAKE_SYSTICK;
    }

    /* Hardware timer (Timer A1) */
    if ((TA1CTL & MC_3) != 0) {
        out->sources |= TIKU_WAKE_HTIMER;
    }

    /* UART RX on the board's console module: its start-bit interrupt, which
     * the console driver enables while a hook is set (the DMA takes the
     * bytes). */
#if (TIKU_BOARD_UART_MODULE + 0) == 1
#if defined(OFS_UCA1IE) && defined(UCSTTIE)
    if ((UCA1IE & UCSTTIE) != 0) {
        out->sources |= TIKU_WAKE_UART_RX;
    }
#endif
#elif defined(OFS_UCA0IE) && defined(UCSTTIE)
    if ((UCA0IE & UCSTTIE) != 0) {
        out->sources |= TIKU_WAKE_UART_RX;
    }
#endif

    /* Watchdog interval-mode interrupt */
#if defined(OFS_SFRIE1) && defined(WDTIE)
    if ((SFRIE1 & WDTIE) != 0) {
        out->sources |= TIKU_WAKE_WDT;
    }
#endif

    /* GPIO edge IRQs.  An edge armed on any port sets TIKU_WAKE_GPIO; the
     * HAL's per-port array has TIKU_WAKE_MAX_GPIO_PORTS entries, which hold
     * the masks of P1 to P4. */
#if defined(OFS_P1IE)
    out->gpio_ie[0] = P1IE;
#endif
#if defined(OFS_P2IE)
    out->gpio_ie[1] = P2IE;
#endif
#if defined(OFS_P3IE)
    out->gpio_ie[2] = P3IE;
#endif
#if defined(OFS_P4IE)
    out->gpio_ie[3] = P4IE;
#endif

    armed = (uint8_t)(out->gpio_ie[0] | out->gpio_ie[1] |
                      out->gpio_ie[2] | out->gpio_ie[3]);
#if defined(OFS_P5IE)
    armed |= P5IE;
#endif
#if defined(OFS_P6IE)
    armed |= P6IE;
#endif
#if defined(OFS_P7IE)
    armed |= P7IE;
#endif
#if defined(OFS_P8IE)
    armed |= P8IE;
#endif
    if (armed != 0u) {
        out->sources |= TIKU_WAKE_GPIO;
    }
}
