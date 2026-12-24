/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_radio_kick_arch.h - the UARTE whose transmit DMA requests the HF
 * clock for the radio: the M33's radio driver and the FLPR's firmware both
 * start it before a burst, and the M33 hands it to the FLPR with the radio.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_RADIO_KICK_ARCH_H_
#define TIKU_RADIO_KICK_ARCH_H_

#include <arch/nordic/tiku_nordic_mdk.h>

/**
 * @brief Serial unit of that UARTE: 20, 21 or 22 (make TIKU_RADIO_KICK_UARTE).
 *
 * Its pins stay disconnected.  The unit must be one the board uses for
 * nothing else: a SPIM, TWIM or UARTE of the same number is the same
 * hardware, and with the radio it goes to the FLPR, out of the M33's reach.
 */
#ifndef TIKU_RADIO_KICK_UARTE
#define TIKU_RADIO_KICK_UARTE  21
#endif

#if TIKU_RADIO_KICK_UARTE == 20
#define TIKU_RADIO_KICK_S       NRF_UARTE20_S
#define TIKU_RADIO_KICK_NS      NRF_UARTE20_NS
#define TIKU_RADIO_KICK_S_BASE  NRF_UARTE20_S_BASE
#elif TIKU_RADIO_KICK_UARTE == 21
#define TIKU_RADIO_KICK_S       NRF_UARTE21_S
#define TIKU_RADIO_KICK_NS      NRF_UARTE21_NS
#define TIKU_RADIO_KICK_S_BASE  NRF_UARTE21_S_BASE
#elif TIKU_RADIO_KICK_UARTE == 22
#define TIKU_RADIO_KICK_S       NRF_UARTE22_S
#define TIKU_RADIO_KICK_NS      NRF_UARTE22_NS
#define TIKU_RADIO_KICK_S_BASE  NRF_UARTE22_S_BASE
#else
#error "TIKU_RADIO_KICK_UARTE is 20, 21 or 22"
#endif

/** @brief The unit's slot in SPU20: bits 17:12 of its address. */
#define TIKU_RADIO_KICK_SPU20  ((TIKU_RADIO_KICK_S_BASE >> 12) & 0x3Fu)

#endif /* TIKU_RADIO_KICK_ARCH_H_ */
