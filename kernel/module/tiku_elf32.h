/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_elf32.h - load a trusted RV32 or ARM Thumb-2 shared object from a
 * stable byte reader.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_ELF32_H
#define TIKU_ELF32_H
#include <stdint.h>

typedef struct {
    void *ctx;
    uint32_t size;
    /** Copy the requested bytes, returning zero on success. */
    int (*read)(void *ctx, uint32_t offset, void *out, uint32_t bytes);
} tiku_elf_reader_t;

typedef struct {
    const char *identity_section;
    const uint8_t *fingerprint; /**< 32 bytes. */
    const char *entry_name;
    uint32_t entry_size, max_image_bytes;
} tiku_elf_contract_t;

typedef struct {
    void *ctx;
    /** Reserve contiguous image and scratch bytes. Supply the write mapping
     * and the aligned execution address. Zero indicates success. */
    int (*reserve)(void *ctx, uint32_t bytes, uint32_t alignment,
                   uint8_t **write_map, uint32_t *address);
    /** Return zero for an unavailable name or a call to a data object. */
    uint32_t (*resolve)(void *ctx, const char *name, int callable);
    /** Publish the initialized image to instruction fetch; zero on success. */
    int (*publish)(void *ctx, uint8_t *write_map, uint32_t image_bytes);
    void (*release)(void *ctx, uint8_t *write_map);
} tiku_elf_target_t;

typedef struct {
    uint8_t *write_map;
    uint32_t address, bytes, entry_offset, code_offset, code_bytes, data_offset, data_bytes, relocations;
} tiku_elf_image_t;

enum {
    TIKU_ELF_OK, TIKU_ELF_FORMAT, TIKU_ELF_IDENTITY, TIKU_ELF_IMPORT,
    TIKU_ELF_RELOCATION, TIKU_ELF_MEMORY, TIKU_ELF_IO
};

/** Load a little-endian RV32 ILP32F or ARM EABI v5 hard-float ET_DYN with
 * RX and RW segments from a stable reader into an empty image. A failed load
 * releases its reservation and leaves the image empty. */
int tiku_elf32_load(const tiku_elf_reader_t *reader, const tiku_elf_contract_t *contract,
                    const tiku_elf_target_t *target, tiku_elf_image_t *image);
/**
 * @brief Copy the 32 data bytes of the allocated section named @p name, which
 *        a load compares with its contract's fingerprint, without a load.
 * @return TIKU_ELF_OK; TIKU_ELF_FORMAT for a NULL argument or read function, a
 *         file header a load refuses, section names that are no string table,
 *         or a section whose header or name cannot be read, whose bytes lie
 *         outside the file or whose name is no string of under 128 bytes in
 *         that table; else TIKU_ELF_IDENTITY unless exactly one allocated
 *         section has the name and it holds 32 data bytes; TIKU_ELF_IO when
 *         reading them fails
 */
int tiku_elf32_identity(const tiku_elf_reader_t *reader, const char *name, uint8_t out[32]);
/** Release a loaded image once its code and data have no live users. */
void tiku_elf32_unload(const tiku_elf_target_t *target, tiku_elf_image_t *image);
#endif
