/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_i2s_bus_arch.c - P4 I2S0 clocks for a board codec, and playback over
 * AHB DMA channel 0.  Registers follow ESP-IDF i2s_reg.h, i2s_ll.h,
 * hp_sys_clkrst_reg.h, lp_clkrst_reg.h, ahb_dma_reg.h and gpio_sig_map.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stddef.h>
#include <string.h>
#include <tiku.h>
#include <hal/tiku_cpu.h>
#include <interfaces/gpio/tiku_gpio_owner.h>
#include <kernel/memory/tiku_mem.h>
#include "tiku_i2s_bus_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_dma_arch.h"
#include "tiku_esp32p4_regs.h"
#include "tiku_irq_arch.h"

/* I2S0's transmitter.  It is the clock master of both directions; the
 * receiver (tiku_pdm_arch.c) follows it through SIG_LOOPBACK. */
#define I2S_BASE        0x500C6000u
#define I2S_TX_CONF     (I2S_BASE + 0x24u)
#define I2S_TX_CONF1    (I2S_BASE + 0x2Cu)
#define I2S_TX_TDM_CTRL (I2S_BASE + 0x54u)
#define TX_RESET        (1u << 0)
#define TX_FIFO_RESET   (1u << 1)
#define TX_START        (1u << 2)
#define TX_CHAN_EQUAL   (1u << 5)
#define TX_MONO         (1u << 6)
#define TX_UPDATE       (1u << 8)
#define TX_PCM_BYPASS   (1u << 12)
#define TX_MSB_SHIFT    (1u << 13)
#define TX_BCK_NO_DELAY (1u << 14)
#define TX_LEFT_ALIGN   (1u << 15)
#define TX_TDM_EN       (1u << 19)
#define TX_BCK_DIV(n)   (((n) - 1u) << 21)          /* [26:21] */
#define SIG_LOOPBACK    (1u << 30)
/* Philips format, BCLK = MCLK / 8, the one DMA sample in both slots. */
#define TX_CONF_CODEC   (TX_CHAN_EQUAL | TX_MONO | TX_PCM_BYPASS | \
                         TX_MSB_SHIFT | TX_BCK_NO_DELAY | TX_LEFT_ALIGN | \
                         TX_TDM_EN | TX_BCK_DIV(8u) | SIG_LOOPBACK)
/* ws_width [8:0], bits_mod [18:14], half_sample [26:19], chan [31:27]: 16. */
#define TX_CONF1_16BIT  (15u | (15u << 14) | (15u << 19) | (15u << 27))
#define TX_TWO_SLOTS    ((1u << 16) | 1u)           /* DMA fills the left */

/* HP_SYS_CLKRST: I2S0's bus clock and reset, and the transmit clock tree. */
#define CLK_SOC2        0x500E601Cu                  /* SOC_CLK_CTRL2 */
#define CLK_SOC2_I2S0   (1u << 14)
#define RST_EN2         0x500E60C8u                  /* HP_RST_EN2 */
#define RST_EN2_I2S0    (1u << 4)
#define CLK_TX          0x500E604Cu                  /* PERI_CLK_CTRL13 */
#define CLK_TX_EN       (1u << 10)
#define CLK_TX_FIELDS   0x3FFFFC00u                  /* EN, SRC, N, X */
#define CLK_TX_N(n)     ((n) << 13)
#define CLK_TX_X(x)     ((x) << 21)
#define CLK_MST         0x500E6050u                  /* PERI_CLK_CTRL14 */
#define CLK_MST_YZ      0x0007FFFFu                  /* Y, Z, YN1 */
#define CLK_MST_Z(z)    ((z) << 9)
#define CLK_MST_YN1     (1u << 18)
#define CLK_MST_TX      (1u << 19)                   /* MCLK from TX */
#define LP_HP_CLK       0x50111040u                  /* LP_CLKRST_HP_CLK_CTRL */
#define LP_HP_I2S0_MCLK (1u << 12)
#define XTAL_HZ         40000000u
#define FRAC_MAX        511u

/* Pads and the GPIO matrix (io_mux_reg.h, gpio_reg.h, gpio_sig_map.h). */
#define IO_MUX(n)       (0x500E1004u + 4u * (n))
#define PIN_CONFIG(n)   (0x500E0074u + 4u * (n))
#define PIN_ROUTE(n)    (0x500E0558u + 4u * (n))
#define PIN_ENABLE(n)   ((n) < 32u ? 0x500E0020u : 0x500E002Cu)
#define PIN_ENABLE_SET(n) ((n) < 32u ? 0x500E0024u : 0x500E0030u)
#define PIN_ENABLE_CLR(n) ((n) < 32u ? 0x500E0028u : 0x500E0034u)
#define PIN_OUT_SET(n)  ((n) < 32u ? 0x500E0008u : 0x500E0014u)
#define PIN_OUT_CLR(n)  ((n) < 32u ? 0x500E000Cu : 0x500E0018u)
#define PIN_BIT(n)      (1u << ((n) & 31u))
#define MUX_SEL_MSK     (7u << 12)
#define MUX_SEL_GPIO    (1u << 12)
#define MUX_PULLS       (3u << 7)
#define SIG_BCLK_OUT    25u                          /* I2S0_O_BCK */
#define SIG_MCLK_OUT    26u
#define SIG_WS_OUT      27u                          /* I2S0_O_WS */
#define SIG_SD_OUT      28u                          /* I2S0_O_SD */
#define SIG_GPIO_OUT    256u                         /* the output register */

/* AHB DMA channel 0, feeding peripheral 3 (I2S0). */
#define DMA_BASE        0x50085000u
#define DMA_OUT_ST      (DMA_BASE + 0x34u)
#define DMA_OUT_ENA     (DMA_BASE + 0x38u)
#define DMA_OUT_CLR     (DMA_BASE + 0x3Cu)
#define DMA_OUT_CONF0   (DMA_BASE + 0xD0u)
#define DMA_OUT_CONF1   (DMA_BASE + 0xD4u)
#define DMA_OUT_LINK    (DMA_BASE + 0xE0u)
#define DMA_OUT_EOF_DES (DMA_BASE + 0xE8u)           /* last one sent */
#define DMA_OUT_PERI    (DMA_BASE + 0x100u)
#define DMA_OUT_ADDR    (DMA_BASE + 0x3B8u)
#define OUT_RST         (1u << 0)
#define OUT_EOF_MODE    (1u << 3)                    /* EOF once popped */
#define OUT_DSCR_BURST  (1u << 4)
#define OUT_DATA_BURST  (1u << 5)
#define CHECK_OWNER     (1u << 12)
#define OUT_STOP        (1u << 0)
#define OUT_START       (1u << 1)
#define OUT_EOF         (1u << 1)
#define OUT_DSCR_ERR    (1u << 2)
#define OUT_ALL         0x7Fu
#define PERI_I2S0       3u
#define DMA_IRQ_LINE    14u
#define DMA_IRQ_SOURCE  59u                          /* AHB_PDMA_OUT_CH0 */
#define DESC_OWNER      (1u << 31)
#define DESC_EOF        (1u << 30)
#define BUFS            TIKU_P4_I2S_TX_BUFS
#define SAMPLES         TIKU_P4_I2S_TX_SAMPLES
#define BUF_BYTES       (SAMPLES * 2u)

/** @brief An out-link descriptor on its own cache line. */
typedef struct {
    uint32_t dw0;               /* size [11:0], length [23:12], EOF, owner */
    uint32_t buf;               /* the buffer's address */
    uint32_t next;              /* the following descriptor's */
    uint32_t pad[13];
} dma_desc_t;
_Static_assert(sizeof(dma_desc_t) == 64u, "a descriptor fills a cache line");
_Static_assert(BUF_BYTES % 64u == 0u, "a buffer ends on a cache line");

/* The bus plays this one-descriptor loop of silence without playback: the
 * transmitter's FIFO stays fed while the receiver uses its clocks. */
static dma_desc_t idle_desc __attribute__((aligned(64)));
static uint8_t idle_buf[64] __attribute__((aligned(64)));

/* The playback ring, in the SRAM tier's high span while playback runs. */
#define RING_BYTES      (BUFS * sizeof(dma_desc_t) + BUFS * BUF_BYTES)
#define RING_ARENA_ID   72u
static tiku_arena_t ring_arena;
static dma_desc_t *ring;
static uint8_t (*bufs)[BUF_BYTES];
static uint32_t at;                             /* the next buffer to fill */
static tiku_p4_i2s_source_t playing;
static uint8_t dma_ready;

static uint32_t bus_rate;
static unsigned shares;

/** @brief A pad's settings before the bus took it. */
typedef struct { uint32_t mux, route, config, enabled; } pad_state_t;
static const struct { uint8_t pin, signal; } clock_pads[] = {
    {TIKU_BOARD_I2S_MCLK_PIN, SIG_MCLK_OUT},
    {TIKU_BOARD_I2S_BCLK_PIN, SIG_BCLK_OUT},
    {TIKU_BOARD_I2S_WS_PIN, SIG_WS_OUT},
};
#define CLOCK_PADS (sizeof clock_pads / sizeof clock_pads[0])
static pad_state_t clock_saved[CLOCK_PADS], data_saved, amplifier_saved;

/** @brief Set @p bits of register @p reg to their values in @p value. */
static void put_bits(uint32_t reg, uint32_t bits, uint32_t value)
{
    TIKU_P4_REG_WRITE(reg, (TIKU_P4_REG_READ(reg) & ~bits) | (value & bits));
}

/** @brief Whether the board reserves @p pin under @p label. */
TIKU_P4_XIP_TEXT
static int pad_is(unsigned pin, const char *label)
{
    const char *owner = tiku_gpio_owner((uint8_t)(pin / 8u + 1u),
                                        (uint8_t)(pin % 8u));
    return owner != NULL && strcmp(owner, label) == 0;
}

/** @brief Drive @p signal out of @p pin, its settings kept in @p was. */
TIKU_P4_XIP_TEXT
static void pad_take(unsigned pin, unsigned signal, pad_state_t *was)
{
    was->mux = TIKU_P4_REG_READ(IO_MUX(pin));
    was->route = TIKU_P4_REG_READ(PIN_ROUTE(pin));
    was->config = TIKU_P4_REG_READ(PIN_CONFIG(pin));
    was->enabled = TIKU_P4_REG_READ(PIN_ENABLE(pin)) & PIN_BIT(pin);
    TIKU_P4_REG_WRITE(IO_MUX(pin), (was->mux & ~(MUX_SEL_MSK | MUX_PULLS)) |
                                       MUX_SEL_GPIO);
    TIKU_P4_REG_WRITE(PIN_CONFIG(pin), 0u);
    TIKU_P4_REG_WRITE(PIN_ROUTE(pin), signal);
    TIKU_P4_REG_WRITE(PIN_ENABLE_SET(pin), PIN_BIT(pin));
}

/** @brief Give @p pin the settings in @p was. */
TIKU_P4_XIP_TEXT
static void pad_give(unsigned pin, const pad_state_t *was)
{
    TIKU_P4_REG_WRITE(PIN_ROUTE(pin), was->route);
    TIKU_P4_REG_WRITE(PIN_CONFIG(pin), was->config);
    TIKU_P4_REG_WRITE(IO_MUX(pin), was->mux);
    TIKU_P4_REG_WRITE(was->enabled ? PIN_ENABLE_SET(pin) : PIN_ENABLE_CLR(pin),
                      PIN_BIT(pin));
}

/** @brief The transmit clock at 256 * @p rate_hz from the crystal, MCLK from
 *         it: a divider of n + b/a with the closest a up to FRAC_MAX. */
TIKU_P4_XIP_TEXT
static void set_clock(uint32_t rate_hz)
{
    uint32_t mclk = rate_hz * 256u, n = XTAL_HZ / mclk, rem = XTAL_HZ % mclk;
    uint32_t a, b, best_a = 1u, best_b = 0u, x = 0u, y = 0u, z = 0u, yn1 = 0u;
    uint64_t best = ~0ull;

    for (a = 1u; a <= FRAC_MAX && best != 0u; a++) {
        uint64_t want = (uint64_t)rem * a, have, err;

        b = (uint32_t)((want + mclk / 2u) / mclk);
        have = (uint64_t)b * mclk;
        /* In units of mclk / a, brought to one scale. */
        err = (want > have ? want - have : have - want) * FRAC_MAX / a;
        if (err < best) {
            best = err;
            best_a = a;
            best_b = b;
        }
    }
    if (best_b == best_a) {
        n++;
        best_b = 0u;
    }
    if (best_b != 0u) {
        yn1 = 2u * best_b > best_a;
        z = yn1 ? best_a - best_b : best_b;
        x = best_a / z - 1u;
        y = best_a % z;
    }
    put_bits(CLK_MST, CLK_MST_YZ | CLK_MST_TX,
             y | CLK_MST_Z(z) | (yn1 ? CLK_MST_YN1 : 0u) | CLK_MST_TX);
    put_bits(CLK_TX, CLK_TX_FIELDS, CLK_TX_EN | CLK_TX_N(n) | CLK_TX_X(x));
}

/** @brief Restart the DMA channel at @p desc.  The transmitter keeps its
 *         clocks and what its FIFO holds. */
static void link_to(const dma_desc_t *desc)
{
    put_bits(DMA_OUT_LINK, OUT_STOP, OUT_STOP);
    put_bits(DMA_OUT_CONF0, OUT_RST, OUT_RST);
    put_bits(DMA_OUT_CONF0, OUT_RST, 0u);
    TIKU_P4_REG_WRITE(DMA_OUT_CONF0, OUT_EOF_MODE | OUT_DSCR_BURST |
                                         OUT_DATA_BURST);
    put_bits(DMA_OUT_CONF1, CHECK_OWNER, 0u);
    TIKU_P4_REG_WRITE(DMA_OUT_PERI, PERI_I2S0);
    TIKU_P4_REG_WRITE(DMA_OUT_CLR, OUT_ALL);
    TIKU_P4_REG_WRITE(DMA_OUT_ADDR, (uint32_t)(uintptr_t)desc);
    put_bits(DMA_OUT_LINK, OUT_START, OUT_START);
}

/** @brief DMA interrupt: refill every buffer sent since the last one, or end
 *         playback on a descriptor error. */
static void dma_isr(void)
{
    uint32_t st = TIKU_P4_REG_READ(DMA_OUT_ST), last;

    TIKU_P4_REG_WRITE(DMA_OUT_CLR, st);
    if (playing == NULL) {
        return;
    }
    if (st & OUT_DSCR_ERR) {
        TIKU_P4_REG_WRITE(DMA_OUT_ENA, 0u);
        link_to(&idle_desc);
        playing(NULL, 0u, 1);
        return;
    }
    last = (TIKU_P4_REG_READ(DMA_OUT_EOF_DES) - (uint32_t)(uintptr_t)ring) /
           sizeof(dma_desc_t);
    /* The last buffer sent may be one the previous interrupt refilled. */
    if (!(st & OUT_EOF) || last >= BUFS || (last + 1u) % BUFS == at) {
        return;
    }
    for (;;) {
        uint32_t filled = at;

        playing((int16_t *)bufs[filled], SAMPLES, 0);
        tiku_cpu_dcache_clean(bufs[filled], BUF_BYTES);
        at = (filled + 1u) % BUFS;
        if (filled == last) {
            return;
        }
    }
}

TIKU_P4_XIP_TEXT
int tiku_p4_i2s_bus_open(uint32_t rate_hz)
{
    uint32_t state;
    unsigned i;

    if (rate_hz < TIKU_P4_I2S_RATE_MIN || rate_hz > TIKU_P4_I2S_RATE_MAX) {
        return TIKU_P4_I2S_ERR_PARAM;
    }
    if (shares != 0u) {
        if (rate_hz != bus_rate) {
            return TIKU_P4_I2S_ERR_BUSY;
        }
        shares++;
        return TIKU_P4_I2S_OK;
    }
    for (i = 0u; i < CLOCK_PADS; i++) {
        if (!pad_is(clock_pads[i].pin, TIKU_GPIO_OWNER_MICROPHONE)) {
            return TIKU_P4_I2S_ERR_BUSY;
        }
    }
    idle_desc.dw0 = sizeof idle_buf | (sizeof idle_buf << 12) | DESC_OWNER;
    idle_desc.buf = (uint32_t)(uintptr_t)idle_buf;
    idle_desc.next = (uint32_t)(uintptr_t)&idle_desc;
    tiku_cpu_dcache_clean(&idle_desc, sizeof idle_desc);
    tiku_cpu_dcache_clean(idle_buf, sizeof idle_buf);
    state = TIKU_P4_IRQ_SAVE();
    tiku_p4_ahb_dma_power();
    put_bits(CLK_SOC2, CLK_SOC2_I2S0, CLK_SOC2_I2S0);
    put_bits(LP_HP_CLK, LP_HP_I2S0_MCLK, LP_HP_I2S0_MCLK);
    put_bits(RST_EN2, RST_EN2_I2S0, RST_EN2_I2S0);
    put_bits(RST_EN2, RST_EN2_I2S0, 0u);
    set_clock(rate_hz);
    TIKU_P4_REG_WRITE(I2S_TX_CONF, TX_CONF_CODEC | TX_RESET);
    TIKU_P4_REG_WRITE(I2S_TX_CONF, TX_CONF_CODEC);
    TIKU_P4_REG_WRITE(I2S_TX_CONF1, TX_CONF1_16BIT);
    TIKU_P4_REG_WRITE(I2S_TX_TDM_CTRL, TX_TWO_SLOTS);
    put_bits(I2S_TX_CONF, TX_FIFO_RESET, TX_FIFO_RESET);
    put_bits(I2S_TX_CONF, TX_FIFO_RESET, 0u);
    TIKU_P4_REG_WRITE(DMA_OUT_ENA, 0u);
    link_to(&idle_desc);
    put_bits(I2S_TX_CONF, TX_UPDATE, TX_UPDATE);
    while (TIKU_P4_REG_READ(I2S_TX_CONF) & TX_UPDATE) {
    }
    for (i = 0u; i < CLOCK_PADS; i++) {
        pad_take(clock_pads[i].pin, clock_pads[i].signal, &clock_saved[i]);
    }
    put_bits(I2S_TX_CONF, TX_START, TX_START);
    bus_rate = rate_hz;
    shares = 1u;
    TIKU_P4_IRQ_RESTORE(state);
    return TIKU_P4_I2S_OK;
}

TIKU_P4_XIP_TEXT
void tiku_p4_i2s_bus_close(void)
{
    uint32_t state;
    unsigned i;

    if (shares == 0u || --shares != 0u) {
        return;
    }
    state = TIKU_P4_IRQ_SAVE();
    put_bits(I2S_TX_CONF, TX_START, 0u);
    put_bits(DMA_OUT_LINK, OUT_STOP, OUT_STOP);
    put_bits(DMA_OUT_CONF0, OUT_RST, OUT_RST);
    put_bits(DMA_OUT_CONF0, OUT_RST, 0u);
    put_bits(I2S_TX_CONF, TX_RESET, TX_RESET);
    put_bits(I2S_TX_CONF, TX_RESET, 0u);
    put_bits(CLK_TX, CLK_TX_EN, 0u);
    put_bits(LP_HP_CLK, LP_HP_I2S0_MCLK, 0u);
    put_bits(CLK_SOC2, CLK_SOC2_I2S0, 0u);
    for (i = 0u; i < CLOCK_PADS; i++) {
        pad_give(clock_pads[i].pin, &clock_saved[i]);
    }
    bus_rate = 0u;
    TIKU_P4_IRQ_RESTORE(state);
}

TIKU_P4_XIP_TEXT
uint32_t tiku_p4_i2s_bus_rate(void)
{
    return bus_rate;
}

/** @brief The ring from a high-SRAM span, on cache lines. */
TIKU_P4_XIP_TEXT
static int allocate_ring(void)
{
    const uint8_t *base;
    tiku_mem_stats_t space;

    if (tiku_tier_init() != TIKU_MEM_OK) {
        return TIKU_P4_I2S_ERR_NOMEM;
    }
    for (unsigned i = 0u; i < 256u; i++) {
        uintptr_t address;

        if (tiku_tier_span_stats(TIKU_MEM_SRAM, (uint8_t)i, &base, &space) !=
            TIKU_MEM_OK) {
            break;
        }
        address = (uintptr_t)base;
        if (address < 0x4ff40000u || address >= 0x4ffa0000u ||
            space.total_bytes > 0x4ffa0000u - address) {
            continue;
        }
        if (tiku_tier_arena_create_span(&ring_arena, TIKU_MEM_SRAM, (uint8_t)i,
                                        RING_BYTES, 64u, RING_ARENA_ID) ==
            TIKU_MEM_OK) {
            return TIKU_P4_I2S_OK;
        }
    }
    return TIKU_P4_I2S_ERR_NOMEM;
}

TIKU_P4_XIP_TEXT
int tiku_p4_i2s_tx_start(uint32_t rate_hz, tiku_p4_i2s_source_t source)
{
    uint32_t state;
    unsigned i;
    int rc;

    if (source == NULL) {
        return TIKU_P4_I2S_ERR_PARAM;
    }
    if (ring != NULL) {
        return TIKU_P4_I2S_ERR_STATE;
    }
    if (!pad_is(TIKU_BOARD_I2S_DOUT_PIN, TIKU_GPIO_OWNER_SPEAKER) ||
        !pad_is(TIKU_BOARD_AMPLIFIER_PIN, TIKU_GPIO_OWNER_SPEAKER)) {
        return TIKU_P4_I2S_ERR_BUSY;
    }
    rc = tiku_p4_i2s_bus_open(rate_hz);
    if (rc != TIKU_P4_I2S_OK) {
        return rc;
    }
    if (!dma_ready) {
        dma_ready = tiku_p4_irq_attach(DMA_IRQ_LINE, DMA_IRQ_SOURCE, 1u,
                                       dma_isr) == 0 &&
                    tiku_p4_irq_enable(DMA_IRQ_LINE, 1) == 0;
    }
    if (!dma_ready || allocate_ring() != TIKU_P4_I2S_OK) {
        tiku_p4_i2s_bus_close();
        return dma_ready ? TIKU_P4_I2S_ERR_NOMEM : TIKU_P4_I2S_ERR_BUSY;
    }
    ring = (dma_desc_t *)ring_arena.buf;
    bufs = (uint8_t (*)[BUF_BYTES])(ring_arena.buf + BUFS * sizeof *ring);
    memset(bufs, 0, BUFS * BUF_BYTES);
    for (i = 0u; i < BUFS; i++) {
        ring[i].dw0 = BUF_BYTES | (BUF_BYTES << 12) | DESC_EOF | DESC_OWNER;
        ring[i].buf = (uint32_t)(uintptr_t)bufs[i];
        ring[i].next = (uint32_t)(uintptr_t)&ring[(i + 1u) % BUFS];
    }
    tiku_cpu_dcache_clean(ring, RING_BYTES);
    state = TIKU_P4_IRQ_SAVE();
    TIKU_P4_REG_WRITE(PIN_OUT_CLR(TIKU_BOARD_AMPLIFIER_PIN),
                      PIN_BIT(TIKU_BOARD_AMPLIFIER_PIN));
    pad_take(TIKU_BOARD_AMPLIFIER_PIN, SIG_GPIO_OUT, &amplifier_saved);
    pad_take(TIKU_BOARD_I2S_DOUT_PIN, SIG_SD_OUT, &data_saved);
    at = 0u;
    playing = source;
    link_to(ring);
    TIKU_P4_REG_WRITE(DMA_OUT_ENA, OUT_EOF | OUT_DSCR_ERR);
    TIKU_P4_IRQ_RESTORE(state);
    return TIKU_P4_I2S_OK;
}

TIKU_P4_XIP_TEXT
void tiku_p4_i2s_amplifier(int on)
{
    if (ring != NULL) {
        TIKU_P4_REG_WRITE(on ? PIN_OUT_SET(TIKU_BOARD_AMPLIFIER_PIN)
                             : PIN_OUT_CLR(TIKU_BOARD_AMPLIFIER_PIN),
                          PIN_BIT(TIKU_BOARD_AMPLIFIER_PIN));
    }
}

TIKU_P4_XIP_TEXT
void tiku_p4_i2s_tx_stop(void)
{
    uint32_t state;

    if (ring == NULL) {
        return;
    }
    state = TIKU_P4_IRQ_SAVE();
    TIKU_P4_REG_WRITE(DMA_OUT_ENA, 0u);
    playing = NULL;
    link_to(&idle_desc);
    pad_give(TIKU_BOARD_I2S_DOUT_PIN, &data_saved);
    TIKU_P4_REG_WRITE(PIN_OUT_CLR(TIKU_BOARD_AMPLIFIER_PIN),
                      PIN_BIT(TIKU_BOARD_AMPLIFIER_PIN));
    pad_give(TIKU_BOARD_AMPLIFIER_PIN, &amplifier_saved);
    ring = NULL;
    bufs = NULL;
    TIKU_P4_IRQ_RESTORE(state);
    (void)tiku_arena_destroy(&ring_arena);
    tiku_p4_i2s_bus_close();
}
