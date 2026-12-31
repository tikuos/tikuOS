/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_model.c - "model" command: int8 models from /data.
 *
 * The model and its input are read in place; the layers, the workspace and the
 * output are borrowed until the command ends.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_cmd_model.h"
#include "tiku.h"
#include <shell/tiku_shell_config.h>

#if TIKU_SHELL_CMD_MODEL

#include <shell/tiku_shell_cwd.h>
#include <shell/tiku_shell_io.h>
#include "tiku_shell_cmd_time.h"
#include "tiku_shell_cmd_util.h"
#include <kernel/cpu/tiku_hang.h>
#include <kernel/cpu/tiku_watchdog.h>
#include <kernel/fs/tiku_tfs.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/vfs/tree/tiku_vfs_tree_data.h>
#include <tikukits/ml/inference/tiku_kits_ml_file.h>

#define SHOWN 16u                        /* outputs printed at most */

/** @brief Memory borrowed for a command; released by give_back(). */
typedef struct {
    tiku_mem_workspace_t from[3];
    uint8_t count;
} borrowed_t;

/** @brief @p bytes of working memory aligned as an int64_t, or NULL. */
static void *borrow(borrowed_t *b, size_t bytes)
{
    const tiku_mem_request_t aligned = { .alignment = _Alignof(int64_t) };
    tiku_mem_workspace_t *w = &b->from[b->count];

    if ((size_t)(tiku_mem_arch_size_t)bytes != bytes ||
        tiku_mem_workspace_open(w, (tiku_mem_arch_size_t)bytes, &aligned) !=
        TIKU_MEM_OK) {
        SHELL_PRINTF("model: no room for %lu bytes\n", (unsigned long)bytes);
        return NULL;
    }
    b->count++;
    return tiku_arena_alloc(w, (tiku_mem_arch_size_t)bytes);
}

static void give_back(borrowed_t *b)
{
    while (b->count != 0u) {
        (void)tiku_mem_workspace_close(&b->from[--b->count]);
    }
}

/** @brief A file of /data where it lies, or NULL. */
static const void *in_data(const char *arg, size_t *bytes)
{
    char at[TIKU_SHELL_CWD_SIZE];
    tiku_tfs_t *fs = tiku_vfs_tree_data_store();
    const void *p = NULL;

    tiku_shell_cwd_resolve(arg, at, sizeof at);
    if (strncmp(at, "/data/", 6u) != 0 || fs == NULL ||
        tiku_tfs_map(fs, at + 6, &p, bytes) != TFS_OK) {
        SHELL_PRINTF("model: no file '%s' in /data\n", at);
        return NULL;
    }
    return p;
}

/** @brief Open the model of a file.  @return 1, or 0 when it said why not. */
static int load(borrowed_t *b, tiku_kits_ml_model_t *model, const char *arg)
{
    static const char *const why[] = {
        "cannot be read here", "is no model file", "is damaged",
        "needs more memory", "holds no valid model"
    };
    size_t bytes, need;
    const void *file = in_data(arg, &bytes);
    void *layers = NULL;
    int rc;

    if (file == NULL) {
        return 0;
    }
    need = tiku_kits_ml_file_layers_size(file, bytes);
    if (need != 0u && (layers = borrow(b, need)) == NULL) {
        return 0;
    }
    rc = tiku_kits_ml_file_open(model, file, bytes, layers, need);
    if (rc != TIKU_KITS_ML_FILE_OK) {
        SHELL_PRINTF("model: '%s' %s\n", arg, why[-rc - 1]);
        return 0;
    }
    return 1;
}

static unsigned long size_of(tiku_kits_ml_shape_t s)
{
    return (unsigned long)s.height * s.width * s.channels;
}

static void print_shape(const char *what, tiku_kits_ml_shape_t s)
{
    SHELL_PRINTF("%s: %lu x %lu x %lu, %lu bytes\n", what,
                 (unsigned long)s.height, (unsigned long)s.width,
                 (unsigned long)s.channels, size_of(s));
}

static void info(const char *arg)
{
    borrowed_t b = { .count = 0u };
    tiku_kits_ml_model_t m;

    if (load(&b, &m, arg)) {
        SHELL_PRINTF("layers: %lu\n", (unsigned long)m.count);
        print_shape("input", m.input);
        print_shape("output", tiku_kits_ml_model_output_shape(&m));
        SHELL_PRINTF("memory: %lu bytes prepared, %lu to run at most\n",
                     (unsigned long)(m.count * sizeof(tiku_kits_ml_layer_t) +
                                     tiku_kits_ml_model_ready_size(&m)),
                     (unsigned long)tiku_kits_ml_model_workspace_size(&m));
    }
    give_back(&b);
}

/** @brief Print a time of hardware-timer counts divided by @p times. */
static void print_time(const char *what, uint32_t counts, uint32_t times)
{
    uint32_t us = (uint32_t)((uint64_t)counts * 1000000u / TIKU_HTIMER_SECOND /
                             times);

    SHELL_PRINTF("%s: %lu.%03lu ms\n", what, (unsigned long)(us / 1000u),
                 (unsigned long)(us % 1000u));
}

static void print_output(const int8_t *output, uint32_t count)
{
    uint32_t i, most = 0u;

    for (i = 1u; i < count; i++) {
        most = output[i] > output[most] ? i : most;
    }
    SHELL_PRINTF("output:");
    for (i = 0u; i < count && i < SHOWN; i++) {
        SHELL_PRINTF(" %d", (int)output[i]);
    }
    SHELL_PRINTF("%s\nlargest: %d at %lu\n", count > SHOWN ? " ..." : "",
                 (int)output[most], (unsigned long)most);
}

/** @brief Prepare a model, run it @p times on the same input and report. */
static void run(const char *arg, const char *from, uint32_t times)
{
    borrowed_t b = { .count = 0u };
    tiku_kits_ml_model_t m;
    tiku_kits_ml_model_ready_t ready;
    const int8_t *input;
    int8_t *output = NULL, *memory;
    void *work;
    size_t bytes, size, keep;
    tiku_clock_time_t tick;
    tiku_htimer_clock_t fine;
    uint32_t i, first, runs = 0u;
    int rc = TIKU_KITS_ML_DENSE_OK;

    if (!load(&b, &m, arg) || (input = in_data(from, &bytes)) == NULL) {
        goto done;
    }
    if (bytes != size_of(m.input)) {
        SHELL_PRINTF("model: '%s' has %lu bytes, the input takes %lu\n", from,
                     (unsigned long)bytes, size_of(m.input));
        goto done;
    }
    size = (size_t)size_of(tiku_kits_ml_model_output_shape(&m));
    keep = tiku_kits_ml_model_ready_size(&m);
    if ((memory = borrow(&b, keep + size)) == NULL) {
        goto done;
    }
    output = memory + keep;
    tick = tiku_clock_time();
    fine = TIKU_HTIMER_NOW();
    rc = tiku_kits_ml_model_prepare(&ready, &m, memory, keep);
    first = tiku_cmd_since(tick, fine);
    if (rc == TIKU_KITS_ML_DENSE_OK) {
        if ((work = borrow(&b, ready.bytes)) == NULL) {
            goto done;
        }
        tick = tiku_clock_time();
        fine = TIKU_HTIMER_NOW();
        for (i = 0u; i < times && rc == TIKU_KITS_ML_DENSE_OK; i++) {
            rc = tiku_kits_ml_model_run(&ready, input, bytes, output, size,
                                        work, ready.bytes);
            tiku_watchdog_kick();
            tiku_hang_checkin();
        }
        runs = tiku_cmd_since(tick, fine);
    }
    if (rc != TIKU_KITS_ML_DENSE_OK) {
        SHELL_PRINTF("model: '%s' failed (%d)\n", arg, rc);
        goto done;
    }
    print_output(output, (uint32_t)size);
    print_time("prepared", first, 1u);
    print_time("run", runs, times);
done:
    give_back(&b);
}

void tiku_shell_cmd_model(uint8_t argc, const char *argv[])
{
    uint32_t times = argc == 5u ? tiku_cmd_parse_u32(argv[4]) : 1u;

    if (argc == 3u && tiku_cmd_streq(argv[1], "info")) {
        info(argv[2]);
        return;
    }
    if ((argc == 4u || argc == 5u) && tiku_cmd_streq(argv[1], "run") &&
        times != 0u) {
        run(argv[2], argv[3], times);
        return;
    }
    SHELL_PRINTF("Usage: model info <model> | run <model> <input> [times]\n");
}

#endif /* TIKU_SHELL_CMD_MODEL */
