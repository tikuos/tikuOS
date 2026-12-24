/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_peer_job.h - work a supervisor leaves for its peer in the mailbox.
 *
 * A job is shell lines in /mailbox/<name>.job.  The worker runs them, leaves
 * their output in /mailbox/<name>.out, then deletes the job.  The supervisor
 * switches the peer on for a job it finds off, and off again after.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_PEER_JOB_H_
#define TIKU_PEER_JOB_H_

#include <stdint.h>

/** @brief Longest job name: with ".job" it fills a mailbox name. */
#define TIKU_PEER_JOB_NAME_MAX  19u

/** @brief Seconds of this side's clock the supervisor waits for a result. */
#ifndef TIKU_PEER_JOB_WAIT_S
#define TIKU_PEER_JOB_WAIT_S    60u
#endif

/** @brief 1 on the side with board controls, which switches its peer's
 *         power and submits jobs, as boot/tiku_boot_peer.c decides the
 *         supervisor; 0 on the side that runs them. */
#if (TIKU_BOARD_HAS_BOARD_CTL + 0)
#define TIKU_PEER_JOB_SUPERVISOR  1
#else
#define TIKU_PEER_JOB_SUPERVISOR  0
#endif

#if (TIKU_PEER_JOB_ENABLE + 0)

/*
 * A name is 1 to TIKU_PEER_JOB_NAME_MAX characters of A-Z, a-z, 0-9, '_'
 * and '-'.  Every call returns 0 or a byte count, or a negative TIKU_VFS_*
 * status: EINVAL for a bad name or an empty job, ENOENT for no such job or
 * peer, ESTALE for a job not done in time, EIO for a peer that did not
 * start, and the mailbox's own statuses.
 */

/** @brief 1 when @p name can name a job, else 0. */
int tiku_peer_job_name_ok(const char *name);

/*---------------------------------------------------------------------------*/
/* THE SUPERVISOR                                                            */
/*---------------------------------------------------------------------------*/

/**
 * @brief Leave a job: its old result is deleted first, then its lines are
 *        written and the peer is told.
 */
int tiku_peer_job_submit(const char *name, const char *text, uint32_t len);

/**
 * @brief Wait until the job's file is gone and its result is there,
 *        running the scheduler meanwhile.
 * @param seconds  This side's clock; at most 500
 * @return the result's length
 */
int tiku_peer_job_wait(const char *name, uint32_t seconds);

/**
 * @brief Run a job on the peer at @p index: submit @p text (NULL runs the
 *        job file already there), switch the peer on if it is off, wait,
 *        and switch it off again if this call switched it on.
 * @param switched  Out, optional: 1 when this call switched the peer on
 * @return the result's length
 */
int tiku_peer_job_run(uint8_t index, const char *name, const char *text,
                      uint32_t len, uint32_t seconds, uint8_t *switched);

/** @brief Copy at most @p max bytes of the job's result from @p offset on. */
int tiku_peer_job_result(const char *name, uint32_t offset, char *buf,
                         uint32_t max);

/*---------------------------------------------------------------------------*/
/* THE WORKER                                                                */
/*---------------------------------------------------------------------------*/

/**
 * @brief The name of a job waiting in the mailbox.
 * @param name  Out: TIKU_PEER_JOB_NAME_MAX + 1 bytes
 * @return 1 when there is one, 0 when there is none
 */
int tiku_peer_job_next(char *name);

/**
 * @brief The job's lines into @p buf.
 * @return their length, or E2BIG when they are longer than @p max
 */
int tiku_peer_job_text(const char *name, char *buf, uint32_t max);

/**
 * @brief Begin the job: leave a mark in its result's place.  A job with a
 *        result already there began at an earlier start: it is deleted, its
 *        mark replaced by a line that says so, and the peer told.
 * @return 1 to run the job, 0 when it is not to run, or EBUSY to call again
 */
int tiku_peer_job_begin(const char *name);

/**
 * @brief Leave the job's result, then delete the job and tell the peer.
 *        With no room for the result a line saying so takes its place, or
 *        none does; on EBUSY the caller calls again with the same result.
 */
int tiku_peer_job_finish(const char *name, const char *out, uint32_t len);

#endif /* TIKU_PEER_JOB_ENABLE */

#endif /* TIKU_PEER_JOB_H_ */
