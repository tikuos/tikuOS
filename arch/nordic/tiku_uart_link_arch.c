/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_uart_link_arch.c - the board's link UART on a second UARTE (nRF54L).
 *
 * The link calls of hal/tiku_uart_port_hal.h on TIKU_BOARD_LINK_UARTE: one
 * EasyDMA byte per RX transfer into a ring, up to LINK_TX_BYTES per TX
 * transfer.  On a board without one, tiku_uart_link_open() returns NULL.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <hal/tiku_uart_port_hal.h>
#include <arch/nordic/tiku_device_select.h>   /* board macros, MDK types  */
#include <arch/nordic/tiku_nordic_core.h>     /* NVIC helpers             */
#include <arch/nordic/tiku_gpio_arch.h>
#if (TIKU_BOARD_LINK_REST + 0)
#include <hal/tiku_cpu.h>                          /* tiku_atomic_enter() */
#include <hal/tiku_gpio_irq_hal.h>                 /* the RX edge at rest */
#include <arch/nordic/tiku_timer_arch.h>           /* TIKU_CLOCK_ARCH_SECOND */
#include <kernel/timers/tiku_clock.h>
#include <arch/nordic/tiku_cpu_common.h>           /* tiku_cpu_nordic_delay_us() */
#include <arch/nordic/tiku_cpu_freq_boot_arch.h>   /* tiku_nordic_deep_rest_add() */
#include <arch/nordic/tiku_power_arch.h>           /* tiku_nordic_uart_link_wake() */
#endif

#if defined(TIKU_BOARD_LINK_UARTE)

#define LINK              TIKU_BOARD_LINK_UARTE
/* Nordic's BAUDRATE constants at the 16 MHz UARTE reference clock, as
 * X(baud, BAUDRATE): the link starts at TIKU_BOARD_LINK_BAUD. */
#define LINK_RATES(X)                                                          \
    X(9600UL,    0x00275000UL) X(19200UL,   0x004EA000UL)                      \
    X(38400UL,   0x009D0000UL) X(115200UL,  0x01D60000UL)                      \
    X(230400UL,  0x03B00000UL) X(250000UL,  0x04000000UL)                      \
    X(460800UL,  0x07400000UL) X(500000UL,  0x08000000UL)                      \
    X(921600UL,  0x0F000000UL) X(1000000UL, 0x10000000UL)
#define LINK_RATE_IS(baud, reg)  + ((TIKU_BOARD_LINK_BAUD) == (baud))
#if (0 LINK_RATES(LINK_RATE_IS)) != 1
#error "TIKU_BOARD_LINK_BAUD has no row in LINK_RATES"
#endif
#define LINK_ENABLE_VAL   0x8UL               /* UARTE_ENABLE_ENABLE_Enabled */
#define LINK_PSEL(port, pin)  (((uint32_t)(port) << 5) | ((uint32_t)(pin)))

/** @brief Bytes of the RX ring: a power of two. */
#ifndef TIKU_UART_LINK_RX_RING
#define TIKU_UART_LINK_RX_RING  1024u
#endif

/** @brief Most bytes one TX transfer carries: a 128-byte message's frame
 *         with every byte escaped. */
#define LINK_TX_BYTES     288u

/* INTENSET bits of the events the ISR serves, and ERRORSRC's break. */
#define LINK_INT_ERROR    (1UL << 5)          /* ERROR                    */
#define LINK_INT_RX_END   (1UL << 19)         /* DMARXEND                 */
#define LINK_INT_TX_END   (1UL << 26)         /* DMATXEND                 */
#define LINK_ERR_BREAK    (1UL << 3)

static volatile uint8_t  rx_byte __attribute__((aligned(4)));
static volatile uint8_t  rx_ring[TIKU_UART_LINK_RX_RING];
static volatile uint16_t rx_head, rx_tail;    /* ISR writes head          */
static volatile uint16_t link_errors;
static uint8_t           tx_buf[LINK_TX_BYTES] __attribute__((aligned(4)));
static volatile uint8_t  tx_busy;             /* ISR clears it            */
static uint8_t           link_open;
static void            (*volatile link_hook)(void);
static uint8_t           link_end;
static uint32_t          link_baud = TIKU_BOARD_LINK_BAUD;

#if (TIKU_BOARD_LINK_REST + 0)
/**
 * @name The link at rest (TIKU_BOARD_LINK_REST)
 * Before a deep idle a quiet link disables its UARTE, which holds the HF
 * clock while it listens, and arms a falling edge on RX to enable it again.
 * @{
 */
/** @brief The fastest speed the link rests at: a frame's leading END lets
 *         the receiver start in time only while a character outlasts the
 *         wake. */
#ifndef TIKU_BOARD_LINK_REST_BAUD
#define TIKU_BOARD_LINK_REST_BAUD  9600UL
#endif
/** @brief Ticks with no byte in or out before the link rests: 50 ms. */
#define LINK_REST_HOLD   ((tiku_clock_time_t)(TIKU_CLOCK_SECOND / 20u + 1u))
/** @brief 1 while the RX pin reads high. */
#define LINK_RX_HIGH()   (tiku_nordic_gpio_read(TIKU_BOARD_LINK_RX_PORT,     \
                                                TIKU_BOARD_LINK_RX_PIN) != 0u)
/** @brief The RX pin's port as the GPIO interrupt calls number it. */
#define LINK_RX_IRQ_PORT ((uint8_t)(TIKU_BOARD_LINK_RX_PORT + 1u))
/** @brief Note a byte in or out at the tick count now. */
#define LINK_SEEN()      (link_seen = tiku_clock_time())
/** @} */

static volatile uint8_t           link_awake;   /* 0 while the UARTE rests */
static volatile tiku_clock_time_t link_seen;
#else
#define LINK_SEEN()      ((void)0)
#endif

/** @brief Spins to wait for the receiver and the transmitter to stop: more
 *         than five byte times at 9600 baud at 128 MHz. */
#define LINK_STOP_SPINS   2000000UL

/** @brief The BAUDRATE value for @p baud, or 0 for none. */
static uint32_t
link_rate(uint32_t baud)
{
#define LINK_RATE_ROW(b, reg)                                                  \
    if (baud == (b)) {                                                         \
        return (reg);                                                          \
    }
    LINK_RATES(LINK_RATE_ROW)
#undef LINK_RATE_ROW
    return 0UL;
}

/** @brief Count one lost or damaged byte, saturating. */
static void
link_error(void)
{
    if (link_errors != 0xFFFFu) {
        link_errors++;
    }
}

/** @brief Put @p byte in the ring, or count it lost when the ring is full. */
static void
rx_put(uint8_t byte)
{
    uint16_t next = (uint16_t)((rx_head + 1u) % TIKU_UART_LINK_RX_RING);

    if (next != rx_tail) {
        rx_ring[rx_head] = byte;
        rx_head = next;
    } else {
        link_error();
    }
}

/**
 * @brief Link UARTE ISR: move the DMA'd byte into the ring, re-arm, and
 *        count a full ring and the receiver's error sources; mark a
 *        finished TX transfer.  The hook is called for the byte that ends a
 *        frame and for a finished transfer.
 *
 * A break reaches the ring as a zero byte, as the MSP430's receiver gives
 * it: from a slower sender a faster receiver sees nothing else.  Overrides
 * the start-up file's weak handler of the UARTE's interrupt line.
 */
void
TIKU_BOARD_LINK_UARTE_ISR(void)
{
    void (*hook)(void) = link_hook;
    uint8_t tell = 0u;
    uint32_t err;

    if (LINK->EVENTS_DMA.RX.END != 0UL) {
        uint8_t byte = rx_byte;

        LINK->EVENTS_DMA.RX.END = 0UL;
        (void)LINK->EVENTS_DMA.RX.END;           /* flush the clear */
        rx_put(byte);
        LINK->TASKS_DMA.RX.START = 1UL;
        LINK_SEEN();
        if (byte == link_end) {
            tell = 1u;
        }
    }
    if (LINK->EVENTS_ERROR != 0UL) {
        LINK->EVENTS_ERROR = 0UL;
        (void)LINK->EVENTS_ERROR;                /* flush the clear */
        err = LINK->ERRORSRC;
        if (err != 0UL) {
            LINK->ERRORSRC = err;                /* W1C */
            link_error();
            if ((err & LINK_ERR_BREAK) != 0UL) {
                rx_put(0u);
            }
        }
    }
    if (LINK->EVENTS_DMA.TX.END != 0UL) {
        LINK->EVENTS_DMA.TX.END = 0UL;
        (void)LINK->EVENTS_DMA.TX.END;           /* flush the clear */
        tx_busy = 0u;
        LINK_SEEN();
        tell = 1u;
    }
    if (tell != 0u && hook != (void (*)(void))0) {
        hook();
    }
}

#if (TIKU_BOARD_LINK_REST + 0)
/** @brief Enable a disabled UARTE and start its receiver; its registers
 *         keep the pins, the rate and the DMA byte. */
static void
link_on(void)
{
    LINK->EVENTS_DMA.RX.END = 0UL;
    LINK->EVENTS_DMA.TX.END = 0UL;
    LINK->EVENTS_ERROR = 0UL;
    LINK->ERRORSRC = LINK->ERRORSRC;             /* W1C */
    LINK->ENABLE = LINK_ENABLE_VAL;
    LINK->TASKS_DMA.RX.START = 1UL;
    tiku_nordic_nvic_clear_pending(TIKU_BOARD_LINK_UARTE_IRQN);
    tiku_nordic_nvic_enable(TIKU_BOARD_LINK_UARTE_IRQN);
}

/**
 * @brief Wake a resting link; call with interrupts masked.
 *
 * RX is polled a quarter of a bit apart.  A frame's leading END holds it low
 * for seven bits: after 5.5 or more, and a rise within two characters, the
 * receiver starts on that high.  Otherwise it waits for a character of high.
 *
 * @param edge  1 from the edge's interrupt, 0 from thread context
 */
static void
link_wake(uint8_t edge)
{
    uint32_t quarter = 250000UL / link_baud, low = 0u, high = 0u, n = 0u;

    (void)tiku_gpio_irq_arch_disable(LINK_RX_IRQ_PORT, TIKU_BOARD_LINK_RX_PIN);
    while (!LINK_RX_HIGH() && low < 80u) {
        tiku_cpu_nordic_delay_us(quarter);       /* inside a character */
        low++;
    }
    if ((low < 22u || !LINK_RX_HIGH()) && (edge != 0u || low != 0u)) {
        /* Ten bits of high, within eight characters. */
        while (high < 40u && n < 320u) {
            tiku_cpu_nordic_delay_us(quarter);
            n++;
            high = LINK_RX_HIGH() ? high + 1u : 0u;
        }
    }
    link_on();
    link_awake = 1u;
    LINK_SEEN();
}

/**
 * @brief Before a deep idle: disable the UARTE when the link is open and has
 *        been quiet for LINK_REST_HOLD, at a speed no faster than
 *        TIKU_BOARD_LINK_REST_BAUD, with nothing received and unread.
 *
 * A start bit already under way when the edge is armed wakes the link here.
 *
 * @return 1 while a transfer is going out, else 0
 */
static int
link_rest(void)
{
    if (link_open == 0u || link_awake == 0u) {
        return 0;
    }
    if (tx_busy != 0u) {
        return 1;
    }
    if (link_baud > TIKU_BOARD_LINK_REST_BAUD || rx_head != rx_tail ||
        LINK->EVENTS_DMA.RX.END != 0UL || LINK->EVENTS_ERROR != 0UL ||
        (tiku_clock_time_t)(tiku_clock_time() - link_seen) < LINK_REST_HOLD) {
        return 0;
    }
    tiku_nordic_nvic_disable(TIKU_BOARD_LINK_UARTE_IRQN);
    LINK->ENABLE = 0UL;
    link_awake = 0u;
    (void)tiku_gpio_irq_arch_enable(LINK_RX_IRQ_PORT, TIKU_BOARD_LINK_RX_PIN,
                                    TIKU_GPIO_EDGE_FALLING);
    if (!LINK_RX_HIGH()) {
        link_wake(1u);
    }
    return 0;
}

int
tiku_nordic_uart_link_wake(uint8_t port, uint8_t pin)
{
    if (port != TIKU_BOARD_LINK_RX_PORT || pin != TIKU_BOARD_LINK_RX_PIN ||
        link_open == 0u || link_awake != 0u) {
        return 0;
    }
    link_wake(1u);
    return 1;
}

/** @brief Wake a resting link from thread context. */
static void
link_wake_now(void)
{
    if (link_awake == 0u) {
        tiku_atomic_enter();
        if (link_awake == 0u) {
            link_wake(0u);
        }
        tiku_atomic_exit();
    }
}
#define LINK_WAKE_NOW()  link_wake_now()
#else
#define LINK_WAKE_NOW()  ((void)0)
#endif

/** @brief Copy up to @p length received bytes into @p out. */
static int
link_read(void *unused, uint8_t *out, size_t length)
{
    size_t n = 0;

    (void)unused;
    if (link_open == 0u || (out == (uint8_t *)0 && length != 0u)) {
        return -1;
    }
    while (n < length && rx_tail != rx_head) {
        out[n++] = rx_ring[rx_tail];
        rx_tail = (uint16_t)((rx_tail + 1u) % TIKU_UART_LINK_RX_RING);
    }
    return (int)n;
}

/** @brief Start sending up to LINK_TX_BYTES of @p data; 0 while a transfer
 *         is in flight. */
static int
link_write(void *unused, const uint8_t *data, size_t length)
{
    size_t n, i;

    (void)unused;
    if (link_open == 0u || (data == (const uint8_t *)0 && length != 0u)) {
        return -1;
    }
    if (tx_busy != 0u || length == 0u) {
        return 0;
    }
    LINK_WAKE_NOW();
    n = (length > LINK_TX_BYTES) ? LINK_TX_BYTES : length;
    for (i = 0; i < n; i++) {
        tx_buf[i] = data[i];
    }
    LINK->DMA.TX.PTR    = (uint32_t)tx_buf;
    LINK->DMA.TX.MAXCNT = (uint32_t)n;
    tx_busy = 1u;                                /* the ISR clears it */
    LINK_SEEN();
    LINK->TASKS_DMA.TX.START = 1UL;
    return (int)n;
}

static const tiku_uart_port_io_t link_io = { link_read, link_write, 0 };

const tiku_uart_port_io_t *
tiku_uart_link_open(void)
{
    if (link_open != 0u) {
        return &link_io;
    }
    /* TX idle-high before the UARTE takes it; RX as an input. */
    tiku_nordic_gpio_init_output(TIKU_BOARD_LINK_TX_PORT,
                                 TIKU_BOARD_LINK_TX_PIN, 1u);
    tiku_nordic_gpio_init_input_pullup(TIKU_BOARD_LINK_RX_PORT,
                                       TIKU_BOARD_LINK_RX_PIN);
    LINK->PSEL.TXD = LINK_PSEL(TIKU_BOARD_LINK_TX_PORT, TIKU_BOARD_LINK_TX_PIN);
    LINK->PSEL.RXD = LINK_PSEL(TIKU_BOARD_LINK_RX_PORT, TIKU_BOARD_LINK_RX_PIN);
    LINK->BAUDRATE = link_rate(link_baud);
    LINK->CONFIG   = 0UL;                        /* 8N1, no flow control */
    LINK->ENABLE   = LINK_ENABLE_VAL;

    rx_head = rx_tail = 0u;
    link_errors = 0u;
    tx_busy = 0u;
    LINK->SHORTS = 0UL;
    LINK->ERRORSRC = LINK->ERRORSRC;             /* W1C stale errors */
    LINK->DMA.RX.PTR    = (uint32_t)(&rx_byte);
    LINK->DMA.RX.MAXCNT = 1UL;
    LINK->EVENTS_DMA.RX.END = 0UL;
    LINK->EVENTS_DMA.TX.END = 0UL;
    LINK->EVENTS_ERROR = 0UL;
    LINK->INTENSET = LINK_INT_ERROR | LINK_INT_RX_END | LINK_INT_TX_END;
    tiku_nordic_nvic_clear_pending(TIKU_BOARD_LINK_UARTE_IRQN);
    tiku_nordic_nvic_set_priority(TIKU_BOARD_LINK_UARTE_IRQN, 2u);
    tiku_nordic_nvic_enable(TIKU_BOARD_LINK_UARTE_IRQN);
    link_open = 1u;
#if (TIKU_BOARD_LINK_REST + 0)
    link_awake = 1u;
    LINK_SEEN();
    (void)tiku_nordic_deep_rest_add(link_rest);
#endif
    LINK->TASKS_DMA.RX.START = 1UL;
    return &link_io;
}

void
tiku_uart_link_close(void)
{
    if (link_open != 0u) {
        LINK_WAKE_NOW();
    }
    tiku_nordic_nvic_disable(TIKU_BOARD_LINK_UARTE_IRQN);
    LINK->INTENCLR = 0xFFFFFFFFUL;
    LINK->TASKS_DMA.RX.STOP = 1UL;
    LINK->TASKS_DMA.TX.STOP = 1UL;
    LINK->ENABLE = 0UL;
    LINK->PSEL.TXD = 0xFFFFFFFFUL;               /* disconnected */
    LINK->PSEL.RXD = 0xFFFFFFFFUL;
    link_open = 0u;
    tx_busy = 0u;
    tiku_nordic_gpio_init_input_pullup(TIKU_BOARD_LINK_TX_PORT,
                                       TIKU_BOARD_LINK_TX_PIN);
}

uint16_t
tiku_uart_link_errors(void)
{
    return link_errors;
}

int
tiku_uart_link_on_event(void (*hook)(void), uint8_t end)
{
    link_hook = (void (*)(void))0;
    link_end = end;
    link_hook = hook;
    return 1;
}

int
tiku_uart_link_set_baud(uint32_t baud)
{
    uint32_t reg = link_rate(baud), n;

    if (reg == 0UL) {
        return -1;
    }
    if (link_open != 0u) {
        if (tx_busy != 0u) {
            return 1;
        }
        LINK_WAKE_NOW();
        /* Stop both directions, then change the rate with the UARTE off. */
        tiku_nordic_nvic_disable(TIKU_BOARD_LINK_UARTE_IRQN);
        LINK->EVENTS_RXTO = 0UL;
        LINK->EVENTS_TXSTOPPED = 0UL;
        LINK->TASKS_DMA.RX.STOP = 1UL;
        LINK->TASKS_DMA.TX.STOP = 1UL;
        for (n = 0; n < LINK_STOP_SPINS && (LINK->EVENTS_RXTO == 0UL ||
                                            LINK->EVENTS_TXSTOPPED == 0UL); n++) {
        }
        LINK->ENABLE = 0UL;
        LINK->BAUDRATE = reg;
        LINK->EVENTS_RXTO = 0UL;
        LINK->EVENTS_TXSTOPPED = 0UL;
        LINK->EVENTS_DMA.RX.END = 0UL;
        LINK->EVENTS_DMA.TX.END = 0UL;
        LINK->EVENTS_ERROR = 0UL;
        LINK->ERRORSRC = LINK->ERRORSRC;         /* W1C */
        LINK->ENABLE = LINK_ENABLE_VAL;
        LINK->TASKS_DMA.RX.START = 1UL;
        tiku_nordic_nvic_clear_pending(TIKU_BOARD_LINK_UARTE_IRQN);
        tiku_nordic_nvic_enable(TIKU_BOARD_LINK_UARTE_IRQN);
    }
    link_baud = baud;
    return 0;
}

int
tiku_uart_link_baud_ok(uint32_t baud)
{
    return (link_rate(baud) != 0UL) ? 1 : 0;
}

uint32_t
tiku_uart_link_baud(void)
{
    return link_baud;
}

#else /* no link UART on this board, or the console holds it */

const tiku_uart_port_io_t *
tiku_uart_link_open(void)
{
    return (const tiku_uart_port_io_t *)0;
}

void
tiku_uart_link_close(void)
{
}

uint16_t
tiku_uart_link_errors(void)
{
    return 0u;
}

int
tiku_uart_link_on_event(void (*hook)(void), uint8_t end)
{
    (void)hook;
    (void)end;
    return 0;
}

int
tiku_uart_link_set_baud(uint32_t baud)
{
    (void)baud;
    return -1;
}

int
tiku_uart_link_baud_ok(uint32_t baud)
{
    (void)baud;
    return 0;
}

uint32_t
tiku_uart_link_baud(void)
{
    return 0u;
}

#endif /* TIKU_BOARD_LINK_UARTE */
