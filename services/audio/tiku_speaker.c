/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_speaker.c - The playback ring.  Kernel-context calls move its head;
 * the port's interrupt, on the kernel's core, moves its tail.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_speaker.h"
#include <kernel/memory/tiku_mem.h>
#include <kernel/threads/tiku_thread.h>
#include <string.h>

#define RING TIKU_SPEAKER_RING_SAMPLES
#define RING_BYTES (RING * sizeof(int16_t))
#define ARENA_TAG 0x53u
#if (RING & (RING - 1u)) != 0
#error "TIKU_SPEAKER_RING_SAMPLES must be a power of two"
#endif

static struct {
    tiku_arena_t arena;
    int16_t *ring;
    volatile uint32_t head, tail;   /* samples written and played */
    volatile uint32_t underruns, faults;
    volatile uint8_t state;
    uint8_t starved;                /* the last block had silence in it */
    uint8_t volume, master;
    uint16_t starts;
    uint32_t rate;
} spk = {.starved = 1, .volume = TIKU_SPEAKER_VOLUME_DEFAULT, .master = TIKU_SPEAKER_VOLUME_MAX,
         .rate = TIKU_SPEAKER_RATE_DEFAULT};

/** @brief Release the ring and its arena. */
static void release(void)
{
    if (spk.ring != NULL) (void)tiku_mem_workspace_close(&spk.arena);
    spk.ring = NULL;
}

/** @brief Give a running port the volume's share of the master volume,
 *  rounded up, so that only a 0 is silent. */
static int apply(void)
{
    int percent = (spk.volume * spk.master + 99) / 100;

    if (spk.state == TIKU_SPEAKER_RUNNING && tiku_speaker_arch_volume(percent) != 0)
        return TIKU_SPEAKER_ERR_DEVICE;
    return TIKU_SPEAKER_OK;
}

int tiku_speaker_start(void)
{
    if (!tiku_thread_in_kernel() || spk.state == TIKU_SPEAKER_RUNNING)
        return TIKU_SPEAKER_ERR_STATE;
    tiku_speaker_stop();
    if (tiku_tier_arena_create_span(&spk.arena, TIKU_MEM_PSRAM, 0, RING_BYTES, 64,
                                    ARENA_TAG) != TIKU_MEM_OK)
        return TIKU_SPEAKER_ERR_MEMORY;
    spk.ring = tiku_arena_alloc(&spk.arena, RING_BYTES);
    if (spk.ring == NULL) {
        (void)tiku_arena_destroy(&spk.arena);
        return TIKU_SPEAKER_ERR_MEMORY;
    }
    spk.head = spk.tail = 0;
    spk.underruns = spk.faults = 0;
    spk.starved = 1;
    /* The port's first interrupt may come before its open returns. */
    spk.state = TIKU_SPEAKER_RUNNING;
    if (tiku_speaker_arch_open(spk.rate) != 0) {
        spk.state = TIKU_SPEAKER_IDLE;
        release();
        return TIKU_SPEAKER_ERR_DEVICE;
    }
    if (apply() != TIKU_SPEAKER_OK) {
        tiku_speaker_stop();
        return TIKU_SPEAKER_ERR_DEVICE;
    }
    spk.starts++;
    return TIKU_SPEAKER_OK;
}

void tiku_speaker_stop(void)
{
    if (!tiku_thread_in_kernel()) return;
    if (spk.state != TIKU_SPEAKER_IDLE) tiku_speaker_arch_close();
    spk.state = TIKU_SPEAKER_IDLE;
    release();
    spk.head = spk.tail;
}

int tiku_speaker_write(const void *pcm, size_t n)
{
    uint32_t head = spk.head, at = head & (RING - 1u), first = RING - at;

    if (!tiku_thread_in_kernel() || spk.state == TIKU_SPEAKER_IDLE)
        return TIKU_SPEAKER_ERR_STATE;
    if (spk.state == TIKU_SPEAKER_FAILED) return TIKU_SPEAKER_ERR_DEVICE;
    if (pcm == NULL || n > RING) return TIKU_SPEAKER_ERR_RANGE;
    if (n > RING - (head - spk.tail)) return TIKU_SPEAKER_ERR_FULL;
    if (first > n) first = (uint32_t)n;
    memcpy(&spk.ring[at], pcm, first * sizeof(int16_t));
    memcpy(spk.ring, (const uint8_t *)pcm + first * sizeof(int16_t),
           (n - first) * sizeof(int16_t));
    /* The samples are stored before the interrupt sees the new head. */
    __atomic_signal_fence(__ATOMIC_RELEASE);
    spk.head = head + (uint32_t)n;
    return TIKU_SPEAKER_OK;
}

void tiku_speaker_next(int16_t *out, unsigned n, int fault)
{
    uint32_t tail = spk.tail, waiting = spk.head - tail, at, first;
    unsigned have = waiting < n ? (unsigned)waiting : n;

    if (fault) {
        spk.faults++;
        spk.state = TIKU_SPEAKER_FAILED;
        return;
    }
    __atomic_signal_fence(__ATOMIC_ACQUIRE);
    at = tail & (RING - 1u);
    first = RING - at < have ? RING - at : have;
    memcpy(out, &spk.ring[at], first * sizeof(int16_t));
    memcpy(&out[first], spk.ring, (have - first) * sizeof(int16_t));
    memset(&out[have], 0, (n - have) * sizeof(int16_t));
    if (have < n && !spk.starved) spk.underruns++;
    spk.starved = have < n;
    spk.tail = tail + have;
}

int tiku_speaker_rate(uint32_t hz)
{
    static const uint16_t rates[] = {8000, 11025, 12000, 16000, 22050,
                                     24000, 32000, 44100, 48000};

    if (!tiku_thread_in_kernel()) return TIKU_SPEAKER_ERR_STATE;
    for (unsigned i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        if (rates[i] != hz) continue;
        if (spk.state != TIKU_SPEAKER_IDLE && hz != spk.rate)
            return TIKU_SPEAKER_ERR_STATE;
        spk.rate = hz;
        return TIKU_SPEAKER_OK;
    }
    return TIKU_SPEAKER_ERR_RANGE;
}

int tiku_speaker_volume(int percent)
{
    if (!tiku_thread_in_kernel()) return TIKU_SPEAKER_ERR_STATE;
    if (percent < 0 || percent > TIKU_SPEAKER_VOLUME_MAX) return TIKU_SPEAKER_ERR_RANGE;
    spk.volume = (uint8_t)percent;
    return apply();
}

int tiku_speaker_master(int percent)
{
    if (!tiku_thread_in_kernel()) return TIKU_SPEAKER_ERR_STATE;
    if (percent < 0 || percent > TIKU_SPEAKER_VOLUME_MAX) return TIKU_SPEAKER_ERR_RANGE;
    spk.master = (uint8_t)percent;
    return apply();
}

void tiku_speaker_status(tiku_speaker_status_t *out)
{
    uint32_t tail = spk.tail;   /* read first: the head only grows */

    if (out == NULL) return;
    *out = (tiku_speaker_status_t){
        .state = spk.state, .volume = spk.volume, .master = spk.master,
        .starts = spk.starts, .rate = spk.rate,
        .buffered = spk.head - tail, .played = tail,
        .underruns = spk.underruns, .faults = spk.faults
    };
}
