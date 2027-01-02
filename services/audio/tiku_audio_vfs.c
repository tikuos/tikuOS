/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_audio_vfs.c - /sys/audio over the microphone's and speaker's nodes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_audio_vfs.h"
#if TIKU_MIC_ENABLE
#include "tiku_mic_vfs.h"
#endif
#if TIKU_SPEAKER_ENABLE
#include "tiku_speaker_vfs.h"
#endif

static const tiku_vfs_node_t devices[] = {
#if TIKU_MIC_ENABLE
    {.name = "mic", .type = TIKU_VFS_DIR, .children = tiku_mic_vfs_nodes,
     .child_count = TIKU_MIC_VFS_NODES},
#endif
#if TIKU_SPEAKER_ENABLE
    {.name = "speaker", .type = TIKU_VFS_DIR, .children = tiku_speaker_vfs_nodes,
     .child_count = TIKU_SPEAKER_VFS_NODES},
#endif
};

static const tiku_vfs_node_t audio = {
    .name = "audio", .type = TIKU_VFS_DIR, .children = devices,
    .child_count = sizeof devices / sizeof devices[0]
};

const tiku_vfs_node_t *tiku_audio_vfs_sys(void) { return &audio; }
