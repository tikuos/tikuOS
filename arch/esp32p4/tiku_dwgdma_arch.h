/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_dwgdma_arch.h - P4 DW-GDMA: memory-to-memory copies on the AXI DMA
 * that serves the MIPI DSI/CSI bridges and the ISP, from its first
 * channel; channels 2 and 3 move blocks between memory and the bridge FIFO
 * under a hardware handshake for the ISP.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ESP32P4_DWGDMA_ARCH_H_
#define TIKU_ESP32P4_DWGDMA_ARCH_H_
#include <stdint.h>
#include <stddef.h>

#define TIKU_P4_DWGDMA_OK           0
#define TIKU_P4_DWGDMA_ERR_PARAM   (-1)   /**< null, empty, overlapping,
                                           *   unreachable or over-long */
#define TIKU_P4_DWGDMA_ERR_BUSY    (-2)   /**< a copy is in flight */
#define TIKU_P4_DWGDMA_ERR_FAULT   (-3)   /**< the engine reported an error */
#define TIKU_P4_DWGDMA_ERR_TIMEOUT (-4)   /**< it did not finish in time */

/** @brief The most bytes one copy moves: the 22-bit block count of
 *         4-byte beats. */
#define TIKU_P4_DWGDMA_MAX_BYTES   (4u << 22)

/** @brief Completion callback of an asynchronous copy, run from the
 *         interrupt with TIKU_P4_DWGDMA_OK or a negative error. */
typedef void (*tiku_p4_dwgdma_done_t)(void *ctx, int rc);

/** @brief 1 when [@p base, @p base + @p n) lies in HP SRAM or PSRAM. */
int tiku_p4_dwgdma_reachable(const void *base, uint32_t n);
/** @brief Copy @p bytes from @p src to @p dst (no overlap), the beat width
 *         from their alignment, and wait: TIKU_P4_DWGDMA_OK or an error. */
int tiku_p4_dwgdma_copy(void *dst, const void *src, uint32_t bytes);
/** @brief The same copy started and left to the engine: @p done runs
 *         from the completion interrupt; until then the core leaves both
 *         buffers alone. */
int tiku_p4_dwgdma_copy_async(void *dst, const void *src, uint32_t bytes,
                              tiku_p4_dwgdma_done_t done, void *ctx);
/** @brief Copies completed and failed since boot. */
void tiku_p4_dwgdma_stats(uint32_t *done, uint32_t *failed);

/** @brief The CSI bridge's FIFO as the engine addresses it, through
 *         master port 0; every other address is memory on port 1. */
#define TIKU_P4_DWGDMA_BRIDGE_MEM   0x50104000u
#define TIKU_P4_DWGDMA_BRIDGE_PTR   ((void *)(uintptr_t)TIKU_P4_DWGDMA_BRIDGE_MEM)
/** @brief Hardware-handshake peripherals (CFG1 src_per / dst_per). */
#define TIKU_P4_DWGDMA_DSI_FIFO     0x50105000u
#define TIKU_P4_DWGDMA_FLOW_M2P_DMA 1u
#define TIKU_P4_DWGDMA_PERIPH_DSI   0u
#define TIKU_P4_DWGDMA_PERIPH_CSI   1u
#define TIKU_P4_DWGDMA_PERIPH_ISP   2u
/** @brief Transfer flows (CFG1 tt_fc): memory to a peripheral that
 *         controls the flow, a peripheral that controls the flow to
 *         memory. */
#define TIKU_P4_DWGDMA_FLOW_M2P_DST 6u
#define TIKU_P4_DWGDMA_FLOW_P2M_SRC 4u
/** @brief Channel status bits: block ended, transfer ended, invalid LLI, errors. */
#define TIKU_P4_DWGDMA_ST_BLOCK_DONE  (1u << 0)
#define TIKU_P4_DWGDMA_ST_DONE        (1u << 1)
#define TIKU_P4_DWGDMA_ST_LLI_INVALID (1u << 13)
#define TIKU_P4_DWGDMA_ST_ERRORS      0x3FE0u

/** @brief Linked-list descriptor markers in ctl1. */
#define TIKU_P4_DWGDMA_LLI_IOC   (1u << 26)
#define TIKU_P4_DWGDMA_LLI_LAST  (1u << 30)
#define TIKU_P4_DWGDMA_LLI_VALID (1u << 31)

/** @brief Hardware linked-list item (64 bytes, 64-byte aligned in memory). */
struct tiku_p4_dwgdma_lli {
    uint32_t sar0;              /**< source address low 32 bits */
    uint32_t sar1;              /**< source address high 32 bits */
    uint32_t dar0;              /**< destination address low 32 bits */
    uint32_t dar1;              /**< destination address high 32 bits */
    uint32_t block_ts0;         /**< beats minus one */
    uint32_t reserved0;
    uint32_t llp0;              /**< next descriptor address and master port */
    uint32_t llp1;              /**< next descriptor high 32 bits */
    uint32_t ctl0;              /**< control low word */
    uint32_t ctl1;              /**< control high word and block markers */
    uint32_t sstat;             /**< source peripheral status writeback */
    uint32_t dstat;             /**< destination peripheral status writeback */
    uint32_t status0;           /**< completed beats written back */
    uint32_t status1;           /**< remaining FIFO bytes written back */
    uint32_t reserved1;
    uint32_t reserved2;
};

/** @brief One contiguous block transfer on channel 2 or 3, in 64-bit
 *         beats, between memory and a bridge FIFO. */
struct tiku_p4_dwgdma_block {
    const void *src;            /**< memory, or TIKU_P4_DWGDMA_BRIDGE_PTR */
    void *dst;                  /**< memory, or TIKU_P4_DWGDMA_BRIDGE_PTR */
    uint32_t beats;             /**< 64-bit beats, 1 .. 2^22 */
    uint8_t src_fixed;          /**< 1: the source address stays (a FIFO) */
    uint8_t dst_fixed;          /**< 1: the destination address stays */
    uint8_t src_msize;          /**< burst size codes 0..9 = 1..1024 beats */
    uint8_t dst_msize;
    uint8_t flow;               /**< TIKU_P4_DWGDMA_FLOW_* */
    uint8_t src_periph;         /**< TIKU_P4_DWGDMA_PERIPH_* when the
                                 *   source handshakes */
    uint8_t dst_periph;
    uint8_t src_sw_handshake;   /**< 1: the source side needs no request */
    uint8_t src_outstanding;    /**< requests in flight, 1..16 */
    uint8_t dst_outstanding;
    uint8_t axi_len;            /**< AXI burst length on both sides, 0 off */
    uint32_t src_status_addr;   /**< the source peripheral's status word,
                                 *   0 none */
};

/** @brief Called from the controller's interrupt when channel @p ch ends
 *         or fails, with its status bits. */
typedef void (*tiku_p4_dwgdma_chan_cb_t)(unsigned ch, uint32_t status,
                                         void *ctx);

/** @brief Program and start channel @p ch (2 or 3) for @p block; with
 *         @p cb the end is signalled from the interrupt, without it the
 *         caller polls tiku_p4_dwgdma_chan_status(). */
int tiku_p4_dwgdma_chan_start(unsigned ch, const struct tiku_p4_dwgdma_block *block,
                              tiku_p4_dwgdma_chan_cb_t cb, void *ctx);
/** @brief Channel @p ch's status bits (TIKU_P4_DWGDMA_ST_*). */
uint32_t tiku_p4_dwgdma_chan_status(unsigned ch);
/** @brief Abort channel @p ch if it still runs and clear its status. */
void tiku_p4_dwgdma_chan_stop(unsigned ch);
/** @brief Return one when the hardware has disabled channel 2 or 3. */
int tiku_p4_dwgdma_chan_idle(unsigned ch);
/** @brief Fill @p lli from @p block, linked to @p next (NULL for none),
 *         with @p markers (TIKU_P4_DWGDMA_LLI_*). */
int tiku_p4_dwgdma_lli_fill(struct tiku_p4_dwgdma_lli *lli,
                            const struct tiku_p4_dwgdma_block *block,
                            const struct tiku_p4_dwgdma_lli *next,
                            uint32_t markers);
/** @brief Start channel @p ch (2 or 3) in continuous linked-list mode at
 *         @p head; @p cb stays armed across blocks until stopped or faulted. */
int tiku_p4_dwgdma_chan_start_lli(unsigned ch,
                                  const struct tiku_p4_dwgdma_block *block,
                                  const struct tiku_p4_dwgdma_lli *head,
                                  tiku_p4_dwgdma_chan_cb_t cb, void *ctx);
/** @brief Read the current source address register of channel @p ch (2 or 3). */
uint32_t tiku_p4_dwgdma_chan_sar(unsigned ch);
/** @brief Read the 64-byte-aligned next-LLI address of channel @p ch (2 or 3). */
uint32_t tiku_p4_dwgdma_chan_llp(unsigned ch);
/** @brief Request channel @p ch (2 or 3) to re-read an invalidated LLI. */
void tiku_p4_dwgdma_chan_resume(unsigned ch);
#endif
