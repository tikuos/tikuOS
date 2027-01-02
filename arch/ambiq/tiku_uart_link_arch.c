/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_uart_link_arch.c - the board's link UART on a second UART (Apollo510).
 *
 * The link calls of hal/tiku_uart_port_hal.h on TIKU_BOARD_LINK_UART: the
 * receive interrupt fills a ring and the transmit interrupt feeds the FIFO
 * from another.  On a board without one, tiku_uart_link_open() returns NULL.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <hal/tiku_uart_port_hal.h>
#include "tiku.h"            /* board pin macros via the device-select router */
#include "apollo510.h"       /* CMSIS register map (UART / PWRCTRL / GPIO)    */
#include "tiku_cpu_common.h" /* tiku_ambiq_clock_force()                      */
#if (TIKU_BOARD_LINK_REST + 0)
#include <hal/tiku_cpu.h>              /* tiku_atomic_enter()        */
#include "tiku_cpu_freq_boot_arch.h"   /* tiku_ambiq_deep_rest_add() */
#include "tiku_timer_arch.h"           /* tiku_ambiq_tickless_until() */
#endif

#if defined(TIKU_BOARD_LINK_UART)

/**
 * @name The link's UART instance, its PWRCTRL field names and its line
 * UARTn is a UART0_Type at its own base on IRQ 15 + n.  The vector table
 * (tiku_crt_early.c) gives every UART line but the console's to
 * tiku_ambiq_uart_link_isr().
 * @{
 */
#if TIKU_BOARD_LINK_UART == 0
#define LINK            UART0
#define LINK_PWREN      PWRENUART0
#define LINK_PWRST      PWRSTUART0
#elif TIKU_BOARD_LINK_UART == 1
#define LINK            UART1
#define LINK_PWREN      PWRENUART1
#define LINK_PWRST      PWRSTUART1
#elif TIKU_BOARD_LINK_UART == 2
#define LINK            UART2
#define LINK_PWREN      PWRENUART2
#define LINK_PWRST      PWRSTUART2
#elif TIKU_BOARD_LINK_UART == 3
#define LINK            UART3
#define LINK_PWREN      PWRENUART3
#define LINK_PWRST      PWRSTUART3
#else
#error "TIKU_BOARD_LINK_UART must be 0 to 3"
#endif
#define LINK_IRQ        (15u + (uint32_t)TIKU_BOARD_LINK_UART)
/** @} */

/** @name NVIC enable, disable and clear-pending registers (a host model
 *  defines its own)
 * @{ */
#ifndef NVIC_ISER
#define NVIC_ISER ((volatile uint32_t *)0xE000E100UL)
#endif
#ifndef NVIC_ICER
#define NVIC_ICER ((volatile uint32_t *)0xE000E180UL)
#endif
#ifndef NVIC_ICPR
#define NVIC_ICPR ((volatile uint32_t *)0xE000E280UL)
#endif
/** @} */

#if (TIKU_BOARD_LINK_REST + 0)
/**
 * @name The link at rest (TIKU_BOARD_LINK_REST)
 * Before a deep sleep a quiet link powers its UART down and listens on RX
 * for a falling edge, which powers it up again.  The edge's line is GPIO
 * line 56 + RX pad / 32; the vector table gives lines 57 to 63 to
 * tiku_ambiq_uart_link_wake_isr().
 * @{
 */
#define LINK_WAKE_GROUP  (TIKU_BOARD_LINK_RX_PIN / 32u)
#if LINK_WAKE_GROUP == 0u || LINK_WAKE_GROUP > 7u
#error "TIKU_BOARD_LINK_REST needs the link's RX pad between 32 and 255"
#endif
#define LINK_WAKE_BIT    (1UL << (TIKU_BOARD_LINK_RX_PIN % 32u))
#define LINK_WAKE_IRQ    (56u + LINK_WAKE_GROUP)
/** @brief The RX pad's group's interrupt enable (0), status (1), clear (2)
 *         and set (3) registers. */
#define LINK_WAKE_INT(k) ((&GPIO->MCUN0INT0EN)[LINK_WAKE_GROUP * 4u + (k)])
/** @brief 1 while the RX pad reads high. */
#define LINK_RX_HIGH()   (((&GPIO->RD0)[LINK_WAKE_GROUP] & LINK_WAKE_BIT) != 0u)
/** @brief The RX pad listening: GPIO input with the 50k pull-up. */
#define LINK_PAD_LISTEN  (3u | GPIO_PINCFG0_INPEN0_Msk |                    \
                          ((uint32_t)GPIO_PINCFG0_PULLCFG0_PU50K <<          \
                           GPIO_PINCFG0_PULLCFG0_Pos))
/** @brief The RX pad at rest: listening, an interrupt on its falling edge. */
#define LINK_PAD_WAKE    (LINK_PAD_LISTEN |                                  \
                          ((uint32_t)GPIO_PINCFG0_IRPTEN0_INTFALL <<         \
                           GPIO_PINCFG0_IRPTEN0_Pos))
/** @brief The fastest speed the link rests at: a frame's leading END lets
 *         the receiver start in time only while a character outlasts the
 *         wake. */
#ifndef TIKU_BOARD_LINK_REST_BAUD
#define TIKU_BOARD_LINK_REST_BAUD  9600UL
#endif
/** @brief STIMER counts from the last byte in to a rest: 50 ms at 32,768 Hz,
 *         and 2 ms when that byte ended a frame. */
#define LINK_REST_HOLD   1638u
#define LINK_REST_GAP    66u
/** @} */

/** @brief The STIMER's count, triple-read and voted as the timer driver
 *         reads it. */
static uint32_t
link_now(void)
{
    uint32_t v0 = STIMER->STTMR;
    uint32_t v1 = STIMER->STTMR;
    uint32_t v2 = STIMER->STTMR;

    return (v0 == v1) ? v0 : v2;
}

/** @brief 1 when count @p a is after count @p b. */
static int
link_after(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}
#endif

/** @name DR: one received character with its error bits, or one byte sent
 *  (a host model defines its own)
 * @{ */
#ifndef LINK_DR_READ
#define LINK_DR_READ()     (LINK->DR)
#endif
#ifndef LINK_DR_WRITE
#define LINK_DR_WRITE(b)   (LINK->DR = (uint32_t)(b))
#endif
/** @} */

/* The console's UART: UART1 with TIKU_CONSOLE_UART1, UART0 otherwise. */
#if defined(TIKU_CONSOLE_UART1)
#define LINK_CONSOLE_UART  1
#else
#define LINK_CONSOLE_UART  0
#endif
#if TIKU_BOARD_LINK_UART == LINK_CONSOLE_UART
#error "The link UART and the console are on the same UART"
#endif

/** @brief The UART's clock: the HFRC's 24 MHz tap, as the console's. */
#define LINK_CLK_HZ     24000000UL

/* The speeds the link takes, as X(baud): the rows of the TikuComputer's other
 * processors.  The link starts at TIKU_BOARD_LINK_BAUD. */
#define LINK_RATES(X)                                                          \
    X(9600UL) X(19200UL) X(38400UL) X(115200UL) X(230400UL) X(250000UL)        \
    X(460800UL) X(500000UL) X(921600UL) X(1000000UL)
#define LINK_RATE_IS(baud)  + ((TIKU_BOARD_LINK_BAUD) == (baud))
#if (0 LINK_RATES(LINK_RATE_IS)) != 1
#error "TIKU_BOARD_LINK_BAUD has no row in LINK_RATES"
#endif

/** @brief CR with the UART off and its clock on. */
#define LINK_CR_OFF     (((uint32_t)UART0_CR_CLKSEL_HFRC_24MHZ <<              \
                          UART0_CR_CLKSEL_Pos) | UART0_CR_CLKEN_Msk)
/** @brief CR with the UART, its transmitter and its receiver on. */
#define LINK_CR_ON      (LINK_CR_OFF | UART0_CR_UARTEN_Msk |                   \
                         UART0_CR_TXE_Msk | UART0_CR_RXE_Msk)
/** @brief LCRH: 8 data bits, no parity, one stop bit, FIFOs on. */
#define LINK_LCRH       ((3u << UART0_LCRH_WLEN_Pos) | UART0_LCRH_FEN_Msk)
/** @brief The error bits a received character carries in DR. */
#define LINK_DR_ERRORS  (UART0_DR_FEDATA_Msk | UART0_DR_PEDATA_Msk |           \
                         UART0_DR_BEDATA_Msk | UART0_DR_OEDATA_Msk)

/** @brief PADKEY unlock value required before writing any PINCFG register. */
#define LINK_PADKEY     0x73u
/** @brief A parked pad: GPIO, input and output off, the 50k pull-up on. */
#define LINK_PAD_PARKED (3u | ((uint32_t)GPIO_PINCFG0_PULLCFG0_PU50K <<        \
                               GPIO_PINCFG0_PULLCFG0_Pos))

/** @brief Bytes of the receive ring: a power of two. */
#ifndef TIKU_UART_LINK_RX_RING
#define TIKU_UART_LINK_RX_RING  1024u
#endif
/** @brief Bytes of the transmit ring: a power of two. */
#ifndef TIKU_UART_LINK_TX_RING
#define TIKU_UART_LINK_TX_RING  512u
#endif
#if (TIKU_UART_LINK_RX_RING & (TIKU_UART_LINK_RX_RING - 1u)) != 0u ||         \
    (TIKU_UART_LINK_TX_RING & (TIKU_UART_LINK_TX_RING - 1u)) != 0u
#error "TIKU_UART_LINK_RX_RING and TIKU_UART_LINK_TX_RING must be powers of two"
#endif

static volatile uint8_t  rx_ring[TIKU_UART_LINK_RX_RING];
static volatile uint16_t rx_head, rx_tail;    /* ISR writes head          */
static volatile uint8_t  tx_ring[TIKU_UART_LINK_TX_RING];
static volatile uint16_t tx_head, tx_tail;    /* the feeder writes tail   */
static volatile uint16_t link_errors;
static uint8_t           link_open;
#if (TIKU_BOARD_LINK_REST + 0)
static volatile uint8_t  link_awake;          /* the UART powered          */
static volatile uint32_t link_rx_over;        /* STIMER when no more bytes */
static volatile uint32_t link_tx_over;        /* are waited for, or go out */
static uint32_t link_counts(uint32_t quarters);
#endif
static void            (*volatile link_hook)(void);
static uint8_t           link_end;
static uint32_t          link_baud = TIKU_BOARD_LINK_BAUD;

/** @brief 1 when @p baud is one of LINK_RATES, else 0. */
static int
link_rate_ok(uint32_t baud)
{
#define LINK_RATE_ROW(b)                                                       \
    if (baud == (b)) {                                                         \
        return 1;                                                              \
    }
    LINK_RATES(LINK_RATE_ROW)
#undef LINK_RATE_ROW
    return 0;
}

/** @brief Program the divisors for @p baud: IBRD = clk / (16 x baud), FBRD
 *         the remainder in 64ths, rounded.  An LCRH write latches them. */
static void
link_divisors(uint32_t baud)
{
    uint32_t div16 = 16UL * baud;

    LINK->IBRD = LINK_CLK_HZ / div16;
    LINK->FBRD = (((LINK_CLK_HZ % div16) * 64UL) + (div16 / 2UL)) / div16;
}

/** @brief Mask the link's line in the NVIC; it is masked on return. */
static void
link_irq_off(void)
{
    NVIC_ICER[LINK_IRQ >> 5] = 1UL << (LINK_IRQ & 31u);
    __DSB();
    __ISB();
}

/** @brief Unmask the link's line in the NVIC. */
static void
link_irq_on(void)
{
    NVIC_ISER[LINK_IRQ >> 5] = 1UL << (LINK_IRQ & 31u);
}

/** @brief Write @p cfg to pad @p pad's PINCFG under the PADKEY lock. */
static void
link_pad(uint32_t pad, uint32_t cfg)
{
    GPIO->PADKEY = LINK_PADKEY;
    (&GPIO->PINCFG0)[pad] = cfg;
    GPIO->PADKEY = 0u;
}

/** @brief Count one lost or damaged byte, saturating. */
static void
link_error(void)
{
    if (link_errors != 0xFFFFu) {
        link_errors++;
    }
}

/** @brief Put @p byte in the receive ring, or count it lost when full. */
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

#if (TIKU_BOARD_LINK_REST + 0)
/** @brief Have the core awake when the link may rest, whichever way its last
 *         byte goes. */
static void
link_rest_due(void)
{
    if (link_baud <= TIKU_BOARD_LINK_REST_BAUD) {
        tiku_ambiq_tickless_until(link_after(link_tx_over, link_rx_over)
                                  ? link_tx_over : link_rx_over);
    }
}

/** @brief Wait @p counts for the next byte in. */
static void
link_rx_wait(uint32_t counts)
{
    link_rx_over = link_now() + counts;
    link_rest_due();
}

/** @brief @p n more characters are on their way out, after those before. */
static void
link_tx_more(uint32_t n)
{
    uint32_t now = link_now();
    uint32_t character = link_counts(40u);

    /* Each batch ends one character late, for the one in the shifter. */
    if (!link_after(link_tx_over, now + character)) {
        link_tx_over = now + character;
    }
    link_tx_over += link_counts(40u * n);
    link_rest_due();
}
#endif

/** @brief Move transmit-ring bytes into the FIFO until it is full.
 *  @return Bytes left in the ring. */
static uint16_t
tx_fill(void)
{
    uint16_t tail = tx_tail;
    uint16_t n = 0u;

    while (tail != tx_head && (LINK->FR & UART0_FR_TXFF_Msk) == 0u) {
        LINK_DR_WRITE(tx_ring[tail]);
        tail = (uint16_t)((tail + 1u) % TIKU_UART_LINK_TX_RING);
        n++;
    }
    tx_tail = tail;
#if (TIKU_BOARD_LINK_REST + 0)
    if (n != 0u) {
        link_tx_more(n);
    }
#else
    (void)n;
#endif
    return (uint16_t)((tx_head - tail) % TIKU_UART_LINK_TX_RING);
}

/**
 * @brief Link UART ISR: drain the receive FIFO into the ring, counting each
 *        character with an error and a full ring; feed the transmit FIFO.
 *        The hook is called for the byte that ends a frame and when the
 *        transmit ring has emptied into the FIFO.
 *
 * A break reaches the ring as the zero byte the UART receives with it, as
 * the MSP430's receiver gives it.  The transmit interrupt runs only while
 * bytes wait in the ring, and stops itself once they are in the FIFO.
 */
void
tiku_ambiq_uart_link_isr(void)
{
    void (*hook)(void) = link_hook;
    uint32_t mis = LINK->MIS;
    uint8_t tell = 0u;
#if (TIKU_BOARD_LINK_REST + 0)
    uint32_t wait = 0u;
#endif

    LINK->IEC = mis;
    while ((LINK->FR & UART0_FR_RXFE_Msk) == 0u) {
        uint32_t data = LINK_DR_READ();
        uint8_t byte = (uint8_t)(data & 0xFFu);

        if ((data & LINK_DR_ERRORS) != 0u) {
            link_error();
        }
        rx_put(byte);
        if (byte == link_end) {
            tell = 1u;
        }
#if (TIKU_BOARD_LINK_REST + 0)
        wait = (byte == link_end && hook != (void (*)(void))0)
               ? LINK_REST_GAP : LINK_REST_HOLD;
#endif
    }
#if (TIKU_BOARD_LINK_REST + 0)
    if (wait != 0u) {
        link_rx_wait(wait);
    }
#endif
    if ((mis & UART0_MIS_TXMIS_Msk) != 0u && tx_fill() == 0u) {
        LINK->IER &= ~UART0_IER_TXIM_Msk;
        tell = 1u;
    }
    if (tell != 0u && hook != (void (*)(void))0) {
        hook();
    }
}

/**
 * @brief Force the HFRC, power the UART and program it at link_baud with the
 *        receive interrupts, still off; the pads stay as they are.
 */
static void
link_power_up(void)
{
    /* Deep sleep stops an HFRC nothing forces, and the UART with it: a frame
     * in the FIFO stays there and a byte on RX is not received. */
    tiku_ambiq_clock_force(TIKU_AMBIQ_CLOCK_LINK, CLKGEN_MISC_FRCHFRC_Msk);
    PWRCTRL->DEVPWREN_b.LINK_PWREN = 1u;
    while (PWRCTRL->DEVPWRSTATUS_b.LINK_PWRST == 0u) {
        /* wait for the power domain */
    }
    LINK->CR = LINK_CR_OFF;
    link_divisors(link_baud);
    LINK->LCRH = LINK_LCRH;
    LINK->IFLS = 0u;                             /* both FIFOs at 1/8 */
    LINK->IEC = 0xFFFFFFFFu;
    LINK->IER = UART0_IER_RXIM_Msk | UART0_IER_RTIM_Msk;
}

/**
 * @brief Turn the UART on between its pads: RX first, so the receiver starts
 *        on the line as it is, TX once the UART drives it idle-high; then
 *        clear the line's pending flag.
 */
static void
link_on(void)
{
    link_pad(TIKU_BOARD_LINK_RX_PIN, TIKU_BOARD_LINK_FUNCSEL);
    LINK->CR = LINK_CR_ON;
    link_pad(TIKU_BOARD_LINK_TX_PIN, TIKU_BOARD_LINK_FUNCSEL);
    NVIC_ICPR[LINK_IRQ >> 5] = 1UL << (LINK_IRQ & 31u);
}

/** @brief The UART's interrupts and the UART off, its domain off, the HFRC
 *         released. */
static void
link_power_down(void)
{
    LINK->IER = 0u;
    LINK->IEC = 0xFFFFFFFFu;
    LINK->CR = 0u;
    PWRCTRL->DEVPWREN_b.LINK_PWREN = 0u;
    tiku_ambiq_clock_force(TIKU_AMBIQ_CLOCK_LINK, 0u);
}

#if (TIKU_BOARD_LINK_REST + 0)
/** @brief Stop listening for the edge: the pad's interrupt off, its flag and
 *         its line's pending flag cleared, the line masked. */
static void
link_wake_disarm(void)
{
    LINK_WAKE_INT(0) &= ~LINK_WAKE_BIT;
    LINK_WAKE_INT(2) = LINK_WAKE_BIT;
    NVIC_ICER[LINK_WAKE_IRQ >> 5] = 1UL << (LINK_WAKE_IRQ & 31u);
    NVIC_ICPR[LINK_WAKE_IRQ >> 5] = 1UL << (LINK_WAKE_IRQ & 31u);
}

/** @brief STIMER counts in @p quarters quarter-bits at link_baud. */
static uint32_t
link_counts(uint32_t quarters)
{
    return (uint32_t)((32768UL * quarters + 2UL * link_baud) / (4UL * link_baud));
}

/**
 * @brief Power a resting link up; call with interrupts masked.
 *
 * A frame's leading END holds RX low for seven bits: after 5.5 or more, and
 * a rise within two characters, the receiver starts on that high, before the
 * marker.  Otherwise it waits for a character of high, eight at most.
 *
 * @param edge  1 from the edge's interrupt, 0 from thread context
 */
static void
link_wake(uint8_t edge)
{
    uint32_t t0, low, high_since, now;

    link_pad(TIKU_BOARD_LINK_RX_PIN, LINK_PAD_LISTEN);
    link_wake_disarm();
    link_power_up();
    t0 = link_now();
    low = 0u;
    while (!LINK_RX_HIGH() && low < link_counts(80u)) {
        low = link_now() - t0;            /* inside a character */
    }
    if ((low < link_counts(22u) || !LINK_RX_HIGH()) &&
        (edge != 0u || low != 0u)) {
        t0 = link_now();
        high_since = t0;
        do {
            now = link_now();
            if (!LINK_RX_HIGH()) {
                high_since = now;
            }
        } while ((uint32_t)(now - high_since) < link_counts(40u) &&
                 (uint32_t)(now - t0) < link_counts(320u));
    }
    link_on();
    link_awake = 1u;
    link_tx_over = link_now();            /* the last one may be a wrap ago */
    link_rx_wait(LINK_REST_HOLD);
    link_irq_on();
}

/**
 * @brief Before a deep sleep: power the UART down when the link is open and
 *        waits for no byte in or out, at a speed no faster than
 *        TIKU_BOARD_LINK_REST_BAUD.
 *
 * TX is parked high and RX listens for the next start bit.  A start bit
 * already under way when RX began listening raises the edge flag here.
 *
 * @return 1 while bytes wait to go out or are going out, else 0
 */
static int
link_rest(void)
{
    if (link_open == 0u || link_awake == 0u) {
        return 0;
    }
    if (tx_head != tx_tail ||
        (LINK->FR & (UART0_FR_TXFE_Msk | UART0_FR_BUSY_Msk)) !=
            UART0_FR_TXFE_Msk) {
        return 1;
    }
    if (link_baud > TIKU_BOARD_LINK_REST_BAUD ||
        (LINK->FR & UART0_FR_RXFE_Msk) == 0u ||
        link_after(link_rx_over, link_now())) {
        return 0;
    }
    link_irq_off();
    LINK->IER = 0u;
    LINK->IEC = 0xFFFFFFFFu;
    LINK->CR = 0u;
    link_pad(TIKU_BOARD_LINK_TX_PIN, LINK_PAD_PARKED);
    link_pad(TIKU_BOARD_LINK_RX_PIN, LINK_PAD_WAKE);
    LINK_WAKE_INT(2) = LINK_WAKE_BIT;
    LINK_WAKE_INT(0) |= LINK_WAKE_BIT;
    NVIC_ICPR[LINK_WAKE_IRQ >> 5] = 1UL << (LINK_WAKE_IRQ & 31u);
    NVIC_ISER[LINK_WAKE_IRQ >> 5] = 1UL << (LINK_WAKE_IRQ & 31u);
    PWRCTRL->DEVPWREN_b.LINK_PWREN = 0u;
    tiku_ambiq_clock_force(TIKU_AMBIQ_CLOCK_LINK, 0u);
    link_awake = 0u;
    if (!LINK_RX_HIGH()) {
        LINK_WAKE_INT(3) = LINK_WAKE_BIT;
    }
    return 0;
}

/** @brief GPIO lines 57 to 63: the falling edge on a resting link's RX. */
void
tiku_ambiq_uart_link_wake_isr(void)
{
    LINK_WAKE_INT(2) = LINK_WAKE_BIT;
    if (link_open != 0u && link_awake == 0u) {
        link_wake(1u);
    }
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

/**
 * @brief Queue up to the transmit ring's room of @p data; 0 when it is full.
 *
 * The transmit interrupt is raised by the FIFO passing its trigger level on
 * the way down, so an idle UART's FIFO is filled here first; the interrupt
 * goes on only when bytes are left over, with the FIFO full.
 */
static int
link_write(void *unused, const uint8_t *data, size_t length)
{
    uint16_t head = tx_head;
    size_t n = 0;

    (void)unused;
    if (link_open == 0u || (data == (const uint8_t *)0 && length != 0u)) {
        return -1;
    }
    while (n < length) {
        uint16_t next = (uint16_t)((head + 1u) % TIKU_UART_LINK_TX_RING);

        if (next == tx_tail) {
            break;
        }
        tx_ring[head] = data[n++];
        head = next;
    }
    tx_head = head;
    if (n != 0u) {
        LINK_WAKE_NOW();
        link_irq_off();
        if ((LINK->IER & UART0_IER_TXIM_Msk) == 0u && tx_fill() != 0u) {
            LINK->IEC = UART0_IEC_TXIC_Msk;
            LINK->IER |= UART0_IER_TXIM_Msk;
        }
        link_irq_on();
    }
    return (int)n;
}

static const tiku_uart_port_io_t link_io = { link_read, link_write, 0 };

const tiku_uart_port_io_t *
tiku_uart_link_open(void)
{
    if (link_open != 0u) {
        return &link_io;
    }
    rx_head = rx_tail = 0u;
    tx_head = tx_tail = 0u;
    link_errors = 0u;
    link_power_up();
    link_on();
#if (TIKU_BOARD_LINK_REST + 0)
    link_awake = 1u;
    link_tx_over = link_now();
    link_rx_wait(LINK_REST_HOLD);
    (void)tiku_ambiq_deep_rest_add(link_rest);
#endif
    link_open = 1u;
    link_irq_on();
    return &link_io;
}

void
tiku_uart_link_close(void)
{
    if (link_open != 0u) {
        link_irq_off();
#if (TIKU_BOARD_LINK_REST + 0)
        link_wake_disarm();
        if (link_awake != 0u) {
            link_power_down();
        }
        link_awake = 0u;
#else
        link_power_down();
#endif
        link_open = 0u;
    }
    link_pad(TIKU_BOARD_LINK_TX_PIN, LINK_PAD_PARKED);
    link_pad(TIKU_BOARD_LINK_RX_PIN, LINK_PAD_PARKED);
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
    if (link_rate_ok(baud) == 0) {
        return -1;
    }
    if (link_open != 0u) {
        LINK_WAKE_NOW();
        if (tx_head != tx_tail ||
            (LINK->FR & (UART0_FR_TXFE_Msk | UART0_FR_BUSY_Msk)) !=
                UART0_FR_TXFE_Msk) {
            return 1;
        }
        /* The UART off, the divisors, and the LCRH write that latches them;
         * what the receive FIFO holds stays for the ISR. */
        link_irq_off();
        LINK->CR = LINK_CR_OFF;
        link_divisors(baud);
        LINK->LCRH = LINK_LCRH;
        LINK->CR = LINK_CR_ON;
        link_irq_on();
    }
    link_baud = baud;
    return 0;
}

int
tiku_uart_link_baud_ok(uint32_t baud)
{
    return link_rate_ok(baud);
}

uint32_t
tiku_uart_link_baud(void)
{
    return link_baud;
}

#else /* no link UART on this board */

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

#endif /* TIKU_BOARD_LINK_UART */
