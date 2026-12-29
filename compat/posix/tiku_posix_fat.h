/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_posix_fat.h - A FAT32 volume behind the media requests, read-only.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_POSIX_FAT_H
#define TIKU_POSIX_FAT_H

#include <kernel/fs/tiku_fat.h>
#include "tiku_posix_media_io.h"

/** @brief Files open at once. */
#define TIKU_POSIX_FAT_FILES 16u
/** @brief Sectors kept of the allocation table, and read ahead of a file. */
#define TIKU_POSIX_FAT_TABLE 8u
#define TIKU_POSIX_FAT_AHEAD 64u
/** @brief Least memory for tiku_posix_fat_init(). What exceeds the sectors
 *  kept holds one directory's names, with 16 bytes more per name. */
#define TIKU_POSIX_FAT_BYTES \
    ((TIKU_POSIX_FAT_TABLE + TIKU_POSIX_FAT_AHEAD) * TIKU_FAT_SECTOR + 4096u)

/**
 * @brief Where the volume's sectors come from.
 *
 * read() copies @c sectors sectors from volume sector @c lba, and returns
 * nonzero when they do not read. generation() is the number of the volume
 * present: zero for none, and another number for each volume that follows.
 */
typedef struct {
    int (*read)(void *context, uint32_t lba, uint32_t sectors, void *data);
    uint32_t (*generation)(void *context);
    void *context;
} tiku_posix_fat_source_t;

/** @brief A run of sectors in memory. */
typedef struct {
    uint8_t *bytes;
    uint32_t lba, count, room;
} tiku_posix_fat_run_t;

typedef struct {
    const char *name;
    uint32_t size, first_clus;
    uint8_t directory;
} tiku_posix_fat_name_t;

/** @brief A client's state; its fields belong to tiku_posix_fat.c. */
typedef struct {
    tiku_posix_fat_source_t source;
    tiku_fat_t fs;
    uint32_t generation;
    int mounted;
    tiku_posix_fat_run_t table, ahead;
    tiku_posix_fat_name_t *names;       /**< one directory's, sorted */
    size_t names_bytes;                 /**< the array and the text after it */
    uint32_t count;
    int listed;                         /**< names holds directory */
    char directory[TIKU_POSIX_MEDIA_NAME];
    uint64_t opened;
    struct {
        uint64_t reader;                /**< zero: free */
        tiku_fat_file_t file;
    } files[TIKU_POSIX_FAT_FILES];
} tiku_posix_fat_t;

/**
 * @brief Prepare a client over @p memory, which it keeps.
 * @param memory Aligned for a pointer, at least TIKU_POSIX_FAT_BYTES
 * @return 0, or -1 for memory that is too small or missing
 */
int tiku_posix_fat_init(tiku_posix_fat_t *fat, const tiku_posix_fat_source_t *source,
                        void *memory, size_t bytes);

/**
 * @brief Answer one media request on the calling thread; a tiku_posix_media_t
 *        request function with the client as its context.
 *
 * ENUMERATE, OPEN, READ, CLOSE and SPACE are answered, every other operation
 * is DENIED. Without a FAT32 volume the root is empty. After the volume
 * changed, a request made with the old one's epoch or reader is STALE.
 *
 * @note The caller runs one request at a time.
 */
void tiku_posix_fat_request(void *fat, tiku_posix_media_io_t *io);

#endif /* TIKU_POSIX_FAT_H */
