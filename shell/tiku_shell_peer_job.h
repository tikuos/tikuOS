/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_peer_job.h - peer jobs run through this side's shell.
 *
 * The worker's side of services/peer/tiku_peer_job.h: the shell's main loop
 * runs a job's lines, their output captured as the job's result.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_SHELL_PEER_JOB_H_
#define TIKU_SHELL_PEER_JOB_H_

#include <services/peer/tiku_peer_job.h>

/** @brief 1 where the shell runs peer jobs: a build with jobs, on the side
 *         that does not supervise its peer. */
#if (TIKU_PEER_JOB_ENABLE + 0) && !TIKU_PEER_JOB_SUPERVISOR
#define TIKU_SHELL_PEER_JOB_RUNNER  1
#else
#define TIKU_SHELL_PEER_JOB_RUNNER  0
#endif

#if TIKU_SHELL_PEER_JOB_RUNNER
/**
 * @brief Run one job from the mailbox, from the shell's main loop.  Looks
 *        once after boot, after each mailbox notice from the peer, and every
 *        10 s; looks again at once after a job.
 */
void tiku_shell_peer_job_tick(void);

/** @brief 1 while a job taken from the mailbox is still running, else 0. */
uint8_t tiku_shell_peer_job_running(void);
#endif

#endif /* TIKU_SHELL_PEER_JOB_H_ */
