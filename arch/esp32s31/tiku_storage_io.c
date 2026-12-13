/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_storage_io.c - SRAM-only ROM access to the general storage reservation.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_storage_arch.h"
#include "tiku_storage_async.h"
#include "tiku_runtime_arch.h"
#include <kernel/memory/tiku_nvm_meter.h>
#include <kernel/cpu/tiku_watchdog.h>
#include <kernel/threads/tiku_thread.h>
#include <hal/tiku_cpu_cores.h>
extern int esp_rom_spiflash_read(uint32_t address, uint32_t *buffer, int32_t length);
extern int esp_rom_spiflash_write(uint32_t address, const uint32_t *buffer, int32_t length);
extern int esp_rom_spiflash_erase_sector(uint32_t sector);
extern int esp_rom_spiflash_unlock(void);
extern uint32_t Cache_Suspend_L1_CORE0_ICache(void);
extern void Cache_Resume_L1_CORE0_ICache(uint32_t state);
extern uint32_t Cache_Suspend_L1_DCache(void);
extern void Cache_Resume_L1_DCache(uint32_t state);

typedef struct {
    uint32_t irq;
    uint32_t instruction;
    uint32_t data;
} flash_state_t;

/** @brief Hold the other cores, mask interrupts and reserve both caches for
 *         flash register access. */
static inline flash_state_t suspend_caches(void)
{
    uint32_t irq;
    tiku_cpu_cores_pause();
    __asm__ volatile("csrrc %0,mstatus,%1" : "=r"(irq) : "r"(8u) : "memory");
    uint32_t instruction = Cache_Suspend_L1_CORE0_ICache();
    uint32_t data = Cache_Suspend_L1_DCache();
    return (flash_state_t){irq, instruction, data};
}

/** @brief Restore the caches before returning to the saved interrupt state. */
static inline void resume_caches(flash_state_t saved)
{
    uint32_t irq = saved.irq;
    Cache_Resume_L1_DCache(saved.data);
    Cache_Resume_L1_CORE0_ICache(saved.instruction);
    __asm__ volatile("csrw mstatus,%0" :: "r"(irq) : "memory");
    tiku_cpu_cores_resume();
}

#if (TIKU_S31_OWNED_FLASH + 0)
#define FLASH_VADDR      0x40000000u
#define FLASH_MMU_PAGES  1024u
#define FLASH_MMU_VALID  (1u << 12)
#define CACHE_L1_DATA    (1u << 4)
#define REG32(address)   (*(volatile uint32_t *)(address))
#define FLASH_MMU_DATA   REG32(0x2050037cu)
#define FLASH_MMU_INDEX  REG32(0x20500380u)
#define FLASH_MMU_POWER  REG32(0x20500384u)
#define FLASH_CRYPT_CNT  ((REG32(0x20715034u) >> 21) & 7u)

extern int Cache_Invalidate_Addr(uint32_t map, uint32_t address, uint32_t length);

int tiku_s31_storage_invalidate(size_t offset, size_t length)
{
    if (offset >= TIKU_S31_REGION_BYTES || length > TIKU_S31_REGION_BYTES - offset) {
        return -1;
    }
    return Cache_Invalidate_Addr(CACHE_L1_DATA, TIKU_S31_STORAGE_VADDR + offset, length);
}

int tiku_s31_storage_map(void)
{
    unsigned crypt = FLASH_CRYPT_CNT;
    if (!tiku_s31_storage_context() || ((crypt ^ (crypt >> 1) ^ (crypt >> 2)) & 1u)) {
        return -1;
    }

    unsigned shift = 18u - ((FLASH_MMU_POWER >> 3) & 3u);
    unsigned page = 1u << shift;
    unsigned first = (TIKU_S31_STORAGE_VADDR - FLASH_VADDR) >> shift;
    unsigned count = (TIKU_S31_REGION_BYTES + page - 1u) >> shift;
    unsigned physical = TIKU_S31_STORAGE_START >> shift;
    int rc = -1;

    if (first + count > FLASH_MMU_PAGES) return -1;
    flash_state_t saved = suspend_caches();

    /* Validate the whole window before installing any mappings. */
    for (unsigned i = 0; i < count; i++) {
        FLASH_MMU_INDEX = first + i;
        if (FLASH_MMU_DATA & FLASH_MMU_VALID) goto finish;
    }
    for (unsigned i = 0; i < count; i++) {
        FLASH_MMU_INDEX = first + i;
        FLASH_MMU_DATA = FLASH_MMU_VALID | (physical + i);
    }
    __asm__ volatile("fence iorw,iorw" ::: "memory");
    rc = 0;
finish:
    resume_caches(saved);
    return rc ? rc : tiku_s31_storage_invalidate(0, TIKU_S31_REGION_BYTES);
}
#endif

int tiku_s31_storage_io(unsigned operation, uint32_t address, void *buffer, size_t length)
{
#if TIKU_S31_STORAGE_ASYNC_ENABLE
    if (tiku_s31_storage_io_busy()) return -1;
#endif
    uintptr_t ptr = (uintptr_t)buffer;
    if (!tiku_s31_storage_context() || operation > 2 ||
        (operation == 1 ? (address & 4095u) || length != 0 :
         ((address | ptr | length) & 3u) || !length || ptr < 0x2f000000u ||
         ptr >= 0x2f080000u || length > 0x2f080000u - ptr)) return -1;
    if (address < TIKU_S31_STORAGE_START || address >= TIKU_S31_STORAGE_END ||
        length > TIKU_S31_STORAGE_END - address) {
        if (operation || address < 0x8000u || address >= 0x9000u ||
            length > 0x9000u - address) return -1;
    }
    tiku_nvm_mark_t mark = operation ? tiku_nvm_meter_begin() : 0;
    flash_state_t saved = suspend_caches();
    int rc;
    if (!operation) rc = esp_rom_spiflash_read(address, buffer, (int32_t)length);
    else {
        rc = esp_rom_spiflash_unlock();
        if (!rc) rc = operation == 1 ? esp_rom_spiflash_erase_sector(address / 4096u) :
                                      esp_rom_spiflash_write(address, buffer, (int32_t)length);
    }
    resume_caches(saved);
    if (operation) tiku_nvm_meter_end(mark, operation == 2 ? length : 0,
        operation == 2 ? tiku_nvm_units(address, length, 256) : 0, operation == 1);
    if (!rc) tiku_watchdog_kick();
    return rc ? -1 : 0;
}
int tiku_s31_storage_context(void)
{ return !tiku_s31_in_trap && tiku_thread_in_kernel(); }
