/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_speaker_vfs.h - The speaker's nodes: speaker under /dev, and the
 * directory tiku_audio_vfs.c puts under /sys/audio.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_SPEAKER_VFS_H_
#define TIKU_SPEAKER_VFS_H_

#include <kernel/vfs/tiku_vfs.h>

/** @brief /dev/speaker: each write adds PCM16 samples, whole or not at all. */
const tiku_vfs_node_t *tiku_speaker_vfs_dev(void);

/** @brief /sys/audio/speaker's children: enable, rate, volume and master
 *         (capability HW), state, buffered, room, played, underruns and
 *         faults. */
#define TIKU_SPEAKER_VFS_NODES 10u
extern const tiku_vfs_node_t tiku_speaker_vfs_nodes[TIKU_SPEAKER_VFS_NODES];

#endif
