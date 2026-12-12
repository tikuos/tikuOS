/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * esp32s31_repack.c - Host utility to repack a file store into a larger extent.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <kernel/fs/tiku_tfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    tiku_tfs_t *src;
    tiku_tfs_t *dst;
    int result;
} copy_t;

static int write_memory(tiku_nvm_backend_t *be, size_t offset,
                        const void *src, size_t size)
{
    if (offset > be->size || size > be->size - offset) return -1;
    memcpy(be->base + offset, src, size);
    return 0;
}

static void copy_file(const char *name, size_t expected, void *arg)
{
    copy_t *copy = arg;
    const void *src, *dst;
    size_t length, written;
    if (copy->result) return;
    if (tiku_tfs_map(copy->src, name, &src, &length) || length != expected ||
        tiku_tfs_write(copy->dst, name, src, length) ||
        tiku_tfs_map(copy->dst, name, &dst, &written) || length != written ||
        memcmp(src, dst, length)) {
        copy->result = -1;
        fprintf(stderr, "Unable to migrate file %s\n", name);
    }
}

static uint8_t *read_image(const char *path, size_t *size)
{
    FILE *input = fopen(path, "rb");
    if (!input) return NULL;
    uint8_t *region = NULL;
    if (!fseek(input, 0, SEEK_END)) {
        long length = ftell(input);
        if (length > 0 && !fseek(input, 0, SEEK_SET)) {
            *size = (size_t)length;
            region = malloc(*size);
            if (region && fread(region, 1, *size, input) != *size) {
                free(region);
                region = NULL;
            }
        }
    }
    fclose(input);
    return region;
}

int main(int argc, char **argv)
{
    if (argc != 4) return EXIT_FAILURE;
    tiku_nvm_backend_t source = {.write = write_memory};
    tiku_nvm_backend_t target = {.write = write_memory};
    tiku_tfs_cand_t candidate;
    tiku_tfs_t src, dst;

    source.base = read_image(argv[1], &source.size);
    target.size = strtoul(argv[3], NULL, 10);
    if (!source.base || target.size <= source.size) return EXIT_FAILURE;
    if (tiku_tfs_locate(&source, TIKU_TFS_LOCATE_STEP, &candidate, 1) != 1 ||
        candidate.kind != TFS_PROBE_COMPATIBLE || !candidate.off) {
        fprintf(stderr, "Expected one compatible legacy store in the dump\n");
        return EXIT_FAILURE;
    }

    target.base = malloc(target.size);
    if (!target.base) return EXIT_FAILURE;
    memset(target.base, 0xff, target.size);
    memcpy(target.base, source.base, candidate.off);
    tiku_nvm_backend_t old_store = {
        .base = source.base + candidate.off, .size = source.size - candidate.off,
        .write = write_memory,
    };
    tiku_nvm_backend_t new_store = {
        .base = target.base + candidate.off, .size = target.size - candidate.off,
        .write = write_memory,
    };
    if (tiku_tfs_mount(&src, &old_store) || tiku_tfs_init(&dst, &new_store)) {
        fprintf(stderr, "Unable to mount the old store or initialize its replacement\n");
        return EXIT_FAILURE;
    }
    copy_t copy = {.src = &src, .dst = &dst};
    int count = tiku_tfs_list(&src, copy_file, &copy);
    if (count < 0 || copy.result || tiku_tfs_mount(&dst, &new_store) ||
        tiku_tfs_list(&dst, NULL, NULL) != count) return EXIT_FAILURE;

    FILE *out = fopen(argv[2], "wb");
    if (!out) return EXIT_FAILURE;
    size_t written = fwrite(target.base, 1, target.size, out);
    int closed = fclose(out);
    free(target.base);
    free(source.base);
    if (written != target.size || closed) return EXIT_FAILURE;
    printf("%lu %d\n", (unsigned long)candidate.off, count);
    return EXIT_SUCCESS;
}
