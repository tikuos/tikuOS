/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_elf32.c - RV32 (RELA) and ARM Thumb-2 (REL) image placement and
 * import resolution.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_elf32.h"
#include <string.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The ELF32 loader requires a little-endian host"
#endif

/*---------------------------------------------------------------------------*/
/* ELF32 RECORDS                                                             */
/*---------------------------------------------------------------------------*/

typedef struct {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phsize, phnum, shsize, shnum, shstr;
} file_header_t;

typedef struct {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
} segment_t;

typedef struct {
    uint32_t name, type, flags, addr, offset, size, link, info, align, entsize;
} section_t;

typedef struct {
    uint32_t name, value, size;
    uint8_t info, other;
    uint16_t section;
} symbol_t;

typedef struct { uint32_t offset, info, addend; } rela_t;
typedef struct { uint32_t offset, info; } rel_t;

_Static_assert(sizeof(file_header_t) == 52 && sizeof(segment_t) == 32 &&
               sizeof(section_t) == 40 && sizeof(symbol_t) == 16 &&
               sizeof(rela_t) == 12 && sizeof(rel_t) == 8,
               "ELF32 record sizes");

enum { EM_ARM = 40, EM_RISCV = 243,
       PT_LOAD = 1, PT_INTERP = 3, PT_TLS = 7, SHT_STRTAB = 3, SHT_RELA = 4,
       SHT_DYNAMIC = 6, SHT_NOBITS = 8, SHT_REL = 9, SHT_DYNSYM = 11, SHT_RELR = 19,
       SHF_ALLOC = 2, SHF_TLS = 1024 };

/** What the checks find in a file: its two segments, symbol and name tables,
 *  image extent and alignment, entry address and machine. */
typedef struct {
    const tiku_elf_reader_t *r;
    file_header_t h;
    segment_t rx, rw;
    section_t symbols, names;
    uint32_t symbol_index, extent, alignment, entry;
    int is_arm;
} layout_t;

/*---------------------------------------------------------------------------*/
/* READING THE FILE                                                          */
/*---------------------------------------------------------------------------*/

/** Check a span without forming its end until it fits. */
static int fits(uint32_t offset, uint32_t bytes, uint32_t limit)
{
    return offset <= limit && bytes <= limit - offset;
}

/** Whether @p bytes at image address @p address lie in @p s; with @p file, in
 *  the part the file supplies. */
static int inside(uint32_t address, uint32_t bytes, const segment_t *s, int file)
{
    return address >= s->vaddr && fits(address - s->vaddr, bytes, file ? s->filesz : s->memsz);
}

/** Read @p n bytes at file offset @p offset; 0 past the end or on a failed
 *  read. */
static int fetch(const tiku_elf_reader_t *r, uint32_t offset, void *out, uint32_t n)
{
    return fits(offset, n, r->size) && !r->read(r->ctx, offset, out, n);
}

/** Read section header @p i; 0 when its data is not inside the file. */
static int section(const layout_t *l, uint32_t i, section_t *s)
{
    return i < l->h.shnum && fetch(l->r, l->h.shoff + i * sizeof *s, s, sizeof *s) &&
           (s->type == SHT_NOBITS || fits(s->offset, s->size, l->r->size));
}

/** Read the string at @p offset of table @p s; 0 unless it ends within 128
 *  bytes and the table. */
static int string_at(const layout_t *l, const section_t *s, uint32_t offset, char out[128])
{
    if (offset >= s->size) return 0;
    uint32_t n = s->size - offset;
    if (n > 128) n = 128;
    return fetch(l->r, s->offset + offset, out, n) && memchr(out, 0, n);
}

/*---------------------------------------------------------------------------*/
/* CHECKS                                                                    */
/*---------------------------------------------------------------------------*/

/** Whether the file is for this machine: RV32 with the RVC and single-float
 *  ABI flags, or Arm EABI5 hard-float; a host build takes both. */
static int header_machine_ok(const file_header_t *h, int *is_arm)
{
#if defined(__riscv)
    if (h->machine == EM_RISCV && h->flags == 3u) {
        *is_arm = 0;
        return 1;
    }
    return 0;
#elif defined(__arm__)
    if (h->machine == EM_ARM &&
        (h->flags & 0xff000000u) == 0x05000000u &&
        (h->flags & 0x00000400u) != 0u) {
        *is_arm = 1;
        return 1;
    }
    return 0;
#else
    if (h->machine == EM_RISCV && h->flags == 3u) {
        *is_arm = 0;
        return 1;
    }
    if (h->machine == EM_ARM &&
        (h->flags & 0xff000000u) == 0x05000000u &&
        (h->flags & 0x00000400u) != 0u) {
        *is_arm = 1;
        return 1;
    }
    return 0;
#endif
}

/** Find the one read-execute and the one read-write PT_LOAD segment, inside
 *  @p limit and the code below the data. */
static int segments(layout_t *l, uint32_t limit)
{
    l->alignment = 4;
    for (uint32_t i = 0; i < l->h.phnum; ++i) {
        segment_t s;
        if (!fetch(l->r, l->h.phoff + i * sizeof s, &s, sizeof s)) return TIKU_ELF_IO;
        if (s.type == PT_INTERP || s.type == PT_TLS) return TIKU_ELF_FORMAT;
        if (s.type != PT_LOAD) continue;
        if (!s.memsz || s.filesz > s.memsz || !fits(s.offset, s.filesz, l->r->size) ||
            !fits(s.vaddr, s.memsz, limit) || (s.align && ((s.align & (s.align - 1)) ||
            ((s.vaddr - s.offset) & (s.align - 1))))) return TIKU_ELF_FORMAT;
        segment_t *slot;
        if (s.flags == 5) slot = &l->rx;
        else if (s.flags == 6) slot = &l->rw;
        else return TIKU_ELF_FORMAT;
        if (slot->memsz) return TIKU_ELF_FORMAT;
        *slot = s;
        if (s.align > l->alignment) l->alignment = s.align;
    }
    if (!l->rx.memsz || !l->rw.memsz || l->rx.vaddr ||
        l->rx.memsz > l->rw.vaddr) return TIKU_ELF_FORMAT;
    l->extent = l->rw.vaddr + l->rw.memsz;
    return TIKU_ELF_OK;
}

/** Whether the dynamic section holds only tags the loader takes for the
 *  machine, up to DT_NULL. */
static int dynamic_ok(const layout_t *l, const section_t *s)
{
    if (s->entsize != 8 || s->size % 8) return 0;
    for (uint32_t i = 0; i < s->size; i += 8) {
        uint32_t tag;
        if (!fetch(l->r, s->offset + i, &tag, 4)) return 0;
        if (tag == 0u) return 1;
        switch (tag) {
        case 2: case 3: case 4: case 5: case 6:
        case 10: case 11: case 20: case 23:
            break;
        case 7: case 8: case 9: case 0x6ffffff9:
            if (l->is_arm) return 0;
            break;
        case 16: case 17: case 18: case 19:
        case 24: case 30: case 0x6ffffffa: case 0x6ffffffb:
            if (!l->is_arm) return 0;
            break;
        default:
            return 0;
        }
    }
    return 0;
}

/** Nonzero for the form of an identity section: 32 bytes of file data. */
static int identity_data(const section_t *s)
{
    return s->type == 1 && s->size == 32;
}

/** Check every allocated section against its segment, find the symbol table and
 *  compare the identity section with the contract's fingerprint. */
static int metadata(layout_t *l, const tiku_elf_contract_t *c)
{
    section_t strings;
    if (!section(l, l->h.shstr, &strings) || strings.type != SHT_STRTAB) return TIKU_ELF_FORMAT;
    int identity = 0, dynamic = 0;
    for (uint32_t i = 1; i < l->h.shnum; ++i) {
        section_t s;
        char name[128];
        if (!section(l, i, &s) || !string_at(l, &strings, s.name, name)) return TIKU_ELF_FORMAT;
        if (!(s.flags & SHF_ALLOC)) continue;
        const segment_t *seg = inside(s.addr, s.size, &l->rx, 0) ? &l->rx : &l->rw;
        if (!inside(s.addr, s.size, seg, 0) || (s.flags & SHF_TLS) ||
            s.type == SHT_RELR ||
            (!l->is_arm && s.type == SHT_REL) ||
            (l->is_arm && s.type == SHT_RELA)) return TIKU_ELF_FORMAT;
        if (s.type != SHT_NOBITS && (!inside(s.addr, s.size, seg, 1) ||
            s.offset != seg->offset + (s.addr - seg->vaddr))) return TIKU_ELF_FORMAT;
        if (s.type == SHT_DYNSYM) {
            if (l->symbol_index || s.entsize != sizeof(symbol_t) || s.size % sizeof(symbol_t) ||
                !section(l, s.link, &l->names) || l->names.type != SHT_STRTAB) return TIKU_ELF_FORMAT;
            l->symbols = s;
            l->symbol_index = i;
        } else if (s.type == SHT_DYNAMIC) {
            if (dynamic || !dynamic_ok(l, &s)) return TIKU_ELF_FORMAT;
            dynamic = 1;
        }
        if (!strcmp(c->identity_section, name)) {
            uint8_t hash[32];
            if (identity || seg != &l->rx || !identity_data(&s) ||
                !fetch(l->r, s.offset, hash, sizeof hash) ||
                memcmp(hash, c->fingerprint, sizeof hash)) return TIKU_ELF_IDENTITY;
            identity = 1;
        }
    }
    if (!identity) return TIKU_ELF_IDENTITY;
    return dynamic && l->symbol_index ? TIKU_ELF_OK : TIKU_ELF_FORMAT;
}

/** Read dynamic symbol @p i; 0 past the table's end. */
static int symbol_at(const layout_t *l, uint32_t i, symbol_t *s)
{
    return i < l->symbols.size / sizeof *s &&
           fetch(l->r, l->symbols.offset + i * sizeof *s, s, sizeof *s);
}

/** Check that every import resolves and that the one export is the contract's
 *  entry. */
static int exports(layout_t *l, const tiku_elf_contract_t *c, const tiku_elf_target_t *t)
{
    int found = 0;
    for (uint32_t i = 1; i < l->symbols.size / sizeof(symbol_t); ++i) {
        symbol_t s;
        char name[128];
        if (!symbol_at(l, i, &s)) return TIKU_ELF_IO;
        if (!(s.info >> 4)) continue;
        if (!string_at(l, &l->names, s.name, name)) return TIKU_ELF_FORMAT;
        if (!s.section) {
            if (!t->resolve(t->ctx, name, 0)) return TIKU_ELF_IMPORT;
        } else {
            if (found || strcmp(name, c->entry_name) || s.info != 0x11 || (s.other & 3) ||
                s.section >= l->h.shnum || s.size != c->entry_size || (s.value & 3) ||
                (!inside(s.value, s.size, &l->rw, 1) && !inside(s.value, s.size, &l->rx, 1)))
                return TIKU_ELF_FORMAT;
            l->entry = s.value;
            found = 1;
        }
    }
    return found ? TIKU_ELF_OK : TIKU_ELF_FORMAT;
}

/*---------------------------------------------------------------------------*/
/* PLACEMENT                                                                 */
/*---------------------------------------------------------------------------*/

/** @brief Mark one writable word offset as patched; returns 0 on duplicate or bad bounds. */
static int mark_reloc_slot(const layout_t *l, uint8_t *seen, uint32_t offset)
{
    uint8_t mask;

    if (offset % 4u || !inside(offset, 4u, &l->rw, 0)) return 0;
    mask = (uint8_t)(1u << ((offset / 4u) & 7u));
    if (seen[offset / 32u] & mask) return 0;
    seen[offset / 32u] |= mask;
    return 1;
}

/** Apply the RELA records: R_RISCV_RELATIVE, and R_RISCV_32 and _JUMP_SLOT to
 *  imports. */
static int relocate_riscv(const layout_t *l, const tiku_elf_target_t *t, tiku_elf_image_t *img)
{
    uint8_t *seen = img->write_map + img->bytes;
    for (uint32_t i = 1; i < l->h.shnum; ++i) {
        section_t s;
        if (!section(l, i, &s)) return TIKU_ELF_FORMAT;
        if (s.type != SHT_RELA || !(s.flags & SHF_ALLOC)) continue;
        if (s.link != l->symbol_index || s.entsize != sizeof(rela_t) ||
            s.size % sizeof(rela_t)) return TIKU_ELF_RELOCATION;
        for (uint32_t j = 0; j < s.size; j += sizeof(rela_t)) {
            rela_t rel;
            if (!fetch(l->r, s.offset + j, &rel, sizeof rel)) return TIKU_ELF_IO;
            if (!mark_reloc_slot(l, seen, rel.offset)) return TIKU_ELF_RELOCATION;
            uint32_t kind = rel.info & 255u, index = rel.info >> 8, value;
            if (kind == 3u && !index) {
                if (!inside(rel.addend, 1u, &l->rx, 0) && !inside(rel.addend, 1u, &l->rw, 0))
                    return TIKU_ELF_RELOCATION;
                value = img->address + rel.addend;
            } else {
                symbol_t sym;
                char name[128];
                if ((kind != 1u && kind != 5u) || !index || !symbol_at(l, index, &sym) ||
                    sym.section || !(sym.info >> 4) || !string_at(l, &l->names, sym.name, name))
                    return TIKU_ELF_RELOCATION;
                value = t->resolve(t->ctx, name, kind == 5u);
                if (!value) return TIKU_ELF_IMPORT;
                value += rel.addend;
            }
            memcpy(img->write_map + rel.offset, &value, 4u);
            ++img->relocations;
        }
    }
    return TIKU_ELF_OK;
}

/** Apply the REL records: R_ARM_RELATIVE, and R_ARM_ABS32, _GLOB_DAT and
 *  _JUMP_SLOT to imports. */
static int relocate_arm(const layout_t *l, const tiku_elf_target_t *t, tiku_elf_image_t *img)
{
    uint8_t *seen = img->write_map + img->bytes;
    for (uint32_t i = 1; i < l->h.shnum; ++i) {
        section_t s;
        if (!section(l, i, &s)) return TIKU_ELF_FORMAT;
        if (s.type != SHT_REL || !(s.flags & SHF_ALLOC)) continue;
        if (s.link != l->symbol_index || s.entsize != sizeof(rel_t) ||
            s.size % sizeof(rel_t)) return TIKU_ELF_RELOCATION;
        for (uint32_t j = 0; j < s.size; j += sizeof(rel_t)) {
            rel_t rel;
            uint32_t addend, value;
            if (!fetch(l->r, s.offset + j, &rel, sizeof rel)) return TIKU_ELF_IO;
            if (!mark_reloc_slot(l, seen, rel.offset)) return TIKU_ELF_RELOCATION;
            memcpy(&addend, img->write_map + rel.offset, 4u);
            uint32_t kind = rel.info & 255u, index = rel.info >> 8;
            if (kind == 23u && !index) {
                /* R_ARM_RELATIVE: aligned img->address preserves Thumb bit 0. */
                if (!inside(addend, 1u, &l->rx, 0) && !inside(addend, 1u, &l->rw, 0))
                    return TIKU_ELF_RELOCATION;
                value = img->address + addend;
            } else {
                symbol_t sym;
                char name[128];
                if ((kind != 2u && kind != 21u && kind != 22u) || !index ||
                    !symbol_at(l, index, &sym) || sym.section || !(sym.info >> 4) ||
                    !string_at(l, &l->names, sym.name, name))
                    return TIKU_ELF_RELOCATION;
                value = t->resolve(t->ctx, name, kind == 22u);
                if (!value) return TIKU_ELF_IMPORT;
                /* R_ARM_ABS32 adds in-place addend; GLOB_DAT and JUMP_SLOT replace the slot. */
                if (kind == 2u) value += addend;
            }
            memcpy(img->write_map + rel.offset, &value, 4u);
            ++img->relocations;
        }
    }
    return TIKU_ELF_OK;
}

/** Copy the file part of @p s into @p map, 512 bytes a read. */
static int copy_segment(const tiku_elf_reader_t *r, const segment_t *s, uint8_t *map)
{
    for (uint32_t i = 0; i < s->filesz;) {
        uint32_t bytes = s->filesz - i;
        if (bytes > 512) bytes = 512;
        if (!fetch(r, s->offset + i, map + s->vaddr + i, bytes)) return TIKU_ELF_IO;
        i += bytes;
    }
    return TIKU_ELF_OK;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

/** Read the file header; nonzero for a little-endian ELF32 ET_DYN that
 * header_machine_ok() accepts, with both header tables inside the file. */
static int header(layout_t *l)
{
    file_header_t *h = &l->h;
    return fetch(l->r, 0, h, sizeof *h) && !memcmp(h->ident, "\177ELF\1\1\1", 7) &&
           h->type == 3 && header_machine_ok(h, &l->is_arm) && h->version == 1 &&
           h->ehsize == sizeof *h && h->phsize == sizeof(segment_t) && h->shsize == sizeof(section_t) &&
           fits(h->phoff, h->phnum * sizeof(segment_t), l->r->size) &&
           fits(h->shoff, h->shnum * sizeof(section_t), l->r->size);
}

int tiku_elf32_identity(const tiku_elf_reader_t *r, const char *name, uint8_t out[32])
{
    if (!r || !r->read || !name || !out) return TIKU_ELF_FORMAT;
    layout_t l = {.r = r};
    section_t strings;
    if (!header(&l) || !section(&l, l.h.shstr, &strings) || strings.type != SHT_STRTAB)
        return TIKU_ELF_FORMAT;
    /* The identity is the one allocated section of the name, as metadata()
     * requires of a module it loads. */
    uint32_t offset = 0, named = 0;
    int formed = 0;
    for (uint32_t i = 1; i < l.h.shnum; ++i) {
        section_t s;
        char text[128];
        if (!section(&l, i, &s) || !string_at(&l, &strings, s.name, text)) return TIKU_ELF_FORMAT;
        if (!(s.flags & SHF_ALLOC) || strcmp(text, name)) continue;
        ++named;
        formed = identity_data(&s);
        offset = s.offset;
    }
    if (named != 1 || !formed) return TIKU_ELF_IDENTITY;
    return fetch(r, offset, out, 32) ? TIKU_ELF_OK : TIKU_ELF_IO;
}

int tiku_elf32_load(const tiku_elf_reader_t *r, const tiku_elf_contract_t *c,
                    const tiku_elf_target_t *t, tiku_elf_image_t *out)
{
    if (!r || !r->read || !c || !c->fingerprint || !c->identity_section || !c->entry_name ||
        !c->entry_size || !t || !t->reserve || !t->release || !t->resolve || !t->publish ||
        !out || out->write_map) return TIKU_ELF_FORMAT;
    layout_t l = {.r = r};
    if (!header(&l)) return TIKU_ELF_FORMAT;
    int status = segments(&l, c->max_image_bytes);
    if (!status) status = metadata(&l, c);
    if (!status) status = exports(&l, c, t);
    if (status) return status;
    uint32_t scratch = l.extent / 32 + (l.extent % 32 != 0);
    if (!fits(l.extent, scratch, UINT32_MAX)) return TIKU_ELF_MEMORY;
    uint32_t total = l.extent + scratch;
    tiku_elf_image_t img = {.bytes = l.extent, .entry_offset = l.entry, .code_offset = l.rx.vaddr,
                            .code_bytes = l.rx.filesz, .data_offset = l.rw.vaddr, .data_bytes = l.rw.filesz};
    if (t->reserve(t->ctx, total, l.alignment, &img.write_map, &img.address)) return TIKU_ELF_MEMORY;
    if (!img.write_map || img.address % l.alignment || !fits(img.address, total, UINT32_MAX) ||
        total > UINTPTR_MAX - (uintptr_t)img.write_map) {
        status = TIKU_ELF_MEMORY;
    } else {
        memset(img.write_map, 0, total);
        status = copy_segment(r, &l.rx, img.write_map);
        if (!status) status = copy_segment(r, &l.rw, img.write_map);
        if (!status) status = l.is_arm ? relocate_arm(&l, t, &img) : relocate_riscv(&l, t, &img);
        if (!status && t->publish(t->ctx, img.write_map, img.bytes)) status = TIKU_ELF_IO;
    }
    if (status) t->release(t->ctx, img.write_map);
    else *out = img;
    return status;
}

void tiku_elf32_unload(const tiku_elf_target_t *t, tiku_elf_image_t *img)
{
    if (img && img->write_map) {
        t->release(t->ctx, img->write_map);
        *img = (tiku_elf_image_t){0};
    }
}
