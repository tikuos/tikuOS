/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_tfs.c - Tiku File Store implementation.  See tiku_tfs.h for the model.
 *
 * On-NVM layout is [superblock | directory | data slots].  The file count is
 * derived from the extent the backend reports and recorded in the superblock,
 * so a store is never parsed under another geometry.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_tfs.h"
#include "tiku_tfs_async.h"

#include <string.h>

/* Held leases form a static list.  mount() checks it by handle address and
 * backend overlap and does not read the tiku_tfs_t it is handed, which may be
 * uninitialised. */
#if TIKU_TFS_HOLD_ENABLE
static tiku_tfs_hold_t *tfs_holds;
/** @brief Whether a lease is held on @p fs itself. */
static int tfs_handle_held(const tiku_tfs_t *fs)
{
    const tiku_tfs_hold_t *h;
    for (h = tfs_holds; h; h = h->next) if (h->fs == fs) return 1;
    return 0;
}
/** @brief Whether a lease is held on a store whose backend overlaps @p be. */
static int tfs_backing_held(const tiku_nvm_backend_t *be)
{
    const tiku_tfs_hold_t *h;
    if (!be || !be->base) return 0;
    for (h = tfs_holds; h; h = h->next) {
        const tiku_nvm_backend_t *other = h->fs->be;
        uintptr_t a = (uintptr_t)be->base, b = (uintptr_t)other->base;
        if (a <= b ? b - a < be->size : a - b < other->size) return 1;
    }
    return 0;
}
/** @brief Whether a lease on @p fs, or on an overlapping store, blocks it. */
static int tfs_held(const tiku_tfs_t *fs)
{ return tfs_handle_held(fs) || tfs_backing_held(fs->be); }
int tiku_tfs_hold(tiku_tfs_t *fs, tiku_tfs_hold_t *hold)
{
    tiku_tfs_hold_t *h;
    if (!fs || !fs->mounted || !hold) return TFS_ERR_INVAL;
    if (fs->wr_open) return TFS_ERR_BUSY;
    for (h = tfs_holds; h; h = h->next) if (h == hold) return TFS_ERR_BUSY;
    hold->fs = fs; hold->next = tfs_holds; tfs_holds = hold;
    return TFS_OK;
}
int tiku_tfs_release(tiku_tfs_hold_t *hold)
{
    tiku_tfs_hold_t **h;
    for (h = &tfs_holds; *h; h = &(*h)->next) if (*h == hold) {
        *h = hold->next; hold->fs = NULL; hold->next = NULL;
        return TFS_OK;
    }
    return TFS_ERR_INVAL;
}
#else
/* Leases compiled out: nothing is held, and tiku_tfs_hold() and
 * tiku_tfs_release() return TFS_ERR_INVAL. */
/** @brief No lease exists in this build: returns 0. */
static int tfs_held(const tiku_tfs_t *fs) { (void)fs; return 0; }
/** @brief No lease exists in this build: returns 0. */
static int tfs_handle_held(const tiku_tfs_t *fs) { (void)fs; return 0; }
/** @brief No lease exists in this build: returns 0. */
static int tfs_backing_held(const tiku_nvm_backend_t *be) { (void)be; return 0; }
int tiku_tfs_hold(tiku_tfs_t *fs, tiku_tfs_hold_t *hold)
{ (void)fs; (void)hold; return TFS_ERR_INVAL; }
int tiku_tfs_release(tiku_tfs_hold_t *hold)
{ (void)hold; return TFS_ERR_INVAL; }
#endif

/*---------------------------------------------------------------------------*/
/* ON-NVM LAYOUT                                                             */
/*---------------------------------------------------------------------------*/

#define TFS_MAGIC    0x54465331u   /* "TFS1" -- store is formatted */

/*
 * Superblock: the magic, then a geometry descriptor of one u32 per parameter,
 * compared word by word at mount.  Every dirent and slot offset follows from
 * the geometry, so mount returns TFS_ERR_GEOMETRY for a recorded geometry that
 * differs and does not reformat.  The derived data offset is recorded beside
 * its inputs, so no two layouts share a descriptor.
 */
#define TFS_FMT_VERSION  5u        /* the version format writes */
/* A store whose run words may carry a rename tag (below); the first rename
 * on a version-5 store records it before it writes a tag, so firmware that
 * reads only version 5 refuses such a store as another version. */
#define TFS_FMT_RENAMED  6u

/* Descriptor word indices.  Word 0 is the magic and is written last. */
#define TFS_SB_MAGIC_W   0u
#define TFS_SB_VER_W     1u
#define TFS_SB_FILES_W   2u
#define TFS_SB_SLOT_W    3u
#define TFS_SB_NAME_W    4u
#define TFS_SB_SECT_W    5u        /* erase granule; moves the data base */
#define TFS_SB_DE_W      6u
#define TFS_SB_DATA_W    7u        /* derived data offset */
#define TFS_SB_WORDS     8u

#define TFS_GATE     0x4C495645u   /* "LIVE" -- directory entry is in use */

#define TFS_ALIGN4(n)   (((n) + 3u) & ~3u)

#define TFS_SB_BYTES    TIKU_TFS_SB_BYTES                   /* magic+geometry */
#define TFS_DE_BYTES    TFS_ALIGN4(8u + TIKU_TFS_NAME_MAX)  /* gate+run+name  */
#define TFS_DIR_OFF     TFS_SB_BYTES
/* Slot size and data base are aligned to the erase granule (TIKU_TFS_SECT) in
 * tiku_tfs.h, so each slot owns whole erase sectors.  The directory length
 * and the data base follow the file count derived at mount (fs->nfiles,
 * fs->data_off). */
#define TFS_SLOT_BYTES  TIKU_TFS_SLOT_BYTES
/* Smallest extent this build will mount: the floor's worth of store. */
#define TFS_MIN_REGION  TIKU_TFS_EXTENT_FOR_SLOTS(TIKU_TFS_MIN_SLOTS)

/* field offsets within a dirent / a slot */
#define TFS_DE_GATE  0u
#define TFS_DE_SLOT  4u            /* the run word: first | span<<16 */
#define TFS_DE_NAME  8u
#define TFS_SL_LEN   0u
#define TFS_SL_DATA  4u

/*
 * Run word: first slot in bits 0-13, a rename tag in bits 14-15, span in the
 * high 16.  The first typedef fails the build if TIKU_TFS_MAX_SLOTS outgrows
 * the first-slot field, which would alias two runs onto one word; the second
 * if the floor reaches the ceiling, since a store holds at most
 * TIKU_TFS_MAX_SLOTS - 1 files (tfs_fit()).
 *
 * The tag orders the two entries a rename leaves sharing one run until its
 * source is cleared: the rename writes its result's run word with the
 * source's tag plus one, modulo 4 (TFS_RUN_NEXT), and mount clears the entry
 * whose tag the other's follows (tfs_settle()).  A create or a replace writes
 * tag 0; only the two entries of one rename ever share a run.
 */
typedef char tfs_maxslots_check[(TIKU_TFS_MAX_SLOTS <= 0x4000u) ? 1 : -1];
typedef char tfs_floor_check[(TIKU_TFS_MIN_SLOTS < TIKU_TFS_MAX_SLOTS) ? 1 : -1];

#define TFS_RUN_MAKE(first, span)  ((uint32_t)(first) | ((uint32_t)(span) << 16))
#define TFS_RUN_FIRST(w)           ((unsigned)((w) & 0x3FFFu))
#define TFS_RUN_SPAN(w)            ((unsigned)((w) >> 16))
#define TFS_RUN_TAG(w)             ((unsigned)(((w) >> 14) & 3u))
/** @brief The run word without its tag: first slot and span. */
#define TFS_RUN_BODY(w)            ((uint32_t)(w) & ~(uint32_t)0xC000u)
/** @brief The run word a rename's result takes from its source's @p w. */
#define TFS_RUN_NEXT(w) \
    (TFS_RUN_BODY(w) | ((uint32_t)((TFS_RUN_TAG(w) + 1u) & 3u) << 14))

/*
 * How a rename over an existing name commits.  A flip points the target's run
 * word at the source's run: one write commits, a second clears the source.  A
 * flip torn inside the word names a run that was never written, so where the
 * medium is rewritten in place and can tear a word (tiku_nvm_media.h) the
 * result is stamped into a free entry instead, whose gate commits; the target
 * and then the source are cleared after it.  A torn gate reads as not live,
 * and the words around it are rewritten with the values they held.  Where a
 * write erases a sector a stamp protects nothing more, and a flip takes fewer
 * erases.
 *
 * With no free entry a line-tearing medium flips after all: a cut inside that
 * write can lose the target's entry, or leave a run mount refuses
 * (TFS_ERR_CORRUPT).  A byte-tearing one returns TFS_ERR_NOSPACE.
 */
#define TFS_RENAME_FLIP \
    (TIKU_TFS_SECT > 4u || TIKU_NVM_MEDIA_TEAR == TIKU_NVM_TEAR_NONE)

/** @brief Content bytes a run of @p span slots holds (span 1: SLOT_DATA). */
#define TFS_RUN_CAP(span)  ((size_t)(span) * TFS_SLOT_BYTES - TFS_SL_DATA)

/*---------------------------------------------------------------------------*/
/* LOW-LEVEL ACCESS                                                          */
/*---------------------------------------------------------------------------*/

/** @brief Alignment-safe 32-bit read at @p off from the extent at @p base. */
static uint32_t rd32_at(const uint8_t *base, size_t off)
{
    uint32_t v;
    const uint8_t *address = base + off;
#if (TIKU_S31_OWNED_FLASH + 0)
    address = tiku_tfs_metadata_view(address, sizeof v);
#endif
    memcpy(&v, address, sizeof v);
    return v;
}

/** @brief Alignment-safe 32-bit read from the store at @p off. */
static uint32_t rd32(tiku_tfs_t *fs, size_t off)
{
    return rd32_at(fs->be->base, off);
}

/**
 * @brief Backend write of @p n bytes at @p off; TFS_OK or TFS_ERR_IO.
 */
static int wr(tiku_tfs_t *fs, size_t off, const void *p, size_t n)
{
    return (fs->be->write(fs->be, off, p, n) == 0) ? TFS_OK : TFS_ERR_IO;
}

/**
 * @brief Backend write of a 32-bit word @p v at offset @p off.
 */
static int wr32(tiku_tfs_t *fs, size_t off, uint32_t v)
{
    return wr(fs, off, &v, sizeof v);
}

/** @brief Byte offset of directory entry @p i. */
static size_t dirent_off(unsigned i) { return TFS_DIR_OFF + (size_t)i * TFS_DE_BYTES; }
/** @brief Byte offset of data slot @p s. */
static size_t slot_off(tiku_tfs_t *fs, unsigned s)
{
    return (size_t)fs->data_off + (size_t)s * TFS_SLOT_BYTES;
}

/** @brief Gate word of dirent @p i; TFS_GATE when the entry is live. */
static uint32_t de_gate(tiku_tfs_t *fs, unsigned i) { return rd32(fs, dirent_off(i) + TFS_DE_GATE); }
/** @brief Raw run word of dirent @p i (first | span<<16). */
static uint32_t de_run(tiku_tfs_t *fs, unsigned i) { return rd32(fs, dirent_off(i) + TFS_DE_SLOT); }
/** @brief First slot of dirent @p i's run. */
static unsigned de_first(tiku_tfs_t *fs, unsigned i) { return TFS_RUN_FIRST(de_run(fs, i)); }
/** @brief Slot count of dirent @p i's run. */
static unsigned de_span(tiku_tfs_t *fs, unsigned i) { return TFS_RUN_SPAN(de_run(fs, i)); }
/** @brief Pointer to the NUL-padded name of directory entry @p i. */
static const char *de_name_at(const uint8_t *base, unsigned i)
{
    const uint8_t *address = base + dirent_off(i) + TFS_DE_NAME;
#if (TIKU_S31_OWNED_FLASH + 0)
    _Static_assert(TFS_SB_BYTES % TFS_DE_BYTES == 0 &&
                   TIKU_TFS_SECT % TFS_DE_BYTES == 0,
                   "Mapped metadata must fit within a sector");
    address = tiku_tfs_metadata_view(address, TIKU_TFS_NAME_MAX);
#endif
    return (const char *)address;
}

/** @brief Pointer to the name of entry @p i in the store. */
static const char *de_name(tiku_tfs_t *fs, unsigned i)
{
    return de_name_at(fs->be->base, i);
}
/**
 * @brief Length field of data slot @p s; 0 for an index past the data region.
 */
static uint32_t sl_len(tiku_tfs_t *fs, unsigned s)
{
    /* list and list_dir pass de_first() unchecked, so a corrupt dirent could
     * index past the data region: an out-of-range slot reads as length 0.
     * run_check() validates the index for every other caller. */
    if (s >= fs->nslots) {
        return 0u;
    }
    return rd32(fs, slot_off(fs, s) + TFS_SL_LEN);
}
/**
 * @brief Pointer to the content bytes of data slot @p s in the NVM region.
 */
static const uint8_t *sl_data(tiku_tfs_t *fs, unsigned s)
{
    return fs->be->base + slot_off(fs, s) + TFS_SL_DATA;
}

/** @brief Mark slot @p i used in the in-RAM allocation map @p bm. */
static void bm_set(uint8_t *bm, unsigned i) { bm[i >> 3] |= (uint8_t)(1u << (i & 7u)); }
/** @brief Mark slot @p i free in the allocation map @p bm. */
static void bm_clr(uint8_t *bm, unsigned i) { bm[i >> 3] &= (uint8_t)~(1u << (i & 7u)); }
/** @brief Whether slot @p i is marked used in the allocation map @p bm. */
static int  bm_get(const uint8_t *bm, unsigned i) { return (bm[i >> 3] >> (i & 7u)) & 1u; }

/**
 * @brief Look up a file by exact name in the directory.
 *
 * Scans every directory entry for a live (gated) dirent whose name matches.
 *
 * @param name  NUL-terminated file name to match.
 * @return      Directory index of the match, or -1 if not found.
 */
static int tfs_find(tiku_tfs_t *fs, const char *name)
{
    unsigned i;
    for (i = 0; i < fs->nfiles; i++) {
        if (de_gate(fs, i) == TFS_GATE && strcmp(de_name(fs, i), name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/**
 * @brief Find the first non-live directory entry at or after @p from,
 *        wrapping past the last entry to the first.
 *
 * @return  Its index, or -1 if the directory is full.
 */
static int free_dirent_from(tiku_tfs_t *fs, unsigned from)
{
    unsigned i = (from < fs->nfiles) ? from : 0u;
    unsigned k;

    for (k = 0; k < fs->nfiles; k++) {
        if (de_gate(fs, i) != TFS_GATE) {
            return (int)i;
        }
        if (++i == fs->nfiles) {
            i = 0u;
        }
    }
    return -1;
}

/**
 * @brief Find the entry a new file takes: the lowest free one, or with
 *        TIKU_TFS_ROTATE the first free one from fs->de_next, which follows
 *        the last entry stamped or, after a mount, the highest live one.
 *
 * @return  Its index, or -1 if the directory is full.
 */
static int free_dirent(tiku_tfs_t *fs)
{
    return free_dirent_from(fs, TIKU_TFS_ROTATE ? fs->de_next : 0u);
}

/** @brief First slot of the lowest live run longer than one slot; nslots if
 *         there is none. */
static unsigned long_floor(tiku_tfs_t *fs)
{
    unsigned i, lo = fs->nslots;

    for (i = 0; i < fs->nfiles; i++) {
        if (de_gate(fs, i) == TFS_GATE && de_span(fs, i) > 1u &&
            de_first(fs, i) < lo) {
            lo = de_first(fs, i);
        }
    }
    return lo;
}

/**
 * @brief Find @p span contiguous free data slots.
 *
 * A longer run goes as high as it fits.  A one-slot run takes the lowest free
 * slot; rotating, the first free one from @p from below every long run,
 * wrapping, else the lowest free slot anywhere.
 *
 * @return  Index of the run's first slot, or -1 if no such run exists.
 */
static int free_run(tiku_tfs_t *fs, unsigned span, unsigned from)
{
    unsigned s, k;

    if (span == 0u || span > fs->nslots) {
        return -1;
    }
    if (span == 1u) {
        if (TIKU_TFS_ROTATE) {
            unsigned top = long_floor(fs);

            s = (from < top) ? from : 0u;
            for (k = 0u; k < top; k++) {
                if (!bm_get(fs->slot_used, s)) {
                    return (int)s;
                }
                if (++s == top) {
                    s = 0u;
                }
            }
        }
        for (s = 0; s < fs->nslots; s++) {
            if (!bm_get(fs->slot_used, s)) {
                return (int)s;
            }
        }
        return -1;
    }
    /* Top-down: the highest start first, then back one slot at a time. */
    for (s = fs->nslots - span + 1u; s-- > 0u; ) {
        for (k = 0u; k < span; k++) {
            if (bm_get(fs->slot_used, s + k)) {
                break;
            }
        }
        if (k == span) {
            return (int)s;
        }
    }
    return -1;
}

/**
 * @brief Mark every slot of a run allocated / free.
 *
 * Clamps the run to the slot array first, so `first + k` cannot wrap.  Some
 * callers pass a run word read from a dirent without run_check(); a corrupt
 * `first` marks nothing, and a corrupt span stops at the last slot.
 */
static void run_mark(tiku_tfs_t *fs, unsigned first, unsigned span, int used)
{
    unsigned k;

    if (first >= fs->nslots) {
        return;                                /* corrupt run word: ignore */
    }
    if (span > fs->nslots - first) {
        span = fs->nslots - first;
    }
    for (k = 0u; k < span; k++) {
        if (used) {
            bm_set(fs->slot_used, first + k);
        } else {
            bm_clr(fs->slot_used, first + k);
        }
    }
}

/** @brief Slots needed to hold @p len content bytes (never fewer than one). */
static unsigned run_span_for(size_t len)
{
    unsigned span = 1u;
    while (TFS_RUN_CAP(span) < len) {
        span++;
    }
    return span;
}

/**
 * @brief Validate dirent @p i's run word; return its first slot and length.
 *
 * Read, map, stat and mount validate through this.  The bound is written as
 * `span > nslots - first`: `first + span` can wrap in a 16-bit unsigned
 * (MSP430) for a corrupt word and index fs->slot_used out of bounds.
 *
 * @param i      Directory index (caller has already confirmed the gate).
 * @param first  Out: index of the run's first slot.  May be NULL.
 * @param len    Out: content length from the first slot's length word.  May be
 *               NULL.
 * @return TFS_OK, or TFS_ERR_CORRUPT if the run or the length is inconsistent.
 */
static int run_check(tiku_tfs_t *fs, unsigned i, unsigned *first, uint32_t *len)
{
    unsigned f  = de_first(fs, i);
    unsigned sp = de_span(fs, i);
    uint32_t n;

    if (sp == 0u || f >= fs->nslots || sp > fs->nslots - f) {
        return TFS_ERR_CORRUPT;
    }
    n = sl_len(fs, f);
    if ((size_t)n > TFS_RUN_CAP(sp)) {
        return TFS_ERR_CORRUPT;
    }
    if (first != NULL) {
        *first = f;
    }
    if (len != NULL) {
        *len = n;
    }
    return TFS_OK;
}

/**
 * @brief Write entry @p i's run word and name in one write; its gate is not
 *        touched, so a free entry stays free.
 *
 * @param name  NUL-terminated, shorter than TIKU_TFS_NAME_MAX
 * @return TFS_OK or TFS_ERR_IO
 */
static int de_record(tiku_tfs_t *fs, unsigned i, const char *name, uint32_t run)
{
    uint8_t b[4u + TIKU_TFS_NAME_MAX];

    memcpy(b, &run, 4u);
    memset(b + 4u, 0, TIKU_TFS_NAME_MAX);
    memcpy(b + 4u, name, strlen(name));
    return wr(fs, dirent_off(i) + TFS_DE_SLOT, b, sizeof b) ? TFS_ERR_IO : TFS_OK;
}

/** @brief Write entry @p i's gate, the commit point of a stamp. @return TFS_OK
 *         or TFS_ERR_IO */
static int de_open(tiku_tfs_t *fs, unsigned i)
{
    if (wr32(fs, dirent_off(i) + TFS_DE_GATE, TFS_GATE)) {
        return TFS_ERR_IO;
    }
    if (TIKU_TFS_ROTATE) {
        fs->de_next = (uint16_t)((i + 1u < fs->nfiles) ? i + 1u : 0u);
    }
    return TFS_OK;
}

/**
 * @brief Walk forward from live entry @p k of the @p n at @p base over
 *        consecutive live entries, wrapping, to the next one with its name.
 * @return Its index, or @p k when the walk meets a free entry or comes round
 */
static unsigned de_next_same(const uint8_t *base, unsigned n, unsigned k)
{
    const char *name = de_name_at(base, k);
    unsigned j = k;

    for (;;) {
        if (++j == n) {
            j = 0u;
        }
        if (j == k || rd32_at(base, dirent_off(j) + TFS_DE_GATE) != TFS_GATE) {
            return k;
        }
        if (strncmp(name, de_name_at(base, j), TIKU_TFS_NAME_MAX) == 0) {
            return j;
        }
    }
}

/**
 * @brief Whether live entry @p k of the @p n at @p base is superseded: another
 *        entry of its name follows it.
 */
static int de_superseded(const uint8_t *base, unsigned n, unsigned k)
{
    unsigned j = de_next_same(base, n, k);

    /*
     * A rotating replace stamps the first free entry after the file's own and
     * then clears the old one, so after a cut between the two the walk from the
     * older entry meets the newer.  The walk back meets a free entry, unless
     * the replace took the last one; then each follows the other, and the entry
     * with the higher index stays: the old content or the new one, for a
     * replace that never returned.
     */
    return j != k && (j > k || de_next_same(base, n, j) != k);
}

/** @brief Whether entry @p i of the store at @p base is live. */
static int de_live_at(const uint8_t *base, unsigned i)
{
    return rd32_at(base, dirent_off(i) + TFS_DE_GATE) == TFS_GATE;
}

/** @brief The run word of entry @p i of the store at @p base. */
static uint32_t de_run_at(const uint8_t *base, unsigned i)
{
    return rd32_at(base, dirent_off(i) + TFS_DE_SLOT);
}

/** @brief Whether entries @p a and @p b of the store at @p base share a name. */
static int de_same_name(const uint8_t *base, unsigned a, unsigned b)
{
    return strncmp(de_name_at(base, a), de_name_at(base, b), TIKU_TFS_NAME_MAX) == 0;
}

/**
 * @brief Whether live entry @p k of the @p n at @p base is a cut rename's
 *        result: another live entry shares its run with the tag before its own.
 */
static int de_rename_result(const uint8_t *base, unsigned n, unsigned k)
{
    uint32_t rk = de_run_at(base, k);
    unsigned j;

    for (j = 0u; j < n; j++) {
        if (j != k && de_live_at(base, j) && rk == TFS_RUN_NEXT(de_run_at(base, j))) {
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Whether live entry @p k of the @p n at @p base is one a cut rename
 *        replaces: the rename's source, or the old entry of its result's name.
 *
 * Read by the probe, which writes nothing; mount clears these entries
 * (tfs_settle()).
 */
static int de_rename_loser(const uint8_t *base, unsigned n, unsigned k)
{
    uint32_t next = TFS_RUN_NEXT(de_run_at(base, k));
    unsigned j;

    for (j = 0u; j < n; j++) {
        if (j == k || !de_live_at(base, j)) {
            continue;
        }
        if (de_run_at(base, j) == next ||
            (de_same_name(base, j, k) && de_rename_result(base, n, j))) {
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Finish a rename a power cut interrupted after its commit: of two
 *        live entries sharing a run, the one whose tag follows the other's is
 *        the result.
 *
 * Another live entry with the result's name is cleared, then the source, in
 * the rename's own order; a pair whose tags do not follow is left for the map
 * build to refuse.  fs->slot_used is scratch here; the map build clears it.
 *
 * @return TFS_OK, or TFS_ERR_IO when a gate could not be cleared
 */
static int tfs_settle(tiku_tfs_t *fs)
{
    const uint8_t *base = fs->be->base;
    unsigned i, j, k, f, src, res;
    uint32_t ri, rj;

    memset(fs->slot_used, 0, sizeof fs->slot_used);
    for (i = 0u; i < fs->nfiles; i++) {
        if (!de_live_at(base, i)) {
            continue;
        }
        f = de_first(fs, i);
        if (f >= fs->nslots) {
            continue;                     /* the map build refuses the run */
        }
        if (!bm_get(fs->slot_used, f)) {
            bm_set(fs->slot_used, f);
            continue;
        }
        for (j = 0u; j < i; j++) {
            if (de_live_at(base, j) && de_first(fs, j) == f) {
                break;
            }
        }
        if (j == i) {
            continue;                     /* its claimant was cleared here */
        }
        ri = de_run(fs, i);
        rj = de_run(fs, j);
        if (ri == TFS_RUN_NEXT(rj)) {
            res = i;
            src = j;
        } else if (rj == TFS_RUN_NEXT(ri)) {
            res = j;
            src = i;
        } else {
            continue;                     /* the map build refuses the pair */
        }
        for (k = 0u; k < fs->nfiles; k++) {
            if (k != res && k != src && de_live_at(base, k) &&
                de_same_name(base, k, res) &&
                wr32(fs, dirent_off(k) + TFS_DE_GATE, 0u)) {
                return TFS_ERR_IO;
            }
        }
        if (wr32(fs, dirent_off(src) + TFS_DE_GATE, 0u)) {
            return TFS_ERR_IO;
        }
    }
    return TFS_OK;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/

size_t tiku_tfs_region_size(void)
{
    return TFS_MIN_REGION;
}

/**
 * @brief Largest file count whose store fits in an extent of @p ext bytes.
 *
 * The closed form charges a full sector of directory padding and can come out
 * one file short; the loops then raise n while the next file fits and lower
 * it while n does not.
 *
 * @param ext Extent in bytes.
 * @return File count, clamped to the addressing ceiling; 0 if nothing fits.
 */
static unsigned tfs_fit(size_t ext)
{
    unsigned n;

    if (ext <= (size_t)TFS_SB_BYTES + TFS_SLOT_BYTES) {
        return 0u;
    }
    n = (unsigned)((ext - TFS_SB_BYTES - TFS_SLOT_BYTES - (TIKU_TFS_SECT - 1u)) /
                   (TFS_DE_BYTES + TFS_SLOT_BYTES));
    if (n > (unsigned)TIKU_TFS_MAX_SLOTS - 1u) {
        n = (unsigned)TIKU_TFS_MAX_SLOTS - 1u;      /* ceiling: bitmap bound */
    }
    /* Climb while the next file still fits, then back off on overshoot. */
    while (n + 1u <= (unsigned)TIKU_TFS_MAX_SLOTS - 1u &&
           TIKU_TFS_EXTENT_FOR_SLOTS(n + 1u) <= ext) {
        n++;
    }
    while (n > 0u && TIKU_TFS_EXTENT_FOR_SLOTS(n) > ext) {
        n--;
    }
    return n;
}

/** @brief The two geometry values that depend on the extent. */
typedef struct {
    uint16_t nfiles;
    uint32_t data_off;
} tfs_geom_t;

/** @brief Geometry for an extent of @p ext bytes.  Returns 0 if too small. */
static int tfs_geom_for(size_t ext, tfs_geom_t *g)
{
    unsigned n = tfs_fit(ext);

    if (n < (unsigned)TIKU_TFS_MIN_SLOTS) {
        return 0;               /* carve below what this class promises */
    }
    g->nfiles   = (uint16_t)n;
    g->data_off = (uint32_t)TIKU_TFS_DATA_OFF_FOR(n);
    return 1;
}

/** @brief Adopt the geometry for @p ext; 0 if the extent is too small. */
static int tfs_derive(tiku_tfs_t *fs, size_t ext)
{
    tfs_geom_t g;

    if (!tfs_geom_for(ext, &g)) {
        return 0;
    }
    fs->nfiles   = g.nfiles;
    fs->nslots   = (uint16_t)(g.nfiles + 1u);
    fs->data_off = g.data_off;
    return 1;
}

/** @brief Descriptor value for word @p w under geometry @p g. */
static uint32_t tfs_word_for(const tfs_geom_t *g, unsigned w)
{
    switch (w) {
    case TFS_SB_VER_W:   return (uint32_t)TFS_FMT_VERSION;
    case TFS_SB_FILES_W: return (uint32_t)g->nfiles;
    case TFS_SB_SLOT_W:  return (uint32_t)TFS_SLOT_BYTES;
    case TFS_SB_NAME_W:  return (uint32_t)TIKU_TFS_NAME_MAX;
    case TFS_SB_SECT_W:  return (uint32_t)TIKU_TFS_SECT;
    case TFS_SB_DE_W:    return (uint32_t)TFS_DE_BYTES;
    case TFS_SB_DATA_W:  return g->data_off;
    default:             return 0u;              /* word 0, the magic */
    }
}

/** @brief This store's geometry descriptor value for word @p w. */
static uint32_t tfs_sb_word(tiku_tfs_t *fs, unsigned w)
{
    tfs_geom_t g;

    g.nfiles   = fs->nfiles;
    g.data_off = fs->data_off;
    return tfs_word_for(&g, w);
}

/**
 * @brief Whether the stored descriptor matches the geometry this build derives.
 *
 * Compared word by word (the version may also read TFS_FMT_RENAMED); mount
 * returns TFS_ERR_GEOMETRY on any difference.  The magic, the "formatted"
 * flag written last so a torn format does not look complete, is excluded.
 *
 * @return 1 on a match, 0 otherwise.
 */
static int tfs_sb_matches(tiku_tfs_t *fs)
{
    unsigned w;
    for (w = 1u; w < TFS_SB_WORDS; w++) {
        uint32_t v = rd32(fs, w * 4u);
        if (v != tfs_sb_word(fs, w) &&
            !(w == TFS_SB_VER_W && v == TFS_FMT_RENAMED)) {
            return 0;
        }
    }
    return 1;
}

/** @brief Write the descriptor, then the magic; non-zero on an IO error. */
static int tfs_sb_write(tiku_tfs_t *fs)
{
    unsigned w;
    for (w = 1u; w < TFS_SB_WORDS; w++) {
        if (wr32(fs, w * 4u, tfs_sb_word(fs, w))) {
            return 1;
        }
    }
    /* Magic last: it is the commit point for the whole descriptor. */
    return wr32(fs, TFS_SB_MAGIC_W * 4u, TFS_MAGIC) ? 1 : 0;
}

int tiku_tfs_format(tiku_tfs_t *fs)
{
    unsigned i;
    if (fs == NULL || fs->be == NULL || fs->be->base == NULL) {
        return TFS_ERR_INVAL;
    }
    if (tfs_held(fs)) return TFS_ERR_BUSY;
    if (!tfs_derive(fs, fs->be->size)) {
        return TFS_ERR_NOSPACE;
    }
    /* An open streamed write commits into this directory, so format returns
     * TFS_ERR_BUSY while one is open. */
    if (fs->wr_open || tfs_held(fs)) {
        return TFS_ERR_BUSY;
    }
    /* The magic is cleared first.  The descriptor spans several words, and a
     * power cut while it is rewritten leaves it half old and half new; with
     * the magic cleared, such a store reads as no store and does not mount at
     * the wrong offsets.  From this write until the new superblock is in place
     * no store is mounted, so a failed format takes no file. */
    fs->mounted = 0;
    if (wr32(fs, TFS_SB_MAGIC_W * 4u, 0u)) {
        return TFS_ERR_IO;
    }
    /* Clear live directory entries before stamping the superblock. */
    for (i = 0; i < fs->nfiles; i++) {
        if (TIKU_TFS_SECT > 4u && de_gate(fs, i) != TFS_GATE) continue;
        if (wr32(fs, dirent_off(i) + TFS_DE_GATE, 0u)) {
            return TFS_ERR_IO;
        }
    }
    if (tfs_sb_write(fs)) {
        return TFS_ERR_IO;
    }
    memset(fs->slot_used, 0, sizeof fs->slot_used);
    if (TIKU_TFS_ROTATE) {
        fs->de_next = 0u;
        fs->sl_next = 0u;
    }
    fs->mounted = 1;
    return TFS_OK;
}

int tiku_tfs_mount(tiku_tfs_t *fs, tiku_nvm_backend_t *be)
{
    unsigned i;
    if (fs == NULL || be == NULL || be->base == NULL || be->write == NULL) {
        return TFS_ERR_INVAL;
    }
    if (tfs_handle_held(fs) || tfs_backing_held(be)) return TFS_ERR_BUSY;
    fs->be = be;
    fs->mounted = 0;
    fs->wr_open = 0;          /* a remount abandons any half-open writer */
    /* Derive before reading the superblock: every offset below, including the
     * superblock comparison's own view of the directory, depends on it. */
    if (!tfs_derive(fs, be->size)) {
        return TFS_ERR_NOSPACE;
    }
    if (rd32(fs, TFS_SB_MAGIC_W * 4u) != TFS_MAGIC) {
        return TFS_ERR_NOSTORE;
    }
    if (!tfs_sb_matches(fs)) {
        return TFS_ERR_GEOMETRY;
    }
    if (rd32(fs, TFS_SB_VER_W * 4u) == TFS_FMT_RENAMED && tfs_settle(fs) != TFS_OK) {
        return TFS_ERR_IO;
    }
    /* A cut between a rotating replace's two gate writes leaves the file's old
     * entry live beside the new one.  Its gate is cleared before the map is
     * built, so its run reads as free. */
    if (TIKU_TFS_ROTATE) {
        for (i = 0; i < fs->nfiles; i++) {
            if (de_gate(fs, i) == TFS_GATE &&
                de_superseded(be->base, fs->nfiles, i) &&
                wr32(fs, dirent_off(i) + TFS_DE_GATE, 0u)) {
                return TFS_ERR_IO;
            }
        }
    }
    /* Rebuild the data-slot allocation map from the live directory.  Every
     * run is bounds-checked and claimed slot by slot; two files that claim one
     * slot fail the mount with TFS_ERR_CORRUPT. */
    memset(fs->slot_used, 0, sizeof fs->slot_used);
    if (TIKU_TFS_ROTATE) {
        fs->de_next = 0u;
        fs->sl_next = 0u;
    }
    for (i = 0; i < fs->nfiles; i++) {
        if (de_gate(fs, i) == TFS_GATE) {
            unsigned first;
            unsigned span;
            unsigned k;
            if (run_check(fs, i, &first, NULL) != TFS_OK) {
                return TFS_ERR_CORRUPT;
            }
            span = de_span(fs, i);
            for (k = 0u; k < span; k++) {
                if (bm_get(fs->slot_used, first + k)) {
                    return TFS_ERR_CORRUPT;     /* two names own one slot */
                }
                bm_set(fs->slot_used, first + k);
            }
            if (TIKU_TFS_ROTATE) {
                /* New files start after the highest live entry and run. */
                fs->de_next = (uint16_t)(i + 1u);
                fs->sl_next = (uint16_t)(first + span);
            }
        }
    }
    fs->mounted = 1;
    return TFS_OK;
}

/**
 * @brief Settle a synchronous commit whose write reported an error: it may
 *        have landed all the same.
 *
 * The directory then names the new run or still the old one, so neither can
 * be freed from here.  The store is mounted again and its map rebuilt from the
 * directory as the medium holds it; it stays unmounted when that mount fails.
 *
 * @return TFS_ERR_IO, the commit's result
 */
static int tfs_unsure(tiku_tfs_t *fs)
{
    fs->mounted = 0;
    fs->wr_open = 0;
    (void)tiku_tfs_mount(fs, fs->be);
    return TFS_ERR_IO;
}

int tiku_tfs_init(tiku_tfs_t *fs, tiku_nvm_backend_t *be)
{
    if (fs == NULL || be == NULL || be->base == NULL || be->write == NULL) {
        return TFS_ERR_INVAL;
    }
    if (tfs_handle_held(fs) || tfs_backing_held(be)) return TFS_ERR_BUSY;
    fs->be = be;
    fs->mounted = 0;
    fs->wr_open = 0;
    return tiku_tfs_format(fs);
}

/**
 * @brief Classify the store at @p base; @p full also counts live entries.
 *
 * Every count read from the medium is clamped to what @p size can hold
 * before it indexes anything.
 */
static void tfs_classify(const uint8_t *base, size_t size, int full,
                         tiku_tfs_probe_t *out)
{
    tfs_geom_t g;
    uint32_t   w[TFS_SB_WORDS];
    unsigned   i;
    int        match = 1;
    size_t     scan = 0u;
    size_t     fits;
    size_t     k;

    memset(out, 0, sizeof *out);
    if (!tfs_geom_for(size, &g)) {
        out->kind = TFS_PROBE_TOOSMALL;
        return;
    }
    for (i = 0u; i < TFS_SB_WORDS; i++) {
        w[i] = rd32_at(base, (size_t)i * 4u);
        if (i != TFS_SB_MAGIC_W && w[i] != tfs_word_for(&g, i) &&
            !(i == TFS_SB_VER_W && w[i] == TFS_FMT_RENAMED)) {
            match = 0;
        }
    }
    fits = (size - TFS_SB_BYTES) / TFS_DE_BYTES;
    if (w[TFS_SB_MAGIC_W] == TFS_MAGIC) {
        out->version = w[TFS_SB_VER_W];
        out->nfiles  = w[TFS_SB_FILES_W];
        out->kind = (w[TFS_SB_VER_W] != TFS_FMT_VERSION &&
                     w[TFS_SB_VER_W] != TFS_FMT_RENAMED) ? TFS_PROBE_VERSION
                  : match ? TFS_PROBE_COMPATIBLE : TFS_PROBE_GEOMETRY;
        scan = ((size_t)w[TFS_SB_FILES_W] < fits) ? (size_t)w[TFS_SB_FILES_W]
                                                   : fits;
    } else {
        out->nfiles = g.nfiles;
        out->kind   = match ? TFS_PROBE_TORN : TFS_PROBE_BLANK;
        scan = g.nfiles;
    }
    if (!full) {
        return;
    }
    for (k = 0u; k < scan && out->live < 0xFFFFu; k++) {
        size_t de = TFS_DIR_OFF + k * TFS_DE_BYTES;

        if (rd32_at(base, de + TFS_DE_GATE) != TFS_GATE) {
            continue;
        }
        if (TIKU_TFS_ROTATE && out->kind == TFS_PROBE_COMPATIBLE &&
            de_superseded(base, (unsigned)scan, (unsigned)k)) {
            continue;                    /* mount clears it */
        }
        if (out->kind == TFS_PROBE_COMPATIBLE && w[TFS_SB_VER_W] == TFS_FMT_RENAMED &&
            de_rename_loser(base, (unsigned)scan, (unsigned)k)) {
            continue;                    /* mount clears it */
        }
        out->live++;
        if (out->kind == TFS_PROBE_COMPATIBLE) {
            uint32_t run = rd32_at(base, de + TFS_DE_SLOT);
            unsigned f = TFS_RUN_FIRST(run), sp = TFS_RUN_SPAN(run);
            uint32_t n;

            if (sp == 0u || f > g.nfiles || sp > g.nfiles + 1u - f) {
                continue;                /* mount returns TFS_ERR_CORRUPT */
            }
            n = rd32_at(base, g.data_off + (size_t)f * TFS_SLOT_BYTES + TFS_SL_LEN);
            if ((size_t)n <= TFS_RUN_CAP(sp)) {
                out->bytes += n;
            }
        }
    }
    if (out->kind == TFS_PROBE_BLANK && out->live != 0u) {
        out->kind = TFS_PROBE_TORN;          /* entries outlived their header */
    }
    if (out->kind == TFS_PROBE_BLANK) {
        /* Blank needs every byte equal to base[0], and base[0] 0x00 or 0xFF;
         * any other content is TFS_PROBE_UNKNOWN. */
        uint8_t fill = base[0];
        if (fill != 0u && fill != 0xFFu) {
            out->kind = TFS_PROBE_UNKNOWN;
        } else {
            for (k = 1u; k < size; k++) {
                if (base[k] != fill) {
                    out->kind = TFS_PROBE_UNKNOWN;
                    break;
                }
            }
        }
    }
}

int tiku_tfs_probe(const tiku_nvm_backend_t *be, tiku_tfs_probe_t *out)
{
    if (be == NULL || be->base == NULL || out == NULL) {
        return TFS_ERR_INVAL;
    }
    tfs_classify(be->base, be->size, 1, out);
    return TFS_OK;
}

int tiku_tfs_locate(const tiku_nvm_backend_t *region, size_t step,
                    tiku_tfs_cand_t *out, int max)
{
    size_t off = 0u;
    int    n = 0;

    if (region == NULL || region->base == NULL || step == 0u) {
        return TFS_ERR_INVAL;
    }
    while (off < region->size && region->size - off >= TFS_MIN_REGION) {
        tiku_tfs_probe_t p;

        tfs_classify(region->base + off, region->size - off, 0, &p);
        if (p.kind != TFS_PROBE_BLANK && p.kind != TFS_PROBE_TOOSMALL) {
            if (out != NULL && n < max) {
                out[n].off  = (uint32_t)off;
                out[n].kind = p.kind;
            }
            n++;
        }
        if (step > region->size - off) {
            break;
        }
        off += step;
    }
    return n;
}

int tiku_tfs_may_provision(const tiku_nvm_backend_t *region, size_t base_off,
                           size_t step)
{
    tiku_nvm_backend_t at;
    tiku_tfs_probe_t   p;

    if (region == NULL || region->base == NULL || base_off >= region->size) {
        return 0;
    }
    at = *region;
    at.base = region->base + base_off;
    at.size = region->size - base_off;
    if (tiku_tfs_probe(&at, &p) != TFS_OK || p.kind != TFS_PROBE_BLANK) {
        return 0;
    }
    /* The bytes before base_off must hold the same fill, so a 1 means the
     * whole backing region is blank.  A 1 grants no ownership: region-backed
     * /data records ownership separately. */
    (void)step;
    if (base_off != 0u) {
        size_t i;
        for (i = 0u; i < base_off; i++) {
            if (region->base[i] != at.base[0]) {
                return 0;
            }
        }
    }
    return 1;
}

const char *tiku_tfs_probe_name(tfs_probe_kind_t kind)
{
    switch (kind) {
    case TFS_PROBE_COMPATIBLE: return "compatible";
    case TFS_PROBE_BLANK:      return "blank";
    case TFS_PROBE_TORN:       return "torn";
    case TFS_PROBE_GEOMETRY:   return "geometry";
    case TFS_PROBE_VERSION:    return "version";
    case TFS_PROBE_TOOSMALL:   return "too small";
    case TFS_PROBE_UNKNOWN:    return "unknown nonblank data";
    }
    return "unknown";
}

int tiku_tfs_create(tiku_tfs_t *fs, const char *name)
{
    size_t nl;
    int i, s;

    if (fs == NULL || !fs->mounted || name == NULL) {
        return TFS_ERR_INVAL;
    }
    /* An open stream's commit needs a free directory entry, so create returns
     * TFS_ERR_BUSY while one is open. */
    if (fs->wr_open || tfs_held(fs)) return TFS_ERR_BUSY;
    nl = strlen(name);
    if (nl == 0 || nl >= TIKU_TFS_NAME_MAX) {
        return TFS_ERR_NAMELEN;
    }
    if (tfs_find(fs, name) >= 0) {
        return TFS_ERR_EXISTS;
    }
    i = free_dirent(fs);
    if (i < 0) {
        return TFS_ERR_NOSPACE;
    }
    s = free_run(fs, 1u, fs->sl_next);          /* empty file: one slot */
    if (s < 0) {
        return TFS_ERR_NOSPACE;
    }
    if (wr32(fs, slot_off(fs, (unsigned)s) + TFS_SL_LEN, 0u) ||
        de_record(fs, (unsigned)i, name, TFS_RUN_MAKE((unsigned)s, 1u))) {
        return TFS_ERR_IO;                     /* the entry is still free */
    }
    if (de_open(fs, (unsigned)i)) {
        return tfs_unsure(fs);
    }
    bm_set(fs->slot_used, (unsigned)s);
    if (TIKU_TFS_ROTATE) {
        fs->sl_next = (uint16_t)(s + 1);
    }
    return TFS_OK;
}

int tiku_tfs_open_w(tiku_tfs_t *fs, tiku_tfs_wr_t *w,
                    const char *name, size_t max_len)
{
    unsigned span;
    size_t   nl;
    int      r, i;

    if (fs == NULL || !fs->mounted || w == NULL || name == NULL) {
        return TFS_ERR_INVAL;
    }
    if (max_len > TIKU_TFS_FILE_MAX) {
        return TFS_ERR_TOOBIG;
    }
    nl = strlen(name);
    if (nl == 0 || nl >= TIKU_TFS_NAME_MAX) {
        return TFS_ERR_NAMELEN;
    }
    /* A new name needs a free directory entry: a full directory fails here
     * with TFS_ERR_NOSPACE, and commit checks again. */
    i = tfs_find(fs, name);
    if (i < 0 && free_dirent(fs) < 0) {
        return TFS_ERR_NOSPACE;
    }
    /*
     * One writer at a time.  A streamed write spans many calls with yields
     * between them, and two interleaved writers would stage into each other's
     * run or race the dirent flip, so a second writer gets TFS_ERR_BUSY at
     * once; the check never blocks.  read, map and stat ignore the interlock;
     * tiku_tfs_hold() returns TFS_ERR_BUSY until the stream commits or aborts.
     */
    if (fs->wr_open || tfs_held(fs)) {
        return TFS_ERR_BUSY;
    }

    span = run_span_for(max_len);
#if defined(PLATFORM_MSP430)
    /*
     * MSP430 keeps one slot per file.  The commit point is the 32-bit run
     * word (first | span<<16), and a 32-bit store is two instructions on this
     * 16-bit CPU, so the commit is atomic only while the high half never
     * changes, that is while every span is 1.  A torn flip of a longer span
     * leaves an inconsistent run, and mount rejects the whole store for it.
     */
    if (span > 1u) {
        return TFS_ERR_TOOBIG;
    }
#endif
    /* A rotating replace looks for the slot after the file's own. */
    r = free_run(fs, span, (TIKU_TFS_ROTATE && i >= 0)
                           ? de_first(fs, (unsigned)i) + 1u : fs->sl_next);
    if (r < 0) {
        return TFS_ERR_NOSPACE;
    }
    if (TIKU_TFS_ROTATE && span == 1u) {
        fs->sl_next = (uint16_t)(r + 1);
    }
    /* Reserve in the RAM map so nothing else takes the run mid-stream.  The
     * reservation is RAM-only: after a power cut before commit, the next mount
     * rebuilds the map from live dirents, none of which reference the staged
     * run, so the run is free again. */
    run_mark(fs, (unsigned)r, span, 1);
    w->fs     = fs;
    w->first  = (unsigned)r;
    w->span   = span;
    w->cap    = TFS_RUN_CAP(span);
    w->off    = 0u;
    w->active = 1;
    fs->wr_open = 1;
    memset(w->name, 0, sizeof w->name);
    memcpy(w->name, name, nl);
    return TFS_OK;
}

int tiku_tfs_write_chunk(tiku_tfs_wr_t *w, const void *data, size_t len)
{
    if (w == NULL || !w->active || (len && data == NULL)) {
        return TFS_ERR_INVAL;
    }
    if (tfs_held(w->fs)) return TFS_ERR_BUSY;
    if (len > w->cap - w->off) {
        return TFS_ERR_TOOBIG;
    }
    if (len && wr(w->fs, slot_off(w->fs, w->first) + TFS_SL_DATA + w->off, data, len)) {
        return TFS_ERR_IO;
    }
    w->off += len;
    return TFS_OK;
}

int tiku_tfs_commit(tiku_tfs_wr_t *w)
{
    tiku_tfs_t *fs;
    int         i, j;
    unsigned    keep;
    uint32_t    run, old = 0u;

    if (w == NULL || !w->active) {
        return TFS_ERR_INVAL;
    }
    fs = w->fs;
    if (tfs_held(fs)) return TFS_ERR_BUSY;
    if (wr32(fs, slot_off(fs, w->first) + TFS_SL_LEN, (uint32_t)w->off)) {
        return TFS_ERR_IO;
    }
    keep = run_span_for(w->off);        /* the slots the content reached */
    run  = TFS_RUN_MAKE(w->first, keep);
    i = tfs_find(fs, w->name);
    j = -1;
    if (i < 0) {
        j = free_dirent(fs);
        if (j < 0) {
            return TFS_ERR_NOSPACE;            /* directory filled mid-stream */
        }
    } else {
        old = de_run(fs, (unsigned)i);
        if (TIKU_TFS_ROTATE) {
            j = free_dirent_from(fs, (unsigned)i + 1u);
        }
    }
    if (j >= 0) {
        /* A new file, or a rotating replace, which moves the file to the first
         * free entry after its own: the content and its length word are
         * durable before the entry is stamped, and the entry's gate is the one
         * commit point.  A cut before it leaves no new entry. */
        if (de_record(fs, (unsigned)j, w->name, run)) {
            return TFS_ERR_IO;                 /* the entry is still free */
        }
        /* A moved file's old gate is cleared next; after a cut between the
         * two, mount clears it. */
        if (de_open(fs, (unsigned)j) ||
            (i >= 0 && wr32(fs, dirent_off((unsigned)i) + TFS_DE_GATE, 0u))) {
            w->active = 0;
            return tfs_unsure(fs);
        }
    } else {
        /* A replace in place: one aligned word repoints the entry at the new
         * run.  A power cut before it leaves the entry on the old run.  A
         * rotating store comes here with its directory full, and a cut that
         * tears the line can then lose the entry. */
        if (wr32(fs, dirent_off((unsigned)i) + TFS_DE_SLOT, run)) {
            w->active = 0;
            return tfs_unsure(fs);
        }
    }
    if (i >= 0) {
        run_mark(fs, TFS_RUN_FIRST(old), TFS_RUN_SPAN(old), 0);
    }
    /* The reservation's unused tail is freed after the directory names the
     * short run.  The content starts at the run's first slot, so the tail is
     * its high end; the map is RAM only, and a remount derives the same map
     * from the dirent. */
    if (keep < w->span) {
        run_mark(fs, w->first + keep, w->span - keep, 0);
    }
    w->active = 0;
    fs->wr_open = 0;
    return TFS_OK;
}

void tiku_tfs_abort(tiku_tfs_wr_t *w)
{
    if (w != NULL && w->active) {
        run_mark(w->fs, w->first, w->span, 0);
        w->active = 0;
        w->fs->wr_open = 0;          /* release the interlock */
    }
}

int tiku_tfs_write(tiku_tfs_t *fs, const char *name, const void *data, size_t len)
{
    tiku_tfs_wr_t w;
    int           rc;

    if (len != 0u && data == NULL) {
        return TFS_ERR_INVAL;
    }
    rc = tiku_tfs_open_w(fs, &w, name, len);
    if (rc != TFS_OK) {
        return rc;
    }
    rc = tiku_tfs_write_chunk(&w, data, len);
    if (rc == TFS_OK) {
        rc = tiku_tfs_commit(&w);
    }
    if (rc != TFS_OK) {
        tiku_tfs_abort(&w);
    }
    return rc;
}

int tiku_tfs_read(tiku_tfs_t *fs, const char *name, void *buf, size_t max, size_t *out_len)
{
    int i;
    uint32_t s, len;
    size_t n;

    if (fs == NULL || !fs->mounted || name == NULL || (max && buf == NULL)) {
        return TFS_ERR_INVAL;
    }
    i = tfs_find(fs, name);
    if (i < 0) {
        return TFS_ERR_NOTFOUND;
    }
    {
        unsigned f;
        int rc = run_check(fs, (unsigned)i, &f, &len);
        if (rc != TFS_OK) {
            return rc;
        }
        s = f;
    }
    n = (len < max) ? len : max;
    if (n) {
        memcpy(buf, sl_data(fs, (unsigned)s), n);
    }
    if (out_len) {
        *out_len = len;
    }
    return TFS_OK;
}

int tiku_tfs_map(tiku_tfs_t *fs, const char *name, const void **p, size_t *len)
{
    int i;
    uint32_t s;

    if (fs == NULL || !fs->mounted || name == NULL || p == NULL || len == NULL) {
        return TFS_ERR_INVAL;
    }
    i = tfs_find(fs, name);
    if (i < 0) {
        return TFS_ERR_NOTFOUND;
    }
    {
        unsigned f;
        uint32_t n;
        int rc = run_check(fs, (unsigned)i, &f, &n);
        if (rc != TFS_OK) {
            return rc;                 /* a corrupt run sets neither output */
        }
        s = f;
        /* One pointer covers the whole run: only the first slot's length
         * word is metadata, so the content is contiguous across the span. */
        *p = sl_data(fs, (unsigned)s);         /* points into the NVM region */
        *len = n;
    }
    return TFS_OK;
}

int tiku_tfs_delete(tiku_tfs_t *fs, const char *name)
{
    int i;
    uint32_t s;

    if (fs == NULL || !fs->mounted || name == NULL) {
        return TFS_ERR_INVAL;
    }
    /* Like create, open_w and format, delete returns TFS_ERR_BUSY while a
     * stream or a lease is open; mount and init clear the stream interlock. */
    if (fs->wr_open || tfs_held(fs)) {
        return TFS_ERR_BUSY;
    }
    i = tfs_find(fs, name);
    if (i < 0) {
        return TFS_ERR_NOTFOUND;
    }
    s = de_run(fs, (unsigned)i);
    if (wr32(fs, dirent_off((unsigned)i) + TFS_DE_GATE, 0u)) {   /* commit */
        return tfs_unsure(fs);
    }
    run_mark(fs, TFS_RUN_FIRST(s), TFS_RUN_SPAN(s), 0);
    return TFS_OK;
}

/**
 * @brief Where a rename to @p to commits (TFS_RENAME_FLIP).
 *
 * @param t      Out: the live entry named @p to, or -1
 * @param entry  Out: the entry whose write commits: @p t when its run word is
 *               flipped, else a free entry stamped with the result
 * @return TFS_OK, or TFS_ERR_NOSPACE when a stamp finds no free entry
 */
static int rename_entry(tiku_tfs_t *fs, const char *to, int *t, int *entry)
{
    *t = tfs_find(fs, to);
    *entry = *t;
    if (*t < 0 || !TFS_RENAME_FLIP) {
        *entry = free_dirent(fs);
        if (*entry < 0 && TIKU_NVM_MEDIA_TEAR == TIKU_NVM_TEAR_LINE) {
            *entry = *t;
        }
        if (*entry < 0) {
            return TFS_ERR_NOSPACE;
        }
    }
    return TFS_OK;
}

/**
 * @brief Check a rename's arguments.
 *
 * @param s  Out: the live entry named @p from
 * @return TFS_OK, or the error tiku_tfs_rename() returns for them
 */
static int rename_check(tiku_tfs_t *fs, const char *from, const char *to, int *s)
{
    size_t nl;

    if (fs == NULL || !fs->mounted || from == NULL || to == NULL) {
        return TFS_ERR_INVAL;
    }
    if (fs->wr_open || tfs_held(fs)) {
        return TFS_ERR_BUSY;
    }
    nl = strlen(to);
    if (nl == 0u || nl >= TIKU_TFS_NAME_MAX) {
        return TFS_ERR_NAMELEN;
    }
    *s = tfs_find(fs, from);
    return (*s < 0) ? TFS_ERR_NOTFOUND : TFS_OK;
}

int tiku_tfs_rename(tiku_tfs_t *fs, const char *from, const char *to)
{
    int      s, t, j, rc;
    uint32_t run, old = 0u;

    rc = rename_check(fs, from, to, &s);
    if (rc != TFS_OK || strcmp(from, to) == 0) {
        return rc;
    }
    rc = rename_entry(fs, to, &t, &j);
    if (rc != TFS_OK) {
        return rc;
    }
    /* Recorded before any tag is written; nothing is published yet. */
    if (rd32(fs, TFS_SB_VER_W * 4u) != TFS_FMT_RENAMED &&
        wr32(fs, TFS_SB_VER_W * 4u, TFS_FMT_RENAMED)) {
        return TFS_ERR_IO;
    }
    run = TFS_RUN_NEXT(de_run(fs, (unsigned)s));
    if (t >= 0) {
        old = de_run(fs, (unsigned)t);
    }
    if (j == t) {
        if (wr32(fs, dirent_off((unsigned)t) + TFS_DE_SLOT, run)) {
            goto unsure;
        }
    } else {
        if (de_record(fs, (unsigned)j, to, run)) {
            return TFS_ERR_IO;            /* the entry's gate is still clear */
        }
        if (de_open(fs, (unsigned)j) ||
            (t >= 0 && wr32(fs, dirent_off((unsigned)t) + TFS_DE_GATE, 0u))) {
            goto unsure;
        }
    }
    if (wr32(fs, dirent_off((unsigned)s) + TFS_DE_GATE, 0u)) {
        goto unsure;
    }
    if (t >= 0) {
        run_mark(fs, TFS_RUN_FIRST(old), TFS_RUN_SPAN(old), 0);
    }
    return TFS_OK;
unsure:
    /* The commit may have landed and the allocation map no longer follows the
     * directory: the store stays unmounted until tiku_tfs_mount() settles it. */
    fs->mounted = 0;
    return TFS_ERR_IO;
}

int tiku_tfs_stat(tiku_tfs_t *fs, const char *name, size_t *len)
{
    int i, rc;
    uint32_t n;

    if (fs == NULL || !fs->mounted || name == NULL || len == NULL) {
        return TFS_ERR_INVAL;
    }
    i = tfs_find(fs, name);
    if (i < 0) {
        return TFS_ERR_NOTFOUND;
    }
    rc = run_check(fs, (unsigned)i, NULL, &n);  /* callers size buffers by it */
    if (rc != TFS_OK) {
        return rc;
    }
    *len = n;
    return TFS_OK;
}

int tiku_tfs_list(tiku_tfs_t *fs, tiku_tfs_iter_cb cb, void *ctx)
{
    unsigned i;
    int n = 0;
    if (fs == NULL || !fs->mounted) {
        return TFS_ERR_INVAL;
    }
    for (i = 0; i < fs->nfiles; i++) {
        if (de_gate(fs, i) == TFS_GATE) {
            if (cb) {
                cb(de_name(fs, i), sl_len(fs, de_first(fs, i)), ctx);
            }
            n++;
        }
    }
    return n;
}

int tiku_tfs_list_dir(tiku_tfs_t *fs, const char *prefix,
                      tiku_tfs_iter_cb cb, void *ctx)
{
    unsigned i, j;
    size_t   plen;
    int      n = 0;

    if (fs == NULL || !fs->mounted || prefix == NULL) {
        return TFS_ERR_INVAL;
    }
    plen = strlen(prefix);

    for (i = 0; i < fs->nfiles; i++) {
        const char *name, *rest, *slash;
        if (de_gate(fs, i) != TFS_GATE) {
            continue;
        }
        name = de_name(fs, i);
        if (strncmp(name, prefix, plen) != 0) {
            continue;                          /* not under this directory */
        }
        rest = name + plen;
        if (*rest == '\0') {
            continue;                          /* the directory's own marker */
        }
        slash = strchr(rest, '/');
        if (slash == NULL) {                   /* a file in this directory */
            if (cb) {
                cb(rest, sl_len(fs, de_first(fs, i)), ctx);
            }
            n++;
        } else {                               /* a sub-folder: first segment */
            size_t seglen = (size_t)(slash - rest) + 1;   /* include the '/' */
            int    dup = 0;
            for (j = 0; j < i; j++) {           /* emit each folder once */
                const char *nm2;
                if (de_gate(fs, j) != TFS_GATE) {
                    continue;
                }
                nm2 = de_name(fs, j);
                if (strncmp(nm2, prefix, plen) == 0 &&
                    strncmp(nm2 + plen, rest, seglen) == 0) {
                    dup = 1;
                    break;
                }
            }
            if (!dup) {
                char fbuf[TIKU_TFS_NAME_MAX + 1];
                if (seglen < sizeof fbuf) {
                    memcpy(fbuf, rest, seglen);          /* "<segment>/" */
                    fbuf[seglen] = '\0';
                    if (cb) cb(fbuf, 0, ctx);
                    n++;
                }
            }
        }
    }
    return n;
}

size_t tiku_tfs_used_slots(tiku_tfs_t *fs)
{
    unsigned s;
    size_t n = 0;
    if (fs == NULL || !fs->mounted) {
        return 0;
    }
    for (s = 0; s < fs->nslots; s++) {
        if (bm_get(fs->slot_used, s)) {
            n++;
        }
    }
    return n;
}

size_t tiku_tfs_free_files(tiku_tfs_t *fs)
{
    unsigned i;
    size_t f = 0;
    if (fs == NULL || !fs->mounted) {
        return 0;
    }
    for (i = 0; i < fs->nfiles; i++) {
        if (de_gate(fs, i) != TFS_GATE) {
            f++;
        }
    }
    return f;
}

uint32_t tiku_tfs_pace_s(tiku_tfs_t *fs, size_t bytes, uint32_t life_days)
{
    static const tiku_nvm_media_t media = TIKU_NVM_MEDIA_INIT;
    unsigned s, top, slots = 0u;
    size_t   entries;

    if (fs == NULL || !fs->mounted) {
        return 0u;
    }
    entries = tiku_tfs_free_files(fs);
    if (!TIKU_TFS_ROTATE || entries == 0u || run_span_for(bytes) > 1u) {
        /* Every replace programs the entry's run-word line in place, or the
         * first line of one of the two runs a long file alternates between
         * twice (content, length word). */
        return tiku_nvm_pace_s(&media, 1u, 1u, life_days);
    }
    /* The file cycles over its own entry and slot and the free ones, the
     * slots below the lowest long run.  A visit programs the entry's first
     * line three times (stamp, gate, clear) and a slot's first line, which
     * may share a unit with the slot before it, at most three. */
    top = long_floor(fs);
    for (s = 0u; s < top; s++) {
        if (!bm_get(fs->slot_used, s)) {
            slots++;
        }
    }
    if ((size_t)slots < entries) {
        entries = slots;
    }
    return tiku_nvm_pace_s(&media, 3u, (uint32_t)entries + 1u, life_days);
}

#if TIKU_TFS_ASYNC_ENABLE
/* The payload of one data request: an erase sector, which a request may not
 * cross, so each sector is programmed once; 256 bytes where the medium is
 * rewritten in place (TIKU_TFS_SECT 4). */
#define TFS_ASYNC_CHUNK ((TIKU_TFS_SECT > 4u) ? TIKU_TFS_SECT : 256u)

/** @brief The directory commit follows durable payload and metadata; a
 *         rename's clears follow its commit. */
enum {
    ASYNC_DATA = 1,
    ASYNC_LENGTH,
    ASYNC_ENTRY,
    ASYNC_GATE,
    ASYNC_REPLACE,
    ASYNC_VERSION,
    ASYNC_CLEAR_TARGET,
    ASYNC_CLEAR_SOURCE
};

/** @brief Retire ownership; an uncertain write result requires a remount. */
static int async_finish(tiku_tfs_async_t *op, int result)
{
    tiku_tfs_t *fs = op->writer.fs;

    if (result == TFS_ERR_IO) {
        fs->mounted = 0;
    }
    if (result == TFS_OK) {
        if (op->replacing) {
            run_mark(fs, TFS_RUN_FIRST(op->old_run),
                     TFS_RUN_SPAN(op->old_run), 0);
        }
        op->writer.active = 0;
        fs->wr_open = 0;
    } else if (op->committing) {
        /* The commit may be durable despite a failed acknowledgement. */
        op->writer.active = 0;
        fs->wr_open = 0;
    } else {
        tiku_tfs_abort(&op->writer);
    }
    op->result = result;
    op->phase = 0;
    op->pending = 0;
    op->data = NULL;
    return 0;
}

int tiku_tfs_async_begin(tiku_tfs_t *fs, tiku_tfs_async_t *op,
                         const char *name, const void *data, size_t length,
                         const tiku_tfs_async_ops_t *ops, void *context)
{
    tiku_tfs_wr_t writer;
    uint32_t run;
    int rc, dir, replacing;

    if (op == NULL || (data == NULL && length != 0u) || length > UINT32_MAX ||
        ops == NULL || ops->begin == NULL || ops->poll == NULL || TIKU_TFS_ROTATE) {
        return TFS_ERR_INVAL;
    }
    if (op->phase) {
        return TFS_ERR_BUSY;
    }
    rc = tiku_tfs_open_w(fs, &writer, name, length);
    if (rc != TFS_OK) {
        return rc;
    }
    dir = tfs_find(fs, name);
    replacing = dir >= 0;
    if (dir < 0) {
        dir = free_dirent(fs);
    }
    if (dir < 0) {
        tiku_tfs_abort(&writer);
        return TFS_ERR_NOSPACE;
    }
    *op = (tiku_tfs_async_t){
        .writer = writer, .ops = ops, .context = context, .data = data,
        .length = length, .dir = (unsigned)dir, .phase = ASYNC_DATA,
        .replacing = (uint8_t)replacing
    };
    if (replacing) {
        op->old_run = de_run(fs, (unsigned)dir);
    }
    run = TFS_RUN_MAKE(writer.first, writer.span);
    memcpy(op->record, &run, 4u);
    memcpy(op->record + 4u, writer.name, TIKU_TFS_NAME_MAX);
    return TFS_OK;
}

int tiku_tfs_async_rename(tiku_tfs_t *fs, tiku_tfs_async_t *op,
                          const char *from, const char *to,
                          const tiku_tfs_async_ops_t *ops, void *context)
{
    int s, t, j, rc;
    uint32_t run;

    if (op == NULL || ops == NULL || ops->begin == NULL || ops->poll == NULL ||
        TIKU_TFS_ROTATE) {
        return TFS_ERR_INVAL;
    }
    if (op->phase) {
        return TFS_ERR_BUSY;
    }
    rc = rename_check(fs, from, to, &s);
    if (rc != TFS_OK) {
        return rc;
    }
    if (strcmp(from, to) == 0) {
        *op = (tiku_tfs_async_t){ .writer = { .fs = fs }, .result = TFS_OK };
        return TFS_OK;
    }
    rc = rename_entry(fs, to, &t, &j);
    if (rc != TFS_OK) {
        return rc;
    }
    *op = (tiku_tfs_async_t){
        .writer = { .fs = fs, .active = 1 }, .ops = ops, .context = context,
        .dir = (unsigned)j, .source = (unsigned)s,
        .target = (unsigned)(t >= 0 ? t : 0), .replacing = (uint8_t)(t >= 0),
        .renaming = 1,
        .phase = rd32(fs, TFS_SB_VER_W * 4u) != TFS_FMT_RENAMED ? ASYNC_VERSION
               : j == t ? ASYNC_REPLACE : ASYNC_ENTRY
    };
    memcpy(op->writer.name, to, strlen(to));
    if (t >= 0) {
        op->old_run = de_run(fs, (unsigned)t);
    }
    run = TFS_RUN_NEXT(de_run(fs, (unsigned)s));
    memcpy(op->record, &run, 4u);
    memcpy(op->record + 4u, op->writer.name, TIKU_TFS_NAME_MAX);
    fs->wr_open = 1;
    return TFS_OK;
}

int tiku_tfs_async_delete(tiku_tfs_t *fs, tiku_tfs_async_t *op, const char *name,
                          const tiku_tfs_async_ops_t *ops, void *context)
{
    int i;

    if (op == NULL || ops == NULL || ops->begin == NULL || ops->poll == NULL ||
        TIKU_TFS_ROTATE) {
        return TFS_ERR_INVAL;
    }
    if (op->phase) {
        return TFS_ERR_BUSY;
    }
    if (fs == NULL || !fs->mounted || name == NULL) {
        return TFS_ERR_INVAL;
    }
    if (fs->wr_open || tfs_held(fs)) {
        return TFS_ERR_BUSY;
    }
    i = tfs_find(fs, name);
    if (i < 0) {
        return TFS_ERR_NOTFOUND;
    }
    /* The entry's own gate is the one request and the commit; its run is
     * freed on success as a replaced run is. */
    *op = (tiku_tfs_async_t){
        .writer = { .fs = fs, .active = 1 }, .ops = ops, .context = context,
        .dir = (unsigned)i, .source = (unsigned)i, .replacing = 1, .renaming = 1,
        .old_run = de_run(fs, (unsigned)i), .phase = ASYNC_CLEAR_SOURCE
    };
    fs->wr_open = 1;
    return TFS_OK;
}

/** @brief The fallback backend: one write through be->write, durable when it
 *         returns. */
static int port_begin(void *context, tiku_nvm_backend_t *be, size_t offset,
                      const void *data, size_t length)
{
    (void)context;
    return be->write(be, offset, data, length) == 0 ? 1 : TFS_ERR_IO;
}

/** @brief The fallback backend's write is durable once begin returned. */
static int port_poll(void *context)
{
    (void)context;
    return TFS_OK;
}

__attribute__((weak)) const tiku_tfs_async_ops_t *tiku_tfs_async_port(void **context)
{
    static const tiku_tfs_async_ops_t ops = { port_begin, port_poll };

    if (context != NULL) {
        *context = NULL;
    }
    return &ops;
}

int tiku_tfs_async_step(tiku_tfs_async_t *op)
{
    tiku_tfs_t *fs;
    size_t offset, length;
    const void *data;
    int rc;

    if (op == NULL) {
        return TFS_ERR_INVAL;
    }
    if (!op->phase) {
        return 0;
    }
    if (op->pending) {
        rc = op->ops->poll(op->context);
        if (rc == 1 || rc == TFS_ERR_BUSY) {
            return 1;
        }
        op->pending = 0;
        if (rc != TFS_OK) {
            return async_finish(op, TFS_ERR_IO);
        }
        if (op->committing) {
            if (!op->renaming || op->phase == ASYNC_CLEAR_SOURCE) {
                return async_finish(op, TFS_OK);
            }
            /* After a stamp the old entry of the name goes first, then the
             * source (tfs_settle() clears them in that order). */
            op->phase = (op->phase == ASYNC_GATE && op->replacing)
                      ? ASYNC_CLEAR_TARGET : ASYNC_CLEAR_SOURCE;
            return 1;
        }
        if (op->cancelled) {
            return async_finish(op, TIKU_TFS_ASYNC_CANCELLED);
        }
        if (op->phase == ASYNC_DATA) {
            op->writer.off += op->chunk;
        } else if (op->phase == ASYNC_LENGTH) {
            op->phase = op->replacing ? ASYNC_REPLACE : ASYNC_ENTRY;
        } else if (op->phase == ASYNC_ENTRY) {
            op->phase = ASYNC_GATE;
        } else if (op->phase == ASYNC_VERSION) {
            op->phase = (op->replacing && op->dir == op->target) ? ASYNC_REPLACE
                                                                 : ASYNC_ENTRY;
        }
        return 1;
    }
    if (op->cancelled) {
        return async_finish(op, TIKU_TFS_ASYNC_CANCELLED);
    }
    fs = op->writer.fs;
    if (op->phase == ASYNC_DATA) {
        if (op->writer.off == op->length) {
            op->phase = ASYNC_LENGTH;
            return 1;
        }
        length = op->length - op->writer.off;
        offset = slot_off(fs, op->writer.first) + TFS_SL_DATA + op->writer.off;
        if (length > TFS_ASYNC_CHUNK - offset % TFS_ASYNC_CHUNK) {
            length = TFS_ASYNC_CHUNK - offset % TFS_ASYNC_CHUNK;
        }
        data = op->data + op->writer.off;
        op->chunk = length;
    } else if (op->phase == ASYNC_LENGTH) {
        op->word = (uint32_t)op->length;
        data = &op->word;
        length = 4u;
        offset = slot_off(fs, op->writer.first) + TFS_SL_LEN;
    } else if (op->phase == ASYNC_ENTRY) {
        data = op->record;
        length = sizeof op->record;
        offset = dirent_off(op->dir) + TFS_DE_SLOT;
    } else if (op->phase == ASYNC_GATE) {
        op->word = TFS_GATE;
        data = &op->word;
        length = 4u;
        offset = dirent_off(op->dir) + TFS_DE_GATE;
    } else if (op->phase == ASYNC_REPLACE) {
        data = op->record;
        length = 4u;
        offset = dirent_off(op->dir) + TFS_DE_SLOT;
    } else if (op->phase == ASYNC_VERSION) {
        op->word = TFS_FMT_RENAMED;
        data = &op->word;
        length = 4u;
        offset = TFS_SB_VER_W * 4u;
    } else if (op->phase == ASYNC_CLEAR_TARGET || op->phase == ASYNC_CLEAR_SOURCE) {
        op->word = 0u;
        data = &op->word;
        length = 4u;
        offset = dirent_off(op->phase == ASYNC_CLEAR_TARGET ? op->target : op->source)
               + TFS_DE_GATE;
    } else {
        return async_finish(op, TFS_ERR_IO);
    }
    rc = op->ops->begin(op->context, fs->be, offset, data, length);
    if (rc == TFS_ERR_BUSY) {
        return 1;
    }
    if (rc != 1) {
        return async_finish(op, TFS_ERR_IO);
    }
    op->pending = 1;
    if (op->phase == ASYNC_GATE || op->phase == ASYNC_REPLACE ||
        (op->phase == ASYNC_CLEAR_SOURCE && op->dir == op->source)) {
        op->committing = 1;             /* a delete commits at its one clear */
    }
    return 1;
}

int tiku_tfs_async_cancel(tiku_tfs_async_t *op)
{
    if (op == NULL || !op->phase) {
        return TFS_ERR_INVAL;
    }
    if (op->committing) {
        return TFS_ERR_BUSY;
    }
    op->cancelled = 1;
    return TFS_OK;
}
#endif
