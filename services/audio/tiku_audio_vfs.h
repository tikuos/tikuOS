/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_audio_vfs.h - /sys/audio, for boot to mount under /sys.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_AUDIO_VFS_H_
#define TIKU_AUDIO_VFS_H_

#include <kernel/vfs/tiku_vfs.h>

/** @brief audio, with a directory for each audio device the build has: mic
 *         and speaker. */
const tiku_vfs_node_t *tiku_audio_vfs_sys(void);

#endif
