/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_posix_fat.c - Sorted directories, open files and read-ahead over FAT32.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_posix_fat.h"
#include <stdlib.h>
#include <string.h>

#define FSINFO_AT    48u    /* the boot sector's field for the info sector */
#define FSINFO_FREE 488u    /* the info sector's count of free clusters */

/*---------------------------------------------------------------------------*/
/* SECTORS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief Fill @p run from sector @p lba. */
static int fill(tiku_posix_fat_t *fat, tiku_posix_fat_run_t *run, uint32_t lba, uint32_t count)
{
    run->count = 0;
    if (fat->source.read(fat->source.context, lba, count, run->bytes) != 0) return -1;
    run->lba = lba;
    run->count = count;
    return 0;
}

/**
 * @brief Read sectors through the kept runs; the tiku_fat_t read callback.
 *
 * A read that continues the last run fills the whole of it. Another one takes
 * TIKU_POSIX_FAT_TABLE sectors, or its own number when that is larger.
 */
static int sectors_read(uint32_t lba, uint32_t n, void *buf, void *context)
{
    tiku_posix_fat_t *fat = context;
    tiku_posix_fat_run_t *run = lba < fat->fs.data_lba ? &fat->table : &fat->ahead;
    uint8_t *out = buf;

    while (n != 0u) {
        uint32_t at = lba - run->lba, take, end;

        if (lba >= run->lba && at < run->count) {
            take = run->count - at < n ? run->count - at : n;
            memcpy(out, run->bytes + (size_t)at * TIKU_FAT_SECTOR, (size_t)take * TIKU_FAT_SECTOR);
            lba += take;
            out += (size_t)take * TIKU_FAT_SECTOR;
            n -= take;
            continue;
        }
        if (n >= run->room) {
            if (fat->source.read(fat->source.context, lba, n, out) != 0) return -1;
            run->lba = lba + n;
            run->count = 0;
            return 0;
        }
        take = lba == run->lba + run->count ? run->room : TIKU_POSIX_FAT_TABLE;
        if (take < n) take = n;
        end = run == &fat->table ? fat->fs.data_lba : fat->fs.total_sec;
        if (end <= lba || end - lba < n) take = n;      /* not mounted, or past the end */
        else if (take > end - lba) take = end - lba;
        if (fill(fat, run, lba, take) != 0) return -1;
    }
    return 0;
}

/** @brief Follow the source to the volume present now; nonzero with one mounted. */
static int volume(tiku_posix_fat_t *fat)
{
    uint32_t now = fat->source.generation(fat->source.context);

    if (now != fat->generation) {
        fat->generation = now;
        fat->listed = fat->mounted = 0;
        fat->table.count = fat->ahead.count = 0;
        for (unsigned i = 0; i < TIKU_POSIX_FAT_FILES; i++) fat->files[i].reader = 0;
        memset(&fat->fs, 0, sizeof fat->fs);
        if (now != 0u) fat->mounted = tiku_fat_mount(&fat->fs, sectors_read, fat) == TIKU_FAT_OK;
    }
    return fat->mounted;
}

/*---------------------------------------------------------------------------*/
/* DIRECTORIES                                                               */
/*---------------------------------------------------------------------------*/

static int by_name(const void *a, const void *b)
{
    return strcmp(((const tiku_posix_fat_name_t *)a)->name, ((const tiku_posix_fat_name_t *)b)->name);
}

/** @brief The media result for a reader error. */
static int result_of(tiku_fat_err_t error)
{
    if (error == TIKU_FAT_OK) return TIKU_POSIX_MEDIA_OK;
    if (error == TIKU_FAT_ERR_NOENT || error == TIKU_FAT_ERR_NOTDIR) return TIKU_POSIX_MEDIA_END;
    return TIKU_POSIX_MEDIA_UNAVAILABLE;
}

/**
 * @brief Read the directory named by the @p len bytes at @p path, sorted.
 *
 * The array of names grows from the start of the memory and their text from
 * its end.
 */
static int list(tiku_posix_fat_t *fat, const char *path, size_t len)
{
    char *text = (char *)fat->names + fat->names_bytes;
    tiku_fat_dirent_t entry;
    tiku_fat_dir_t dir;
    tiku_fat_err_t error;

    if (fat->listed && strlen(fat->directory) == len && memcmp(fat->directory, path, len) == 0)
        return TIKU_POSIX_MEDIA_OK;
    fat->listed = 0;
    fat->count = 0;
    memcpy(fat->directory, path, len);
    fat->directory[len] = '\0';
    error = tiku_fat_opendir(&fat->fs, fat->directory, &dir);
    if (error != TIKU_FAT_OK) return result_of(error);
    while ((error = tiku_fat_readdir(&fat->fs, &dir, &entry)) == TIKU_FAT_OK) {
        tiku_posix_fat_name_t *name = &fat->names[fat->count];
        size_t bytes = strlen(entry.name) + 1u;

        if (strcmp(entry.name, ".") == 0 || strcmp(entry.name, "..") == 0 || bytes == 1u ||
            len + (len != 0u) + bytes > TIKU_POSIX_MEDIA_NAME)
            continue;
        if ((size_t)(text - (char *)name) < sizeof *name + bytes) return TIKU_POSIX_MEDIA_LIMIT;
        text -= bytes;
        memcpy(text, entry.name, bytes);
        *name = (tiku_posix_fat_name_t){text, entry.size, entry.first_clus, entry.is_dir};
        fat->count++;
    }
    if (error != TIKU_FAT_ERR_NOENT) return result_of(error);   /* NOENT is the end */
    qsort(fat->names, fat->count, sizeof *fat->names, by_name);
    fat->listed = 1;
    return TIKU_POSIX_MEDIA_OK;
}

/** @brief Index of the first name at or after @p leaf, or after it when
 *  @p exclusive; the count when there is none. */
static uint32_t find(const tiku_posix_fat_t *fat, const char *leaf, int exclusive)
{
    uint32_t low = 0, high = fat->count;

    while (low < high) {
        uint32_t middle = low + (high - low) / 2u;
        int order = strcmp(fat->names[middle].name, leaf);

        if (order < 0 || (exclusive && order == 0)) low = middle + 1u;
        else high = middle;
    }
    return low;
}

/** @brief List the directory of @p name and return the start of its last
 *  part in @p leaf. */
static int list_for(tiku_posix_fat_t *fat, const char *name, const char **leaf)
{
    const char *slash = strrchr(name, '/');

    *leaf = slash != NULL ? slash + 1 : name;
    return list(fat, name, slash != NULL ? (size_t)(slash - name) : 0u);
}

/*---------------------------------------------------------------------------*/
/* REQUESTS                                                                  */
/*---------------------------------------------------------------------------*/

static int enumerate(tiku_posix_fat_t *fat, tiku_posix_media_io_t *io)
{
    const tiku_posix_fat_name_t *name;
    const char *leaf;
    uint32_t i;
    size_t len;
    int result = list_for(fat, io->name, &leaf);

    if (result != TIKU_POSIX_MEDIA_OK) return result;
    i = find(fat, leaf, io->exclusive != 0u);
    if (i == fat->count) return TIKU_POSIX_MEDIA_END;
    name = &fat->names[i];
    len = (size_t)(leaf - io->name);
    memcpy(io->found, io->name, len);
    memcpy(io->found + len, name->name, strlen(name->name) + 1u);
    io->directory = name->directory;
    io->size = name->size;
    /* A cluster number has 28 bits; the volume's number tells apart two
     * volumes that keep a file in the same place. */
    io->id = (uint64_t)fat->generation << 32 | ((uint64_t)name->first_clus + 1u);
    io->rank = i;
    io->epoch = fat->generation;
    return TIKU_POSIX_MEDIA_OK;
}

static int open_file(tiku_posix_fat_t *fat, tiku_posix_media_io_t *io)
{
    const tiku_posix_fat_name_t *name;
    const char *leaf;
    unsigned slot = 0;
    uint32_t i;
    int result = list_for(fat, io->name, &leaf);

    if (result != TIKU_POSIX_MEDIA_OK) return result;
    i = find(fat, leaf, 0);
    if (i == fat->count || strcmp(fat->names[i].name, leaf) != 0) return TIKU_POSIX_MEDIA_END;
    name = &fat->names[i];
    if (name->directory) return TIKU_POSIX_MEDIA_INVALID;
    while (slot < TIKU_POSIX_FAT_FILES && fat->files[slot].reader != 0u) slot++;
    if (slot == TIKU_POSIX_FAT_FILES) return TIKU_POSIX_MEDIA_LIMIT;
    result = result_of(tiku_fat_open_at(&fat->fs, name->first_clus, name->size, &fat->files[slot].file));
    if (result != TIKU_POSIX_MEDIA_OK) return result;
    fat->files[slot].reader = io->reader = ++fat->opened * TIKU_POSIX_FAT_FILES + slot;
    io->size = name->size;
    return TIKU_POSIX_MEDIA_OK;
}

static int read_file(tiku_posix_fat_t *fat, tiku_posix_media_io_t *io)
{
    unsigned slot = (unsigned)(io->reader % TIKU_POSIX_FAT_FILES);
    tiku_fat_file_t *file = &fat->files[slot].file;
    int32_t got;

    if (io->reader == 0u || fat->files[slot].reader != io->reader) return TIKU_POSIX_MEDIA_STALE;
    if ((io->bytes == NULL && io->length != 0u) || io->length > TIKU_POSIX_MEDIA_CHUNK)
        return TIKU_POSIX_MEDIA_INVALID;
    if (io->offset >= file->size || io->length == 0u) return TIKU_POSIX_MEDIA_OK;
    if (tiku_fat_seek(&fat->fs, file, (uint32_t)io->offset) != TIKU_FAT_OK)
        return TIKU_POSIX_MEDIA_UNAVAILABLE;
    got = tiku_fat_read(&fat->fs, file, io->bytes, (uint32_t)io->length);
    if (got < 0) {
        /* The walk stopped inside the chain: the next one starts at its first cluster. */
        (void)tiku_fat_open_at(&fat->fs, file->first_clus, file->size, file);
        return TIKU_POSIX_MEDIA_UNAVAILABLE;
    }
    io->count = (size_t)got;
    return TIKU_POSIX_MEDIA_OK;
}

/** @brief The volume's bytes, and the free ones its info sector records;
 *  zero free without such a record. */
static int space(tiku_posix_fat_t *fat, tiku_posix_media_io_t *io)
{
    uint8_t *at = fat->table.bytes;
    uint64_t cluster = (uint64_t)fat->fs.sec_per_clus * TIKU_FAT_SECTOR;
    uint32_t info, unused;

    io->offset = fat->fs.clusters * cluster;
    io->size = 0;
    if (fill(fat, &fat->table, 0u, 1u) != 0) return TIKU_POSIX_MEDIA_UNAVAILABLE;
    info = at[FSINFO_AT] | (uint32_t)at[FSINFO_AT + 1u] << 8;
    if (info == 0u || info >= fat->fs.rsvd_sec) return TIKU_POSIX_MEDIA_OK;
    if (fill(fat, &fat->table, info, 1u) != 0) return TIKU_POSIX_MEDIA_UNAVAILABLE;
    unused = at[FSINFO_FREE] | (uint32_t)at[FSINFO_FREE + 1u] << 8 |
             (uint32_t)at[FSINFO_FREE + 2u] << 16 | (uint32_t)at[FSINFO_FREE + 3u] << 24;
    if (memcmp(at, "RRaA", 4u) == 0 && memcmp(at + 484u, "rrAa", 4u) == 0 && unused <= fat->fs.clusters)
        io->size = unused * cluster;
    return TIKU_POSIX_MEDIA_OK;
}

static int answer(tiku_posix_fat_t *fat, tiku_posix_media_io_t *io)
{
    int present = volume(fat);

    switch (io->operation) {
    case TIKU_POSIX_MEDIA_ENUMERATE:
    case TIKU_POSIX_MEDIA_OPEN:
        if (memchr(io->name, 0, sizeof io->name) == NULL) return TIKU_POSIX_MEDIA_INVALID;
        if (io->epoch != 0u && io->epoch != fat->generation) return TIKU_POSIX_MEDIA_STALE;
        if (!present) return TIKU_POSIX_MEDIA_END;
        return io->operation == TIKU_POSIX_MEDIA_OPEN ? open_file(fat, io) : enumerate(fat, io);
    case TIKU_POSIX_MEDIA_READ:
        return read_file(fat, io);
    case TIKU_POSIX_MEDIA_CLOSE:
        if (io->reader != 0u && fat->files[io->reader % TIKU_POSIX_FAT_FILES].reader == io->reader)
            fat->files[io->reader % TIKU_POSIX_FAT_FILES].reader = 0;
        return TIKU_POSIX_MEDIA_OK;
    case TIKU_POSIX_MEDIA_SPACE:
        if (present) return space(fat, io);
        io->offset = io->size = 0;
        return TIKU_POSIX_MEDIA_OK;
    default:
        return TIKU_POSIX_MEDIA_DENIED;
    }
}

void tiku_posix_fat_request(void *fat, tiku_posix_media_io_t *io)
{
    io->count = 0;
    io->result = answer(fat, io);
}

int tiku_posix_fat_init(tiku_posix_fat_t *fat, const tiku_posix_fat_source_t *source,
                        void *memory, size_t bytes)
{
    const size_t runs = (size_t)(TIKU_POSIX_FAT_TABLE + TIKU_POSIX_FAT_AHEAD) * TIKU_FAT_SECTOR;

    if (memory == NULL || bytes < TIKU_POSIX_FAT_BYTES) return -1;
    memset(fat, 0, sizeof *fat);
    fat->source = *source;
    fat->table = (tiku_posix_fat_run_t){memory, 0, 0, TIKU_POSIX_FAT_TABLE};
    fat->ahead = (tiku_posix_fat_run_t){(uint8_t *)memory + TIKU_POSIX_FAT_TABLE * TIKU_FAT_SECTOR,
                                        0, 0, TIKU_POSIX_FAT_AHEAD};
    fat->names = (tiku_posix_fat_name_t *)(void *)((uint8_t *)memory + runs);
    fat->names_bytes = bytes - runs;
    return 0;
}
