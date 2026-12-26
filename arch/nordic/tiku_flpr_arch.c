/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_flpr_arch.c - nRF54L FLPR (VPR RISC-V) coprocessor control.
 *
 * Copies the embedded FLPR image into the SRAM carve once per power-on,
 * scrubs the shared IPC page and starts the core there.  A stop parks the
 * firmware and resets its core; a later start runs it again.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arch/nordic/tiku_flpr_arch.h>
#include <arch/nordic/tiku_radio_kick_arch.h>

#if TIKU_FLPR_ENABLE

#include <arch/nordic/tiku_device_select.h>   /* NRF_VPR00_NS / NRF_MPC00  */
#include <arch/nordic/tiku_nordic_core.h>     /* NVIC enable (IRQ 76)      */
#include <arch/nordic/tiku_cpu_common.h>      /* tiku_nordic_cpu_hz_now()  */
#include <arch/nordic/tiku_timer_arch.h>       /* TIKU_CLOCK_ARCH_SECOND    */
#include <arch/nordic/tiku_cpu_freq_boot_arch.h> /* tiku_nordic_hf_nap()    */
#include <arch/nordic/tiku_radio_arch.h>       /* the session's clock hold  */
#include <kernel/timers/tiku_clock.h>          /* pulse wall-clock measure  */
#include <kernel/cpu/tiku_watchdog.h>          /* kick during the long probe */
#include <arch/nordic/flpr/tiku_flpr_ipc.h>
#include <arch/nordic/tiku_crypto_arch.h>      /* AES-ECB for the session key */
#include <arch/nordic/tiku_trng_arch.h>        /* SKDs/IVs entropy            */
#include <stddef.h>
#include <string.h>

#define TIKU_NORDIC_IRQ_VPR00  76             /* MDK IRQn enum value       */

/* DEBUGIF.DMCONTROL with the debug module active and ndmreset asserted: the
 * VPR's reset, short of the system's. */
#define FLPR_DM_RESET  ((1u << 0) | (1u << 1))

/* Embedded FLPR image, created by `objcopy -I binary` in the Makefile. */
extern const uint8_t _binary_tiku_flpr_bin_start[];
extern const uint8_t _binary_tiku_flpr_bin_end[];

#define FLPR_IMAGE_SIZE \
    ((uint32_t)(_binary_tiku_flpr_bin_end - _binary_tiku_flpr_bin_start))

/* Room for the image: the carve minus the shared page and a 1 KB stack
 * floor (mirrors the ASSERT in tiku_flpr.ld). */
#define FLPR_IMAGE_MAX  (TIKU_FLPR_RAM_SIZE - TIKU_FLPR_PAGE_BYTES - 0x400u)

/* The link the tiku_flpr_arch_conn_*, _enc_*, _phy_*, _len_* and _cu_*
 * calls address (tiku_flpr_arch_link_select()), and its share of the page. */
static uint8_t flpr_sel;
#define FLPR_L0  (&TIKU_FLPR_SHARED->link[flpr_sel])

static void flpr_cmd_wait(void);
static void flpr_cmd_go(uint32_t c);

/* The last f2a fragment taken (f2a_seq then). */
static uint32_t flpr_nus_rx_seen;

/**
 * @brief Make the SRAM carve non-secure R+W+X with MPC00 override region 0.
 *
 * The VPR is a non-secure bus master, and this port's secure-by-default map
 * rejects its fetches: CPURUN reads Running while the core executes nothing.
 * Secure M33 accesses to the carve stay legal.
 */
static void flpr_carve_nonsecure(void)
{
    NRF_MPC00_S->OVERRIDE[0].STARTADDR = TIKU_FLPR_RAM_BASE;
    NRF_MPC00_S->OVERRIDE[0].ENDADDR   = TIKU_FLPR_RAM_BASE
                                         + TIKU_FLPR_RAM_SIZE;
    NRF_MPC00_S->OVERRIDE[0].PERM =
        (1u << 0) | (1u << 1) | (1u << 2) |    /* READ | WRITE | EXECUTE   */
        (0u << 3);                             /* SECATTR = NonSecure      */
    NRF_MPC00_S->OVERRIDE[0].PERMMASK = 0xFu;  /* override all four fields */
    NRF_MPC00_S->OVERRIDE[0].CONFIG   = (1u << 9);              /* ENABLE  */
}

/* Set once the image is loaded; it is not reloaded this power-on: a start
 * out of a park runs the image the carve holds. */
static uint8_t flpr_booted;

/* Long jobs handed to the firmware that stop its heartbeat: beacon mode
 * (set by tiku_flpr_arch_beacon(), cleared by _beacon_stop()) and a
 * connection advertise or hold (set by _conn_capture() and _conn_start(),
 * cleared by _conn_stop()).  Both clear on a fault restart, which runs the
 * firmware's main() again. */
static uint8_t flpr_beacon_posted;
static uint8_t flpr_conn_posted;       /* a bit a link: its job is posted  */

static void flpr_nap_end(void);

int tiku_flpr_arch_start(void)
{
    uint32_t size = FLPR_IMAGE_SIZE;

    if (size == 0u || size > FLPR_IMAGE_MAX) {
        return -1;
    }

    if (flpr_booted) {
        /* A faulted payload sits in its trap park; CPURUN cannot restart
         * the core, so TIKU_FLPR_CMD_RESTART makes the trap handler call
         * tiku_flpr_main() again. */
        if (TIKU_FLPR_SHARED->magic == TIKU_FLPR_MAGIC_FAULT) {
            uint32_t spin;

            flpr_beacon_posted = 0u;
            flpr_conn_posted = 0u;
            TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_RESTART;
            __asm__ volatile ("dsb 0xF" ::: "memory");
            for (spin = 0u; spin < 2000000u; spin++) {
                if (TIKU_FLPR_SHARED->magic == TIKU_FLPR_MAGIC) {
                    return 0;
                }
            }
            return -1;
        }
        /* Start a parked firmware; already-running is a no-op.  The stop
         * left its core stopped and reset: CPURUN runs the image again from
         * INITPC, and the firmware leaves the park.  A core the stop left
         * running in its park takes RESUME. */
        if (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_PARKED) {
            uint32_t spin;

            TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_RESUME;
            __asm__ volatile ("dsb 0xF" ::: "memory");
            NRF_VPR00_NS->CPURUN = 1u;
            for (spin = 0u; spin < 2000000u; spin++) {
                if (TIKU_FLPR_SHARED->rsp != TIKU_FLPR_RSP_PARKED) {
                    /* The reset cleared the doorbell's enable with the rest
                     * of the VEVIF half: armed again now that the firmware
                     * has that half enabled. */
                    NRF_VPR00_NS->EVENTS_TRIGGERED[TIKU_FLPR_DOORBELL_EVENT]
                        = 0u;
                    NRF_VPR00_NS->INTENSET =
                        (1u << TIKU_FLPR_DOORBELL_EVENT);
                    return 0;
                }
            }
            return -1;
        }
        return 0;
    }

    flpr_carve_nonsecure();

    /* First (and only) load this power-on: image + scrubbed shared page. */
    memcpy((void *)TIKU_FLPR_RAM_BASE, _binary_tiku_flpr_bin_start, size);
    memset((void *)TIKU_FLPR_SHARED_ADDR, 0, TIKU_FLPR_PAGE_BYTES);
    __asm__ volatile ("dsb 0xF" ::: "memory");

    NRF_VPR00_NS->INITPC = TIKU_FLPR_RAM_BASE;
    NRF_VPR00_NS->CPURUN = 1u;                  /* EN = Running             */

    /* The doorbell is armed after the firmware's magic appears: VPR00's
     * VEVIF half (tasks, events, INTEN; offsets below 0x800) reads zero and
     * ignores writes, from bus and probe alike, until the firmware enables
     * its RT-peripheral interface (keyed VPRNORDICCTRL CSR).  Event
     * TIKU_FLPR_DOORBELL_EVENT is the one with an INTEN bit toward this
     * core; the firmware raises it through its VEVIF EVENTS CSR. */
    {
        uint32_t spin;
        for (spin = 0u; spin < 2000000u; spin++) {
            if (TIKU_FLPR_SHARED->magic == TIKU_FLPR_MAGIC) {
                break;
            }
        }
    }
    NRF_VPR00_NS->EVENTS_TRIGGERED[TIKU_FLPR_DOORBELL_EVENT] = 0u;
    NRF_VPR00_NS->INTENSET = (1u << TIKU_FLPR_DOORBELL_EVENT);
    tiku_nordic_nvic_enable(TIKU_NORDIC_IRQ_VPR00);
    flpr_booted = 1u;
    return 0;
}

uint32_t tiku_flpr_arch_magic(void)
{
    return flpr_booted ? TIKU_FLPR_SHARED->magic : 0u;
}

void tiku_flpr_arch_stop(void)
{
    /* Cooperative park: ask the firmware to poll in its parked loop and
     * wait (bounded) for the answer.  A core polling there draws as much as
     * one at work, and clearing CPURUN does not halt it: the parked core is
     * reset through its debug module with CPURUN clear, and stays stopped,
     * drawing nothing.  The image stays loaded; see flpr_booted. */
    if (flpr_booted && TIKU_FLPR_SHARED->magic == TIKU_FLPR_MAGIC &&
        TIKU_FLPR_SHARED->rsp != TIKU_FLPR_RSP_PARKED) {
        uint32_t spin;
        TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_PARK;
        __asm__ volatile ("dsb 0xF" ::: "memory");
        /* A firmware asleep between two radio events sees the command once
         * its nap is ended and its WFI woken. */
        flpr_nap_end();
        NRF_VPR00_NS->TASKS_TRIGGER[TIKU_FLPR_WAKE_TASK] = 1u;
        for (spin = 0u; spin < 2000000u; spin++) {
            if (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_PARKED) {
                break;
            }
        }
        if (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_PARKED) {
            NRF_VPR00_NS->CPURUN = 0u;
            NRF_VPR00_NS->DEBUGIF.DMCONTROL = FLPR_DM_RESET;
            NRF_VPR00_NS->DEBUGIF.DMCONTROL = 0u;
        }
    }
}

int tiku_flpr_arch_running(void)
{
    /* "Running" = booted and not parked.  CPURUN itself stays set for the
     * rest of the power-on (see flpr_booted). */
    return (flpr_booted &&
            TIKU_FLPR_SHARED->rsp != TIKU_FLPR_RSP_PARKED) ? 1 : 0;
}

int tiku_flpr_arch_alive(void)
{
    return (TIKU_FLPR_SHARED->magic == TIKU_FLPR_MAGIC) ? 1 : 0;
}

uint32_t tiku_flpr_arch_heartbeat(void)
{
    return TIKU_FLPR_SHARED->heartbeat;
}

int tiku_flpr_arch_busy(void)
{
    uint32_t st, i;

    /* Beacon mode advances the heartbeat once per burst interval, which
     * tiku_flpr_arch_beacon() bounds only by overflow; a connection
     * advertise (up to 4000 channel attempts) and the hold that follows a
     * CONNECT_IND (conn_state 1, until the link ends) do not advance it. */
    if (flpr_beacon_posted || (flpr_conn_posted & 0xF0u) != 0u) {
        return 1;                       /* a beacon, a set, or the scanner */
    }
    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        st = TIKU_FLPR_SHARED->link[i].conn_state;
        if ((flpr_conn_posted & (1u << i)) != 0u && (st == 0u || st == 1u)) {
            return 1;
        }
    }
    return 0;
}

uint32_t tiku_flpr_arch_image_size(void)
{
    return FLPR_IMAGE_SIZE;
}

/*---------------------------------------------------------------------------*/
/* Mailbox IPC (doorbelled flpr->app, polled app->flpr)                       */
/*---------------------------------------------------------------------------*/

/* Last flpr->app message, captured by tiku_nordic_flpr_isr(), whether the
 * doorbell interrupt or tiku_flpr_arch_poll() called it. */
static uint8_t  flpr_reply[TIKU_FLPR_MSG_CAP];
static volatile uint32_t flpr_reply_len;
static volatile uint32_t flpr_reply_seq;

/*---------------------------------------------------------------------------*/
/* Naps of the firmware between radio events (see tiku_flpr_ipc.h)           */
/*---------------------------------------------------------------------------*/

/* Microseconds ahead of a nap's target that its alarm is set: this core's
 * wake from deep idle, the crystal's start and the FLPR's wake. */
#define FLPR_NAP_LEAD_US  900u
/* The shortest nap taken, in microseconds past that lead. */
#define FLPR_NAP_MIN_US   2500u
/* TIMER10 ticks a microsecond, as the firmware sets its prescaler. */
#define FLPR_T10_PER_US   2u
/* TIMER10 capture register this core reads the timer through. */
#define FLPR_T10_CC_M33   7u

static volatile uint8_t flpr_nap_on;    /* napping: the alarm is armed       */
static uint32_t flpr_nap_seen;          /* the request last answered         */
static uint32_t flpr_nap_t0;            /* TIMER10 and GRTC at one moment    */
static uint64_t flpr_nap_g0;            /*   before the nap                  */
static uint64_t flpr_nap_at;            /* the alarm's time                  */
static uint8_t  flpr_nap_kept;          /* the nap kept the session's clocks */

/* The radio lent to this core inside a nap (tiku_flpr_arch_radio_*). */
static volatile uint8_t flpr_loan_want; /* a borrower uses the naps          */
static volatile uint8_t flpr_loan_on;   /* the radio is this core's now      */
static volatile uint8_t flpr_loan_soft; /* ... for a listen that can be shut */
static volatile uint8_t flpr_loan_due;  /* the nap's end waits for its return */
static volatile uint8_t flpr_listen_on; /* a listen opens with each nap      */
static void (*flpr_listen_open)(void);
static void (*flpr_listen_shut)(void);
static void flpr_loan_open(void);
static void flpr_loan_shut(void);

/** @brief Mask interrupts; the return value restores them. */
static uint32_t flpr_irq_mask(void)
{
    uint32_t primask;

    __asm__ volatile ("mrs %0, primask" : "=r" (primask));
    __asm__ volatile ("cpsid i" ::: "memory");
    return primask;
}

/** @brief Answer the request flpr_nap_seen names and wake the firmware. */
static void flpr_nap_ack(uint32_t base)
{
    TIKU_FLPR_SHARED->nap_base = base;
    TIKU_FLPR_SHARED->nap_ack_seq = flpr_nap_seen;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    NRF_VPR00_NS->TASKS_TRIGGER[TIKU_FLPR_WAKE_TASK] = 1u;
}

/**
 * @brief End the nap: the crystal and constant latency again, TIMER10
 *        restarted from zero, and the firmware told where that zero lies on
 *        its old timeline.  The alarm's call; a stop makes it too.
 */
static void flpr_nap_end(void)
{
    uint32_t primask = flpr_irq_mask();
    uint64_t g1;
    uint32_t took, base;

    if (flpr_nap_on && flpr_loan_on && flpr_loan_soft) {
        flpr_listen_shut();                 /* the listen gives way          */
        flpr_loan_shut();
    }
    if (flpr_nap_on && flpr_loan_on) {
        /* An operation holds the radio: the nap ends at its return, and
         * the firmware finds the time it then is. */
        flpr_loan_due = 1u;
    } else if (flpr_nap_on) {
        flpr_nap_on = 0u;
        tiku_nordic_grtc_alarm(0u, (void (*)(void))0);
        if (!flpr_nap_kept) {
            tiku_nordic_hf_nap(0);
            tiku_radio_arch_constlat_hold(1);
        }
        flpr_nap_kept = 0u;
        /* A first read waits for the SYSCOUNTER to run again after the
         * wake, so that the read beside the timer's start takes no time. */
        (void)tiku_nordic_grtc_now();
        NRF_TIMER10_NS->TASKS_CLEAR = 1u;
        NRF_TIMER10_NS->TASKS_START = 1u;
        g1 = tiku_nordic_grtc_now();
        took = (uint32_t)(g1 - flpr_nap_at);
        if (g1 >= flpr_nap_at && took > TIKU_FLPR_SHARED->nap_wake_us) {
            TIKU_FLPR_SHARED->nap_wake_us = took;
        }
        TIKU_FLPR_SHARED->nap_count = TIKU_FLPR_SHARED->nap_count + 1u;
        base = flpr_nap_t0 + (uint32_t)(g1 - flpr_nap_g0) * FLPR_T10_PER_US;
        flpr_nap_ack(base != 0u ? base : 1u);   /* 0 says no nap */
    }
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
}

/*---------------------------------------------------------------------------*/
/* The radio lent to this core inside a nap                                  */
/*---------------------------------------------------------------------------*/
/*
 * While the firmware naps it drives no radio, and this core may: the RADIO
 * and the clock-request UARTE come back secure for the loan, with the
 * firmware's RADIO settings saved, and go back as they were before the nap
 * ends.  An operation that outlasts the nap delays its end, and the
 * firmware then finds a connection event missed; a listen is shut by the
 * nap's end instead.
 */

/* Microseconds before the nap's alarm that a loan counts as over. */
#define FLPR_LOAN_BACK_US        200u
/* The shortest nap a listen is opened in, past the nap's lead. */
#define FLPR_LOAN_LISTEN_MIN_US  2000u

/* The RADIO registers this core's radio code sets, as byte offsets. */
static const uint16_t flpr_loan_off[] = {
    offsetof(NRF_RADIO_Type, SHORTS),    offsetof(NRF_RADIO_Type, FREQUENCY),
    offsetof(NRF_RADIO_Type, TXPOWER),   offsetof(NRF_RADIO_Type, MODE),
    offsetof(NRF_RADIO_Type, PCNF0),     offsetof(NRF_RADIO_Type, PCNF1),
    offsetof(NRF_RADIO_Type, BASE0),     offsetof(NRF_RADIO_Type, BASE1),
    offsetof(NRF_RADIO_Type, PREFIX0),   offsetof(NRF_RADIO_Type, PREFIX1),
    offsetof(NRF_RADIO_Type, TXADDRESS), offsetof(NRF_RADIO_Type, RXADDRESSES),
    offsetof(NRF_RADIO_Type, CRCCNF),    offsetof(NRF_RADIO_Type, CRCPOLY),
    offsetof(NRF_RADIO_Type, CRCINIT),   offsetof(NRF_RADIO_Type, TIFS),
    offsetof(NRF_RADIO_Type, DATAWHITE), offsetof(NRF_RADIO_Type, SFD),
    offsetof(NRF_RADIO_Type, CCACTRL),   offsetof(NRF_RADIO_Type, EDCTRL),
    offsetof(NRF_RADIO_Type, PACKETPTR),
};
#define FLPR_LOAN_REGS  (sizeof flpr_loan_off / sizeof flpr_loan_off[0])
static uint32_t flpr_loan_saved[FLPR_LOAN_REGS];

/** @brief The RADIO register at byte offset @p off of the secure alias. */
static volatile uint32_t *flpr_loan_reg(uint16_t off)
{
    return (volatile uint32_t *)((uintptr_t)NRF_RADIO_S + off);
}

/** @brief Take the radio for this core; the caller has interrupts masked
 *         and a nap is on. */
static void flpr_loan_open(void)
{
    uint32_t i;

    if (!flpr_nap_kept) {
        tiku_nordic_hf_nap(0);
        tiku_radio_arch_constlat_hold(1);
        flpr_nap_kept = 1u;
    }
    NRF_SPU10_S->PERIPH[10].PERM |= (1u << 4) | (1u << 5);
    NRF_SPU20_S->PERIPH[TIKU_RADIO_KICK_SPU20].PERM |= (1u << 4) | (1u << 5);
    __asm__ volatile ("dsb 0xF" ::: "memory");
    for (i = 0u; i < FLPR_LOAN_REGS; i++) {
        flpr_loan_saved[i] = *flpr_loan_reg(flpr_loan_off[i]);
    }
    flpr_loan_soft = 0u;
    flpr_loan_on = 1u;
}

/** @brief Give the radio back as it was lent, disabled; the caller has
 *         interrupts masked. */
static void flpr_loan_shut(void)
{
    uint32_t i, spin;

    if (NRF_RADIO_S->STATE != 0u) {
        NRF_RADIO_S->SHORTS = 0u;
        NRF_RADIO_S->EVENTS_DISABLED = 0u;
        NRF_RADIO_S->TASKS_DISABLE = 1u;
        for (spin = 0u; spin < 20000u &&
                        NRF_RADIO_S->EVENTS_DISABLED == 0u; spin++) {
        }
    }
    for (i = 0u; i < FLPR_LOAN_REGS; i++) {
        *flpr_loan_reg(flpr_loan_off[i]) = flpr_loan_saved[i];
    }
    tiku_radio_arch_kick_end();             /* off before it goes back      */
    NRF_SPU20_S->PERIPH[TIKU_RADIO_KICK_SPU20].PERM &= ~((1u << 4) | (1u << 5));
    NRF_SPU10_S->PERIPH[10].PERM &= ~((1u << 4) | (1u << 5));
    __asm__ volatile ("dsb 0xF" ::: "memory");
    flpr_loan_on = 0u;
    flpr_loan_soft = 0u;
}

int tiku_flpr_arch_radio_shared(void)
{
    return (flpr_loan_on ||
            (NRF_SPU10_S->PERIPH[10].PERM & (1u << 4)) == 0u) ? 1 : 0;
}

void tiku_flpr_arch_radio_want(int on)
{
    flpr_loan_want = (uint8_t)(on != 0);
    TIKU_FLPR_SHARED->loan_want = flpr_loan_want;   /* the scanner naps */
}

int32_t tiku_flpr_arch_radio_left_us(void)
{
    if (!flpr_loan_on) {
        return 0;
    }
    return (int32_t)(flpr_nap_at - tiku_nordic_grtc_now()) -
           (int32_t)FLPR_LOAN_BACK_US;
}

void tiku_flpr_arch_radio_listener(void (*open)(void), void (*shut)(void))
{
    uint32_t primask = flpr_irq_mask();

    flpr_listen_open = open;
    flpr_listen_shut = shut;
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
}

void tiku_flpr_arch_radio_listen(int on)
{
    uint32_t primask = flpr_irq_mask();

    flpr_listen_on = (uint8_t)(on != 0);
    if (flpr_listen_on && flpr_nap_on && !flpr_loan_on &&
        flpr_listen_open != (void (*)(void))0 &&
        (int32_t)(flpr_nap_at - tiku_nordic_grtc_now()) >
            (int32_t)FLPR_LOAN_LISTEN_MIN_US) {
        flpr_loan_open();                   /* the nap under way            */
        flpr_loan_soft = 1u;
        flpr_listen_open();
    } else if (!flpr_listen_on && flpr_loan_on && flpr_loan_soft) {
        flpr_listen_shut();
        flpr_loan_shut();
    }
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
}

int tiku_flpr_arch_radio_borrow(uint32_t need_us, uint32_t wait_ms)
{
    tiku_clock_time_t start = tiku_clock_time();
    tiku_clock_time_t dl =
        (tiku_clock_time_t)(((uint32_t)TIKU_CLOCK_SECOND * wait_ms) / 1000u);
    uint32_t spin = 0u;

    /* A scanner naps while this waits, and a nap is what lends. */
    TIKU_FLPR_SHARED->loan_want = 1u;
    for (;;) {
        uint32_t primask = flpr_irq_mask();

        if (flpr_nap_on && flpr_loan_on && flpr_loan_soft) {
            flpr_listen_shut();             /* an operation comes first      */
            flpr_loan_shut();
        }
        if (flpr_nap_on && !flpr_loan_on) {
            flpr_loan_open();
            if (tiku_flpr_arch_radio_left_us() >= (int32_t)need_us) {
                TIKU_FLPR_SHARED->loan_want = flpr_loan_want;
                __asm__ volatile ("msr primask, %0" :: "r" (primask)
                                  : "memory");
                return 0;
            }
            flpr_loan_shut();               /* too little of this nap left   */
        }
        __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
        if ((++spin & 0xFFFu) == 0u) {
            tiku_watchdog_kick();
            if ((tiku_clock_time_t)(tiku_clock_time() - start) >= dl) {
                TIKU_FLPR_SHARED->loan_want = flpr_loan_want;
                return -1;
            }
        }
    }
}

void tiku_flpr_arch_radio_return(void)
{
    uint32_t primask = flpr_irq_mask();

    if (flpr_loan_on) {
        flpr_loan_shut();
        if (flpr_loan_due) {
            flpr_loan_due = 0u;
            flpr_nap_end();
        }
    }
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
}

/**
 * @brief Take a nap request the firmware has posted: refuse one too short
 *        to be worth it, or with a command waiting; else stop TIMER10,
 *        release the session's clocks and set the alarm.
 */
static void flpr_nap_service(void)
{
    tiku_flpr_shared_t *sh = TIKU_FLPR_SHARED;
    uint32_t primask, seq = sh->nap_req_seq, t0;
    uint64_t g0;
    int32_t  gap_us;

    if (!flpr_booted || seq == flpr_nap_seen) {
        return;
    }
    primask = flpr_irq_mask();
    flpr_nap_seen = seq;
    (void)tiku_nordic_grtc_now();           /* as in flpr_nap_end()   */
    NRF_TIMER10_NS->TASKS_CAPTURE[FLPR_T10_CC_M33] = 1u;
    g0 = tiku_nordic_grtc_now();
    t0 = NRF_TIMER10_NS->CC[FLPR_T10_CC_M33];
    gap_us = (int32_t)(sh->nap_target - t0) / (int32_t)FLPR_T10_PER_US;
    if (sh->cmd != 0u || !tiku_nordic_grtc_alarm_available() ||
        gap_us < (int32_t)(FLPR_NAP_LEAD_US + FLPR_NAP_MIN_US)) {
        flpr_nap_ack(0u);
    } else {
        NRF_TIMER10_NS->TASKS_STOP = 1u;
        flpr_nap_t0 = t0;
        flpr_nap_g0 = g0;
        flpr_nap_at = g0 + (uint32_t)gap_us - FLPR_NAP_LEAD_US;
        flpr_nap_on = 1u;
        /* A borrower of the radio keeps the crystal and constant latency
         * through the nap. */
        flpr_nap_kept = flpr_loan_want;
        if (!flpr_nap_kept) {
            tiku_radio_arch_constlat_hold(0);
            tiku_nordic_hf_nap(1);
        }
        tiku_nordic_grtc_alarm(flpr_nap_at, flpr_nap_end);
        if (flpr_listen_on && flpr_listen_open != (void (*)(void))0 &&
            gap_us > (int32_t)(FLPR_NAP_LEAD_US + FLPR_LOAN_LISTEN_MIN_US)) {
            flpr_loan_open();
            flpr_loan_soft = 1u;
            flpr_listen_open();
        }
    }
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
}

/* The link's owner's call at each doorbell, or NULL. */
static void (*flpr_bell)(void);

void tiku_flpr_arch_bell_set(void (*fn)(void))
{
    flpr_bell = fn;
}

/**
 * @brief VPR00 doorbell ISR (IRQ 76): clear the event, take a nap request,
 *        call the link's owner, and copy the f2a message into flpr_reply.
 *        tiku_flpr_arch_poll() also calls it.
 */
void tiku_nordic_flpr_isr(void)
{
    uint32_t len = TIKU_FLPR_SHARED->f2a_len;

    NRF_VPR00_NS->EVENTS_TRIGGERED[TIKU_FLPR_DOORBELL_EVENT] = 0u;
    flpr_nap_service();
    if (flpr_bell != (void (*)(void))0) {
        flpr_bell();
    }
    if (len > TIKU_FLPR_MSG_CAP) {
        len = TIKU_FLPR_MSG_CAP;
    }
    memcpy(flpr_reply, (const void *)TIKU_FLPR_SHARED->f2a_buf, len);
    flpr_reply_len = len;
    flpr_reply_seq++;
}

int tiku_flpr_arch_send(const void *data, uint32_t len)
{
    if (len > TIKU_FLPR_MSG_CAP || !tiku_flpr_arch_running()) {
        return -1;
    }
    memcpy((void *)TIKU_FLPR_SHARED->a2f_buf, data, len);
    TIKU_FLPR_SHARED->a2f_len = len;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->a2f_seq = TIKU_FLPR_SHARED->a2f_seq + 1u;
    return 0;
}

/* Polled pull, for a consumer that does not wait on the doorbell: this
 * checks the mailbox seq and captures as the ISR does.  A doorbell that has
 * fired captured first. */
static uint32_t flpr_pulled_seq;

void tiku_flpr_arch_poll(void)
{
    uint32_t seq = TIKU_FLPR_SHARED->f2a_seq;

    if (seq != flpr_pulled_seq) {
        flpr_pulled_seq = seq;
        tiku_nordic_flpr_isr();
    }
}

uint32_t tiku_flpr_arch_reply_seq(void)
{
    return flpr_reply_seq;
}

uint32_t tiku_flpr_arch_reply(void *out, uint32_t cap)
{
    uint32_t len = flpr_reply_len;

    if (len > cap) {
        len = cap;
    }
    memcpy(out, flpr_reply, len);
    return len;
}

/*---------------------------------------------------------------------------*/
/* Pulse engine: command the waveform, verify it on the same pad             */
/*---------------------------------------------------------------------------*/

int tiku_flpr_arch_pulse(uint32_t period_us, uint32_t edges,
                         uint32_t *measured, uint32_t *ms)
{
    volatile tiku_flpr_pulse_t *req =
        (volatile tiku_flpr_pulse_t *)TIKU_FLPR_SHARED->a2f_buf;
#if defined(TIKU_DEVICE_NRF54LV10A)
    /* No pulse engine: VIO bit 7 is P2.07, and this part has no P2. */
    (void)req; (void)period_us; (void)edges; (void)measured; (void)ms;
    return -1;
#else
    uint32_t mask = 1u << TIKU_FLPR_VIO_BIT;
    uint32_t count = 0u, prev, cur, spin;
    tiku_clock_time_t t0 = tiku_clock_time();

    if (!tiku_flpr_arch_running() ||
        period_us < 10u || period_us > 100000u ||
        edges == 0u || edges > 100000u ||
        (period_us * edges) > 6000000u) {      /* <= ~3 s of waveform      */
        return -1;
    }

    /* Hand P2.07 (LED3) to the VPR's fast I/O with the input buffer
     * connected, so this core reads the pad through P2.IN and counts the
     * transitions itself. */
    NRF_P2_S->PIN_CNF[TIKU_FLPR_VIO_BIT] =
        (1u << 28) |                           /* CTRLSEL = VPR            */
        (0u << 1);                             /* INPUT = Connect          */

    /* Half-cycles come from the live core clock: the FLPR shares HCLK128M
     * with the M33 (datasheet block diagram: both sit in "MCU PD
     * (128 MHz)"), so its cycle rate is 64 or 128 MHz with the core. */
    req->half_cycles = period_us * (uint32_t)(tiku_nordic_cpu_hz_now()
                                              / 2000000UL);
    req->edges = edges;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->rsp = 0u;
    TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_PULSE;

    /* Sample the pad until the firmware reports DONE or the spin bound
     * runs out.  The poll loop samples at several MHz, faster than the
     * shortest period accepted (10 us). */
    prev = NRF_P2_S->IN & mask;
    for (spin = 0u; spin < 20000000u; spin++) {
        cur = NRF_P2_S->IN & mask;
        if (cur != prev) {
            count++;
            prev = cur;
        }
        if (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_PULSE_DONE) {
            break;
        }
    }
    TIKU_FLPR_SHARED->rsp = 0u;
    if (measured != (uint32_t *)0) {
        *measured = count;
    }
    if (ms != (uint32_t *)0) {
        *ms = (uint32_t)((tiku_clock_time_t)(tiku_clock_time() - t0))
              * 1000u / (uint32_t)TIKU_CLOCK_SECOND;
    }
    return (spin < 20000000u) ? 0 : -2;       /* -2: firmware never DONE  */
#endif /* TIKU_DEVICE_NRF54LV10A */
}

/*---------------------------------------------------------------------------*/
/* Compute-only load (power characterisation)                                */
/*---------------------------------------------------------------------------*/

int tiku_flpr_arch_spin_start(uint32_t iters)
{
    if (!tiku_flpr_arch_running() || iters == 0u) {
        return -1;
    }
    TIKU_FLPR_SHARED->spin_passes = 0u;
    TIKU_FLPR_SHARED->spin_iters = iters;
    TIKU_FLPR_SHARED->rsp = 0u;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_SPIN;
    return 0;
}

uint32_t tiku_flpr_arch_spin_passes(void)
{
    return TIKU_FLPR_SHARED->spin_passes;
}

/* End a sustained load early.  The firmware re-reads the request count every
 * pass, so zeroing it drops the coprocessor back to its mailbox loop. */
void tiku_flpr_arch_spin_abort(void)
{
    TIKU_FLPR_SHARED->spin_iters = 0u;
    __asm__ volatile ("dsb 0xF" ::: "memory");
}

int tiku_flpr_arch_spin_done(void)
{
    return (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_SPIN_DONE) ? 1 : 0;
}

/* Timed against the GRTC SYSCOUNTER (1 MHz, independent of the PLL); the
 * 128 Hz system tick is too coarse for short runs. */
int tiku_flpr_arch_spin_timed(uint32_t iters, uint32_t *passes, uint32_t *us)
{
    uint32_t t0, spin;

    if (tiku_flpr_arch_spin_start(iters) != 0) {
        return -1;
    }
    t0 = NRF_GRTC_S->SYSCOUNTER[0].SYSCOUNTERL;
    for (spin = 0u; spin < 200000000u; spin++) {
        if (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_SPIN_DONE) {
            break;
        }
    }
    if (us != (uint32_t *)0) {
        *us = (uint32_t)(NRF_GRTC_S->SYSCOUNTER[0].SYSCOUNTERL - t0);
    }
    if (passes != (uint32_t *)0) {
        *passes = TIKU_FLPR_SHARED->spin_passes;
    }
    TIKU_FLPR_SHARED->rsp = 0u;
    return (spin < 200000000u) ? 0 : -2;
}

/*---------------------------------------------------------------------------*/
/* Beacon offload                                                            */
/*---------------------------------------------------------------------------*/

/* CCM00's SPU00 slot: bits 17:12 of its address, 6 on the nRF54L15
 * (0x50046000) and 10 on the nRF54LM20A/B and nRF54LV10A (0x5004A000). */
#define FLPR_SPU00_CCM00  ((NRF_CCM00_S_BASE >> 12) & 0x3Fu)

/**
 * @brief Make the radio peripherals non-secure for the FLPR (@p on), or
 *        secure again.
 *
 * Covers CCM00 (SPU00 slot FLPR_SPU00_CCM00), RADIO, TIMER10 and DPPIC10
 * (SPU10 slots 10, 5, 2), the clock-request UARTE (SPU20 slot
 * TIKU_RADIO_KICK_SPU20) and DPPI channels 3..5.
 *
 * @note The M33 programs the radio link config before the flip and leaves
 *       these peripherals alone until the flip back.
 */
static void flpr_radio_ns(int on)
{
    /* SECATTR (bit 4) and the DMA attribute (bit 5) both go non-secure, so
     * the FLPR can drive the peripherals and the radio's EasyDMA can read
     * the PDU from the non-secure carve.  TIMER10 and DPPIC10 time the
     * advertiser's scan response.  The DPPI channels the reply uses
     * (3 PHYEND, 4 ADDRESS, 5 TXEN) carry their own security attribute: a
     * channel left secure never meets a non-secure publisher. */
    uint32_t ch;
    if (on) {
        NRF_SPU00_S->PERIPH[FLPR_SPU00_CCM00].PERM &= ~((1u << 4) | (1u << 5));
        NRF_SPU10_S->PERIPH[10].PERM &= ~((1u << 4) | (1u << 5));
        NRF_SPU10_S->PERIPH[5].PERM  &= ~((1u << 4) | (1u << 5));
        NRF_SPU10_S->PERIPH[2].PERM  &= ~((1u << 4) | (1u << 5));
        NRF_SPU20_S->PERIPH[TIKU_RADIO_KICK_SPU20].PERM &= ~((1u << 4) | (1u << 5));
        for (ch = 3u; ch <= 5u; ch++) {
            NRF_SPU10_S->FEATURE.DPPIC.CH[ch] &= ~(1u << 4);
        }
    } else {
        for (ch = 3u; ch <= 5u; ch++) {
            NRF_SPU10_S->FEATURE.DPPIC.CH[ch] |= (1u << 4);
        }
        NRF_SPU10_S->PERIPH[10].PERM |= (1u << 4) | (1u << 5);
        NRF_SPU10_S->PERIPH[5].PERM  |= (1u << 4) | (1u << 5);
        NRF_SPU10_S->PERIPH[2].PERM  |= (1u << 4) | (1u << 5);
        NRF_SPU20_S->PERIPH[TIKU_RADIO_KICK_SPU20].PERM |= (1u << 4) | (1u << 5);
        NRF_SPU00_S->PERIPH[FLPR_SPU00_CCM00].PERM |= (1u << 4) | (1u << 5);
    }
    __asm__ volatile ("dsb 0xF" ::: "memory");
    if (!on && TIKU_RADIO_KICK_S->ENABLE != 0u) {
        /* The clock-request UARTE comes back as the FLPR left it: enabled,
         * it draws current through this core's sleeps. */
        uint32_t spin;

        TIKU_RADIO_KICK_S->EVENTS_TXSTOPPED  = 0u;
        TIKU_RADIO_KICK_S->TASKS_DMA.TX.STOP = 1u;
        for (spin = 0u; spin < 20000u &&
                        TIKU_RADIO_KICK_S->EVENTS_TXSTOPPED == 0u; spin++) {
        }
        TIKU_RADIO_KICK_S->ENABLE = 0u;
    }
}

int tiku_flpr_arch_beacon(const uint8_t *pdu, uint32_t len,
                          uint32_t interval_ms)
{
    volatile tiku_flpr_beacon_t *b =
        (volatile tiku_flpr_beacon_t *)TIKU_FLPR_SHARED->a2f_buf;
    uint32_t i;

    if (!tiku_flpr_arch_running() || len > sizeof(b->pdu) ||
        interval_ms == 0u ||
        interval_ms > UINT32_MAX /
                      (uint32_t)(tiku_nordic_cpu_hz_now() / 10000UL)) {
        return -1;
    }
    flpr_radio_ns(1);
    for (i = 0u; i < len; i++) {
        b->pdu[i] = pdu[i];
    }
    b->pdu_len = len;
    b->pace_iters = interval_ms *
                    (uint32_t)(tiku_nordic_cpu_hz_now() / 10000UL);
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_BEACON;
    flpr_beacon_posted = 1u;
    return 0;
}

void tiku_flpr_arch_beacon_stop(void)
{
    uint32_t spin;

    TIKU_FLPR_SHARED->rsp = 0u;
    TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_BEACON_STOP;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    for (spin = 0u; spin < 2000000u; spin++) {
        if (TIKU_FLPR_SHARED->rsp == TIKU_FLPR_RSP_BEACON_STOPPED) {
            break;
        }
    }
    TIKU_FLPR_SHARED->rsp = 0u;
    flpr_beacon_posted = 0u;
    flpr_radio_ns(0);
}

uint32_t tiku_flpr_arch_beacon_bursts(void)
{
    if (TIKU_FLPR_SHARED->cmd == TIKU_FLPR_CMD_BEACON) {
        return 0u;  /* The new command has not reset its counter yet. */
    }
    return TIKU_FLPR_SHARED->beacon_bursts;
}

/*---------------------------------------------------------------------------*/
/* RX probe: the FLPR listens on advertising channel 37                      */
/*---------------------------------------------------------------------------*/

int tiku_flpr_arch_rxprobe(uint32_t *addr_evts, uint32_t *crcok_evts,
                           uint8_t *first, uint32_t cap, uint32_t *flen)
{
    uint32_t spin, n;

    if (!tiku_flpr_arch_running()) {
        return -1;
    }
    TIKU_FLPR_SHARED->rx_done = 0u;
    flpr_radio_ns(1);                          /* RADIO+UARTE21 -> NonSecure */
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_RXPROBE;

    /* The FLPR bounds the probe itself; block until it publishes rx_done,
     * kicking the watchdog through the listen. */
    for (spin = 0u; spin < 400000000u; spin++) {
        if (TIKU_FLPR_SHARED->rx_done != 0u) {
            break;
        }
        if ((spin & 0xFFFFFu) == 0u) {
            tiku_watchdog_kick();
        }
    }
    flpr_radio_ns(0);                          /* reclaim secure alias       */

    if (TIKU_FLPR_SHARED->rx_done == 0u) {
        return -2;
    }
    if (addr_evts != (uint32_t *)0) {
        *addr_evts = TIKU_FLPR_SHARED->rx_addr_evts;
    }
    if (crcok_evts != (uint32_t *)0) {
        *crcok_evts = TIKU_FLPR_SHARED->rx_crcok_evts;
    }
    n = TIKU_FLPR_SHARED->rx_first_len;
    if (n > cap) {
        n = cap;
    }
    if (first != (uint8_t *)0) {
        memcpy(first, (const void *)TIKU_FLPR_SHARED->rx_first, n);
    }
    if (flen != (uint32_t *)0) {
        *flen = n;
    }
    return 0;
}

/*---------------------------------------------------------------------------*/
/* Connection controller: the FLPR advertises, captures and holds a link     */
/*---------------------------------------------------------------------------*/

uint32_t tiku_flpr_arch_adv_txen_ticks;      /* 0 = the controller's own */
uint32_t tiku_flpr_arch_adv_gap_us;          /* 0 = the firmware's 20 ms  */

/**
 * @brief Stage the SCAN_RSP and the reply timing for the next advertise.
 *
 * An absent, empty or oversized @p rsp leaves rsp_len 0, and the controller
 * mirrors the advert, which a scanner's duplicate filter can drop as a
 * repeat.
 */
static void flpr_conn_set_scanrsp(volatile tiku_flpr_conn_t *in,
                                  const uint8_t *rsp, uint32_t rsp_len)
{
    uint32_t i;

    in->txen_ticks = tiku_flpr_arch_adv_txen_ticks;
    in->gap_us = tiku_flpr_arch_adv_gap_us;

    if (rsp == (const uint8_t *)0 || rsp_len == 0u ||
        rsp_len > sizeof(in->rsp)) {
        in->rsp_len = 0u;
        return;
    }
    in->rsp_len = rsp_len;
    for (i = 0u; i < rsp_len; i++) {
        in->rsp[i] = rsp[i];
    }
}

int tiku_flpr_arch_conn_capture(const uint8_t *adv, uint32_t adv_len,
                                const uint8_t *rsp, uint32_t rsp_len,
                                const uint8_t *addr,
                                tiku_flpr_conn_info_t *out)
{
    volatile tiku_flpr_conn_t *in =
        (volatile tiku_flpr_conn_t *)TIKU_FLPR_SHARED->arg;
    uint32_t i, spin, st;

    if (!tiku_flpr_arch_running() || adv_len > sizeof(in->adv)) {
        return -1;
    }
    flpr_cmd_wait();
    FLPR_L0->conn_state = 0u;
    flpr_radio_ns(1);                          /* RADIO+UARTE21 -> NonSecure */
    in->adv_len = adv_len;
    for (i = 0u; i < 6u; i++) {
        in->addr[i] = addr[i];
    }
    for (i = 0u; i < adv_len; i++) {
        in->adv[i] = adv[i];
    }
    flpr_conn_set_scanrsp(in, rsp, rsp_len);
    in->ext = 0u;
    flpr_cmd_go(TIKU_FLPR_CMD_CONN_ADV);
    flpr_conn_posted |= (uint8_t)(1u << flpr_sel);

    /* Block until the FLPR connects (1) or gives up (2), or the spin bound
     * runs out; the watchdog is kicked meanwhile. */
    for (spin = 0u; spin < 400000000u; spin++) {
        st = FLPR_L0->conn_state;
        if (st == 1u || st == 2u) {
            break;
        }
        if ((spin & 0xFFFFFu) == 0u) {
            tiku_watchdog_kick();
        }
    }

    if (FLPR_L0->conn_state != 1u) {
        tiku_flpr_arch_conn_stop();            /* stop, reclaim secure       */
        return -2;
    }
    /* Connected: the FLPR holds the link and still drives the non-secure
     * RADIO, so the radio stays non-secure here; conn_stop() flips it back
     * once the coprocessor has left its hold loop. */
    if (out != (tiku_flpr_conn_info_t *)0) {
        out->aa       = FLPR_L0->conn_aa;
        out->crcinit  = FLPR_L0->conn_crcinit;
        out->interval = FLPR_L0->conn_interval;
        out->timeout  = FLPR_L0->conn_timeout;
        out->hop      = FLPR_L0->conn_hop;
        out->winsize  = FLPR_L0->conn_winsize;
    }
    return 0;
}

/* 1 while the FLPR is holding a live link. */
int tiku_flpr_arch_conn_active(void)
{
    return (FLPR_L0->conn_state == 1u) ? 1 : 0;
}

uint32_t tiku_flpr_arch_conn_state(void)
{
    return FLPR_L0->conn_state;
}

/* Connection events the FLPR has serviced (rising = link alive). */
uint32_t tiku_flpr_arch_conn_events(void)
{
    return FLPR_L0->conn_events;
}

/* Peer and local address from the CONNECT_IND, for SMP f5/f6.  Copies InitA
 * (central = A) and AdvA (local = B); returns the type bitfield (bit0 InitA,
 * bit1 AdvA; 1 = random).  Valid once conn_active(). */
uint8_t tiku_flpr_arch_conn_addrs(uint8_t inita[6], uint8_t adva[6])
{
    int i;
    for (i = 0; i < 6; i++) {
        if (inita != (uint8_t *)0) {
            inita[i] = FLPR_L0->conn_inita[i];
        }
        if (adva != (uint8_t *)0) {
            adva[i] = FLPR_L0->conn_adva[i];
        }
    }
    return FLPR_L0->conn_addr_types;
}

/* Last enc_req_seq a session key was derived for. */
/* What this core keeps for each link's encryption start: the request last
 * serviced, and as the central the key, the start posted and the start
 * whose key went out. */
static struct {
    uint32_t enc_serviced, cen_seq, cen_keyed;
    uint8_t  cen_ltk[16];
} flpr_per[TIKU_FLPR_LINKS];
#define flpr_enc_serviced  (flpr_per[flpr_sel].enc_serviced)
#define flpr_cen_seq       (flpr_per[flpr_sel].cen_seq)
#define flpr_cen_keyed     (flpr_per[flpr_sel].cen_keyed)
#define flpr_cen_ltk       (flpr_per[flpr_sel].cen_ltk)

/* Service an LL_ENC_REQ the FLPR forwarded: generate SKDs and IVs, derive
 * SK = e(LTK, SKDm||SKDs) and IV = IVm||IVs, publish them, and release the
 * FLPR to send LL_ENC_RSP.  Returns 1 on the call that services a request. */
int tiku_flpr_arch_enc_request(uint8_t rand[8], uint16_t *ediv)
{
    uint32_t req = FLPR_L0->enc_req_seq;
    uint8_t  skds[8], ivs[4];
    int i;

    if (req == flpr_enc_serviced || req == 0u) {
        return 0;                                /* no new request           */
    }
    flpr_enc_serviced = req;
    tiku_trng_arch_init();
    (void)tiku_trng_arch_read_bytes(skds, 8);
    (void)tiku_trng_arch_read_bytes(ivs, 4);
    for (i = 0; i < 8; i++) {
        FLPR_L0->enc_skds[i] = skds[i];
        rand[i] = FLPR_L0->enc_rand[i];
    }
    for (i = 0; i < 4; i++) {
        FLPR_L0->enc_ivs[i] = ivs[i];
    }
    *ediv = FLPR_L0->enc_ediv;
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->enc_rsp_seq = req;                       /* LL_ENC_RSP goes out      */
    return 1;
}

/* SK = e(LTK, SKD), SKD = SKDs || SKDm: AES takes both most significant
 * octet first, and the LTK comes least first, as HCI carries it, the halves
 * as they went on air.  IV = IVm || IVs.  Both roles derive it the same
 * way, from the SKDs and SKDm the shared page holds. */
static void flpr_enc_derive(const uint8_t ltk[16])
{
    uint8_t key[16], skd[16], sk[16];
    int i;

    for (i = 0; i < 16; i++) {
        key[i] = ltk[15 - i];
    }
    for (i = 0; i < 8; i++) {
        skd[i] = FLPR_L0->enc_skds[7 - i];
        skd[8 + i] = FLPR_L0->enc_skdm[7 - i];
    }
    (void)tiku_crypto_arch_aes_ecb(0, key, 16u, skd, sk);
    for (i = 0; i < 16; i++) {
        FLPR_L0->enc_sk[i] = sk[i];
    }
    for (i = 0; i < 4; i++) {
        FLPR_L0->enc_iv[i] = FLPR_L0->enc_ivm[i];
        FLPR_L0->enc_iv[4 + i] = FLPR_L0->enc_ivs[i];
    }
    FLPR_L0->enc_key_status = 0u;
}

void tiku_flpr_arch_enc_key(const uint8_t ltk[16])
{
    if (ltk == (const uint8_t *)0) {
        FLPR_L0->enc_key_status = 0x06u;              /* PIN or Key Missing       */
    } else {
        flpr_enc_derive(ltk);
    }
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->enc_key_seq = flpr_enc_serviced;         /* START_ENC_REQ, or REJECT */
}

/* The central's start: the LTK waits here for the peripheral's SKDs. */

int tiku_flpr_arch_enc_start(const uint8_t rand[8], uint16_t ediv,
                             const uint8_t ltk[16])
{
    uint8_t skdm[8], ivm[4];
    int i;

    if (!tiku_flpr_arch_conn_active() || FLPR_L0->conn_role == 0u ||
        ltk == (const uint8_t *)0) {
        return -1;
    }
    tiku_trng_arch_init();
    (void)tiku_trng_arch_read_bytes(skdm, 8);
    (void)tiku_trng_arch_read_bytes(ivm, 4);
    for (i = 0; i < 8; i++) {
        FLPR_L0->enc_rand[i] = rand[i];
        FLPR_L0->enc_skdm[i] = skdm[i];
    }
    for (i = 0; i < 4; i++) {
        FLPR_L0->enc_ivm[i] = ivm[i];
    }
    FLPR_L0->enc_ediv = ediv;
    FLPR_L0->enc_fail = 0u;
    memcpy(flpr_cen_ltk, ltk, 16u);
    flpr_cen_seq = FLPR_L0->enc_start_seq + 1u;
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->enc_start_seq = flpr_cen_seq;            /* LL_ENC_REQ goes out      */
    return 0;
}

int tiku_flpr_arch_enc_central_service(void)
{
    if (FLPR_L0->conn_role == 0u || flpr_cen_seq == 0u ||
        FLPR_L0->enc_rsp_seq != flpr_cen_seq || flpr_cen_keyed == flpr_cen_seq) {
        return 0;                                /* no SKDs for this start   */
    }
    flpr_cen_keyed = flpr_cen_seq;
    flpr_enc_derive(flpr_cen_ltk);
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->enc_key_seq = flpr_cen_seq;              /* the FLPR takes the key   */
    return 1;
}

uint32_t tiku_flpr_arch_enc_fail(void)
{
    uint32_t code = FLPR_L0->enc_fail;

    if (code != 0u) {
        FLPR_L0->enc_fail = 0u;
    }
    return code;
}

uint32_t tiku_flpr_arch_conn_role(void)
{
    return FLPR_L0->conn_role;
}

uint32_t tiku_flpr_arch_enc_on(void)
{
    return FLPR_L0->enc_on;
}

int tiku_flpr_arch_enc_service(const uint8_t ltk[16])
{
    uint8_t  rand[8];
    uint16_t ediv;

    if (ltk == (const uint8_t *)0 || !tiku_flpr_arch_enc_request(rand, &ediv)) {
        return 0;                                /* no new request           */
    }
    tiku_flpr_arch_enc_key(ltk);
    return 1;
}

/* Copy the derived session key (valid once enc_service() has returned 1). */
void tiku_flpr_arch_enc_sk(uint8_t sk[16])
{
    int i;
    for (i = 0; i < 16; i++) {
        sk[i] = FLPR_L0->enc_sk[i];
    }
}

/* Copy the session IV = IVm||IVs (valid once enc_service() has returned 1). */
void tiku_flpr_arch_enc_iv(uint8_t iv[8])
{
    int i;
    for (i = 0; i < 8; i++) {
        iv[i] = FLPR_L0->enc_iv[i];
    }
}

/* Effective DLE max LL payload (0 until an LL_LENGTH_REQ is answered). */
uint32_t tiku_flpr_arch_dle_max(void)
{
    return FLPR_L0->dle_max;
}

/* Current PHY (0 = 1M, 1 = 2M, 2 = Coded S8); @p at_evt gets the
 * conn_events count at the switch. */
uint32_t tiku_flpr_arch_conn_phy(uint32_t *at_evt)
{
    if (at_evt != (uint32_t *)0) {
        *at_evt = FLPR_L0->conn_phy_evt;
    }
    return FLPR_L0->conn_phy;
}

void tiku_flpr_arch_phy_request(uint32_t want)
{
    FLPR_L0->phy_want = want & 0x07u;
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->phy_req_seq = FLPR_L0->phy_req_seq + 1u;      /* the FLPR takes it next    */
}

void tiku_flpr_arch_cu_request(uint32_t interval, uint32_t latency,
                               uint32_t timeout)
{
    FLPR_L0->cu_want_interval = interval;
    FLPR_L0->cu_want_latency  = latency;
    FLPR_L0->cu_want_timeout  = timeout;
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->cu_req_seq = FLPR_L0->cu_req_seq + 1u;        /* the FLPR takes it next    */
}

uint32_t tiku_flpr_arch_cu_done(uint32_t *status)
{
    if (status != (uint32_t *)0) {
        *status = FLPR_L0->cu_status;
    }
    return FLPR_L0->cu_done_seq;
}

void tiku_flpr_arch_len_request(uint32_t octets)
{
    FLPR_L0->len_want = octets;
    __asm__ volatile ("dmb 0xF" ::: "memory");
    FLPR_L0->len_req_seq = FLPR_L0->len_req_seq + 1u;      /* the FLPR takes it next    */
}

uint32_t tiku_flpr_arch_len_done(uint32_t *tx, uint32_t *rx)
{
    if (tx != (uint32_t *)0) {
        *tx = FLPR_L0->len_tx;
    }
    if (rx != (uint32_t *)0) {
        *rx = FLPR_L0->len_rx;
    }
    return FLPR_L0->len_done_seq;
}

void tiku_flpr_arch_phy_allow(uint32_t mask)
{
    uint32_t i;

    for (i = 0u; i < TIKU_FLPR_LINKS; i++) {
        TIKU_FLPR_SHARED->link[i].phy_allow = mask & 0x07u;
    }
}

uint32_t tiku_flpr_arch_phy_done(uint32_t *status)
{
    if (status != (uint32_t *)0) {
        *status = FLPR_L0->phy_status;
    }
    return FLPR_L0->phy_done_seq;
}

/* PHY-switch telemetry: RADIO->MODE read back at the switch (4 = 2M) and the
 * ADDRESS and CRCOK events caught on the new PHY.  mode != 4 after a 2M
 * switch means the write did not take; mode == 4 with addr == 0 means the
 * receiver hears nothing on 2M. */
void tiku_flpr_arch_conn_phy_diag(uint32_t *mode, uint32_t *addr,
                                  uint32_t *crcok)
{
    if (mode != (uint32_t *)0) {
        *mode = FLPR_L0->conn_phy_mode;
    }
    if (addr != (uint32_t *)0) {
        *addr = FLPR_L0->conn_phy_addr;
    }
    if (crcok != (uint32_t *)0) {
        *crcok = FLPR_L0->conn_phy_crcok;
    }
}

/* Advertising telemetry: what the advertiser sent and what answered it. */
void tiku_flpr_arch_adv_counts(uint32_t *tx, uint32_t *scanreq,
                               uint32_t *scanrsp, uint32_t *other)
{
    if (tx != (uint32_t *)0) {
        *tx = TIKU_FLPR_SHARED->adv_tx;
    }
    if (scanreq != (uint32_t *)0) {
        *scanreq = TIKU_FLPR_SHARED->adv_scanreq;
    }
    if (scanrsp != (uint32_t *)0) {
        *scanrsp = TIKU_FLPR_SHARED->adv_scanrsp;
    }
    if (other != (uint32_t *)0) {
        *other = TIKU_FLPR_SHARED->adv_rxother;
    }
}

uint32_t tiku_flpr_arch_adv_tifs(void)
{
    return TIKU_FLPR_SHARED->adv_tifs;
}

/* LL updates the FLPR applied at their Instant this connection. */
uint32_t tiku_flpr_arch_conn_updates(uint32_t *chan_map, uint32_t *conn_upd)
{
    uint32_t cm = FLPR_L0->conn_cm;
    uint32_t cu = FLPR_L0->conn_cu;
    if (chan_map != (uint32_t *)0) {
        *chan_map = cm;
    }
    if (conn_upd != (uint32_t *)0) {
        *conn_upd = cu;
    }
    return cm + cu;
}

/* The held link's parameters, as its CONNECT_IND set them. */
void tiku_flpr_arch_conn_params(tiku_flpr_conn_params_t *out)
{
    out->interval = FLPR_L0->conn_interval;
    out->latency  = FLPR_L0->conn_latency;
    out->timeout  = FLPR_L0->conn_timeout;
    out->sca      = FLPR_L0->conn_sca;
}

uint8_t tiku_flpr_arch_conn_reason(void)
{
    return FLPR_L0->conn_reason;
}

void tiku_flpr_arch_conn_terminate(uint8_t reason)
{
    FLPR_L0->conn_term = (reason != 0u) ? reason : 0x13u;
}

/* Connection-event telemetry from the FLPR, and the CONNECT_IND's window. */
void tiku_flpr_arch_conn_timing(tiku_flpr_conn_timing_t *out)
{
    out->misses     = FLPR_L0->conn_misses;
    out->late_opens = FLPR_L0->conn_late;
    out->late_tx    = FLPR_L0->conn_tx_late;
    out->first      = FLPR_L0->conn_first;
    out->widen_us   = FLPR_L0->conn_widen_us;
    out->interval   = FLPR_L0->conn_interval;
    out->winoffset  = FLPR_L0->conn_winoffset;
    out->winsize    = FLPR_L0->conn_winsize;
}

/** @brief Wait, with the firmware kept awake, until it has taken the last
 *         command: the next one's argument may then be written. */
static void flpr_cmd_wait(void)
{
    uint32_t spin;

    for (spin = 0u; spin < 4000000u && TIKU_FLPR_SHARED->cmd != 0u; spin++) {
        if ((spin & 0x3FFFu) == 0u) {
            flpr_nap_end();
            NRF_VPR00_NS->TASKS_TRIGGER[TIKU_FLPR_WAKE_TASK] = 1u;
            tiku_watchdog_kick();
        }
    }
}

/**
 * @brief Post command @p c for the selected link, and wake the firmware.
 *
 * It finds the firmware awake: a nap asked for after the command is
 * refused, one under way is ended, and the task ends a WFI between two
 * events.
 */
static void flpr_cmd_go(uint32_t c)
{
    TIKU_FLPR_SHARED->cmd_link = flpr_sel;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->cmd = c;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    flpr_nap_end();
    NRF_VPR00_NS->TASKS_TRIGGER[TIKU_FLPR_WAKE_TASK] = 1u;
}

uint8_t tiku_flpr_arch_link_select(uint8_t link)
{
    uint8_t was = flpr_sel;

    if (link < TIKU_FLPR_LINKS) {
        flpr_sel = link;
    }
    return was;
}

uint8_t tiku_flpr_arch_conn_rx_link(void)
{
    return (uint8_t)TIKU_FLPR_SHARED->f2a_link;
}

uint32_t tiku_flpr_arch_conn_rx_info(void)
{
    return TIKU_FLPR_SHARED->f2a_llid;
}

void tiku_flpr_arch_conn_rx_drop(void)
{
    flpr_nus_rx_seen = TIKU_FLPR_SHARED->f2a_seq;
    __asm__ volatile ("dmb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->f2a_ack = flpr_nus_rx_seen;
}

/* The scanner's bit in flpr_conn_posted, above the links'. */
#define FLPR_POSTED_SCAN  0x80u

int tiku_flpr_arch_scan(uint8_t mode, const uint8_t *scana)
{
    uint8_t  phys = (uint8_t)(mode & 0x05u);
    uint32_t spin;

    if (!tiku_flpr_arch_running()) {
        return -1;
    }
    flpr_cmd_wait();
    if (phys != 0u) {
        if (flpr_conn_posted == 0u) {
            tiku_flpr_arch_conn_rx_drop();     /* the mailbox starts free */
        }
        flpr_radio_ns(1);
        flpr_conn_posted |= FLPR_POSTED_SCAN;
        if ((mode & TIKU_FLPR_SCAN_ACTIVE) != 0u &&
            scana != (const uint8_t *)0) {
            for (spin = 0u; spin < 6u; spin++) {
                TIKU_FLPR_SHARED->scan_addr[spin] = scana[spin];
            }
        } else {
            mode = phys;                        /* passive */
        }
    }
    TIKU_FLPR_SHARED->scan_req = (phys != 0u) ? mode : 0u;
    flpr_cmd_go(TIKU_FLPR_CMD_SCAN);
    if (phys == 0u) {
        /* Off the radio before it is taken back. */
        for (spin = 0u; spin < 4000000u &&
                        (TIKU_FLPR_SHARED->cmd != 0u ||
                         TIKU_FLPR_SHARED->scan_on != 0u); spin++) {
            if ((spin & 0x3FFFu) == 0u) {
                tiku_watchdog_kick();
            }
        }
        flpr_conn_posted &= (uint8_t)~FLPR_POSTED_SCAN;
        if (flpr_conn_posted == 0u) {
            flpr_radio_ns(0);
        }
    }
    return 0;
}

/* Ask the FLPR to end the selected link or its job and wait for it; the
 * stop is sent while conn_state is 1, or 0 on a running FLPR.  The RADIO is
 * made secure again once no link's job is left. */
void tiku_flpr_arch_conn_stop(void)
{
    uint32_t spin, st;

    st = FLPR_L0->conn_state;
    if (st == 1u || (st == 0u && tiku_flpr_arch_running())) {
        flpr_cmd_wait();
        flpr_cmd_go(TIKU_FLPR_CMD_CONN_STOP);
        for (spin = 0u; spin < 400000000u; spin++) {
            st = FLPR_L0->conn_state;
            if (st != 0u && st != 1u) {
                break;                          /* off the radio             */
            }
            if ((spin & 0xFFFFFu) == 0u) {
                tiku_watchdog_kick();
            }
        }
    }
    flpr_conn_posted &= (uint8_t)~(1u << flpr_sel);
    if (flpr_conn_posted == 0u) {
        flpr_radio_ns(0);                      /* reclaim secure alias       */
    }
}

/*---------------------------------------------------------------------------*/
/* L2CAP fragment pipe over the mailbox, for the BLE serial facade           */
/*---------------------------------------------------------------------------*/

/* Non-blocking advertise and hold: flip the radio non-secure, hand over the
 * ADV PDU and return.  The FLPR advertises, then holds the link on its own;
 * poll conn_active() for the link. */
/* During a connection the mailbox carries L2CAP fragments: conn_recv pops
 * one the controller forwarded, conn_send hands one of the host's back for
 * TX. */

/* Extended advertising for the next conn_start: the kind (0 legacy) with
 * its PHYs, secondary channel and ADI, taken by that call. */
static uint8_t  flpr_ext_kind, flpr_ext_pri, flpr_ext_sec, flpr_ext_ch;
static uint16_t flpr_ext_adi, flpr_ext_at;

int tiku_flpr_arch_conn_start_ext(uint16_t at, const uint8_t *addr,
                                  uint8_t pri_phy, uint8_t sec_phy,
                                  uint8_t aux_ch, uint16_t adi)
{
    if (!tiku_flpr_arch_running() || at >= TIKU_FLPR_POOL_BYTES ||
        aux_ch > 36u) {
        return -1;
    }
    flpr_ext_kind = 2u;
    flpr_ext_pri = pri_phy;
    flpr_ext_sec = sec_phy;
    flpr_ext_ch = aux_ch;
    flpr_ext_adi = adi;
    flpr_ext_at = at;
    return tiku_flpr_arch_conn_start((const uint8_t *)0, 0u,
                                     (const uint8_t *)0, 0u, addr);
}

uint8_t *tiku_flpr_arch_pool(void)
{
    return (uint8_t *)TIKU_FLPR_SHARED->pool;
}

/* A set's bit in flpr_conn_posted, between the links' and the scanner's. */
#define FLPR_POSTED_SET(i)  ((uint8_t)(0x10u << (i)))

int tiku_flpr_arch_set(uint8_t set, const tiku_flpr_set_t *in)
{
    volatile tiku_flpr_set_t *to;
    const uint8_t *src = (const uint8_t *)in;
    uint32_t i, spin;

    if (!tiku_flpr_arch_running() || set >= TIKU_FLPR_SETS ||
        in == (const tiku_flpr_set_t *)0) {
        return -1;
    }
    to = &TIKU_FLPR_SHARED->set[set];
    flpr_cmd_wait();
    if (in->kind != 0u) {
        flpr_radio_ns(1);
        flpr_conn_posted |= FLPR_POSTED_SET(set);
    }
    for (i = 0u; i < sizeof *in; i++) {
        ((volatile uint8_t *)to)[i] = src[i];
    }
    TIKU_FLPR_SHARED->cmd_link = set;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->cmd = TIKU_FLPR_CMD_SET;
    __asm__ volatile ("dsb 0xF" ::: "memory");
    flpr_nap_end();
    NRF_VPR00_NS->TASKS_TRIGGER[TIKU_FLPR_WAKE_TASK] = 1u;
    if (in->kind == 0u) {
        /* Off the radio before it is taken back. */
        for (spin = 0u; spin < 4000000u &&
                        (TIKU_FLPR_SHARED->cmd != 0u ||
                         (TIKU_FLPR_SHARED->set_on & (1u << set)) != 0u);
             spin++) {
            if ((spin & 0x3FFFu) == 0u) {
                tiku_watchdog_kick();
            }
        }
        flpr_conn_posted &= (uint8_t)~FLPR_POSTED_SET(set);
        if (flpr_conn_posted == 0u) {
            flpr_radio_ns(0);
        }
    }
    return 0;
}

int tiku_flpr_arch_pool_hold(uint8_t on)
{
    uint32_t spin, want = (on != 0u) ? 1u : 0u;

    if (!tiku_flpr_arch_running()) {
        return -1;
    }
    flpr_cmd_wait();
    TIKU_FLPR_SHARED->pool_hold = want;
    flpr_cmd_go(TIKU_FLPR_CMD_HOLD);
    for (spin = 0u; spin < 4000000u &&
                    (TIKU_FLPR_SHARED->cmd != 0u ||
                     TIKU_FLPR_SHARED->pool_held != want); spin++) {
        if ((spin & 0x3FFFu) == 0u) {
            tiku_watchdog_kick();
        }
    }
    return (TIKU_FLPR_SHARED->pool_held == want) ? 0 : -1;
}

uint32_t tiku_flpr_arch_set_events(uint8_t set)
{
    return (set < TIKU_FLPR_SETS) ? TIKU_FLPR_SHARED->set_tx[set] : 0u;
}

/* The sync's bit in flpr_conn_posted, between the sets' and the scanner's. */
#define FLPR_POSTED_SYNC  0x40u

int tiku_flpr_arch_sync(const tiku_flpr_sync_t *req)
{
    const uint8_t *src = (const uint8_t *)req;
    uint32_t i, spin;

    if (!tiku_flpr_arch_running() || req == (const tiku_flpr_sync_t *)0) {
        return -1;
    }
    flpr_cmd_wait();
    if (req->seek != 0u) {
        flpr_radio_ns(1);
        flpr_conn_posted |= FLPR_POSTED_SYNC;
    }
    for (i = 0u; i < sizeof *req; i++) {
        ((volatile uint8_t *)&TIKU_FLPR_SHARED->sync_req)[i] = src[i];
    }
    flpr_cmd_go(TIKU_FLPR_CMD_SYNC);
    if (req->seek == 0u) {
        /* Off the radio before it is taken back. */
        for (spin = 0u; spin < 4000000u &&
                        (TIKU_FLPR_SHARED->cmd != 0u ||
                         TIKU_FLPR_SHARED->sync_state != TIKU_FLPR_SYNC_OFF);
             spin++) {
            if ((spin & 0x3FFFu) == 0u) {
                tiku_watchdog_kick();
            }
        }
        flpr_conn_posted &= (uint8_t)~FLPR_POSTED_SYNC;
        if (flpr_conn_posted == 0u) {
            flpr_radio_ns(0);
        }
    }
    return 0;
}

uint8_t tiku_flpr_arch_sync_state(uint8_t *phy, uint16_t *interval,
                                  uint8_t *sca)
{
    if (phy != (uint8_t *)0) {
        *phy = TIKU_FLPR_SHARED->sync_phy;
    }
    if (interval != (uint16_t *)0) {
        *interval = TIKU_FLPR_SHARED->sync_interval;
    }
    if (sca != (uint8_t *)0) {
        *sca = TIKU_FLPR_SHARED->sync_sca;
    }
    return (uint8_t)TIKU_FLPR_SHARED->sync_state;
}

int tiku_flpr_arch_conn_start(const uint8_t *adv, uint32_t adv_len,
                              const uint8_t *rsp, uint32_t rsp_len,
                              const uint8_t *addr)
{
    volatile tiku_flpr_conn_t *in =
        (volatile tiku_flpr_conn_t *)TIKU_FLPR_SHARED->arg;
    uint32_t i;

    if (!tiku_flpr_arch_running() || adv_len > sizeof(in->adv)) {
        return -1;
    }
    flpr_cmd_wait();
    FLPR_L0->conn_state = 0u;
    FLPR_L0->conn_term = 0u;
    FLPR_L0->conn_reason = 0u;
    FLPR_L0->enc_on = 0u;
    if (flpr_conn_posted == 0u) {
        /* A fragment the last link left untaken is dropped: the mailbox
         * starts free. */
        flpr_nus_rx_seen = TIKU_FLPR_SHARED->f2a_seq;
        TIKU_FLPR_SHARED->f2a_ack = flpr_nus_rx_seen;
    }
    flpr_radio_ns(1);
    in->adv_len = adv_len;
    for (i = 0u; i < 6u; i++) {
        in->addr[i] = addr[i];
    }
    for (i = 0u; i < adv_len; i++) {
        in->adv[i] = adv[i];
    }
    flpr_conn_set_scanrsp(in, rsp, rsp_len);
    in->ext = flpr_ext_kind;
    in->pri_phy = flpr_ext_pri;
    in->sec_phy = flpr_ext_sec;
    in->aux_ch = flpr_ext_ch;
    in->adi = flpr_ext_adi;
    in->ext_at = flpr_ext_at;
    flpr_ext_kind = 0u;
    flpr_cmd_go(TIKU_FLPR_CMD_CONN_ADV);
    flpr_conn_posted |= (uint8_t)(1u << flpr_sel);
    return 0;
}

int tiku_flpr_arch_conn_init(const tiku_flpr_init_t *init)
{
    volatile tiku_flpr_init_t *in =
        (volatile tiku_flpr_init_t *)TIKU_FLPR_SHARED->arg;
    const uint8_t *src = (const uint8_t *)init;
    volatile uint8_t *dst = (volatile uint8_t *)in;
    uint32_t i;

    if (!tiku_flpr_arch_running() || init == (const tiku_flpr_init_t *)0) {
        return -1;
    }
    flpr_cmd_wait();
    FLPR_L0->conn_state = 0u;
    FLPR_L0->conn_term = 0u;
    FLPR_L0->conn_reason = 0u;
    FLPR_L0->enc_on = 0u;
    FLPR_L0->enc_fail = 0u;
    if (flpr_conn_posted == 0u) {
        flpr_nus_rx_seen = TIKU_FLPR_SHARED->f2a_seq;
        TIKU_FLPR_SHARED->f2a_ack = flpr_nus_rx_seen;
    }
    flpr_radio_ns(1);
    for (i = 0u; i < sizeof *init; i++) {
        dst[i] = src[i];
    }
    flpr_cmd_go(TIKU_FLPR_CMD_CONN_INIT);
    flpr_conn_posted |= (uint8_t)(1u << flpr_sel);
    return 0;
}

/* Always 0: the controller leaves conn_sub at 0; the host stack tracks
 * the NUS CCCD. */
int tiku_flpr_arch_conn_subscribed(void)
{
    return (FLPR_L0->conn_sub != 0u) ? 1 : 0;
}

/* Peek: is a received L2CAP frame waiting (no consume)? */
int tiku_flpr_arch_conn_rx_ready(void)
{
    return (TIKU_FLPR_SHARED->f2a_seq != flpr_nus_rx_seen) ? 1 : 0;
}

/* Pop the L2CAP fragment the controller forwarded (f2a); 0 if none new.
 * @p llid (if non-NULL) gets the fragment boundary: 2 = start of an L2CAP
 * PDU, 1 = continuation (the host recombines). */
int tiku_flpr_arch_conn_recv(uint8_t *buf, uint32_t cap, uint8_t *llid)
{
    uint32_t seq = TIKU_FLPR_SHARED->f2a_seq;
    uint32_t n;

    if (seq == flpr_nus_rx_seen || buf == (uint8_t *)0 || cap == 0u) {
        return 0;
    }
    flpr_nus_rx_seen = seq;
    n = TIKU_FLPR_SHARED->f2a_len;
    if (n > cap) {
        n = cap;
    }
    memcpy(buf, (const void *)TIKU_FLPR_SHARED->f2a_buf, n);
    if (llid != (uint8_t *)0) {
        *llid = (uint8_t)TIKU_FLPR_SHARED->f2a_llid;
    }
    /* Taken: the controller may hand on the next fragment. */
    __asm__ volatile ("dmb 0xF" ::: "memory");
    TIKU_FLPR_SHARED->f2a_ack = seq;
    return (int)n;
}

/* Hand one L2CAP fragment (at most TIKU_FLPR_DLE_MAX_OCTETS bytes; longer
 * ones are cut) to the controller for TX on a2f, tagged with @p llid (2 =
 * start of an L2CAP PDU, 1 = continuation).  Returns the bytes queued, -2 while the previous
 * fragment is unconsumed (a2f_ack != a2f_seq), or -1 with no link or no
 * buffer. */
int tiku_flpr_arch_conn_send(const uint8_t *buf, uint32_t len, uint8_t llid)
{
    volatile tiku_flpr_shared_t *sh = TIKU_FLPR_SHARED;
    uint32_t i;

    if (!tiku_flpr_arch_conn_active() || buf == (const uint8_t *)0) {
        return -1;
    }
    if (sh->a2f_ack != sh->a2f_seq) {
        return -2;                             /* TX slot busy: retry later  */
    }
    if (len > TIKU_FLPR_DLE_MAX_OCTETS) {
        len = TIKU_FLPR_DLE_MAX_OCTETS;        /* one fragment / data PDU    */
    }
    for (i = 0u; i < len; i++) {
        sh->a2f_buf[i] = buf[i];
    }
    sh->a2f_len = len;
    sh->a2f_link = flpr_sel;
    sh->a2f_llid = (llid == 1u) ? 1u : 2u;     /* default to start           */
    __asm__ volatile ("dsb 0xF" ::: "memory");
    sh->a2f_seq = sh->a2f_seq + 1u;
    return (int)len;
}

#endif /* TIKU_FLPR_ENABLE */
