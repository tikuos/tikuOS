/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_speaker.h - The speaker as mono PCM16: a PSRAM ring that callers
 * fill and the port's interrupt empties.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef TIKU_SPEAKER_H_
#define TIKU_SPEAKER_H_
#include <stddef.h>
#include <stdint.h>

/** Ring capacity in samples, a power of two: 1.3 seconds at 48 kHz, 128 KB
 *  of PSRAM. */
#ifndef TIKU_SPEAKER_RING_SAMPLES
#define TIKU_SPEAKER_RING_SAMPLES 65536u
#endif
/** Sample rate and volume at boot. */
#ifndef TIKU_SPEAKER_RATE_DEFAULT
#define TIKU_SPEAKER_RATE_DEFAULT 16000u
#endif
#ifndef TIKU_SPEAKER_VOLUME_DEFAULT
#define TIKU_SPEAKER_VOLUME_DEFAULT 70
#endif
#define TIKU_SPEAKER_VOLUME_MAX 100

#define TIKU_SPEAKER_OK          0
#define TIKU_SPEAKER_ERR_STATE  (-1)  /**< not kernel context, or the call
                                           needs the other state */
#define TIKU_SPEAKER_ERR_MEMORY (-2)  /**< no PSRAM for the ring */
#define TIKU_SPEAKER_ERR_DEVICE (-3)  /**< the port refused, or playback
                                           failed */
#define TIKU_SPEAKER_ERR_RANGE  (-4)  /**< a rate, volume or length off its
                                           range */
#define TIKU_SPEAKER_ERR_FULL   (-5)  /**< the ring has no room for the
                                           samples now */

typedef enum {
    TIKU_SPEAKER_IDLE = 0,      /**< stopped; nothing is held */
    TIKU_SPEAKER_RUNNING,       /**< playing the ring, silence once empty */
    TIKU_SPEAKER_FAILED         /**< playback ended on a port error; the
                                     ring and port are held until stop */
} tiku_speaker_state_t;

/** @brief The settings, and the counters since the last start. */
typedef struct {
    uint8_t  state;         /**< tiku_speaker_state_t */
    uint8_t  volume;        /**< percent, 0 silent */
    uint8_t  master;        /**< percent of the volume that is played */
    uint16_t starts;        /**< starts since boot */
    uint32_t rate;          /**< samples a second */
    uint32_t buffered;      /**< samples waiting in the ring */
    uint32_t played;        /**< samples the port has taken */
    uint32_t underruns;     /**< times the ring ran empty, the end of a
                                 sound included */
    uint32_t faults;        /**< port errors; each ends playback */
} tiku_speaker_status_t;

/** @brief Take the PSRAM ring and start the port, which plays silence until
 *         samples come; kernel context.
 *  @return TIKU_SPEAKER_OK, or an error after which nothing is held */
int tiku_speaker_start(void);

/** @brief Stop playback at once, dropping what waits, and free the ring;
 *         kernel context.  Stopping an idle speaker does nothing. */
void tiku_speaker_stop(void);

/**
 * @brief Add @p n little-endian mono samples at @p pcm, of any alignment, to
 *        the ring: all of them or none; kernel context.
 * @return TIKU_SPEAKER_OK; _ERR_FULL when they do not fit now; _ERR_RANGE
 *         when they are more than the ring holds; _ERR_STATE while idle;
 *         _ERR_DEVICE after a failure
 */
int tiku_speaker_write(const void *pcm, size_t n);

/** @brief Set the rate of the next start: 8000, 11025, 12000, 16000, 22050,
 *         24000, 32000, 44100 or 48000; kernel context, not while playing. */
int tiku_speaker_rate(uint32_t hz);

/** @brief Set the volume to @p percent, 0..TIKU_SPEAKER_VOLUME_MAX; kernel
 *         context.  It applies at once while playing, and at each start.
 *  @return _ERR_DEVICE when the port refused it (the setting is kept) */
int tiku_speaker_volume(int percent);

/** @brief Set the master volume, which scales the volume of each program:
 *         @p percent, 0..TIKU_SPEAKER_VOLUME_MAX, 0 silent, and the maximum
 *         at boot; kernel context.  It applies as the volume does.
 *  @return _ERR_DEVICE when the port refused it (the setting is kept) */
int tiku_speaker_master(int percent);

/** @brief Copy the settings, counters and state into @p out. */
void tiku_speaker_status(tiku_speaker_status_t *out);

/** @brief For the port, from its interrupt: put the next @p n samples into
 *         @p out, silence where the ring has none.  @p fault 1 reports a
 *         port error instead: playback has ended and @p out is NULL. */
void tiku_speaker_next(int16_t *out, unsigned n, int fault);

/* The port's playback, called in kernel context. */

/** @brief Start playing tiku_speaker_next() at @p hz, silent until a volume
 *         is set; 0 on success. */
int tiku_speaker_arch_open(uint32_t hz);

/** @brief Set the volume to @p percent, 0 silent; 0 on success. */
int tiku_speaker_arch_volume(int percent);

/** @brief Stop and release what open took; tiku_speaker_next() is not called
 *         after it returns. */
void tiku_speaker_arch_close(void);

#endif
