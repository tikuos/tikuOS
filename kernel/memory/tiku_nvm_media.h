/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_nvm_media.h - the medium under a port's NVM, as one descriptor.
 *
 * A port states four facts once, in arch/<port>/tiku_nvm_media_arch.h: the
 * program unit, what a power cut leaves in it, the programs it is rated for
 * and the erase unit.  Store geometry and wear rules derive from them.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_NVM_MEDIA_H_
#define TIKU_NVM_MEDIA_H_

#include <stdint.h>

/*---------------------------------------------------------------------------*/
/* WHAT A CUT LEAVES                                                         */
/*---------------------------------------------------------------------------*/

/* What a power cut during a program leaves in the unit being written. */
#define TIKU_NVM_TEAR_NONE  0u   /**< the unit lands whole or stays as it was   */
#define TIKU_NVM_TEAR_BYTE  1u   /**< a prefix of the bytes written has landed  */
#define TIKU_NVM_TEAR_LINE  2u   /**< every byte of the unit may read as anything */

/*---------------------------------------------------------------------------*/
/* THE PORT'S FACTS                                                          */
/*---------------------------------------------------------------------------*/

/*
 * Each port's header defines TIKU_NVM_MEDIA_UNIT (bytes, a power of two),
 * TIKU_NVM_MEDIA_TEAR, TIKU_NVM_MEDIA_ENDURANCE (programs one unit is rated
 * for; 0 when the medium states no limit) and TIKU_NVM_MEDIA_ERASE (bytes
 * erased as one, 0 where a unit is rewritten in place). A storage-free
 * profile defines TIKU_NVM_MEDIA_DISABLED with zero geometry and NVM off.
 */
#if defined(PLATFORM_NORDIC)
#include "arch/nordic/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_AMBIQ)
#include "arch/ambiq/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_RA8P1)
#include "arch/ra8p1/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_MSP430)
#include "arch/msp430/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_RP2350)
#include "arch/arm-rp2350/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_STM32N6)
#include "arch/stm32n6/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_ESP32C61)
#include "arch/esp32c61/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_ESP32C3)
#include "arch/esp32c3/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_ESP32C5)
#include "arch/esp32c5/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_ESP32P4)
#include "arch/esp32p4/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_ESP32C6)
#include "arch/esp32c6/tiku_nvm_media_arch.h"
#elif defined(PLATFORM_ESP32S31)
#include "arch/esp32s31/tiku_nvm_media_arch.h"
#elif defined(__arm__) || defined(__riscv) || defined(__MSP430__)
#error "tiku_nvm_media: this port has no arch/<port>/tiku_nvm_media_arch.h"
#else
/* A host build: a 4-byte word that tears byte by byte, with no limit. */
#define TIKU_NVM_MEDIA_HOST       1
#define TIKU_NVM_MEDIA_UNIT       4u
#define TIKU_NVM_MEDIA_TEAR       TIKU_NVM_TEAR_BYTE
#define TIKU_NVM_MEDIA_ENDURANCE  0ul
#define TIKU_NVM_MEDIA_ERASE      0u
#endif

#if defined(TIKU_NVM_MEDIA_DISABLED)
#if !defined(TIKU_MEM_NVM_ENABLE) || TIKU_MEM_NVM_ENABLE || \
    TIKU_NVM_MEDIA_UNIT != 0u || TIKU_NVM_MEDIA_ERASE != 0u
#error "tiku_nvm_media: an absent medium requires NVM off and zero geometry"
#endif
#else
#if (TIKU_NVM_MEDIA_UNIT < 2u) || \
    ((TIKU_NVM_MEDIA_UNIT & (TIKU_NVM_MEDIA_UNIT - 1u)) != 0u)
#error "tiku_nvm_media: the program unit is a power of two of at least 2"
#endif
#if TIKU_NVM_MEDIA_TEAR > TIKU_NVM_TEAR_LINE
#error "tiku_nvm_media: the tear is one of TIKU_NVM_TEAR_NONE, _BYTE, _LINE"
#endif
#if (TIKU_NVM_MEDIA_ERASE % TIKU_NVM_MEDIA_UNIT) != 0u
#error "tiku_nvm_media: the erase unit is a multiple of the program unit"
#endif
#endif

/*---------------------------------------------------------------------------*/
/* WHAT DERIVES FROM THEM                                                    */
/*---------------------------------------------------------------------------*/

/** @brief Non-zero where a unit is rewritten in place, with no erase. */
#define TIKU_NVM_MEDIA_IN_PLACE \
    (TIKU_NVM_MEDIA_UNIT != 0u && TIKU_NVM_MEDIA_ERASE == 0u)

/** @brief Writes to one place at which the wear check warns: half the
 *         rating, or 0 where the medium states no limit. */
#define TIKU_NVM_WEAR_THRESHOLD  (TIKU_NVM_MEDIA_ENDURANCE / 2ul)

/** @brief Initialiser of a tiku_nvm_media_t holding this port's facts. */
#define TIKU_NVM_MEDIA_INIT \
    { TIKU_NVM_MEDIA_UNIT, (uint8_t)TIKU_NVM_MEDIA_TEAR, 0u, \
      TIKU_NVM_MEDIA_ENDURANCE, TIKU_NVM_MEDIA_ERASE }

/** @brief One of the TIKU_NVM_TEAR_* values. */
typedef uint8_t tiku_nvm_tear_t;

/**
 * @brief The medium under one NVM extent.
 *
 * `unit` is the program granule: a line on RRAM and MRAM (16 bytes, 32 on
 * the RA8P1), the architecture word on FRAM, a page on flash, where
 * `erase_unit` is the sector erased before a rewrite.
 */
typedef struct {
    uint16_t unit;        /**< program granule in bytes, a power of two        */
    uint8_t  tear;        /**< tiku_nvm_tear_t                                 */
    uint8_t  reserved;
    uint32_t endurance;   /**< programs one unit is rated for; 0: no limit     */
    uint32_t erase_unit;  /**< bytes erased as one; 0: rewritten in place      */
} tiku_nvm_media_t;

/** @brief This port's descriptor, the facts of TIKU_NVM_MEDIA_INIT. */
const tiku_nvm_media_t *tiku_nvm_media(void);

/*---------------------------------------------------------------------------*/
/* PACE                                                                      */
/*---------------------------------------------------------------------------*/

/** @brief Days a durable value lasts where its owner declares no life: ten
 *         years. */
#ifndef TIKU_NVM_LIFE_DAYS
#define TIKU_NVM_LIFE_DAYS  3650u
#endif

/**
 * @brief Shortest interval, in seconds, between writes that lets @p m last
 *        @p life_days.
 *
 * Each write programs its busiest unit @p per_visit times, and the writes
 * rotate over @p spread places, so one place takes per_visit programs every
 * spread writes; 0 for @p spread counts as 1.
 *
 * @return 0 where the medium states no limit; at most UINT32_MAX
 */
static inline uint32_t tiku_nvm_pace_s(const tiku_nvm_media_t *m,
                                       uint32_t per_visit, uint32_t spread,
                                       uint32_t life_days)
{
    uint64_t need, room;

    if (m == 0 || m->endurance == 0u) {
        return 0u;
    }
    need = (uint64_t)life_days * 86400u * per_visit;
    room = (uint64_t)m->endurance * (spread ? spread : 1u);
    need = (need + room - 1u) / room;
    return (need > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)need;
}

/**
 * @brief Places that writes made @p per_hour times an hour must rotate over
 *        for @p m to last @p life_days, each programming its place
 *        @p per_visit times.
 *
 * @return 0 where the medium states no limit or the rate or the life is 0;
 *         at most UINT32_MAX
 */
static inline uint32_t tiku_nvm_spread_for(const tiku_nvm_media_t *m,
                                           uint32_t per_visit,
                                           uint32_t per_hour,
                                           uint32_t life_days)
{
    uint64_t n;

    if (m == 0 || m->endurance == 0u || per_hour == 0u || life_days == 0u) {
        return 0u;
    }
    n = (uint64_t)per_hour * 24u * life_days * per_visit;
    n = (n + m->endurance - 1u) / m->endurance;
    return (n > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)n;
}

#endif /* TIKU_NVM_MEDIA_H_ */
