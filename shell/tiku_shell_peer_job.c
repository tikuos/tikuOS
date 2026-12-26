/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_peer_job.c - the worker runs a peer job's lines in the shell.
 *
 * The shell's main loop calls the tick, as it fires scheduled jobs, so a job
 * never runs inside another command.  Each line's output goes into the
 * job's result through an I/O backend of its own.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_peer_job.h"

#if TIKU_SHELL_PEER_JOB_RUNNER

#include <shell/tiku_shell.h>
#include <shell/tiku_shell_io.h>
#include <shell/tiku_shell_parser.h>
#include <services/peer/tiku_peer_mount.h>  /* TIKU_PEER_MOUNT_CAP */
#include <services/mailbox/tiku_mailbox_vfs.h>
#include <kernel/vfs/tiku_vfs.h>
#include <kernel/timers/tiku_clock.h>
#include <string.h>

/** @brief Bytes of a job's lines this side takes. */
#ifndef TIKU_PEER_JOB_TEXT_MAX
#define TIKU_PEER_JOB_TEXT_MAX  512u
#endif

/** @brief Bytes of a job's result; more output is cut. */
#ifndef TIKU_PEER_JOB_OUT_MAX
#define TIKU_PEER_JOB_OUT_MAX   1024u
#endif

/** @brief Ticks between looks at the mailbox while no notice comes. */
#define JOB_SCAN_TICKS  ((tiku_clock_time_t)(10u * TIKU_CLOCK_SECOND))

/** @brief The end of a result that was cut. */
static const char job_cut[] = "\n[cut]\n";

static char job_text[TIKU_PEER_JOB_TEXT_MAX + 1u];
static char job_out[TIKU_PEER_JOB_OUT_MAX];
static uint16_t job_len;
static uint8_t job_full;

/** @brief The job whose result is to be left; empty while there is none. */
static char job_name[TIKU_PEER_JOB_NAME_MAX + 1u];

/** @brief Append @p c to the result; past its end the byte is dropped and
 *         job_full set. */
static void
job_putc(char c)
{
    if (job_len < sizeof(job_out)) {
        job_out[job_len++] = c;
    } else {
        job_full = 1u;
    }
}

/** @brief 0: a job reads no input. */
static uint8_t
job_rx_ready(void)
{
    return 0u;
}

/** @brief -1: a job reads no input. */
static int
job_getc(void)
{
    return -1;
}

/** @brief Output to the result, no input; writes as the peer's mount. */
static const tiku_shell_io_t job_io = {
    job_putc, job_rx_ready, job_getc, 0u, (uint8_t)TIKU_PEER_MOUNT_CAP
};

/** @brief Append the string @p s to the result. */
static void
job_say(const char *s)
{
    while (*s != '\0') {
        job_putc(*s++);
    }
}

/** @brief Run the lines of @p text in order; empty and '#' lines are not
 *         run. */
static void
job_lines(char *text)
{
    const tiku_shell_io_t *prev = tiku_shell_io_get_backend();
    char line[TIKU_SHELL_LINE_SIZE];
    char *p = text;

    tiku_shell_io_set_backend(&job_io);
    while (*p != '\0') {
        char *end = strchr(p, '\n');
        size_t n = (end != (char *)0) ? (size_t)(end - p) : strlen(p);

        if (n != 0u && p[0] != '#') {
            if (n >= sizeof(line)) {
                job_say("peer job: a line is too long\n");
            } else {
                memcpy(line, p, n);
                line[n] = '\0';
                tiku_shell_parser_execute(line);
            }
        }
        p += n;
        if (*p == '\n') {
            p++;
        }
    }
    tiku_shell_io_set_backend(prev);
    if (job_full) {
        memcpy(job_out + sizeof(job_out) - (sizeof(job_cut) - 1u), job_cut,
               sizeof(job_cut) - 1u);
    }
}

uint8_t
tiku_shell_peer_job_running(void)
{
    return (job_name[0] != '\0') ? 1u : 0u;
}

void
tiku_shell_peer_job_tick(void)
{
    static uint16_t heard;
    static tiku_clock_time_t looked;
    static uint8_t looked_once;
    tiku_clock_time_t now = tiku_clock_time();
    uint16_t notices = tiku_mailbox_notices();
    int rc;

    if (job_name[0] == '\0') {
        if (looked_once && notices == heard &&
            (tiku_clock_time_t)(now - looked) < JOB_SCAN_TICKS) {
            return;
        }
        looked_once = 1u;
        heard = notices;
        looked = now;
        if (tiku_peer_job_next(job_name) != 1) {
            job_name[0] = '\0';
            return;
        }
        rc = tiku_peer_job_begin(job_name);
        if (rc != 1) {
            job_name[0] = '\0';             /* busy: at the next look */
            if (rc == 0) {
                looked_once = 0u;           /* another job may wait */
            }
            return;
        }
        rc = tiku_peer_job_text(job_name, job_text, TIKU_PEER_JOB_TEXT_MAX);
        if (rc == TIKU_VFS_EBUSY) {
            job_name[0] = '\0';             /* at the next look */
            return;
        }
        job_len = 0u;
        job_full = 0u;
        if (rc == TIKU_VFS_E2BIG) {
            job_say("peer job: the job is too long\n");
        } else if (rc < 0) {
            job_say("peer job: the job could not be read\n");
        } else {
            job_text[rc] = '\0';
            job_lines(job_text);
        }
    }
    if (tiku_peer_job_finish(job_name, job_out, job_len) == TIKU_VFS_EBUSY) {
        return;                             /* the same result, next pass */
    }
    job_name[0] = '\0';
    looked_once = 0u;                       /* another job may wait */
}

#endif /* TIKU_SHELL_PEER_JOB_RUNNER */
