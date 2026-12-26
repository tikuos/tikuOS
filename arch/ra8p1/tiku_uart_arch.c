/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_uart_arch.c - RA8P1 console on SCI8.
 *
 * Transmit polls TDRE; receive is interrupt-driven into a ring.  The channel
 * and its pins come from the board header.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_uart_arch.h"
#include "tiku_ra8p1_regs.h"
#include "tiku_cpu_freq_boot_arch.h"

#include <stdarg.h>

#define SCI     TIKU_BOARD_CONSOLE_SCI

/*
 * UM 39's asynchronous baud equation, solved for BRR and rounded to nearest:
 *
 *     baud = SCICLK / (32 * 2^(2*CKS) * (BRR + 1))
 *
 * The generator divides by 32 per bit, not 16.  The assert below checks the
 * formula against the manual's table.
 */
#define SCI_BRR_FOR(pclk, baud) \
    ((uint32_t)((((pclk) + (16UL * (baud))) / (32UL * (baud))) - 1UL))

#define CONSOLE_BRR \
    SCI_BRR_FOR(TIKU_RA8P1_PCLKA_BOOT_HZ, TIKU_BOARD_UART_BAUD)

/** @brief The console's baud rate. */
static const unsigned long uart_baud = TIKU_BOARD_UART_BAUD;

/* UM Table 39.11: 9600 baud from an 8 MHz SCICLK is CKS 0, BRR 25.  The
 * assert checks the formula, not the live configuration. */
_Static_assert(SCI_BRR_FOR(8000000UL, 9600UL) == 25UL,
               "SCI baud formula disagrees with UM Table 39.11 -- the "
               "generator divides by 32 per bit, not 16");

/*
 * The receive ISR moves each byte into a ring.  The scheduler idles in WFI
 * between ticks, so the shell reads at 128 Hz, while 8N1 characters arrive
 * at 11520/s at 115200 baud.
 *
 * A ring of N holds N-1 bytes, and it must last through a pause in the
 * reader: a long crypto or NVM operation blocks it for tens of milliseconds.
 * N is a power of two up to 65536; override with -DTIKU_UART_RX_RING=<N>.
 */
#ifndef TIKU_UART_RX_RING
#define TIKU_UART_RX_RING   4096U
#endif

static volatile uint8_t  uart_rxring[TIKU_UART_RX_RING];
static volatile uint16_t uart_rx_head;
static volatile uint16_t uart_rx_tail;
static void (* volatile uart_rx_cb)(void);

/** @brief Bytes lost, whether to a full ring or a hardware overrun. */
static volatile uint16_t uart_overruns;

/** @brief NVIC slots the SCI events are linked to; the map is in the regs. */
#define UART_RXI_SLOT   RA8P1_ICU_SLOT_UART_RXI
#define UART_ERI_SLOT   RA8P1_ICU_SLOT_UART_ERI
#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE
#define UART_TXI_SLOT   RA8P1_ICU_SLOT_UART_TXI

#ifndef TIKU_UART_TX_RING
#define TIKU_UART_TX_RING   2048U
#endif

_Static_assert((TIKU_UART_TX_RING & (TIKU_UART_TX_RING - 1U)) == 0U &&
               TIKU_UART_TX_RING >= 64U,
               "TIKU_UART_TX_RING must be a power of two >= 64");

static volatile uint8_t  uart_txring[TIKU_UART_TX_RING];
static volatile uint16_t uart_tx_head;
static volatile uint16_t uart_tx_tail;
static volatile uint32_t uart_tx_drop_count;
static volatile uint16_t uart_tx_high_water;
static uint32_t          uart_tx_saved_pm;
static uint16_t          uart_tx_stage_head;
static size_t            uart_tx_stage_rem;

/** @brief Disable interrupts; PRIMASK as it was before. */
static inline uint32_t uart_irq_save(void)
{
    uint32_t pm;
    __asm__ volatile ("mrs %0, primask\ncpsid i" : "=r"(pm) :: "memory");
    return pm;
}

/** @brief Put back the PRIMASK that uart_irq_save() returned. */
static inline void uart_irq_restore(uint32_t pm)
{
    __asm__ volatile ("msr primask, %0" :: "r"(pm) : "memory");
}

/** @brief Bytes waiting in the transmit ring. */
static inline uint16_t uart_tx_used(void)
{
    return (uint16_t)((uart_tx_head - uart_tx_tail) & (TIKU_UART_TX_RING - 1U));
}

/** @brief Move the oldest byte of the ring, which must not be empty, to the
 *         transmitter and clear its data-empty flag. */
static inline void uart_tx_push_hw(void)
{
    uint8_t b = uart_txring[uart_tx_tail];
    uart_tx_tail = (uint16_t)((uart_tx_tail + 1U) & (TIKU_UART_TX_RING - 1U));
    TIKU_REG32(RA8P1_SCI_TDR(SCI)) = (uint32_t)b;
    TIKU_REG32(RA8P1_SCI_CFCLR(SCI)) = RA8P1_SCI_CFCLR_TDREC;
}
#endif

/**
 * @brief Point one NVIC slot at one peripheral event and unmask it.
 *
 * @param slot   NVIC slot, 0..TIKU_RA8P1_NUM_EXT_IRQS-1
 * @param event  Event number from the manual's event list
 */
static void icu_link(unsigned slot, uint32_t event)
{
    TIKU_REG32(RA8P1_ICU_IELSR(slot)) = event;
    /* Read back before unmasking: the write crosses into the ICU's clock
     * domain, and an NVIC enable that overtakes it arms the slot while it
     * still carries its previous event. */
    (void)TIKU_REG32(RA8P1_ICU_IELSR(slot));
    TIKU_REG32(RA8P1_NVIC_ISER(slot / 32U)) = (1UL << (slot % 32U));
}

/**
 * @brief Clear a slot's interrupt-status flag before the handler returns.
 *
 * The read-back retires the IELSR write; a handler that returns before it
 * retires is pended again, and one byte arrives twice.
 *
 * @param slot  NVIC slot to acknowledge
 */
static void icu_ack(unsigned slot)
{
    TIKU_REG32(RA8P1_ICU_IELSR(slot)) &= ~RA8P1_ICU_IELSR_IR;
    (void)TIKU_REG32(RA8P1_ICU_IELSR(slot));
    __asm__ volatile ("dsb" ::: "memory");
}

/* The console slots stay unmasked, so they hold no stale NVIC pend and the
 * IELSR clear is enough. */

/**
 * @brief SCI error interrupt: count overruns and clear receive error flags.
 *
 * ORER, PER and FER all assert SCI_ERI; leaving any set re-enters the handler
 * continuously and stalls reception.
 */
void tiku_ra8p1_sci_eri_handler(void)
{
    uint32_t csr = TIKU_REG32(RA8P1_SCI_CSR(SCI));
    uint32_t clr = 0UL;

    if (csr & RA8P1_SCI_CSR_ORER) {
        uart_overruns++;
        clr |= RA8P1_SCI_CFCLR_ORERC;
    }
    if (csr & RA8P1_SCI_CSR_PER) {
        clr |= RA8P1_SCI_CFCLR_PERC;
    }
    if (csr & RA8P1_SCI_CSR_FER) {
        clr |= RA8P1_SCI_CFCLR_FERC;
    }
    if (clr != 0UL) {
        TIKU_REG32(RA8P1_SCI_CFCLR(SCI)) = clr;
    }
    icu_ack(UART_ERI_SLOT);
}

/**
 * @brief SCI receive interrupt: move the byte into the ring.
 *
 * A full ring drops the new byte and counts an overrun; the bytes already
 * queued are kept.
 */
void tiku_ra8p1_sci_rxi_handler(void)
{
    uint8_t b = (uint8_t)(TIKU_REG32(RA8P1_SCI_RDR(SCI)) & 0xFFUL);
    uint16_t head = uart_rx_head;
    uint16_t next = (uint16_t)((head + 1U) % TIKU_UART_RX_RING);
    int was_empty = (head == uart_rx_tail);

    if (next != uart_rx_tail) {
        uart_rxring[head] = b;
        uart_rx_head = next;
        if (was_empty && uart_rx_cb != 0) {
            uart_rx_cb();
        }
    } else {
        uart_overruns++;
    }
    icu_ack(UART_RXI_SLOT);
}

void tiku_uart_rx_hook(void (*fn)(void))
{
    uart_rx_cb = fn;
}

#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE
/** @brief SCI transmit-data-empty ISR: drain queued bytes until empty. */
void tiku_ra8p1_sci_txi_handler(void)
{
    if (uart_tx_tail != uart_tx_head &&
        (TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TDRE)) {
        uart_tx_push_hw();
    }
    if (uart_tx_tail == uart_tx_head) {
        TIKU_REG32(RA8P1_SCI_CCR0(SCI)) &= ~RA8P1_SCI_CCR0_TIE;
    }
    icu_ack(UART_TXI_SLOT);
}
#endif

void tiku_uart_init(void)
{
    /* SCI8 leaves module stop before its registers are written: a write to
     * a module-stopped peripheral is lost with no fault. */
    TIKU_REG32(RA8P1_MSTPCRB) &= ~RA8P1_MSTPB_SCI8;

    /* PFS writes are protected.  Clear B0WI first, then set PFSWE: the two
     * cannot be written in one access. */
    TIKU_REG8(RA8P1_PWPR_S) = 0x00U;
    TIKU_REG8(RA8P1_PWPR_S) = (uint8_t)RA8P1_PWPR_PFSWE;

    const uint32_t pfs_sci = (RA8P1_PFS_PSEL_SCI << RA8P1_PFS_PSEL_SHIFT) |
                             RA8P1_PFS_PMR;
    TIKU_REG32(RA8P1_PFS(TIKU_BOARD_CONSOLE_TX_PORT,
                         TIKU_BOARD_CONSOLE_TX_PIN)) = pfs_sci;
    TIKU_REG32(RA8P1_PFS(TIKU_BOARD_CONSOLE_RX_PORT,
                         TIKU_BOARD_CONSOLE_RX_PIN)) = pfs_sci;

    TIKU_REG8(RA8P1_PWPR_S) = (uint8_t)RA8P1_PWPR_B0WI;   /* re-protect */

    /* Drain before disabling: clearing TE stops the shifter mid-character
     * and truncates output in flight.  Skipped while TE is clear, as on the
     * first init, when TEND means nothing. */
    if (TIKU_REG32(RA8P1_SCI_CCR0(SCI)) & RA8P1_SCI_CCR0_TE) {
#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE
        tiku_uart_tx_flush();
#else
        while ((TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TEND) == 0UL) { }
#endif
    }

    /* Transmitter and receiver off while the divisor changes. */
    TIKU_REG32(RA8P1_SCI_CCR0(SCI)) = 0UL;
    while (TIKU_REG32(RA8P1_SCI_CCR0(SCI)) != 0UL) { }

    /* From the live SCICLK, the SCI's own clock; it equals PCLKA only at
     * boot, when both are MOCO at /1. */
    {
        unsigned long sciclk = tiku_cpu_ra8p1_sciclk_get_hz();
        uint32_t brr = (uint32_t)(((sciclk + (16UL * uart_baud)) /
                                   (32UL * uart_baud)) - 1UL);

        if (brr > 0xFFUL) { brr = 0xFFUL; }   /* clamp, never wrap */
        TIKU_REG32(RA8P1_SCI_CCR2(SCI)) = RA8P1_SCI_CCR2_BASE |
                                          RA8P1_SCI_CCR2_BRR(brr) |
                                          RA8P1_SCI_CCR2_CKS(0);
    }

    /* CCR1, CCR3 and CCR4 keep their reset values: asynchronous 8N1 on the
     * internal clock (UM 39: MOD=000, CHR=10 for 8-bit, STP=0). */
    uart_rx_head = 0U;
    uart_rx_tail = 0U;
#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE
    uart_tx_head = 0U;
    uart_tx_tail = 0U;
    uart_tx_stage_rem = 0U;
#endif
    TIKU_REG32(RA8P1_SCI_CFCLR(SCI)) = RA8P1_SCI_CFCLR_ORERC |
                                       RA8P1_SCI_CFCLR_PERC |
                                       RA8P1_SCI_CFCLR_FERC;
    icu_link(UART_RXI_SLOT, RA8P1_EVENT_SCI8_RXI);
    icu_link(UART_ERI_SLOT, RA8P1_EVENT_SCI8_ERI);
#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE
    icu_link(UART_TXI_SLOT, RA8P1_EVENT_SCI8_TXI);
#endif

    TIKU_REG32(RA8P1_SCI_CCR0(SCI)) = RA8P1_SCI_CCR0_TE | RA8P1_SCI_CCR0_RE |
                                      RA8P1_SCI_CCR0_RIE;
}

#if defined(TIKU_UART_TX_QUEUE_ENABLE) && TIKU_UART_TX_QUEUE_ENABLE
int tiku_uart_tx_reserve(size_t bytes)
{
    uint32_t pm = uart_irq_save();
    uint16_t free_space = (uint16_t)((TIKU_UART_TX_RING - 1U) - uart_tx_used());

    if (bytes == 0U || bytes > (size_t)free_space) {
        if (bytes > 0U) {
            uart_tx_drop_count++;
        }
        uart_irq_restore(pm);
        return -1;
    }
    uart_tx_saved_pm = pm;
    uart_tx_stage_head = uart_tx_head;
    uart_tx_stage_rem = bytes;
    return 0;
}

void tiku_uart_tx_put_reserved(uint8_t b)
{
    if (uart_tx_stage_rem > 0U) {
        uart_txring[uart_tx_stage_head] = b;
        uart_tx_stage_head = (uint16_t)((uart_tx_stage_head + 1U) &
                                        (TIKU_UART_TX_RING - 1U));
        uart_tx_stage_rem--;
    }
}

void tiku_uart_tx_commit(void)
{
    uint16_t used;
    uint32_t pm = uart_tx_saved_pm;

    uart_tx_head = uart_tx_stage_head;
    uart_tx_stage_rem = 0U;
    used = uart_tx_used();
    if (used > uart_tx_high_water) {
        uart_tx_high_water = used;
    }
    if (uart_tx_tail != uart_tx_head) {
        uint32_t ccr0 = TIKU_REG32(RA8P1_SCI_CCR0(SCI));
        if ((ccr0 & RA8P1_SCI_CCR0_TIE) == 0UL) {
            if (TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TDRE) {
                uart_tx_push_hw();
            }
            if (uart_tx_tail != uart_tx_head) {
                TIKU_REG32(RA8P1_SCI_CCR0(SCI)) = ccr0 | RA8P1_SCI_CCR0_TIE;
                if (TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TDRE) {
                    uart_tx_push_hw();
                    if (uart_tx_tail == uart_tx_head) {
                        TIKU_REG32(RA8P1_SCI_CCR0(SCI)) = ccr0;
                    }
                }
            }
        }
    }
    uart_irq_restore(pm);
}

void tiku_uart_tx_flush(void)
{
    uint32_t ipsr;
    uint32_t pm;

    __asm__ volatile ("mrs %0, ipsr" : "=r"(ipsr));
    __asm__ volatile ("mrs %0, primask" : "=r"(pm));
    if (ipsr != 0UL || (pm & 1UL) != 0UL) {
        TIKU_REG32(RA8P1_SCI_CCR0(SCI)) &= ~RA8P1_SCI_CCR0_TIE;
        while (uart_tx_tail != uart_tx_head) {
            while ((TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TDRE) == 0UL) { }
            uart_tx_push_hw();
        }
    } else {
        while (uart_tx_tail != uart_tx_head) { }
    }
    while ((TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TEND) == 0UL) { }
}

uint32_t tiku_uart_tx_drops(void)
{
    return uart_tx_drop_count;
}

uint16_t tiku_uart_tx_hwm(void)
{
    return uart_tx_high_water;
}

void tiku_uart_putc(char c)
{
    uint32_t ipsr;
    uint32_t pm;

    __asm__ volatile ("mrs %0, ipsr" : "=r"(ipsr));
    __asm__ volatile ("mrs %0, primask" : "=r"(pm));
    if (ipsr != 0UL || (pm & 1UL) != 0UL) {
        tiku_uart_tx_flush();
        while ((TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TDRE) == 0UL) { }
        TIKU_REG32(RA8P1_SCI_TDR(SCI)) = (uint32_t)(uint8_t)c;
        TIKU_REG32(RA8P1_SCI_CFCLR(SCI)) = RA8P1_SCI_CFCLR_TDREC;
        return;
    }
    for (;;) {
        uint32_t saved = uart_irq_save();
        if (uart_tx_used() < (uint16_t)(TIKU_UART_TX_RING - 1U)) {
            uart_tx_saved_pm = saved;
            uart_tx_stage_head = uart_tx_head;
            uart_tx_stage_rem = 1U;
            tiku_uart_tx_put_reserved((uint8_t)c);
            tiku_uart_tx_commit();
            return;
        }
        uart_irq_restore(saved);
    }
}
#else
void tiku_uart_putc(char c)
{
    while ((TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_TDRE) == 0UL) { }
    TIKU_REG32(RA8P1_SCI_TDR(SCI)) = (uint32_t)(uint8_t)c;
}
#endif

void tiku_uart_puts(const char *s)
{
    if (s == 0) { return; }
    while (*s != '\0') {
        if (*s == '\n') { tiku_uart_putc('\r'); }
        tiku_uart_putc(*s++);
    }
}

uint8_t tiku_uart_rx_ready(void)
{
    /* An overrun latches ORER and stops reception until it is cleared; the
     * poll clears it as well as the error interrupt. */
    if (TIKU_REG32(RA8P1_SCI_CSR(SCI)) & RA8P1_SCI_CSR_ORER) {
        uart_overruns++;
        TIKU_REG32(RA8P1_SCI_CFCLR(SCI)) = RA8P1_SCI_CFCLR_ORERC;
    }
    return (uart_rx_head != uart_rx_tail) ? 1U : 0U;
}

int tiku_uart_getc(void)
{
    uint8_t b;

    if (uart_rx_head == uart_rx_tail) { return -1; }
    b = uart_rxring[uart_rx_tail];
    uart_rx_tail = (uint16_t)((uart_rx_tail + 1U) % TIKU_UART_RX_RING);
    return (int)b;
}

uint16_t tiku_uart_overrun_count(void)
{
    return uart_overruns;
}

void tiku_uart_overrun_reset(void)
{
    uart_overruns = 0U;
}

/** @brief Emit an unsigned value in the given base, padded to @p width. */
static void uart_num(unsigned long v, unsigned base, int upper,
                     unsigned width, char pad)
{
    char buf[24];
    int n = 0;

    if (v == 0UL) { buf[n++] = '0'; }
    while (v != 0UL && n < (int)sizeof buf) {
        unsigned d = (unsigned)(v % base);
        buf[n++] = (char)(d < 10U ? ('0' + d)
                                  : ((upper ? 'A' : 'a') + (d - 10U)));
        v /= base;
    }
    while (width > (unsigned)n) { tiku_uart_putc(pad); width--; }
    while (n-- > 0) { tiku_uart_putc(buf[n]); }
}

void tiku_uart_printf(const char *fmt, ...)
{
    va_list ap;

    if (fmt == 0) { return; }
    va_start(ap, fmt);
    while (*fmt != '\0') {
        if (*fmt != '%') {
            if (*fmt == '\n') { tiku_uart_putc('\r'); }
            tiku_uart_putc(*fmt++);
            continue;
        }
        fmt++;
        /* The zero flag and width precede the conversion.  An unknown
         * conversion, such as %X, prints as written and consumes no
         * argument, so every argument after it is read one place early. */
        unsigned width = 0U;
        char     pad   = ' ';
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') {
            width = (width * 10U) + (unsigned)(*fmt - '0');
            fmt++;
        }
        int is_long = 0;
        while (*fmt == 'l') { is_long = 1; fmt++; }
        switch (*fmt) {
        case 's': tiku_uart_puts(va_arg(ap, const char *)); break;
        case 'c': tiku_uart_putc((char)va_arg(ap, int)); break;
        case 'u':
            uart_num(is_long ? va_arg(ap, unsigned long)
                             : (unsigned long)va_arg(ap, unsigned int), 10U, 0,
                     width, pad);
            break;
        case 'd': {
            long v = is_long ? va_arg(ap, long) : (long)va_arg(ap, int);
            if (v < 0) { tiku_uart_putc('-'); v = -v; width -= (width != 0U); }
            uart_num((unsigned long)v, 10U, 0, width, pad);
            break;
        }
        case 'x':
            uart_num(is_long ? va_arg(ap, unsigned long)
                             : (unsigned long)va_arg(ap, unsigned int), 16U, 0,
                     width, pad);
            break;
        case '%': tiku_uart_putc('%'); break;
        default:  tiku_uart_putc('%'); tiku_uart_putc(*fmt); break;
        }
        if (*fmt != '\0') { fmt++; }
    }
    va_end(ap);
}
