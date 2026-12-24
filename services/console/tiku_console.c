/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_console.c - the one SLIP decoder and encoder under every console user.
 *
 * Every END ends any open frame, and the byte after it opens a frame for the
 * channel claiming it or is text.  A doubled END costs only itself; after a
 * stray one, text led by a claimed byte is lost until an END or the TTL.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_console.h"
#include "tiku.h"
#if defined(TIKU_CONSOLE_JTAG)
#include "tiku_usb_serial_jtag.h"
#endif
#define CONSOLE_CARRIER ((TIKU_IPC_CONSOLE_ENABLE + 0) || \
                         (TIKU_PEER_ON_CONSOLE + 0) || \
                         (TIKU_NET_MGR_ENABLE + 0))
#if defined(TIKU_CONSOLE_USB)
#if defined(PLATFORM_NORDIC)
#include <arch/nordic/tiku_usb_cdc_arch.h>
#else
#include <arch/arm-rp2350/tiku_usb_cdc_arch.h>
#endif
#endif
#include <kernel/process/tiku_process.h>
#if !TIKU_SHELL_ENABLE || CONSOLE_CARRIER
#include <kernel/timers/tiku_timer.h>
#endif

/*---------------------------------------------------------------------------*/
/* PRIVATE STATE                                                             */
/*---------------------------------------------------------------------------*/

/** @brief A registered channel: the first byte it claims, where its frames
 *         go. */
typedef struct {
    uint8_t  value;                 /**< first byte, under mask */
    uint8_t  mask;
    uint8_t  keep_first;            /**< the first byte is payload */
    uint8_t  used;
    tiku_console_frame_fn fn;
    void    *ctx;
    uint8_t *buf;                   /**< the channel's reassembly buffer */
    size_t   cap;
} channel_t;

/* The wire follows the console: the USB CDC port on a USB-only console
 * (TIKU_CONSOLE=usb on RP2350 or nRF54LM20), and the UART everywhere else,
 * TIKU_CONSOLE=both included. */
#if defined(TIKU_CONSOLE_JTAG)
/* The Serial/JTAG port packetises: a frame waits in its buffer for a
 * newline or the next poll unless it is flushed. */
static const tiku_console_wire_t boot_wire = {
    tiku_serial_jtag_putc, tiku_serial_jtag_rx_ready, tiku_usb_serial_jtag_getc, 1u,
    tiku_serial_jtag_flush
};
#elif defined(TIKU_CONSOLE_USB) && !defined(TIKU_CONSOLE_BOTH)
static const tiku_console_wire_t boot_wire = {
    tiku_usb_cdc_putc, tiku_usb_cdc_rx_ready, tiku_usb_cdc_getc, 1u, (void (*)(void))0
};
#else
static const tiku_console_wire_t boot_wire = {
    tiku_uart_putc, tiku_uart_rx_ready, tiku_uart_getc, 1u, (void (*)(void))0
};
#if defined(TIKU_UART_HAS_RX_DROPS)
/* The boot wire is a UART whose driver counts the times it lost bytes. */
#define BOOT_WIRE_DROPS 1
#endif
#endif

static const tiku_console_wire_t *wire = &boot_wire;
#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE && \
    !defined(TIKU_CONSOLE_JTAG) && \
    !(defined(TIKU_CONSOLE_USB) && !defined(TIKU_CONSOLE_BOTH))
static const tiku_console_tx_queue_t boot_tx_queue = {
    tiku_uart_tx_reserve, tiku_uart_tx_put_reserved, tiku_uart_tx_commit
};
static const tiku_console_tx_queue_t *tx_queue = &boot_tx_queue;
#else
static const tiku_console_tx_queue_t *tx_queue;
#endif
static uint8_t  tx_frame_open;
static uint32_t tx_drop_count;
#define TX_DEFER_CAP 128u
static uint8_t  tx_defer_buf[TX_DEFER_CAP];
static uint8_t  tx_defer_len;
static channel_t channels[TIKU_CONSOLE_CHANNELS];
static uint8_t   n_channels;
static tiku_console_text_fn text_fn;
static void     *text_ctx;
static tiku_console_stats_t stats;

/* The decoder.  cur is the channel the open frame belongs to. */
static struct {
    uint8_t    armed;       /**< an END was seen; the next byte decides */
    uint8_t    in_frame;
    uint8_t    esc;
    uint8_t    overflow;    /**< the frame outgrew its buffer: drop at END */
    uint8_t    closing;     /**< the arming END closed a frame */
    uint8_t    cut;         /**< the wire lost bytes: discard to the next END */
    uint16_t   drops;       /**< the wire's count of losses at the last byte */
    tiku_clock_time_t cut_at;   /**< when the last byte was discarded */
    channel_t *cur;
    size_t     len;
    tiku_clock_time_t opened;
} rx;

/* The boot wire is a UART whose driver reports received bytes from an
 * interrupt (RTT, the Serial/JTAG port and a USB-only console have none). */
#if defined(TIKU_UART_HAS_RX_HOOK) && !defined(TIKU_CONSOLE_JTAG) && \
    !defined(TIKU_CONSOLE_RTT) && \
    !(defined(TIKU_CONSOLE_USB) && !defined(TIKU_CONSOLE_BOTH))
#define CONSOLE_RX_HOOK 1
#else
#define CONSOLE_RX_HOOK 0
#endif

/** @brief The process polled when text arrives for tiku_console_getc(). */
static struct tiku_process *text_waiter;

/** @brief Poll the text waiter, if one is set. */
static void
text_wake(void)
{
    if (text_waiter != (struct tiku_process *)0) {
        tiku_process_poll(text_waiter);
    }
}

/*---------------------------------------------------------------------------*/
/* THE PUMP WITHOUT A SHELL                                                  */
/*---------------------------------------------------------------------------*/

#if !TIKU_SHELL_ENABLE || CONSOLE_CARRIER

/*
 * A registered listener starts this process without a shell or with the IPC
 * console carrier. It services frames while a shell-owned nested wait excludes
 * the shell. The last listener's removal ends the process and its timer.
 */
static struct tiku_timer pump_timer;

TIKU_PROCESS(tiku_console_process, "Console");

/* The wire is the UART and its driver reports received bytes from an
 * interrupt: the pump runs on that report, and the timer is what remains
 * for a wire a test installed or a byte the report missed. */
#if CONSOLE_RX_HOOK
/** @brief In an interrupt of the UART driver: bytes wait, so poll the pump. */
static void
rx_arrived(void)
{
    tiku_process_poll(&tiku_console_process);
}
#endif

/** @brief Ticks to the pump's next drain: TIKU_CONSOLE_IDLE_TICKS while the
 *         boot UART reports its bytes, else TIKU_CONSOLE_POLL_TICKS. */
static tiku_clock_time_t
pump_period(void)
{
    return (CONSOLE_RX_HOOK && wire == &boot_wire) ? TIKU_CONSOLE_IDLE_TICKS
                                                    : TIKU_CONSOLE_POLL_TICKS;
}

/** @brief Whether anyone would take what the wire carries. */
static uint8_t
listening(void)
{
    return n_channels > 0u || text_fn != (tiku_console_text_fn)0;
}

/** @brief Drain the wire once; the polled USB stack is serviced first. */
static void
service(void)
{
#if defined(TIKU_CONSOLE_USB)
    tiku_usb_cdc_poll();
#endif
    tiku_console_pump();
}

/**
 * @brief The pump: drain the wire every TIKU_CONSOLE_POLL_TICKS and on a
 *        poll, until no one listens.  A UART that reports received bytes
 *        polls it for the time it runs.
 */
TIKU_PROCESS_THREAD(tiku_console_process, ev, data)
{
    (void)data;

    TIKU_PROCESS_BEGIN();
    tiku_timer_set_event(&pump_timer, pump_period());
#if CONSOLE_RX_HOOK
    /* The poll takes the bytes that came before the hook was set. */
    tiku_uart_rx_hook(rx_arrived);
    tiku_process_poll(&tiku_console_process);
#endif
    while (listening()) {
        TIKU_PROCESS_WAIT_EVENT();
        if (ev == TIKU_EVENT_TIMER) {
            /* Set from now, so drains are pump_period() apart.
             * tiku_timer_reset() would move the start past a stalled clock,
             * which the expiry test reads as already due, and the timer
             * would fire on every pass. */
            tiku_timer_set_event(&pump_timer, pump_period());
        }
        service();
    }
#if CONSOLE_RX_HOOK
    tiku_uart_rx_hook((void (*)(void))0);
#endif
    tiku_timer_stop(&pump_timer);
    TIKU_PROCESS_END();
}

/** @brief A listener registered: run the pump unless it already is. */
static void
pump_start(void)
{
    /* Registered, so /proc names it; the registry keeps the slot across
     * ends, and a later listener only starts it again. */
    (void)tiku_process_register("Console", &tiku_console_process);
    if (!tiku_process_is_running(&tiku_console_process)) {
        tiku_process_start(&tiku_console_process, (tiku_event_data_t)0);
    }
}

/** @brief A listener left: the pump looks again and ends if it was the last. */
static void
pump_wake(void)
{
    if (tiku_process_is_running(&tiku_console_process)) {
        tiku_process_poll(&tiku_console_process);
    }
}

uint8_t
tiku_console_pumping(void)
{
    return tiku_process_is_running(&tiku_console_process);
}

#else

/** @brief Nothing to start: the shell's loop reads the wire. */
static void
pump_start(void)
{
}

/** @brief Nothing to wake: the shell's loop reads the wire. */
static void
pump_wake(void)
{
}

uint8_t
tiku_console_pumping(void)
{
    return 0u;
}

#endif

void
tiku_console_wake_on_text(struct tiku_process *p)
{
    text_waiter = p;
#if CONSOLE_RX_HOOK && TIKU_SHELL_ENABLE && !CONSOLE_CARRIER
    /* No pump of the console's own: the interrupt polls the reader. */
    tiku_uart_rx_hook((p != (struct tiku_process *)0) ? text_wake
                                                      : (void (*)(void))0);
#endif
}

uint8_t
tiku_console_text_wakes(void)
{
    if (!CONSOLE_RX_HOOK || wire != &boot_wire ||
        text_waiter == (struct tiku_process *)0) {
        return 0u;
    }
#if !TIKU_SHELL_ENABLE || CONSOLE_CARRIER
    /* The pump queues the text, polls the waiter and serves the channels'
     * frames; it runs only while a channel or a text sink is registered. */
    return tiku_console_pumping();
#else
    /* The waiter's drain is the only pump: a channel's frames wait for it. */
    return (n_channels == 0u) ? 1u : 0u;
#endif
}

uint8_t
tiku_console_rx_possible(void)
{
#if defined(TIKU_CONSOLE_RTT)
    /* Only a debugger writes RTT's down ring. */
    return (wire == &boot_wire) ? tiku_uart_rx_attended() : 1u;
#else
    return 1u;
#endif
}

/*---------------------------------------------------------------------------*/
/* THE WIRE                                                                  */
/*---------------------------------------------------------------------------*/

void
tiku_console_set_wire(const tiku_console_wire_t *w)
{
    wire = (w != (const tiku_console_wire_t *)0) ? w : &boot_wire;
#if defined(BOOT_WIRE_DROPS)
    rx.drops = tiku_uart_rx_drops();
    rx.cut = 0u;
#endif
}

const tiku_console_wire_t *
tiku_console_wire(void)
{
    return wire;
}

void
tiku_console_flush(void)
{
    if (wire->flush != (void (*)(void))0) {
        wire->flush();
    }
}

void
tiku_console_set_tx_queue(const tiku_console_tx_queue_t *q)
{
#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE && \
    !defined(TIKU_CONSOLE_JTAG) && \
    !(defined(TIKU_CONSOLE_USB) && !defined(TIKU_CONSOLE_BOTH))
    tx_queue = (q != (const tiku_console_tx_queue_t *)0) ? q : &boot_tx_queue;
#else
    tx_queue = q;
#endif
}

uint32_t
tiku_console_tx_drops(void)
{
    return tx_drop_count;
}

/*---------------------------------------------------------------------------*/
/* CHANNELS                                                                  */
/*---------------------------------------------------------------------------*/

/** @brief The channel whose (value, mask) claims @p b, or NULL. */
static channel_t *
match(uint8_t b)
{
    uint8_t i;

    for (i = 0; i < TIKU_CONSOLE_CHANNELS; i++) {
        if (channels[i].used && (b & channels[i].mask) == channels[i].value) {
            return &channels[i];
        }
    }
    return (channel_t *)0;
}

int
tiku_console_add_channel(uint8_t value, uint8_t mask, uint8_t keep_first,
                         tiku_console_frame_fn fn, void *ctx,
                         uint8_t *buf, size_t cap)
{
    uint8_t i;

    if (fn == (tiku_console_frame_fn)0 || buf == (uint8_t *)0 || cap == 0u) {
        return -1;
    }
    for (i = 0; i < TIKU_CONSOLE_CHANNELS; i++) {
        if (channels[i].used && channels[i].value == value &&
            channels[i].mask == mask) {
            break;                  /* re-registered: the entry is refreshed */
        }
    }
    if (i == TIKU_CONSOLE_CHANNELS) {
        for (i = 0; i < TIKU_CONSOLE_CHANNELS && channels[i].used; i++) {
            ;
        }
        if (i == TIKU_CONSOLE_CHANNELS) {
            return -1;
        }
        n_channels++;
    }
    channels[i].value = value;
    channels[i].mask = mask;
    channels[i].keep_first = keep_first;
    channels[i].fn = fn;
    channels[i].ctx = ctx;
    channels[i].buf = buf;
    channels[i].cap = cap;
    channels[i].used = 1u;
    pump_start();
    return 0;
}

void
tiku_console_remove_channel(uint8_t value, uint8_t mask)
{
    uint8_t i;

    for (i = 0; i < TIKU_CONSOLE_CHANNELS; i++) {
        if (channels[i].used && channels[i].value == value &&
            channels[i].mask == mask) {
            channels[i].used = 0u;
            n_channels--;
            if (rx.cur == &channels[i]) {
                /* Its open frame has nowhere to go. */
                rx.in_frame = 0u;
                rx.cur = (channel_t *)0;
                rx.len = 0u;
                rx.esc = 0u;
            }
            pump_wake();
        }
    }
}

int
tiku_console_channel_at(uint8_t slot, uint8_t *value, uint8_t *mask,
                        size_t *cap)
{
    if (slot >= TIKU_CONSOLE_CHANNELS || !channels[slot].used) {
        return -1;
    }
    *value = channels[slot].value;
    *mask = channels[slot].mask;
    *cap = channels[slot].cap;
    return 0;
}

/*---------------------------------------------------------------------------*/
/* OUT                                                                       */
/*---------------------------------------------------------------------------*/

/** @brief One byte to the wire. */
static void
put(uint8_t b)
{
    wire->putc((char)b);
}

/** @brief @p len bytes of @p p to the wire, escaped the SLIP way. */
static void
put_escaped(const uint8_t *p, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        uint8_t b = p[i];

        if (b == TIKU_CONSOLE_END) {
            put(TIKU_CONSOLE_ESC);
            put(TIKU_CONSOLE_ESC_END);
        } else if (b == TIKU_CONSOLE_ESC) {
            put(TIKU_CONSOLE_ESC);
            put(TIKU_CONSOLE_ESC_ESC);
        } else if (b == 0u && wire->escape_nul) {
            put(TIKU_CONSOLE_ESC);
            put(TIKU_CONSOLE_ESC_NUL);
        } else {
            put(b);
        }
    }
}

/** @brief Compute SLIP-escaped wire byte length for @p len bytes at @p p. */
static size_t
escaped_len(const uint8_t *p, size_t len)
{
    size_t i;
    size_t n = 0u;

    if (p == (const uint8_t *)0) {
        return 0u;
    }
    for (i = 0u; i < len; i++) {
        uint8_t b = p[i];
        if (b == TIKU_CONSOLE_END || b == TIKU_CONSOLE_ESC ||
            (b == 0u && wire->escape_nul)) {
            n += 2u;
        } else {
            n += 1u;
        }
    }
    return n;
}

/** @brief Stream @p len bytes at @p p into an already-reserved TX queue. */
static void
put_escaped_queued(const uint8_t *p, size_t len)
{
    size_t i;

    if (p == (const uint8_t *)0) {
        return;
    }
    for (i = 0u; i < len; i++) {
        uint8_t b = p[i];

        if (b == TIKU_CONSOLE_END) {
            tx_queue->put(TIKU_CONSOLE_ESC);
            tx_queue->put(TIKU_CONSOLE_ESC_END);
        } else if (b == TIKU_CONSOLE_ESC) {
            tx_queue->put(TIKU_CONSOLE_ESC);
            tx_queue->put(TIKU_CONSOLE_ESC_ESC);
        } else if (b == 0u && wire->escape_nul) {
            tx_queue->put(TIKU_CONSOLE_ESC);
            tx_queue->put(TIKU_CONSOLE_ESC_NUL);
        } else {
            tx_queue->put(b);
        }
    }
}

/** @brief Emit deferred console text accumulated while a frame was open. */
static void
flush_deferred_text(void)
{
    uint8_t n = tx_defer_len;
    uint8_t i;

    if (n == 0u) {
        return;
    }
    tx_defer_len = 0u;
    if (wire->putc != (void (*)(char))0) {
        for (i = 0u; i < n; i++) {
            put(tx_defer_buf[i]);
        }
        return;
    }
    if (tx_queue != (const tiku_console_tx_queue_t *)0 &&
        tx_queue->reserve(n) == 0) {
        for (i = 0u; i < n; i++) {
            tx_queue->put(tx_defer_buf[i]);
        }
        tx_queue->commit();
    }
}

int
tiku_console_frame_begin(uint8_t marker)
{
    if (wire->putc == (void (*)(char))0 &&
        tx_queue == (const tiku_console_tx_queue_t *)0) {
        return -1;
    }
    if (tx_frame_open) {
        tx_drop_count++;
        return -1;
    }
    tx_frame_open = 1u;
    if (wire->putc != (void (*)(char))0) {
        put(TIKU_CONSOLE_END);
        put(marker);
        return 0;
    }
    if (tx_queue->reserve(2u) != 0) {
        tx_frame_open = 0u;
        tx_drop_count++;
        return -1;
    }
    tx_queue->put(TIKU_CONSOLE_END);
    tx_queue->put(marker);
    tx_queue->commit();
    return 0;
}

void
tiku_console_frame_put(const void *bytes, size_t len)
{
    if (bytes == (const void *)0 || len == 0u) {
        return;
    }
    if (wire->putc != (void (*)(char))0) {
        put_escaped((const uint8_t *)bytes, len);
        return;
    }
    if (tx_queue != (const tiku_console_tx_queue_t *)0) {
        size_t need = escaped_len((const uint8_t *)bytes, len);
        if (tx_queue->reserve(need) == 0) {
            put_escaped_queued((const uint8_t *)bytes, len);
            tx_queue->commit();
        }
    }
}

void
tiku_console_frame_end(void)
{
    if (wire->putc != (void (*)(char))0) {
        put(TIKU_CONSOLE_END);
    } else if (tx_queue != (const tiku_console_tx_queue_t *)0 &&
               tx_queue->reserve(1u) == 0) {
        tx_queue->put(TIKU_CONSOLE_END);
        tx_queue->commit();
    }
    tx_frame_open = 0u;
    flush_deferred_text();
}

int
tiku_console_send_frame(uint8_t marker, const void *head, size_t hlen,
                        const void *body, size_t blen)
{
    if (tx_frame_open) {
        tx_drop_count++;
        return -1;
    }
    if (tx_queue != (const tiku_console_tx_queue_t *)0) {
        size_t need = 3u + escaped_len((const uint8_t *)head, hlen) +
                      escaped_len((const uint8_t *)body, blen);
        if (tx_queue->reserve(need) != 0) {
            tx_drop_count++;
            return -1;
        }
        tx_queue->put(TIKU_CONSOLE_END);
        tx_queue->put(marker);
        put_escaped_queued((const uint8_t *)head, hlen);
        put_escaped_queued((const uint8_t *)body, blen);
        tx_queue->put(TIKU_CONSOLE_END);
        tx_queue->commit();
        return 0;
    }
    if (tiku_console_frame_begin(marker) != 0) {
        return -1;
    }
    tiku_console_frame_put(head, hlen);
    tiku_console_frame_put(body, blen);
    tiku_console_frame_end();
    return 0;
}

void
tiku_console_write(const void *bytes, size_t len)
{
    const uint8_t *p = (const uint8_t *)bytes;
    size_t i;

    if (bytes == (const void *)0 || len == 0u) {
        return;
    }
    if (tx_frame_open) {
        for (i = 0u; i < len && tx_defer_len < TX_DEFER_CAP; i++) {
            tx_defer_buf[tx_defer_len++] = p[i];
        }
        return;
    }
    if (wire->putc != (void (*)(char))0) {
        for (i = 0u; i < len; i++) {
            put(p[i]);
        }
        return;
    }
    if (tx_queue != (const tiku_console_tx_queue_t *)0 &&
        tx_queue->reserve(len) == 0) {
        for (i = 0u; i < len; i++) {
            tx_queue->put(p[i]);
        }
        tx_queue->commit();
    }
}

void
tiku_console_putc_text(char c)
{
    tiku_console_write(&c, 1u);
}

/*---------------------------------------------------------------------------*/
/* IN                                                                        */
/*---------------------------------------------------------------------------*/

/** @brief The open frame is complete: deliver it, or drop it as a unit.  An
 *         empty frame is neither delivered nor counted. */
static void
close_frame(void)
{
    if (rx.overflow) {
        stats.oversize++;
    } else if (rx.len > 0u) {
        stats.frames[rx.cur - channels]++;
        rx.cur->fn(rx.cur->ctx, rx.cur->buf, rx.len);
    }
}

/**
 * @brief Sort one wire byte into a frame or into the text.
 * @return 1 when the byte belonged to a frame, 0 when it is text
 */
static uint8_t
sort_byte(uint8_t b)
{
    if (n_channels == 0u) {
        return 0u;                  /* nobody frames: every byte is text */
    }
    if (rx.cut) {
        tiku_clock_time_t now = tiku_clock_time();

        if ((tiku_clock_time_t)(now - rx.cut_at)
            > (tiku_clock_time_t)TIKU_CONSOLE_CUT_QUIET) {
            rx.cut = 0u;            /* a quiet line: this byte starts anew */
        } else if (b != TIKU_CONSOLE_END) {
            rx.cut_at = now;
            return 1u;              /* the rest of the frame the loss cut */
        } else {
            rx.cut = 0u;
            rx.closing = 1u;
            rx.armed = 1u;
            rx.len = 0u;
            rx.esc = 0u;
            rx.overflow = 0u;
            return 1u;
        }
    }
    if (b == TIKU_CONSOLE_END) {
        if (rx.in_frame) {
            close_frame();
        }
        rx.closing = rx.in_frame;
        rx.in_frame = 0u;
        rx.armed = 1u;              /* the next byte decides if a frame opens */
        rx.len = 0u;
        rx.esc = 0u;
        rx.overflow = 0u;
        return 1u;
    }
    if (rx.armed) {
        rx.armed = 0u;
        rx.cur = match(b);
        if (rx.cur == (channel_t *)0) {
            /* An END that closed a frame is also the one before the text
             * that follows it; only an END met outside any frame is stray. */
            if (!rx.closing) {
                stats.stray_end++;
            }
            return 0u;              /* this byte is text */
        }
        rx.in_frame = 1u;
        rx.len = 0u;
        rx.esc = 0u;
        rx.overflow = 0u;
        rx.opened = tiku_clock_time();
        if (rx.cur->keep_first) {
            rx.cur->buf[rx.len++] = b;
        }
        return 1u;
    }
    if (!rx.in_frame) {
        return 0u;
    }
    if ((tiku_clock_time_t)(tiku_clock_time() - rx.opened)
        > (tiku_clock_time_t)TIKU_CONSOLE_FRAME_TTL) {
        /* The frame outlived TIKU_CONSOLE_FRAME_TTL: drop it.  This byte
         * and the ones after it are text until the next END. */
        stats.phantom++;
        rx.in_frame = 0u;
        rx.esc = 0u;
        rx.len = 0u;
        return 0u;
    }
    if (rx.esc) {
        rx.esc = 0u;
        if (b == TIKU_CONSOLE_ESC_END) {
            b = TIKU_CONSOLE_END;
        } else if (b == TIKU_CONSOLE_ESC_ESC) {
            b = TIKU_CONSOLE_ESC;
        } else if (b == TIKU_CONSOLE_ESC_NUL) {
            b = 0u;
        }
    } else if (b == TIKU_CONSOLE_ESC) {
        rx.esc = 1u;
        return 1u;
    }
    if (rx.len < rx.cur->cap) {
        rx.cur->buf[rx.len++] = b;
    } else {
        rx.overflow = 1u;
    }
    return 1u;
}

/**
 * @brief Take a byte from the wire.  When the boot UART's count of losses
 *        has moved, the open frame is dropped and sort_byte() discards the
 *        bytes from this one on, to the next END or a quiet line.
 * @return The byte, or -1 when the wire has none
 */
static int
wire_take(void)
{
    int ch = wire->getc();

#if defined(BOOT_WIRE_DROPS)
    if (wire == &boot_wire) {
        uint16_t drops = tiku_uart_rx_drops();

        if (drops != rx.drops) {
            rx.drops = drops;
            if (n_channels != 0u) {
                stats.cut++;
                rx.cut = 1u;
                rx.cut_at = tiku_clock_time();
                rx.in_frame = 0u;
                rx.armed = 0u;
                rx.esc = 0u;
                rx.len = 0u;
            }
        }
    }
#endif
    return ch;
}

/* Text handed in beside the wire, waiting for the shell. */
#define INJECT_CAP 256u
static uint8_t  inject_ring[INJECT_CAP];
static uint16_t inject_head, inject_tail;
static uint8_t  from_inject;
#if TIKU_SHELL_ENABLE && CONSOLE_CARRIER
static uint8_t inject_origin[INJECT_CAP / 8u];
#endif

size_t
tiku_console_inject(const uint8_t *bytes, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        uint16_t next = (uint16_t)((inject_head + 1u) % INJECT_CAP);

        if (next == inject_tail) {
            break;
        }
        inject_ring[inject_head] = bytes[i];
#if TIKU_SHELL_ENABLE && CONSOLE_CARRIER
        inject_origin[inject_head / 8u] |= (uint8_t)(1u << (inject_head % 8u));
#endif
        inject_head = next;
    }
    if (i != 0u) {
        text_wake();
    }
    return i;
}

void tiku_console_inject_clear(void)
{
#if TIKU_SHELL_ENABLE && CONSOLE_CARRIER
    uint16_t read=inject_tail,write=inject_tail;
    while(read!=inject_head){
        if(!(inject_origin[read/8u]&(1u<<(read%8u)))){
            inject_ring[write]=inject_ring[read];
            inject_origin[write/8u]&=(uint8_t)~(1u<<(write%8u));
            write=(uint16_t)((write+1u)%INJECT_CAP);
        }
        read=(uint16_t)((read+1u)%INJECT_CAP);
    }
    inject_head=write;
#else
    inject_head=inject_tail;
#endif
}

uint8_t
tiku_console_from_inject(void)
{
    return from_inject;
}

int
tiku_console_getc(void)
{
    if (inject_head != inject_tail) {
        uint8_t c = inject_ring[inject_tail];

#if TIKU_SHELL_ENABLE && CONSOLE_CARRIER
        from_inject = (uint8_t)((inject_origin[inject_tail / 8u] >> (inject_tail % 8u)) & 1u);
#else
        from_inject = 1u;
#endif
        inject_tail = (uint16_t)((inject_tail + 1u) % INJECT_CAP);
        return (int)c;
    }
    if (wire->getc == (int (*)(void))0) {
        return -1;
    }
    while (wire->rx_ready()) {
        int ch = wire_take();

        if (ch < 0) {
            break;
        }
        if (!sort_byte((uint8_t)ch)) {
            from_inject = 0u;
            return ch;
        }
    }
    return -1;
}

void
tiku_console_set_text_sink(tiku_console_text_fn fn, void *ctx)
{
    text_fn = fn;
    text_ctx = ctx;
    if (fn != (tiku_console_text_fn)0) {
        pump_start();
    } else {
        pump_wake();
    }
}

void
tiku_console_pump(void)
{
    uint8_t queued = 0u;

    if (wire->getc == (int (*)(void))0) {
        return;
    }
    while (wire->rx_ready()) {
        int ch;
#if TIKU_SHELL_ENABLE && CONSOLE_CARRIER
        /* A full text ring stops the pump until the reader drains it. */
        if (!text_fn && (uint16_t)((inject_head+1u)%INJECT_CAP) == inject_tail) {
            queued = 1u;
            break;
        }
#endif
        ch = wire_take();
        if (ch < 0) break;
        if (!sort_byte((uint8_t)ch)) {
            if (text_fn) (void)text_fn(text_ctx,ch);
#if TIKU_SHELL_ENABLE && CONSOLE_CARRIER
            else {
                inject_ring[inject_head] = (uint8_t)ch;
                inject_origin[inject_head / 8u] &= (uint8_t)~(1u << (inject_head % 8u));
                inject_head = (uint16_t)((inject_head+1u)%INJECT_CAP);
                queued = 1u;
            }
#endif
        }
    }
    if (queued) {
        text_wake();
    }
}

/*---------------------------------------------------------------------------*/
/* OBSERVABILITY                                                             */
/*---------------------------------------------------------------------------*/

const tiku_console_stats_t *
tiku_console_stats(void)
{
    return &stats;
}

void
tiku_console_reset(void)
{
    uint8_t i;

    for (i = 0; i < TIKU_CONSOLE_CHANNELS; i++) {
        channels[i].used = 0u;
        stats.frames[i] = 0u;
    }
    n_channels = 0u;
    stats.stray_end = 0u;
    stats.oversize = 0u;
    stats.phantom = 0u;
    stats.cut = 0u;
    tx_frame_open = 0u;
    tx_drop_count = 0u;
    tx_defer_len = 0u;
    rx.armed = 0u;
    rx.in_frame = 0u;
    rx.esc = 0u;
    rx.overflow = 0u;
    rx.closing = 0u;
    rx.cut = 0u;
    rx.cur = (channel_t *)0;
    rx.len = 0u;
    pump_wake();
}
