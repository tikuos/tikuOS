/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_esp32c3_regs.h - ESP32-C3 registers and ROM entry points the port uses.
 *
 * Addresses and bit places follow the ESP32-C3 Technical Reference Manual;
 * the ROM entries are slots of the ROM's jump table.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_ESP32C3_REGS_H_
#define TIKU_ESP32C3_REGS_H_

#include <stdint.h>

/** @brief The 32-bit register at address @p a. */
#define TIKU_REG32(a)               (*(volatile uint32_t *)(uintptr_t)(a))

/*---------------------------------------------------------------------------*/
/* CSRS                                                                      */
/*---------------------------------------------------------------------------*/

/* Read, write, set bits in and clear bits in a CSR.  The CSR is encoded in
 * the instruction, so these are macros; the name is expanded first, so a CSR
 * number may be passed by its macro (ESP32C3_CSR_MPCCR). */
#define ESP32C3_STR_(x)             #x
#define ESP32C3_STR(x)              ESP32C3_STR_(x)
#define ESP32C3_CSR_READ(csr) __extension__ ({                              \
        uint32_t v_;                                                        \
        __asm__ volatile ("csrr %0, " ESP32C3_STR(csr) : "=r" (v_));        \
        v_; })
#define ESP32C3_CSR_WRITE(csr, v) \
        __asm__ volatile ("csrw " ESP32C3_STR(csr) ", %0" \
                          :: "r" ((uint32_t)(v)) : "memory")
#define ESP32C3_CSR_SET(csr, v) \
        __asm__ volatile ("csrs " ESP32C3_STR(csr) ", %0" \
                          :: "r" ((uint32_t)(v)) : "memory")
#define ESP32C3_CSR_CLEAR(csr, v) \
        __asm__ volatile ("csrc " ESP32C3_STR(csr) ", %0" \
                          :: "r" ((uint32_t)(v)) : "memory")

#define ESP32C3_MSTATUS_MIE         (1UL << 3)

/* mtvec is vectored: cause n of an interrupt enters at base + 4n, an
 * exception at the base, which is 256-byte aligned. */
#define ESP32C3_MTVEC_MODE_VECTORED 1UL

/* The core has no mcycle.  Its one performance counter counts the event
 * MPCER selects while MPCMR's enable bit is set, and stops in wfi. */
#define ESP32C3_CSR_MPCER           0x7E0
#define ESP32C3_CSR_MPCMR           0x7E1
#define ESP32C3_CSR_MPCCR           0x7E2
#define ESP32C3_MPCER_CYCLE         1UL
#define ESP32C3_MPCMR_COUNT_EN      1UL

/** @brief Core cycles counted since the start-up enabled the counter. */
#define ESP32C3_CYCLES()            ESP32C3_CSR_READ(ESP32C3_CSR_MPCCR)

/* PMP entry 0: binds machine mode only when locked, and stays locked. */
#define ESP32C3_CSR_PMPCFG0         0x3A0
#define ESP32C3_CSR_PMPADDR0        0x3B0
#define ESP32C3_PMP_LOCK_NAPOT      0x98UL      /* L | A=NAPOT, no R/W/X */

/*---------------------------------------------------------------------------*/
/* ROM ENTRY POINTS                                                          */
/*---------------------------------------------------------------------------*/

/* A core's reset cause (ESP32C3_RESET_* below), and the software reset. */
#define ESP32C3_ROM_RESET_REASON    ((uint32_t (*)(int))0x40000018UL)
#define ESP32C3_ROM_SOFTWARE_RESET  ((void (*)(void))0x40000090UL)
/* Sets the core rate the ROM's delays count with; called after every core
 * clock change. */
#define ESP32C3_ROM_SET_CPU_MHZ     ((void (*)(uint32_t))0x40000588UL)

/** @brief ROM write of bits @p msb..@p lsb of register @p reg of the analog
 *         block @p block, over the chip's internal configuration bus. */
typedef void (*esp32c3_rom_ana_write_t)(uint8_t block, uint8_t host,
                                        uint8_t reg, uint8_t msb, uint8_t lsb,
                                        uint8_t value);
#define ESP32C3_ROM_ANA_WRITE       ((esp32c3_rom_ana_write_t)0x40001960UL)
#define ESP32C3_ANA_REGULATOR       0x6DU
#define ESP32C3_ANA_RTC_LEVEL       4U
#define ESP32C3_ANA_DIG_LEVEL       6U
#define ESP32C3_ANA_BIAS            0x61U       /* register 0, bit 2: its clock */
#define ESP32C3_ANA_PLL             0x66U

/* SPI flash, through the ROM's own routines: 0 is success, 1 an error,
 * 2 a timeout.  Write and read take 4-byte aligned addresses and lengths. */
/** @brief ROM flash setup: identity, size and erase/program geometry. */
typedef int (*esp32c3_rom_flash_config_t)(uint32_t id, uint32_t size,
                                          uint32_t block, uint32_t sector,
                                          uint32_t page, uint32_t status_mask);
/** @brief ROM flash program of @p len bytes from @p src at @p addr. */
typedef int (*esp32c3_rom_flash_write_t)(uint32_t addr, const uint32_t *src,
                                         int32_t len);
/** @brief ROM flash read of @p len bytes at @p addr into @p dst. */
typedef int (*esp32c3_rom_flash_read_t)(uint32_t addr, uint32_t *dst,
                                        int32_t len);
/** @brief ROM MMU map: @p pages pages of @p page_kb KB, @p paddr at
 *         @p vaddr; @p invalid is 0 for flash. */
typedef int (*esp32c3_rom_mmu_set_t)(uint32_t invalid, uint32_t vaddr,
                                     uint32_t paddr, uint32_t page_kb,
                                     uint32_t pages, uint32_t fixed);

#define ESP32C3_ROM_FLASH_ATTACH    ((void (*)(uint32_t, int))0x40000164UL)
#define ESP32C3_ROM_FLASH_CONFIG    ((esp32c3_rom_flash_config_t)0x40000134UL)
#define ESP32C3_ROM_FLASH_UNLOCK    ((int (*)(void))0x40000140UL)
/* Erase takes a sector number. */
#define ESP32C3_ROM_FLASH_ERASE     ((int (*)(uint32_t))0x40000128UL)
#define ESP32C3_ROM_FLASH_WRITE     ((esp32c3_rom_flash_write_t)0x4000012CUL)
#define ESP32C3_ROM_FLASH_READ      ((esp32c3_rom_flash_read_t)0x40000130UL)
/* SPI1, the controller those routines use, and its read-identity command. */
#define ESP32C3_SPI1_CMD            0x60002000UL
#define ESP32C3_SPI1_READ_ID        (1UL << 28)
#define ESP32C3_SPI1_W0             0x60002058UL

/* The cache in front of the flash and the MMU that maps it.  Suspend returns
 * the state resume takes. */
#define ESP32C3_ROM_CACHE_BOOT_INIT ((void (*)(void))0x400004C8UL)
#define ESP32C3_ROM_MMU_SET         ((esp32c3_rom_mmu_set_t)0x40000564UL)
#define ESP32C3_ROM_CACHE_SUSPEND   ((uint32_t (*)(void))0x40000524UL)
#define ESP32C3_ROM_CACHE_RESUME    ((void (*)(uint32_t))0x40000528UL)
#define ESP32C3_ROM_CACHE_INVAL     ((void (*)(uint32_t, uint32_t))0x400004D4UL)
#define ESP32C3_ROM_CACHE_INVAL_ALL ((void (*)(void))0x400004D8UL)
#define ESP32C3_ICACHE_CTRL1        0x600C4004UL
#define ESP32C3_ICACHE_SHUT_BOTH    3UL         /* data bus and code bus */

/* SRAM at its data address. */
#define ESP32C3_SRAM_BASE           0x3FC80000UL
#define ESP32C3_SRAM_END            0x3FCE0000UL

/* Reset cause codes, as ESP32C3_ROM_RESET_REASON returns them. */
#define ESP32C3_RESET_POWERON       1U
#define ESP32C3_RESET_SW_SYS        3U
#define ESP32C3_RESET_DEEPSLEEP     5U
#define ESP32C3_RESET_TG0_WDT_SYS   7U
#define ESP32C3_RESET_TG1_WDT_SYS   8U
#define ESP32C3_RESET_RTC_WDT_SYS   9U
#define ESP32C3_RESET_TG0_WDT_CPU   11U
#define ESP32C3_RESET_SW_CPU        12U
#define ESP32C3_RESET_RTC_WDT_CPU   13U
#define ESP32C3_RESET_BROWNOUT      15U
#define ESP32C3_RESET_RTC_WDT_RTC   16U
#define ESP32C3_RESET_TG1_WDT_CPU   17U
#define ESP32C3_RESET_SUPER_WDT     18U
#define ESP32C3_RESET_USB_UART      21U     /* esptool through USB/UART */
#define ESP32C3_RESET_USB_JTAG      22U

/*---------------------------------------------------------------------------*/
/* USB SERIAL/JTAG -- the console, and the port the ROM loads through        */
/*---------------------------------------------------------------------------*/

#define ESP32C3_USB_BASE            0x60043000UL
#define ESP32C3_USB_EP1             (ESP32C3_USB_BASE + 0x00UL)
#define ESP32C3_USB_EP1_CONF        (ESP32C3_USB_BASE + 0x04UL)
#define ESP32C3_USB_WR_DONE         (1UL << 0)
#define ESP32C3_USB_TX_FREE         (1UL << 1)
#define ESP32C3_USB_RX_AVAIL        (1UL << 2)
#define ESP32C3_USB_INT_ENA         (ESP32C3_USB_BASE + 0x10UL)
#define ESP32C3_USB_CONF0           (ESP32C3_USB_BASE + 0x18UL)
#define ESP32C3_USB_PAD_ON          (1UL << 14)
/* The host's 1 ms frame number: it moves while a host drives the port. */
#define ESP32C3_USB_FRAM_NUM        (ESP32C3_USB_BASE + 0x24UL)
#define ESP32C3_USB_PACKET_SIZE     64U

/*---------------------------------------------------------------------------*/
/* GPIO MATRIX AND IO_MUX                                                    */
/*---------------------------------------------------------------------------*/

#define ESP32C3_GPIO_BASE           0x60004000UL
#define ESP32C3_GPIO_OUT            (ESP32C3_GPIO_BASE + 0x04UL)
#define ESP32C3_GPIO_OUT_W1TS       (ESP32C3_GPIO_BASE + 0x08UL)
#define ESP32C3_GPIO_OUT_W1TC       (ESP32C3_GPIO_BASE + 0x0CUL)
#define ESP32C3_GPIO_ENABLE         (ESP32C3_GPIO_BASE + 0x20UL)
#define ESP32C3_GPIO_ENABLE_W1TS    (ESP32C3_GPIO_BASE + 0x24UL)
#define ESP32C3_GPIO_ENABLE_W1TC    (ESP32C3_GPIO_BASE + 0x28UL)
/* The boot mode the last reset took: this bit, GPIO9 high, is a start from
 * flash.  FORCE_DOWNLOAD clears it for the reset it acts on. */
#define ESP32C3_GPIO_STRAP          (ESP32C3_GPIO_BASE + 0x38UL)
#define ESP32C3_STRAP_FLASH_BOOT    (1UL << 3)
#define ESP32C3_GPIO_IN             (ESP32C3_GPIO_BASE + 0x3CUL)
#define ESP32C3_GPIO_STATUS_W1TC    (ESP32C3_GPIO_BASE + 0x4CUL)
/* The pins that fired and are armed for the CPU. */
#define ESP32C3_GPIO_PCPU_INT       (ESP32C3_GPIO_BASE + 0x5CUL)
#define ESP32C3_GPIO_PIN(n)         (ESP32C3_GPIO_BASE + 0x74UL + 4UL * (n))
#define ESP32C3_GPIO_PIN_TYPE_POS   7U      /* 1 rise, 2 fall, 3 any edge */
#define ESP32C3_GPIO_PIN_TYPE_MSK   (7UL << 7)
#define ESP32C3_GPIO_PIN_LOW_LEVEL  (4UL << 7)
#define ESP32C3_GPIO_PIN_WAKEUP     (1UL << 10) /* ends a light sleep */
#define ESP32C3_GPIO_PIN_ENA_MSK    (0x1FUL << 13)
#define ESP32C3_GPIO_PIN_ENA_PCPU   (1UL << 13)
#define ESP32C3_GPIO_OUT_SEL(n)     (ESP32C3_GPIO_BASE + 0x554UL + 4UL * (n))
#define ESP32C3_GPIO_OUT_SEL_MSK    0xFFUL
#define ESP32C3_GPIO_SIG_OUT        128UL   /* plain GPIO_OUT drives the pin */
/* A peripheral's input: the pin it listens to, or a constant. */
#define ESP32C3_GPIO_IN_SEL(sig)    (ESP32C3_GPIO_BASE + 0x154UL + 4UL * (sig))
#define ESP32C3_GPIO_IN_MATRIX      (1UL << 6)
#define ESP32C3_GPIO_IN_ONE         0x1EUL
#define ESP32C3_GPIO_COUNT          22U

#define ESP32C3_IO_MUX_BASE         0x60009000UL
#define ESP32C3_IO_MUX_GPIO(n)      (ESP32C3_IO_MUX_BASE + 4UL + 4UL * (n))
#define ESP32C3_IO_MUX_FUN_PD       (1UL << 7)
#define ESP32C3_IO_MUX_FUN_PU       (1UL << 8)
#define ESP32C3_IO_MUX_FUN_IE       (1UL << 9)
#define ESP32C3_IO_MUX_DRV_POS      10U
#define ESP32C3_IO_MUX_DRV_MSK      (3UL << 10)
#define ESP32C3_IO_MUX_MCU_SEL_POS  12U
#define ESP32C3_IO_MUX_MCU_SEL_MSK  (7UL << 12)
#define ESP32C3_IO_MUX_FUNC_GPIO    1UL

/*---------------------------------------------------------------------------*/
/* SYSTEM -- the core's clock source and divider, and the bus clock gates    */
/*---------------------------------------------------------------------------*/

#define ESP32C3_SYSTEM_BASE         0x600C0000UL
#define ESP32C3_CPU_PER_CONF        (ESP32C3_SYSTEM_BASE + 0x08UL)
#define ESP32C3_CPU_PERIOD_MSK      3UL         /* from the PLL: 0 80, 1 160 */
#define ESP32C3_CPU_PERIOD_80       0UL
#define ESP32C3_CPU_PERIOD_160      1UL
#define ESP32C3_PLL_FREQ_480        (1UL << 2)
#define ESP32C3_PERIP_CLK_EN0       (ESP32C3_SYSTEM_BASE + 0x10UL)
#define ESP32C3_PERIP_RST_EN0       (ESP32C3_SYSTEM_BASE + 0x18UL)
#define ESP32C3_PERIP_SPI2          (1UL << 6)
#define ESP32C3_PERIP_TIMG0         (1UL << 13)
#define ESP32C3_PERIP_TIMG1         (1UL << 15)
#define ESP32C3_PERIP_SARADC        (1UL << 28)
#define ESP32C3_PERIP_SYSTIMER      (1UL << 29)
/* Software's own interrupt source: 1 raises it, 0 drops it. */
#define ESP32C3_FROM_CPU0           (ESP32C3_SYSTEM_BASE + 0x28UL)
#define ESP32C3_SYSCLK_CONF         (ESP32C3_SYSTEM_BASE + 0x58UL)
#define ESP32C3_SYSCLK_DIV_MSK      0x3FFUL     /* crystal divider - 1 */
#define ESP32C3_SYSCLK_SEL_POS      10U
#define ESP32C3_SYSCLK_SEL_MSK      (3UL << 10)
#define ESP32C3_SYSCLK_XTAL         0UL
#define ESP32C3_SYSCLK_PLL          1UL
#define ESP32C3_SYSCLK_RCFAST       2UL

/*---------------------------------------------------------------------------*/
/* SPI2 -- the one general-purpose SPI controller                            */
/*---------------------------------------------------------------------------*/

#define ESP32C3_SPI2_BASE           0x60024000UL
#define ESP32C3_SPI2_CMD            (ESP32C3_SPI2_BASE + 0x00UL)
#define ESP32C3_SPI_UPDATE          (1UL << 23)
#define ESP32C3_SPI_USR             (1UL << 24)
#define ESP32C3_SPI2_CTRL           (ESP32C3_SPI2_BASE + 0x08UL)
#define ESP32C3_SPI_LSB_ORDER       (3UL << 25)
#define ESP32C3_SPI2_CLOCK          (ESP32C3_SPI2_BASE + 0x0CUL)
#define ESP32C3_SPI_CLK_UNDIVIDED   (1UL << 31)
#define ESP32C3_SPI2_USER           (ESP32C3_SPI2_BASE + 0x10UL)
#define ESP32C3_SPI_DOUTDIN         (1UL << 0)
#define ESP32C3_SPI_CK_OUT_EDGE     (1UL << 9)
#define ESP32C3_SPI_USR_MOSI        (1UL << 27)
#define ESP32C3_SPI_USR_MISO        (1UL << 28)
#define ESP32C3_SPI2_USER1          (ESP32C3_SPI2_BASE + 0x14UL)
#define ESP32C3_SPI2_USER2          (ESP32C3_SPI2_BASE + 0x18UL)
#define ESP32C3_SPI2_MS_DLEN        (ESP32C3_SPI2_BASE + 0x1CUL)    /* bits - 1 */
#define ESP32C3_SPI2_MISC           (ESP32C3_SPI2_BASE + 0x20UL)
#define ESP32C3_SPI_CS_ALL_OFF      0x3FUL
#define ESP32C3_SPI_CK_IDLE_HIGH    (1UL << 29)
#define ESP32C3_SPI2_DMA_CONF       (ESP32C3_SPI2_BASE + 0x30UL)
#define ESP32C3_SPI2_INT_ENA        (ESP32C3_SPI2_BASE + 0x34UL)
#define ESP32C3_SPI2_INT_CLR        (ESP32C3_SPI2_BASE + 0x38UL)
#define ESP32C3_SPI2_INT_RAW        (ESP32C3_SPI2_BASE + 0x3CUL)
#define ESP32C3_SPI_TRANS_DONE      (1UL << 12)
#define ESP32C3_SPI2_W(n)           (ESP32C3_SPI2_BASE + 0x98UL + 4UL * (n))
#define ESP32C3_SPI2_SLAVE          (ESP32C3_SPI2_BASE + 0xE0UL)
#define ESP32C3_SPI2_CLK_GATE       (ESP32C3_SPI2_BASE + 0xE8UL)
#define ESP32C3_SPI_CLK_PLL80       7UL     /* on, active, from the PLL */
/* Its signals in the GPIO matrix. */
#define ESP32C3_SIG_SPI2_CLK        63UL
#define ESP32C3_SIG_SPI2_Q          64UL
#define ESP32C3_SIG_SPI2_D          65UL

/*---------------------------------------------------------------------------*/
/* SYSTIMER -- 52-bit, from the 40 MHz crystal through a fixed divider       */
/*---------------------------------------------------------------------------*/

#define ESP32C3_SYSTIMER_BASE       0x60023000UL
#define ESP32C3_SYSTIMER_CONF       (ESP32C3_SYSTIMER_BASE + 0x00UL)
#define ESP32C3_SYSTIMER_CLK_EN     (1UL << 31)
#define ESP32C3_SYSTIMER_UNIT0_EN   (1UL << 30)
#define ESP32C3_SYSTIMER_UNIT0_OP   (ESP32C3_SYSTIMER_BASE + 0x04UL)
#define ESP32C3_SYSTIMER_LOAD_HI    (ESP32C3_SYSTIMER_BASE + 0x0CUL)
#define ESP32C3_SYSTIMER_LOAD_LO    (ESP32C3_SYSTIMER_BASE + 0x10UL)
#define ESP32C3_SYSTIMER_LOAD       (ESP32C3_SYSTIMER_BASE + 0x5CUL)
#define ESP32C3_SYSTIMER_VALID      (1UL << 29)
#define ESP32C3_SYSTIMER_UPDATE     (1UL << 30)
#define ESP32C3_SYSTIMER_UNIT0_HI   (ESP32C3_SYSTIMER_BASE + 0x40UL)
#define ESP32C3_SYSTIMER_UNIT0_LO   (ESP32C3_SYSTIMER_BASE + 0x44UL)
#define ESP32C3_SYSTIMER_HZ         16000000UL

/* Three alarms (comparators), each against unit 0 unless told otherwise. */
#define ESP32C3_SYSTIMER_ALARM_EN(n)  (1UL << (24U - (n)))    /* in CONF */
#define ESP32C3_SYSTIMER_TARGET_HI(n) (ESP32C3_SYSTIMER_BASE + 0x1CUL + 8UL * (n))
#define ESP32C3_SYSTIMER_TARGET_LO(n) (ESP32C3_SYSTIMER_BASE + 0x20UL + 8UL * (n))
#define ESP32C3_SYSTIMER_TARGET_CONF(n) (ESP32C3_SYSTIMER_BASE + 0x34UL + 4UL * (n))
#define ESP32C3_SYSTIMER_COMP_LOAD(n) (ESP32C3_SYSTIMER_BASE + 0x50UL + 4UL * (n))
#define ESP32C3_SYSTIMER_INT_ENA    (ESP32C3_SYSTIMER_BASE + 0x64UL)
#define ESP32C3_SYSTIMER_INT_RAW    (ESP32C3_SYSTIMER_BASE + 0x68UL)
#define ESP32C3_SYSTIMER_INT_CLR    (ESP32C3_SYSTIMER_BASE + 0x6CUL)
#define ESP32C3_SYSTIMER_INT_ST     (ESP32C3_SYSTIMER_BASE + 0x70UL)
#define ESP32C3_SYSTIMER_INT(n)     (1UL << (n))

/*---------------------------------------------------------------------------*/
/* INTERRUPTS -- the matrix routes sources to the core's 31 lines            */
/*---------------------------------------------------------------------------*/

/* One map register per source, holding the line it raises; 0 is none. */
#define ESP32C3_INTMTX_BASE         0x600C2000UL
#define ESP32C3_INTMTX_MAP(src)     (ESP32C3_INTMTX_BASE + 4UL * (src))
#define ESP32C3_INTMTX_SOURCES      62U

#define ESP32C3_SRC_GPIO            16U
#define ESP32C3_SRC_USB_JTAG        26U
#define ESP32C3_SRC_SYSTIMER(n)     (37U + (n))
#define ESP32C3_SRC_FROM_CPU0       50U     /* ESP32C3_FROM_CPU0 raises it */

/* Lines 1..31, one bit each in ENABLE, TYPE (1 is edge) and CLEAR.  A line
 * is taken when its priority, 1..15, is at least THRESH. */
#define ESP32C3_INT_ENABLE          (ESP32C3_INTMTX_BASE + 0x104UL)
#define ESP32C3_INT_TYPE            (ESP32C3_INTMTX_BASE + 0x108UL)
#define ESP32C3_INT_CLEAR           (ESP32C3_INTMTX_BASE + 0x10CUL)
#define ESP32C3_INT_PENDING         (ESP32C3_INTMTX_BASE + 0x110UL)
#define ESP32C3_INT_PRI(line)       (ESP32C3_INTMTX_BASE + 0x114UL + 4UL * (line))
#define ESP32C3_INT_THRESH          (ESP32C3_INTMTX_BASE + 0x194UL)
#define ESP32C3_INT_LINES           32U     /* line 0 does not exist */

/*---------------------------------------------------------------------------*/
/* WATCHDOGS -- two TIMG MWDTs, the RTC WDT and the super watchdog           */
/*---------------------------------------------------------------------------*/

#define ESP32C3_WDT_WKEY            0x50D83AA1UL
#define ESP32C3_SWD_WKEY            0x8F1D312AUL

#define ESP32C3_TIMG0_BASE          0x6001F000UL
#define ESP32C3_TIMG1_BASE          0x60020000UL
#define ESP32C3_TIMG_WDTCONFIG0(b)  ((b) + 0x48UL)
#define ESP32C3_TIMG_WDTCONFIG1(b)  ((b) + 0x4CUL)
#define ESP32C3_TIMG_WDTCONFIG2(b)  ((b) + 0x50UL)      /* stage 0 hold */
#define ESP32C3_TIMG_WDTFEED(b)     ((b) + 0x60UL)
#define ESP32C3_TIMG_WDTWPROTECT(b) ((b) + 0x64UL)
#define ESP32C3_TIMG_WDT_EN         (1UL << 31)
#define ESP32C3_TIMG_WDT_STG0_POS   29U
#define ESP32C3_TIMG_WDT_RESET_SYS  3UL
#define ESP32C3_TIMG_WDT_UPDATE     (1UL << 22)
#define ESP32C3_TIMG_WDT_USE_XTAL   (1UL << 21)
#define ESP32C3_TIMG_WDT_RESET_LONG ((7UL << 18) | (7UL << 15))
#define ESP32C3_TIMG_WDT_FLASHBOOT  (1UL << 14)
#define ESP32C3_TIMG_WDT_PRESCALE_POS 16U               /* in CONFIG1 */
#define ESP32C3_TIMG_WDT_DIVCNT_RST (1UL << 0)

#define ESP32C3_RTC_BASE            0x60008000UL
/* The PLL's power.  The RTC block keeps its registers through a deep sleep,
 * so a PLL forced off for one is still forced off at the start after it. */
#define ESP32C3_RTC_OPTIONS0        (ESP32C3_RTC_BASE + 0x00UL)
#define ESP32C3_RTC_PLL_FORCE_OFF   ((1UL << 10) | (1UL << 8) | (1UL << 6))
#define ESP32C3_RTC_PLL_FORCE_ON    ((1UL << 11) | (1UL << 9) | (1UL << 7))
#define ESP32C3_RWDT_CONFIG0        (ESP32C3_RTC_BASE + 0x90UL)
#define ESP32C3_RWDT_CONFIG1        (ESP32C3_RTC_BASE + 0x94UL)     /* stage 0 hold */
#define ESP32C3_RWDT_FEED           (ESP32C3_RTC_BASE + 0xA4UL)
#define ESP32C3_RWDT_FEED_NOW       (1UL << 31)
#define ESP32C3_RWDT_WPROTECT       (ESP32C3_RTC_BASE + 0xA8UL)
#define ESP32C3_RWDT_EN             (1UL << 31)
#define ESP32C3_RWDT_STG0_CORE_RESET (3UL << 28)    /* the RTC block is kept */
#define ESP32C3_RWDT_RESET_LONG     ((7UL << 16) | (7UL << 13))
#define ESP32C3_RWDT_FLASHBOOT      (1UL << 12)
#define ESP32C3_SWD_CONFIG          (ESP32C3_RTC_BASE + 0xACUL)
#define ESP32C3_SWD_WPROTECT        (ESP32C3_RTC_BASE + 0xB0UL)
#define ESP32C3_SWD_AUTO_FEED       (1UL << 31)
#define ESP32C3_SWD_DISABLE         (1UL << 30)

/* A word the ROM and its tables leave free, kept through every reset but a
 * power-on, and the bit that makes the next reset enter download mode. */
#define ESP32C3_RTC_START_MARK      (ESP32C3_RTC_BASE + 0x50UL)
#define ESP32C3_RTC_OPTION1         (ESP32C3_RTC_BASE + 0xF4UL)
#define ESP32C3_RTC_FORCE_DOWNLOAD  (1UL << 0)

/*---------------------------------------------------------------------------*/
/* RNG -- a generator that the SAR ADC's noise and the RC_FAST clock feed    */
/*---------------------------------------------------------------------------*/

#define ESP32C3_RNG_DATA            0x600260B0UL
#define ESP32C3_RTC_CLK_CONF        (ESP32C3_RTC_BASE + 0x70UL)
#define ESP32C3_RTC_RCFAST_OFF      (1UL << 6)
#define ESP32C3_RTC_RCFAST_TO_DIG   (1UL << 10)

/* The ADC: its power, its clocks, and the controller that converts on a
 * timer from a table of inputs. */
#define ESP32C3_RTC_SENSOR_CTRL     (ESP32C3_RTC_BASE + 0x11CUL)
#define ESP32C3_RTC_SAR_POWER       (3UL << 30)
#define ESP32C3_RTC_ANA_CONF        (ESP32C3_RTC_BASE + 0x34UL)
#define ESP32C3_RTC_SAR_BUS_ON      (1UL << 22)
#define ESP32C3_ADC_BASE            0x60040000UL
#define ESP32C3_ADC_CTRL            (ESP32C3_ADC_BASE + 0x00UL)
#define ESP32C3_ADC_POWER_ON        (3UL << 27)
#define ESP32C3_ADC_CLK_ON          (1UL << 6)  /* divider at [14:7] */
#define ESP32C3_ADC_CTRL2           (ESP32C3_ADC_BASE + 0x04UL)
#define ESP32C3_ADC_TIMER_ON        (1UL << 24) /* interval at [23:12] */
#define ESP32C3_ADC_FSM_WAIT        (ESP32C3_ADC_BASE + 0x0CUL)
#define ESP32C3_ADC_PATT_TAB1       (ESP32C3_ADC_BASE + 0x18UL)
/* Entry 0, bits [23:18]: unit 2, channel 1, 12 dB; the others unused. */
#define ESP32C3_ADC_PATT_NOISE      ((0x27UL << 18) | 0x3FFFFUL)
#define ESP32C3_ADC_DMA_CONF        (ESP32C3_ADC_BASE + 0x50UL)
#define ESP32C3_ADC_OUT_ON          (1UL << 31)
#define ESP32C3_ADC_CLKM_CONF       (ESP32C3_ADC_BASE + 0x54UL)
#define ESP32C3_ADC_CLKM_APB        (2UL << 21) /* divider - 1 at [7:0] */
#define ESP32C3_ADC_CLKM_EN         (1UL << 20)

/* The PLL's own calibration, and the SRAM's power in light sleep. */
#define ESP32C3_ANA_PLL_CAL         0x6000E040UL
#define ESP32C3_ANA_PLL_CAL_STOP    (1UL << 2)
#define ESP32C3_ANA_PLL_CAL_RUN     (1UL << 3)
#define ESP32C3_MEM_PD_MASK         (ESP32C3_SYSTEM_BASE + 0x0CUL)
#define ESP32C3_MEM_POWER_UP        0x600260ACUL

/* The configuration bus to the ADC's analog half, off at reset. */
#define ESP32C3_ANA_BUS_OFF         0x6000E044UL
#define ESP32C3_ANA_BUS_SAR_OFF     (1UL << 18)
#define ESP32C3_ANA_BUS_ON          0x6000E048UL
#define ESP32C3_ANA_BUS_SAR_ON      (1UL << 16)
#define ESP32C3_ANA_SARADC          0x69U
#define ESP32C3_ANA_SARADC_INPUT    7U
#define ESP32C3_ANA_SARADC_INTERNAL 0x54U   /* both units on the reference */

/*---------------------------------------------------------------------------*/
/* EFUSE -- the factory MAC is the part's identity                           */
/*---------------------------------------------------------------------------*/

#define ESP32C3_EFUSE_BASE          0x60008800UL
#define ESP32C3_EFUSE_MAC0          (ESP32C3_EFUSE_BASE + 0x44UL)
#define ESP32C3_EFUSE_MAC1          (ESP32C3_EFUSE_BASE + 0x48UL)
/* The regulators' factory trims: slope, offset and the 160 MHz setting. */
#define ESP32C3_EFUSE_SYS4          (ESP32C3_EFUSE_BASE + 0x54UL)
#define ESP32C3_EFUSE_SYS5          (ESP32C3_EFUSE_BASE + 0x58UL)

#endif /* TIKU_ESP32C3_REGS_H_ */
