/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_speaker_vfs.c - /dev/speaker, which takes samples, and
 * /sys/audio/speaker, its settings and counters.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_speaker_vfs.h"
#include "tiku_speaker.h"
#include <stdio.h>

/** @brief The VFS status for a service result. */
static int status(int rc)
{
    switch (rc) {
    case TIKU_SPEAKER_OK:         return TIKU_VFS_OK;
    case TIKU_SPEAKER_ERR_RANGE:  return TIKU_VFS_ERANGE;
    case TIKU_SPEAKER_ERR_MEMORY: return TIKU_VFS_E2BIG;
    case TIKU_SPEAKER_ERR_DEVICE: return TIKU_VFS_EIO;
    default:                      return TIKU_VFS_EBUSY;
    }
}

/** @brief The speaker's status as it is at the call. */
static tiku_speaker_status_t now(void)
{
    tiku_speaker_status_t st;

    tiku_speaker_status(&st);
    return st;
}

/*---------------------------------------------------------------------------*/
/* /dev/speaker, THE SAMPLES                                                 */
/*---------------------------------------------------------------------------*/

/** @brief Little-endian mono PCM16, whole samples, added to the ring together
 *  or refused: TIKU_VFS_EBUSY while they do not fit. */
static int dev_write(const char *buf, size_t len)
{
    if (len == 0 || len % sizeof(int16_t) != 0) return TIKU_VFS_EINVAL;
    if (now().state == TIKU_SPEAKER_IDLE) return TIKU_VFS_ENOTSUP;
    return status(tiku_speaker_write(buf, len / sizeof(int16_t)));
}

static const tiku_vfs_desc_t dev_desc = {
    .ecost = TIKU_VFS_E_PERIPH, .flags = TIKU_VFS_DF_CHAR
};

static const tiku_vfs_node_t dev_node = {
    .name = "speaker", .type = TIKU_VFS_FILE, .write = dev_write, .desc = &dev_desc
};

/*---------------------------------------------------------------------------*/
/* /sys/audio/speaker, THE SETTINGS AND COUNTERS                             */
/*---------------------------------------------------------------------------*/

/** @brief A decimal number of 1 to @p digits digits, a trailing newline or
 *  space ignored, or -1. */
static long number(const char *buf, size_t len, size_t digits)
{
    long value = 0;

    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' '))
        len--;
    if (len == 0 || len > digits) return -1;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] < '0' || buf[i] > '9') return -1;
        value = value * 10 + (buf[i] - '0');
    }
    return value;
}

/** @brief @p value in decimal and a newline. */
static int put(char *buf, size_t max, uint32_t value)
{ return snprintf(buf, max, "%lu\n", (unsigned long)value); }

/** @brief "1" while the speaker plays, else "0". */
static int enable_read(char *buf, size_t max)
{ return put(buf, max, now().state == TIKU_SPEAKER_RUNNING); }

/** @brief "1" starts playback and "0" stops it; a start while playing and a
 *  stop while idle change nothing. */
static int enable_write(const char *buf, size_t len)
{
    long on = number(buf, len, 1);

    if (on != 0 && on != 1) return TIKU_VFS_EINVAL;
    if (on == 0) tiku_speaker_stop();
    if (on == 0 || now().state == TIKU_SPEAKER_RUNNING) return TIKU_VFS_OK;
    return status(tiku_speaker_start());
}

/** @brief The rate in Hz, of playback or of the next start. */
static int rate_read(char *buf, size_t max) { return put(buf, max, now().rate); }

/** @brief One of the rates tiku_speaker_rate() takes; TIKU_VFS_EBUSY while
 *  the speaker plays at another. */
static int rate_write(const char *buf, size_t len)
{
    long hz = number(buf, len, 5);

    return hz < 0 ? TIKU_VFS_EINVAL : status(tiku_speaker_rate((uint32_t)hz));
}

/** @brief The volume in percent. */
static int volume_read(char *buf, size_t max) { return put(buf, max, now().volume); }

/** @brief A whole percentage, 0 silent. */
static int volume_write(const char *buf, size_t len)
{
    long percent = number(buf, len, 3);

    return percent < 0 ? TIKU_VFS_EINVAL : status(tiku_speaker_volume((int)percent));
}

/** @brief The master volume in percent. */
static int master_read(char *buf, size_t max) { return put(buf, max, now().master); }

/** @brief A whole percentage of each volume, 0 silent. */
static int master_write(const char *buf, size_t len)
{
    long percent = number(buf, len, 3);

    return percent < 0 ? TIKU_VFS_EINVAL : status(tiku_speaker_master((int)percent));
}

/** @brief "idle", "running" or "failed", the last after a port error. */
static int state_read(char *buf, size_t max)
{
    static const char *const names[] = {"idle", "running", "failed"};
    unsigned s = now().state;

    return snprintf(buf, max, "%s\n", s < 3u ? names[s] : "failed");
}

/** @brief The samples waiting in the ring. */
static int buffered_read(char *buf, size_t max) { return put(buf, max, now().buffered); }

/** @brief The samples a write may add now: 0 unless the speaker plays. */
static int room_read(char *buf, size_t max)
{
    tiku_speaker_status_t st = now();

    return put(buf, max, st.state == TIKU_SPEAKER_RUNNING
                             ? TIKU_SPEAKER_RING_SAMPLES - st.buffered : 0u);
}

/** @brief The samples the port has taken since the last start. */
static int played_read(char *buf, size_t max) { return put(buf, max, now().played); }

/** @brief The times the ring ran empty since the last start. */
static int underruns_read(char *buf, size_t max) { return put(buf, max, now().underruns); }

/** @brief The port errors since the last start. */
static int faults_read(char *buf, size_t max) { return put(buf, max, now().faults); }

static const tiku_vfs_desc_t switch_desc = {
    .vtype = TIKU_VFS_T_BOOL, .unit = TIKU_VFS_U_BOOL, .fresh = TIKU_VFS_FRESH_CACHED
};
static const tiku_vfs_desc_t rate_desc = {
    .vtype = TIKU_VFS_T_U32, .unit = TIKU_VFS_U_HERTZ, .fresh = TIKU_VFS_FRESH_CACHED,
    .flags = TIKU_VFS_DF_RANGE, .vmin = 8000, .vmax = 48000
};
static const tiku_vfs_desc_t volume_desc = {
    .vtype = TIKU_VFS_T_U32, .unit = TIKU_VFS_U_PERCENT, .fresh = TIKU_VFS_FRESH_CACHED,
    .flags = TIKU_VFS_DF_RANGE, .vmax = TIKU_SPEAKER_VOLUME_MAX
};
static const tiku_vfs_desc_t master_desc = {
    .vtype = TIKU_VFS_T_U32, .unit = TIKU_VFS_U_PERCENT, .fresh = TIKU_VFS_FRESH_CACHED,
    .flags = TIKU_VFS_DF_RANGE, .vmax = TIKU_SPEAKER_VOLUME_MAX
};
static const tiku_vfs_desc_t count_desc = {
    .vtype = TIKU_VFS_T_U32, .unit = TIKU_VFS_U_COUNT, .fresh = TIKU_VFS_FRESH_LIVE
};

const tiku_vfs_node_t tiku_speaker_vfs_nodes[TIKU_SPEAKER_VFS_NODES] = {
    {.name = "enable", .type = TIKU_VFS_FILE, .read = enable_read, .write = enable_write,
     .desc = &switch_desc, .req_cap = TIKU_VFS_CAP_HW},
    {.name = "rate", .type = TIKU_VFS_FILE, .read = rate_read, .write = rate_write,
     .desc = &rate_desc, .req_cap = TIKU_VFS_CAP_HW},
    {.name = "volume", .type = TIKU_VFS_FILE, .read = volume_read, .write = volume_write,
     .desc = &volume_desc, .req_cap = TIKU_VFS_CAP_HW},
    {.name = "master", .type = TIKU_VFS_FILE, .read = master_read, .write = master_write,
     .desc = &master_desc, .req_cap = TIKU_VFS_CAP_HW},
    {.name = "state", .type = TIKU_VFS_FILE, .read = state_read},
    {.name = "buffered", .type = TIKU_VFS_FILE, .read = buffered_read, .desc = &count_desc},
    {.name = "room", .type = TIKU_VFS_FILE, .read = room_read, .desc = &count_desc},
    {.name = "played", .type = TIKU_VFS_FILE, .read = played_read, .desc = &count_desc},
    {.name = "underruns", .type = TIKU_VFS_FILE, .read = underruns_read, .desc = &count_desc},
    {.name = "faults", .type = TIKU_VFS_FILE, .read = faults_read, .desc = &count_desc},
};

const tiku_vfs_node_t *tiku_speaker_vfs_dev(void) { return &dev_node; }
