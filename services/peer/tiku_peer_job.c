/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_peer_job.c - jobs in the mailbox: the supervisor's and worker's sides.
 *
 * The worker marks a job begun in its result's place before it runs it and
 * writes the result before it deletes the job; the supervisor counts a job
 * done only when it is gone and its result is there.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_peer_job.h"

#if (TIKU_PEER_JOB_ENABLE + 0)

#include <interfaces/peer/tiku_peer.h>
#include <services/peer/tiku_peer_ctl.h>
#include <services/mailbox/tiku_mailbox_vfs.h>
#include <kernel/process/tiku_process.h>
#include <kernel/scheduler/tiku_sched.h>
#include <kernel/timers/tiku_clock.h>
#include <kernel/cpu/tiku_hang.h>
#include <limits.h>
#include <string.h>

/** @brief Bytes of a job's file name: the name, ".job" and the NUL. */
#define JOB_FILE  (TIKU_PEER_JOB_NAME_MAX + 5u)

/** @brief Ticks between looks at the mailbox while no notice comes. */
#define JOB_POLL_TICKS  ((tiku_clock_time_t)(2u * TIKU_CLOCK_SECOND))

/** @brief The longest wait: tiku_clock_time_t is 16 bits of 1/128 s. */
#define JOB_WAIT_MAX_S  500u

/** @brief The result left when the mailbox has no room for the real one. */
static const char job_no_room[] = "peer job: the result did not fit\n";

/** @brief The result's place while a job runs. */
static const char job_begun[] = "peer job: begun\n";

/** @brief The result of a job its worker did not finish. */
static const char job_restarted[] =
    "peer job: the worker restarted during the job\n";

int
tiku_peer_job_name_ok(const char *name)
{
    size_t i, n;

    if (name == (const char *)0) {
        return 0;
    }
    n = strlen(name);
    if (n == 0u || n > TIKU_PEER_JOB_NAME_MAX) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        char c = name[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return 0;
        }
    }
    return 1;
}

/** @brief "<name><ext>" into @p file; 0, or EINVAL for a bad name. */
static int
job_file(char *file, const char *name, const char *ext)
{
    size_t n;

    if (!tiku_peer_job_name_ok(name)) {
        return TIKU_VFS_EINVAL;
    }
    n = strlen(name);
    memcpy(file, name, n);
    memcpy(file + n, ext, 5u);              /* ".job" or ".out", NUL */
    return TIKU_VFS_OK;
}

/** @brief Delete @p file; one that is not there counts as deleted. */
static int
job_delete(const char *file)
{
    int rc = tiku_mailbox_delete(&tiku_mailbox_board, file);

    return (rc == TIKU_VFS_ENOENT) ? TIKU_VFS_OK : rc;
}

/*---------------------------------------------------------------------------*/
/* THE SUPERVISOR                                                            */
/*---------------------------------------------------------------------------*/

/** @brief Delete the old result and tell the peer; the job is in place. */
static int
job_send(const char *out)
{
    int rc = job_delete(out);

    if (rc == TIKU_VFS_OK) {
        tiku_peer_ctl_notice(TIKU_PEER_CTL_TOPIC_MAILBOX);
    }
    return rc;
}

int
tiku_peer_job_submit(const char *name, const char *text, uint32_t len)
{
    char job[JOB_FILE], out[JOB_FILE];
    int rc;

    if (job_file(job, name, ".job") != TIKU_VFS_OK ||
        job_file(out, name, ".out") != TIKU_VFS_OK ||
        text == (const char *)0 || len == 0UL) {
        return TIKU_VFS_EINVAL;
    }
    rc = job_delete(out);
    if (rc == TIKU_VFS_OK) {
        rc = tiku_mailbox_write(&tiku_mailbox_board, job,
                                (const uint8_t *)text, len);
    }
    if (rc == TIKU_VFS_OK) {
        tiku_peer_ctl_notice(TIKU_PEER_CTL_TOPIC_MAILBOX);
    }
    return rc;
}

/**
 * @brief 1 with the result's length in @p len once the job is gone and its
 *        result is there, 0 while the job waits or the bus is busy, or a
 *        negative status.
 */
static int
job_done(const char *job, const char *out, uint32_t *len)
{
    int rc = tiku_mailbox_stat(&tiku_mailbox_board, job, (uint32_t *)0);

    if (rc == TIKU_VFS_OK || rc == TIKU_VFS_EBUSY) {
        return 0;
    }
    if (rc != TIKU_VFS_ENOENT) {
        return rc;
    }
    rc = tiku_mailbox_stat(&tiku_mailbox_board, out, len);
    if (rc == TIKU_VFS_EBUSY) {
        return 0;
    }
    return (rc == TIKU_VFS_OK) ? 1 : rc;
}

int
tiku_peer_job_wait(const char *name, uint32_t seconds)
{
    char job[JOB_FILE], out[JOB_FILE];
    struct tiku_process *self = TIKU_THIS();
    tiku_clock_time_t t0, looked, limit;
    uint16_t heard;
    uint32_t len = 0UL;
    int rc;

    if (job_file(job, name, ".job") != TIKU_VFS_OK ||
        job_file(out, name, ".out") != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    if (seconds > JOB_WAIT_MAX_S) {
        seconds = JOB_WAIT_MAX_S;
    }
    limit = (tiku_clock_time_t)(seconds * TIKU_CLOCK_SECOND);
    t0 = tiku_clock_time();
    for (;;) {
        heard = tiku_mailbox_notices();
        looked = tiku_clock_time();
        rc = job_done(job, out, &len);
        if (rc > 0) {
            return (len > (uint32_t)INT_MAX) ? INT_MAX : (int)len;
        }
        if (rc < 0) {
            return rc;
        }
        while (tiku_mailbox_notices() == heard &&
               (tiku_clock_time_t)(tiku_clock_time() - looked) <
                   JOB_POLL_TICKS) {
            if ((tiku_clock_time_t)(tiku_clock_time() - t0) >= limit) {
                return TIKU_VFS_ESTALE;
            }
            (void)tiku_sched_run_once_except(self);
            tiku_hang_checkin();
        }
        if ((tiku_clock_time_t)(tiku_clock_time() - t0) >= limit) {
            return TIKU_VFS_ESTALE;
        }
    }
}

int
tiku_peer_job_run(uint8_t index, const char *name, const char *text,
                  uint32_t len, uint32_t seconds, uint8_t *switched)
{
    char job[JOB_FILE], out[JOB_FILE];
    tiku_peer_status_t st;
    uint8_t on = 0u;
    int rc;

    if (switched != (uint8_t *)0) {
        *switched = 0u;
    }
    if (job_file(job, name, ".job") != TIKU_VFS_OK ||
        job_file(out, name, ".out") != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    if (tiku_peer_status(index, &st) != TIKU_PEER_OK) {
        return TIKU_VFS_ENOENT;
    }
    if (text != (const char *)0) {
        rc = tiku_peer_job_submit(name, text, len);
    } else {
        rc = tiku_mailbox_stat(&tiku_mailbox_board, job, (uint32_t *)0);
        if (rc == TIKU_VFS_OK) {
            rc = job_send(out);
        }
    }
    if (rc != TIKU_VFS_OK) {
        return rc;
    }
    if (st.state == TIKU_PEER_OFF) {
        if (tiku_peer_start(index) != TIKU_PEER_OK) {
            return TIKU_VFS_EIO;
        }
        on = 1u;
    }
    rc = tiku_peer_job_wait(name, seconds);
    if (on) {
        (void)tiku_peer_stop(index);
    }
    if (switched != (uint8_t *)0) {
        *switched = on;
    }
    return rc;
}

int
tiku_peer_job_result(const char *name, uint32_t offset, char *buf,
                     uint32_t max)
{
    char out[JOB_FILE];

    if (job_file(out, name, ".out") != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    return tiku_mailbox_read_at(&tiku_mailbox_board, out, offset,
                                (uint8_t *)buf, max, (uint32_t *)0);
}

/*---------------------------------------------------------------------------*/
/* THE WORKER                                                                */
/*---------------------------------------------------------------------------*/

/** @brief Where tiku_peer_job_next() puts the first job it finds. */
typedef struct {
    char   *name;
    uint8_t found;
} job_find_t;

/** @brief A listed file: the first "<name>.job" with a good name. */
static void
job_one(const char *file, uint32_t len, void *ctx)
{
    job_find_t *f = (job_find_t *)ctx;
    size_t n = strlen(file);

    (void)len;
    if (f->found || n < 5u || n - 4u > TIKU_PEER_JOB_NAME_MAX ||
        strcmp(file + n - 4u, ".job") != 0) {
        return;
    }
    memcpy(f->name, file, n - 4u);
    f->name[n - 4u] = '\0';
    f->found = (uint8_t)tiku_peer_job_name_ok(f->name);
}

int
tiku_peer_job_next(char *name)
{
    job_find_t f;
    int rc;

    f.name = name;
    f.found = 0u;
    rc = tiku_mailbox_list(&tiku_mailbox_board, job_one, &f);
    return (rc < 0) ? rc : (int)f.found;
}

int
tiku_peer_job_text(const char *name, char *buf, uint32_t max)
{
    char job[JOB_FILE];
    uint32_t total = 0UL;
    int rc;

    if (job_file(job, name, ".job") != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    rc = tiku_mailbox_read_at(&tiku_mailbox_board, job, 0UL,
                              (uint8_t *)buf, max, &total);
    if (rc >= 0 && total > max) {
        return TIKU_VFS_E2BIG;
    }
    return rc;
}

int
tiku_peer_job_begin(const char *name)
{
    char job[JOB_FILE], res[JOB_FILE], was[sizeof(job_begun)];
    uint32_t total = 0UL;
    int rc;

    if (job_file(job, name, ".job") != TIKU_VFS_OK ||
        job_file(res, name, ".out") != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    rc = tiku_mailbox_read_at(&tiku_mailbox_board, res, 0UL, (uint8_t *)was,
                              (uint32_t)(sizeof(job_begun) - 1u), &total);
    if (rc == TIKU_VFS_EBUSY) {
        return rc;
    }
    if (rc == TIKU_VFS_ENOENT) {
        /* With no room for the mark the job still runs. */
        rc = tiku_mailbox_write(&tiku_mailbox_board, res,
                                (const uint8_t *)job_begun,
                                (uint32_t)(sizeof(job_begun) - 1u));
        return (rc == TIKU_VFS_EBUSY) ? rc : 1;
    }
    /* A result beside the job: the mark of an earlier start, or the result
     * of a run cut before the job's deletion. */
    if (rc >= 0 && total == (uint32_t)(sizeof(job_begun) - 1u) &&
        memcmp(was, job_begun, sizeof(job_begun) - 1u) == 0) {
        rc = tiku_mailbox_write(&tiku_mailbox_board, res,
                                (const uint8_t *)job_restarted,
                                (uint32_t)(sizeof(job_restarted) - 1u));
        if (rc == TIKU_VFS_EBUSY) {
            return rc;
        }
    }
    rc = job_delete(job);
    if (rc == TIKU_VFS_EBUSY) {
        return rc;
    }
    tiku_peer_ctl_notice(TIKU_PEER_CTL_TOPIC_MAILBOX);
    return 0;
}

int
tiku_peer_job_finish(const char *name, const char *out, uint32_t len)
{
    char job[JOB_FILE], res[JOB_FILE];
    int rc, del;

    if (job_file(job, name, ".job") != TIKU_VFS_OK ||
        job_file(res, name, ".out") != TIKU_VFS_OK) {
        return TIKU_VFS_EINVAL;
    }
    rc = tiku_mailbox_write(&tiku_mailbox_board, res, (const uint8_t *)out,
                            len);
    if (rc == TIKU_VFS_E2BIG) {
        rc = tiku_mailbox_write(&tiku_mailbox_board, res,
                                (const uint8_t *)job_no_room,
                                (uint32_t)(sizeof(job_no_room) - 1u));
    }
    if (rc == TIKU_VFS_EBUSY) {
        return rc;                          /* the caller tries again */
    }
    del = job_delete(job);
    tiku_peer_ctl_notice(TIKU_PEER_CTL_TOPIC_MAILBOX);
    return (rc != TIKU_VFS_OK) ? rc : del;
}

#endif /* TIKU_PEER_JOB_ENABLE */
