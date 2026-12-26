/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_ble_adv.c - BLE broadcaster/observer facade, nRF54L backend.
 *
 * Implements tiku_ble_adv.h on the on-die 2.4 GHz RADIO, compiled only where
 * the build maps a broadcast-capable radio to TIKU_HAS_BLE_ADV.  The beacon is
 * a callback timer in the arming process's context, or runs on the FLPR.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <interfaces/bluetooth/tiku_ble_adv.h>

#if TIKU_BLE_ADV_PRESENT

#include <arch/nordic/tiku_radio_arch.h>
#if (TIKU_FLPR_ENABLE + 0)
#include <arch/nordic/tiku_flpr_arch.h>    /* beacon offload               */
#include <hal/tiku_ieee154_hal.h>          /* its listen gives way         */
#endif
#include <arch/nordic/tiku_timer_arch.h>   /* TIKU_CLOCK_ARCH_SECOND        */
#include <kernel/timers/tiku_clock.h>
#include <kernel/timers/tiku_timer.h>
#include <kernel/cpu/tiku_common.h>        /* tiku_common_unique_id         */
#include <string.h>

/* BLE advInterval legal range for legacy non-connectable advertising. */
#define BLE_ADV_INTERVAL_MIN_MS   100u
#define BLE_ADV_INTERVAL_MAX_MS   10240u
#define BLE_ADV_INTERVAL_DFLT_MS  1000u

/*---------------------------------------------------------------------------*/
/* BEACON STATE                                                              */
/*---------------------------------------------------------------------------*/

static uint8_t  adv_pdu[48] __attribute__((aligned(4))); /* radio DMA source */
static uint8_t  adv_pdu_len;
static struct tiku_timer adv_timer;
static char     adv_name[TIKU_BLE_ADV_NAME_CAP + 1];
static uint8_t  adv_data[TIKU_BLE_ADV_DATA_CAP];
static uint8_t  adv_data_len;       /* telemetry payload, for readback     */
static uint16_t adv_interval_ms;
static uint8_t  adv_on;
static uint32_t adv_burst_count;
static uint8_t  radio_inited;

#if (TIKU_FLPR_ENABLE + 0)
static uint8_t  adv_offloaded;      /* beacon runs on the FLPR             */

/** @brief Stop offload and preserve its final burst count before rearming. */
static void adv_offload_stop(void)
{
    if (adv_offloaded) {
        tiku_flpr_arch_beacon_stop();
        adv_burst_count += tiku_flpr_arch_beacon_bursts();
        adv_offloaded = 0u;
    }
}
#endif

/* Last-scan summary for /sys/radio observability. */
static uint8_t               scan_last_count;
static tiku_ble_adv_report_t scan_last_best;
static uint8_t               scan_have_best;

/* Ownership arbiter: claims are denied, never queued.  radio_owner is the
 * gate; adv_offloaded only tracks the FLPR hand-off. */
static uint8_t radio_owner;             /* tiku_ble_adv_owner_t            */

tiku_ble_adv_owner_t tiku_ble_adv_owner(void)
{
    return (tiku_ble_adv_owner_t)radio_owner;
}

const char *tiku_ble_adv_owner_str(void)
{
    static const char *names[8] = {
        "idle", "beacon", "beacon-flpr", "scan", "observe",
        "beacon+observe", "conn", "154",
    };
    return names[radio_owner];
}

/* 1 while 802.15.4 runs beside the FLPR's Bluetooth job: its claim was
 * given under CONN, or CONN was given over it. */
static uint8_t radio_154_beside;

/* The FLPR serial link claims the whole radio (NonSecure, on the
 * coprocessor) for the connection's lifetime -- no time-division with a
 * beacon/observer.  Claim from IDLE, or over 802.15.4 where the firmware
 * lends that the radio in its naps; the beacon/observe starts refuse while
 * CONN is held (below). */
int tiku_ble_adv_conn_claim(void)
{
#if (TIKU_FLPR_ENABLE + 0) && (TIKU_HAS_154 + 0)
    if (radio_owner == TIKU_BLE_ADV_OWNER_154) {
        tiku_ieee154_arch_yield();          /* its listen opens in the naps */
        radio_154_beside = 1u;
        radio_owner = (uint8_t)TIKU_BLE_ADV_OWNER_CONN;
        return 0;
    }
#endif
    if (radio_owner != TIKU_BLE_ADV_OWNER_IDLE) {
        return -1;
    }
    radio_owner = (uint8_t)TIKU_BLE_ADV_OWNER_CONN;
    return 0;
}

void tiku_ble_adv_conn_release(void)
{
    if (radio_owner == TIKU_BLE_ADV_OWNER_CONN) {
        /* 802.15.4 beside the job keeps the radio after it. */
        radio_owner = (uint8_t)(radio_154_beside ? TIKU_BLE_ADV_OWNER_154
                                                 : TIKU_BLE_ADV_OWNER_IDLE);
        radio_154_beside = 0u;
    }
}

/* 802.15.4 mode-switches the shared RADIO wholesale, so it takes the same
 * exclusive claim -- refusing while a beacon or the observer holds it, and
 * blocking them while it runs (same IDLE gate below).  Under the FLPR's job
 * it is given beside it, where the driver borrows the radio in the
 * firmware's naps. */
int tiku_ble_adv_154_claim(void)
{
#if (TIKU_FLPR_ENABLE + 0)
    if (radio_owner == TIKU_BLE_ADV_OWNER_CONN && !radio_154_beside &&
        tiku_flpr_arch_radio_shared()) {
        radio_154_beside = 1u;
        return 0;
    }
#endif
    if (radio_owner != TIKU_BLE_ADV_OWNER_IDLE) {
        return -1;
    }
    radio_owner = (uint8_t)TIKU_BLE_ADV_OWNER_154;
    return 0;
}

void tiku_ble_adv_154_release(void)
{
    if (radio_154_beside) {
        radio_154_beside = 0u;
    } else if (radio_owner == TIKU_BLE_ADV_OWNER_154) {
        radio_owner = (uint8_t)TIKU_BLE_ADV_OWNER_IDLE;
    }
}

/** @brief Initialise the radio on first use. */
static void adv_radio_init_once(void)
{
    if (!radio_inited) {
        tiku_radio_arch_init();
        radio_inited = 1u;
    }
}

/**
 * @brief Random static device address (Core spec: two MSBs = 11), derived from
 *        the FICR device ID so every board is distinct yet stable across boots.
 */
static void adv_random_addr(uint8_t addr[6])
{
    /* The same random static address as the host stack's (tiku_bt), so a
     * scanner sees the board's beacon and its connectable advert as one
     * device: the unique id, its first octet flipped, the top bits set. */
    tiku_common_unique_id(addr, 6u);
    addr[0] ^= 0x5Au;
    addr[5] |= 0xC0u;
}

/**
 * @brief Send one 3-channel burst.
 *
 * In combined mode it borrows the radio from a running observer (disarm RX),
 * bursts and hands it back (re-arm RX, ring intact); cooperative dispatch
 * never runs it inside the observer's tick, so the borrow needs no lock.
 */
static void beacon_burst(void)
{
    if (radio_owner == TIKU_BLE_ADV_OWNER_BEACON_OBSERVE) {
        tiku_radio_arch_scan_pause();
        tiku_radio_arch_adv_send(adv_pdu, adv_pdu_len);
        tiku_radio_arch_scan_resume();
    } else {
        tiku_radio_arch_adv_send(adv_pdu, adv_pdu_len);
    }
    adv_burst_count++;
}

/**
 * @brief Beacon timer callback, in the arming process's context; re-arms
 *        drift-free.  The per-burst HF clock request that keeps a post-sleep
 *        burst decodable lives in the arch send path.
 */
static void adv_burst_cb(void *ptr)
{
    (void)ptr;
    beacon_burst();
    tiku_timer_reset(&adv_timer);
}

int tiku_ble_adv_available(void)
{
    return 1;
}

int tiku_ble_adv_beacon(const char *name, uint16_t interval_ms)
{
    return tiku_ble_adv_beacon_data(name, interval_ms, (const uint8_t *)0,
                                    0u);
}

int tiku_ble_adv_beacon_data(const char *name, uint16_t interval_ms,
                             const uint8_t *data, uint8_t data_len)
{
    uint8_t ad[31], addr[6];
    uint8_t adlen = 0u, nlen;
    tiku_clock_time_t ticks;
    /* Arbiter: a beacon and the background observer time-divide one
     * radio, so starting a beacon while OBSERVE is allowed and
     * transitions to the combined owner.  obs_active also forces the
     * M33-timer path below -- the FLPR beacon drives the radio
     * NonSecure continuously and cannot coexist with an M33 observer. */
    uint8_t obs_active = (radio_owner == TIKU_BLE_ADV_OWNER_OBSERVE ||
                          radio_owner == TIKU_BLE_ADV_OWNER_BEACON_OBSERVE);

    /* SCAN, CONN and 802.15.4 are refused: a blocking scan holds the radio
     * until it returns, a serial connection drives the radio NonSecure on
     * the FLPR for its whole lifetime, and 802.15.4 has the RADIO in
     * another MODE. */
    if (radio_owner == TIKU_BLE_ADV_OWNER_SCAN ||
        radio_owner == TIKU_BLE_ADV_OWNER_CONN ||
        radio_owner == TIKU_BLE_ADV_OWNER_154) {
        return -1;
    }

    if (name == (const char *)0 || name[0] == '\0') {
        name = "tikuOS";
    }
    nlen = (uint8_t)strlen(name);
    if (nlen > TIKU_BLE_ADV_NAME_CAP) {
        nlen = TIKU_BLE_ADV_NAME_CAP;
    }
    if (data == (const uint8_t *)0) {
        data_len = 0u;
    }
    if (data_len > TIKU_BLE_ADV_DATA_CAP) {
        data_len = TIKU_BLE_ADV_DATA_CAP;
    }
    /* The 31-byte AD budget: Flags(3) + Name(2+nlen) + Mfr(4+data_len).
     * Telemetry has priority -- the name yields when both cannot fit. */
    if ((uint8_t)(9u + nlen + data_len) > 31u) {
        nlen = (uint8_t)(31u - 9u - data_len);
    }
    if (interval_ms == 0u) {
        interval_ms = BLE_ADV_INTERVAL_DFLT_MS;
    }
    if (interval_ms < BLE_ADV_INTERVAL_MIN_MS) {
        interval_ms = BLE_ADV_INTERVAL_MIN_MS;
    }
    if (interval_ms > BLE_ADV_INTERVAL_MAX_MS) {
        interval_ms = BLE_ADV_INTERVAL_MAX_MS;
    }

    /* AD: Flags (LE general discoverable, no BR/EDR) + Complete Local Name
     * + manufacturer data: company id 0x4B54 ('TK' little-endian) followed
     * by the telemetry payload. */
    ad[adlen++] = 0x02u; ad[adlen++] = 0x01u; ad[adlen++] = 0x06u;
    ad[adlen++] = (uint8_t)(1u + nlen);
    ad[adlen++] = 0x09u;
    memcpy(&ad[adlen], name, nlen); adlen = (uint8_t)(adlen + nlen);
    ad[adlen++] = (uint8_t)(3u + data_len);
    ad[adlen++] = 0xFFu; ad[adlen++] = 'T';
    ad[adlen++] = 'K';
    if (data_len) {
        memcpy(&ad[adlen], data, data_len);
        adlen = (uint8_t)(adlen + data_len);
    }

    adv_radio_init_once();
    adv_random_addr(addr);
    adv_pdu_len = tiku_radio_arch_adv_build(adv_pdu, addr, ad, adlen);

    memcpy(adv_name, name, nlen);
    adv_name[nlen] = '\0';
    if (data_len) {
        memcpy(adv_data, data, data_len);
    }
    adv_data_len = data_len;
    adv_interval_ms = interval_ms;

    ticks = (tiku_clock_time_t)(((uint32_t)interval_ms *
                                 (uint32_t)TIKU_CLOCK_SECOND) / 1000u);
    if (ticks == 0u) {
        ticks = 1u;
    }

#if (TIKU_FLPR_ENABLE + 0)
    /* With the coprocessor firmware alive and no M33 observer running, the
     * whole beacon runs on the FLPR and no kernel timer is armed, so the
     * M33 does not wake for a burst.  The arch call hands RADIO and the
     * clock-request UARTE to the FLPR (NonSecure) and passes it the PDU.
     * The FLPR reaches neither POWER nor CLOCK, so Constant Latency and the
     * crystal are held for its whole session (nRF54L erratum 20).  A live
     * observer keeps the beacon on the M33: the hand-off would take the
     * radio from the M33 RX engine. */
    adv_offload_stop();
    if (!obs_active && tiku_flpr_arch_alive()) {
        tiku_radio_arch_constlat_hold(1);
        if (tiku_flpr_arch_beacon(adv_pdu, adv_pdu_len, interval_ms) == 0) {
            /* Stop the M33 timer at the hand-off: its next burst would
             * touch the RADIO and that UARTE through the secure alias after
             * the offload flipped them NonSecure, a precise bus fault. */
            tiku_timer_stop(&adv_timer);
            adv_offloaded = 1u;
            adv_on = 1u;
            radio_owner = TIKU_BLE_ADV_OWNER_BEACON_FLPR;
            return 0;
        }
    }
#endif

    /* On the M33 each burst takes Constant Latency and the crystal for
     * itself in the arch send path, with the HF clock request that keeps a
     * burst after a sleep decodable, and the sleeps between bursts hold
     * neither.  A live observer's receiver stays on: its hold stands. */
    tiku_radio_arch_constlat_hold(obs_active);

    /* The combined owner is set before the first burst, so beacon_burst()
     * takes the borrow path when an observer is live.  The first burst
     * goes out at once and the timer paces the rest;
     * tiku_timer_set_callback() re-arms an already-active timer. */
    radio_owner = obs_active ? TIKU_BLE_ADV_OWNER_BEACON_OBSERVE
                             : TIKU_BLE_ADV_OWNER_BEACON;
    beacon_burst();
    tiku_timer_set_callback(&adv_timer, ticks, adv_burst_cb, (void *)0);
    adv_on = 1u;
    return 0;
}

void tiku_ble_adv_stop(void)
{
    if (adv_on) {
        uint8_t was_combined =
            (uint8_t)(radio_owner == TIKU_BLE_ADV_OWNER_BEACON_OBSERVE);
#if (TIKU_FLPR_ENABLE + 0)
        if (adv_offloaded) {
            adv_offload_stop();
        }
#endif
        tiku_timer_stop(&adv_timer);
        adv_on = 0u;
        adv_name[0] = '\0';
        adv_data_len = 0u;
        adv_interval_ms = 0u;
        if (was_combined) {
            /* The radio goes back to the observer: its RX is armed (the
             * last burst resumed it), its timer is live, and it keeps its
             * CONSTLAT hold. */
            radio_owner = TIKU_BLE_ADV_OWNER_OBSERVE;
        } else {
            tiku_radio_arch_constlat_hold(0);
            radio_owner = TIKU_BLE_ADV_OWNER_IDLE;
        }
    }
}

int tiku_ble_adv_active(void)
{
    return adv_on ? 1 : 0;
}

const char *tiku_ble_adv_name(void)
{
    return adv_name;
}

uint16_t tiku_ble_adv_interval_ms(void)
{
    return adv_interval_ms;
}

uint8_t tiku_ble_adv_data(const uint8_t **out)
{
    if (out != (const uint8_t **)0) {
        *out = adv_data;
    }
    return adv_data_len;
}

int tiku_ble_adv_set_txpower(int8_t dbm)
{
#if (TIKU_FLPR_ENABLE + 0)
    if (adv_offloaded) {
        /* The RADIO answers only on its NonSecure alias while the FLPR
         * owns it -- a TXPOWER write through the secure alias is a
         * precise bus fault.  The radio is reclaimed, the power set and the
         * beacon re-armed through tiku_ble_adv_beacon_data(), which applies
         * its offload and fallback steps (timer stop, SPU hand-back on a
         * dead coprocessor).  Name and data are copied first because that
         * call writes the statics it reads. */
        char    nm[TIKU_BLE_ADV_NAME_CAP + 1];
        uint8_t d[TIKU_BLE_ADV_DATA_CAP];
        uint8_t dl;

        adv_offload_stop();
        if (tiku_radio_arch_set_txpower(dbm) != 0) {
            /* Invalid step: restore the offloaded beacon unchanged. */
            if (tiku_flpr_arch_beacon(adv_pdu, adv_pdu_len,
                                       adv_interval_ms) == 0) {
                adv_offloaded = 1u;
            } else {
                tiku_ble_adv_stop();
            }
            return -1;
        }
        memcpy(nm, adv_name, sizeof(nm));
        dl = adv_data_len;
        memcpy(d, adv_data, sizeof(d));
        return tiku_ble_adv_beacon_data(nm, adv_interval_ms,
                                        dl ? d : (const uint8_t *)0, dl);
    }
#endif
    /* Idle or M33-timer beacon: the register write lands between bursts
     * and is latched at the next ramp-up.  A call before radio init stores
     * the value, and init applies it. */
    return tiku_radio_arch_set_txpower(dbm);
}

int8_t tiku_ble_adv_txpower(void)
{
    return tiku_radio_arch_txpower();
}

uint32_t tiku_ble_adv_bursts(void)
{
#if (TIKU_FLPR_ENABLE + 0)
    if (adv_offloaded) {
        return adv_burst_count + tiku_flpr_arch_beacon_bursts();
    }
#endif
    return adv_burst_count;
}

/*---------------------------------------------------------------------------*/
/* OBSERVER (PASSIVE SCAN)                                                   */
/*---------------------------------------------------------------------------*/

struct scan_ctx {
    tiku_ble_adv_report_t *out;
    uint8_t max;
    uint8_t count;
    const char *prefix;                 /* insert-time name filter (or NULL) */
    uint8_t plen;
};

/**
 * @brief Extract the Local Name (complete 0x09 preferred over shortened 0x08)
 *        from the AD structures.
 */
static void scan_parse_name(const uint8_t *ad, uint8_t ad_len, char *out)
{
    uint8_t i = 0u;
    while ((uint8_t)(i + 1u) < ad_len) {
        uint8_t l = ad[i];
        uint8_t t = ad[i + 1u];
        if (l == 0u || (uint8_t)(i + 1u + l) > ad_len) {
            break;
        }
        if ((t == 0x09u || t == 0x08u) && l >= 2u) {
            uint8_t n = (uint8_t)(l - 1u);
            if (n > TIKU_BLE_ADV_NAME_CAP) {
                n = TIKU_BLE_ADV_NAME_CAP;
            }
            memcpy(out, &ad[i + 2u], n);
            out[n] = '\0';
            if (t == 0x09u) {
                return;                 /* complete name wins outright      */
            }
        }
        i = (uint8_t)(i + 1u + l);
    }
}

/**
 * @brief 'TK' manufacturer-data fallback name, used only while a filter is
 *        armed.
 *
 * A BlueZ host puts its Local Name only in the scan response, so a host to be
 * found by name sends it as ASCII after the 'TK' company id (0x4B54) in the
 * ADV payload.  No other company id is read as a name.
 */
static void scan_parse_mfr_tk(const uint8_t *ad, uint8_t ad_len, char *out)
{
    uint8_t i = 0u;
    while ((uint8_t)(i + 1u) < ad_len) {
        uint8_t l = ad[i];
        uint8_t t = ad[i + 1u];
        if (l == 0u || (uint8_t)(i + 1u + l) > ad_len) {
            break;
        }
        if (t == 0xFFu && l >= 4u &&
            ad[i + 2u] == (uint8_t)'T' && ad[i + 3u] == (uint8_t)'K') {
            uint8_t n = (uint8_t)(l - 3u);
            if (n > TIKU_BLE_ADV_NAME_CAP) {
                n = TIKU_BLE_ADV_NAME_CAP;
            }
            memcpy(out, &ad[i + 4u], n);
            out[n] = '\0';
            return;
        }
        i = (uint8_t)(i + 1u + l);
    }
}

/** @brief The largest payload a legacy advertising PDU carries. */
#define SCAN_PDU_MAX 37u

/* Where scan reports went, counted since boot: no table, an unread PDU
 * kind or length, refused by the name filter, or kept as a new device. */
static uint32_t scan_drop_ctx, scan_drop_kind, scan_drop_name, scan_kept;

void tiku_ble_adv_scan_drops(uint32_t *ctx_bad, uint32_t *kind, uint32_t *named,
                             uint32_t *kept)
{
    if (ctx_bad != (uint32_t *)0) { *ctx_bad = scan_drop_ctx; }
    if (kind != (uint32_t *)0)    { *kind = scan_drop_kind; }
    if (named != (uint32_t *)0)   { *named = scan_drop_name; }
    if (kept != (uint32_t *)0)    { *kept = scan_kept; }
}

/**
 * @brief Per CRC-OK packet: dedup by AdvA, keep the strongest RSSI and the
 *        first name.
 *
 * With a prefix filter armed the name gates slot allocation, so ambient
 * advertisers cannot fill the small table before the sought device is heard;
 * nameless PDUs (ADV_DIRECT_IND carries TargetA, not AD) are dropped then.
 */
static void scan_cb(const uint8_t *buf, uint8_t len, int8_t rssi, void *ud)
{
    struct scan_ctx *ctx = (struct scan_ctx *)ud;
    uint8_t type = (uint8_t)(buf[0] & 0x0Fu);
    const uint8_t *adva = &buf[3];      /* erratum-49 S1 slot at buf[2]     */
    tiku_ble_adv_report_t *slot = (tiku_ble_adv_report_t *)0;
    char name[TIKU_BLE_ADV_NAME_CAP + 1];
    uint8_t i;

    /* A drain runs from a timer callback and from teardown, and either may
     * pass a context with no table: without this check the slot store
     * below writes through a null base and faults. */
    if (ctx == (struct scan_ctx *)0 ||
        ctx->out == (tiku_ble_adv_report_t *)0 || ctx->max == 0u) {
        scan_drop_ctx++;
        return;
    }

    /* Only PDUs whose payload begins with AdvA: ADV_IND(0),
     * ADV_DIRECT_IND(1), ADV_NONCONN_IND(2), SCAN_RSP(4), ADV_SCAN_IND(6);
     * and a plausible length. */
    if (len < 6u ||
        !(type == 0u || type == 1u || type == 2u || type == 4u ||
          type == 6u)) {
        scan_drop_kind++;
        return;
    }
    /* A legacy advertising payload is at most 37 bytes.  The AD walk below
     * runs to len-6, so a larger LENGTH, which no producer's buffer holds,
     * would read past the packet: the sighting is kept and the walk
     * bounded. */
    if (len > SCAN_PDU_MAX) {
        len = SCAN_PDU_MAX;
    }

    /* Parse the Local Name up front: the insert-time filter needs it, and
     * a later sighting may fill a name the first packet lacked.  AD
     * structures follow AdvA except for ADV_DIRECT_IND (TargetA). */
    name[0] = '\0';
    if (type != 1u && len > 6u) {
        scan_parse_name(&buf[9], (uint8_t)(len - 6u), name);
        /* With a filter armed and no Local Name, the 'TK' manufacturer
         * ASCII serves as the name (see scan_parse_mfr_tk()). */
        if (name[0] == '\0' && ctx->plen != 0u) {
            scan_parse_mfr_tk(&buf[9], (uint8_t)(len - 6u), name);
        }
    }
    if (ctx->plen != 0u && strncmp(name, ctx->prefix, ctx->plen) != 0) {
        scan_drop_name++;
        return;
    }

    for (i = 0u; i < ctx->count; i++) {
        if (memcmp(ctx->out[i].addr, adva, 6u) == 0) {
            slot = &ctx->out[i];
            break;
        }
    }
    if (slot == (tiku_ble_adv_report_t *)0) {
        if (ctx->count >= ctx->max) {
            return;
        }
        slot = &ctx->out[ctx->count++];
        scan_kept++;
        memcpy(slot->addr, adva, 6u);
        slot->rssi = rssi;
        slot->adv_type = type;
        slot->addr_random = (uint8_t)((buf[0] >> 6) & 1u);     /* TxAdd */
        slot->name[0] = '\0';
    } else if (rssi > slot->rssi) {
        slot->rssi = rssi;
    }
    if (slot->name[0] == '\0' && name[0] != '\0') {
        memcpy(slot->name, name, sizeof(name));
    }
}

int tiku_ble_adv_scan(tiku_ble_adv_report_t *out, uint8_t max, uint16_t ms)
{
    return tiku_ble_adv_scan_filter(out, max, ms, (const char *)0);
}

int tiku_ble_adv_scan_filter(tiku_ble_adv_report_t *out, uint8_t max,
                             uint16_t ms, const char *prefix)
{
    struct scan_ctx ctx;
    size_t plen;
    uint8_t i;

    if (out == (tiku_ble_adv_report_t *)0 || max == 0u) {
        return -1;
    }
    ctx.out = out;
    ctx.max = max;
    ctx.count = 0u;
    ctx.prefix = prefix;
    plen = (prefix != (const char *)0) ? strlen(prefix) : 0u;
    ctx.plen = (plen > TIKU_BLE_ADV_NAME_CAP)
                   ? (uint8_t)(TIKU_BLE_ADV_NAME_CAP + 1u)   /* matches none */
                   : (uint8_t)plen;

    /* Arbiter: only an idle radio or an M33-timer beacon admits a scan.  The
     * beacon coexists (cooperative scheduling: its bursts queue behind this
     * blocking call), so the scan claims SCAN and restores the prior owner
     * after.  The others are refused: the scan arms and disarms the
     * observer's engine, an FLPR beacon or a connection drives the RADIO on
     * the NS alias, and 802.15.4 has it in another mode. */
    if (radio_owner != TIKU_BLE_ADV_OWNER_IDLE &&
        radio_owner != TIKU_BLE_ADV_OWNER_BEACON) {
        return -1;
    }
    {
        uint8_t prev_owner = radio_owner;
        radio_owner = TIKU_BLE_ADV_OWNER_SCAN;
        adv_radio_init_once();
        tiku_radio_arch_scan(scan_cb, &ctx, ms, (uint32_t *)0,
                             (uint32_t *)0);
        radio_owner = prev_owner;
    }

    scan_last_count = ctx.count;
    scan_have_best = 0u;
    for (i = 0u; i < ctx.count; i++) {
        if (!scan_have_best || out[i].rssi > scan_last_best.rssi) {
            scan_last_best = out[i];
            scan_have_best = 1u;
        }
    }
    return (int)ctx.count;
}

/*---------------------------------------------------------------------------*/
/* BACKGROUND OBSERVER                                                       */
/*---------------------------------------------------------------------------*/
/*
 * The non-blocking half of the observer: the arch engine (IRQ + hardware
 * windows) runs while the shell stays interactive, and a CALLBACK kernel
 * timer drains the packet ring every 2 ticks into a dedup table that is
 * kept after the observer stops.  Results are live in the last-scan summary
 * (and so in `cat /sys/radio/scan`); every service pass that delivered
 * packets fires the scan-notify hook, which the VFS tree maps to
 * tiku_vfs_notify(/sys/radio/scan), the event `watch` and the rules engine
 * subscribe to.
 */

#define OBSERVE_MAX_REPORTS  12u
static tiku_ble_adv_report_t bg_reports[OBSERVE_MAX_REPORTS];
static struct scan_ctx       bg_ctx;

static struct tiku_timer     observe_timer;
static tiku_clock_time_t     observe_deadline;
static uint8_t               observe_forever;
static void                (*scan_notify_fn)(void);

void tiku_ble_adv_set_scan_notify(void (*fn)(void))
{
    scan_notify_fn = fn;
}

/** @brief Refresh the /sys/radio-visible summary from the observer's table. */
static void observe_update_summary(void)
{
    uint8_t i;

    scan_last_count = bg_ctx.count;
    scan_have_best = 0u;
    for (i = 0u; i < bg_ctx.count; i++) {
        if (!scan_have_best || bg_reports[i].rssi > scan_last_best.rssi) {
            scan_last_best = bg_reports[i];
            scan_have_best = 1u;
        }
    }
}

/**
 * @brief Observer timer callback: drain the packet ring, refresh the summary,
 *        call the scan-notify hook and stop at the deadline.
 */
static void observe_tick_cb(void *ptr)
{
    uint8_t n;

    (void)ptr;
    if (radio_owner != TIKU_BLE_ADV_OWNER_OBSERVE &&
        radio_owner != TIKU_BLE_ADV_OWNER_BEACON_OBSERVE) {
        return;                     /* stopped between arm and dispatch    */
    }
    n = tiku_radio_arch_scan_service(scan_cb, &bg_ctx);
    if (n != 0u) {
        observe_update_summary();
        if (scan_notify_fn != (void (*)(void))0) {
            scan_notify_fn();       /* namespace event: re-read for value  */
        }
    }
    if (!observe_forever &&
        TIKU_CLOCK_LT(observe_deadline, tiku_clock_time())) {
        tiku_ble_adv_observe_stop();
        return;
    }
    tiku_timer_reset(&observe_timer);
}

int tiku_ble_adv_observe_start(uint16_t secs)
{
    uint8_t combined;

    /* Starting the observer while a (non-offloaded) beacon runs
     * time-divides the radio -> combined owner.  Deny every other owner:
     * an FLPR-offloaded beacon (radio NonSecure), a blocking scan, a
     * running observer, a connection or 802.15.4. */
    if (radio_owner != TIKU_BLE_ADV_OWNER_IDLE &&
        radio_owner != TIKU_BLE_ADV_OWNER_BEACON) {
        return -1;
    }
    combined = (uint8_t)(radio_owner == TIKU_BLE_ADV_OWNER_BEACON);

    adv_radio_init_once();
    bg_ctx.out = bg_reports;
    bg_ctx.max = (uint8_t)OBSERVE_MAX_REPORTS;
    bg_ctx.count = 0u;
    bg_ctx.prefix = (const char *)0;
    bg_ctx.plen = 0u;
    scan_last_count = 0u;
    scan_have_best = 0u;
    /* The observer's receiver stays on between its ticks, so Constant
     * Latency and the crystal are held until it stops (erratum 20); a
     * beacon's bursts borrow the radio inside that hold. */
    tiku_radio_arch_constlat_hold(1);
    /* Set the owner before arming so a beacon burst dispatched next takes
     * the borrow path. */
    radio_owner = combined ? TIKU_BLE_ADV_OWNER_BEACON_OBSERVE
                           : TIKU_BLE_ADV_OWNER_OBSERVE;
    tiku_radio_arch_scan_start();
    observe_forever = (uint8_t)(secs == 0u);
    observe_deadline = (tiku_clock_time_t)(tiku_clock_time() +
                       (tiku_clock_time_t)secs * TIKU_CLOCK_SECOND);
    tiku_timer_set_callback(&observe_timer, 2u, observe_tick_cb, (void *)0);
    return 0;
}

void tiku_ble_adv_observe_stop(void)
{
    uint8_t was_combined;

    if (radio_owner != TIKU_BLE_ADV_OWNER_OBSERVE &&
        radio_owner != TIKU_BLE_ADV_OWNER_BEACON_OBSERVE) {
        return;
    }
    was_combined = (uint8_t)(radio_owner == TIKU_BLE_ADV_OWNER_BEACON_OBSERVE);
    tiku_timer_stop(&observe_timer);
    tiku_radio_arch_scan_stop();    /* disarm RX; constlat_exit suppressed
                                     * while held (below)                  */
    /* Drain packets that arrived during teardown; when the table changed,
     * refresh the summary and call the scan-notify hook. */
    if (tiku_radio_arch_scan_service(scan_cb, &bg_ctx) != 0u ||
        bg_ctx.count != scan_last_count) {
        observe_update_summary();
        if (scan_notify_fn != (void (*)(void))0) {
            scan_notify_fn();
        }
    }
    /* A beacon that survives has its timer still armed and reverts to the
     * plain (non-borrow) burst path, each burst with its own bracket. */
    radio_owner = was_combined ? TIKU_BLE_ADV_OWNER_BEACON
                               : TIKU_BLE_ADV_OWNER_IDLE;
    tiku_radio_arch_constlat_hold(0);
}

int tiku_ble_adv_observing(void)
{
    return (radio_owner == TIKU_BLE_ADV_OWNER_OBSERVE ||
            radio_owner == TIKU_BLE_ADV_OWNER_BEACON_OBSERVE) ? 1 : 0;
}

uint8_t tiku_ble_adv_observe_get(uint8_t idx, tiku_ble_adv_report_t *out)
{
    if (out == (tiku_ble_adv_report_t *)0 || idx >= bg_ctx.count) {
        return 0u;
    }
    *out = bg_reports[idx];
    return 1u;
}

uint8_t tiku_ble_adv_last_scan_count(void)
{
    return scan_last_count;
}

const tiku_ble_adv_report_t *tiku_ble_adv_last_scan_best(void)
{
    return scan_have_best ? &scan_last_best : (const tiku_ble_adv_report_t *)0;
}

#endif /* TIKU_BLE_ADV_PRESENT */
