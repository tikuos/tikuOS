# services/audio/

Audio services: the microphone and the speaker as devices, and the Opus
encoder.  `tiku_audio_vfs.c` mounts `/sys/audio` with the directories of
the devices the build has.

## The microphone (`tiku_mic.c`, `tiku_mic_vfs.c`)

`TIKU_MIC_ENABLE=1` builds a kernel process that drains the port's
capture into a PSRAM ring of `TIKU_MIC_RING_SAMPLES` mono 16 kHz PCM16
samples (four seconds, 128 KB), and two boot providers:

| Node | Behavior |
|---|---|
| `/dev/mic` | Character device.  Each POSIX read moves the oldest waiting samples out as little-endian PCM16, as many whole samples as the buffer holds.  It returns 0 bytes when capture runs and none wait, `ENOTSUP` while the microphone is off, and `EIO` once a failed capture's ring is empty.  A text read (the shell's `read`) renders up to 32 of the oldest samples in decimal and moves them out too. |
| `/sys/audio/mic/enable` | `1` starts capture, `0` stops it and frees the ring; requires `TIKU_VFS_CAP_HW`.  A start while running and a stop while idle change nothing. |
| `/sys/audio/mic/gain` | The microphones' gain in whole dB, 0..36, 30 at boot; requires `TIKU_VFS_CAP_HW`.  It applies at once while capture runs and at each start; a value the port refuses is kept and reported as `EIO`. |
| `/sys/audio/mic/state` | `idle`, `running` or `failed`. |
| `/sys/audio/mic/rate` | 16000. |
| `/sys/audio/mic/buffered`, `captured`, `dropped`, `faults` | Samples waiting, samples put in the ring since the start, samples lost to a full ring, and port errors. |
| `/sys/audio/mic/peak` | The largest magnitude in the last block, 0..32767. |

The process wakes every 16 ms or less and moves every ready block into
the ring.  It drops the first `TIKU_MIC_SETTLE_BLOCKS` (32) blocks after a
start, while the codec's input settles.  A full ring keeps its oldest
samples and counts the rest in `dropped`; a reader that falls more than
four seconds behind loses audio.  A port error stops capture, closes the
port and leaves the ring readable until the next stop or start.

Every call, the process and the VFS handlers run on the kernel thread;
a worker reaches them through the POSIX library.  A port supplies
`tiku_mic_arch_open()`, `_poll()`, `_gain()` and `_close()`:
`tiku_mic_s31.c` averages the Korvo's two microphones from I2S0 and the
ES8389 and sets the codec's input PGA (`tiku_drv_audio_es8389_input()`); the
S31 build selects it with `S31_MIC=1` (`arch/esp32s31/README.md`).
On the P4X Function EV board, `P4X_MIC=1` selects `tiku_mic_p4x.c`.
The ES8311 samples the analog microphone and sends the left I2S slot to
I2S0. Its input gain uses the analog PGA in 3 dB steps with digital trim.

## The speaker (`tiku_speaker.c`, `tiku_speaker_vfs.c`)

`TIKU_SPEAKER_ENABLE=1` builds a PSRAM ring of
`TIKU_SPEAKER_RING_SAMPLES` mono PCM16 samples (65536, 128 KB) that
writers fill and the port's interrupt empties, and two boot providers:

| Node | Behavior |
|---|---|
| `/dev/speaker` | Character device, written only.  A write adds little-endian PCM16 samples to the ring, all of them or none: `EBUSY` while they do not fit, `ERANGE` for more than the ring holds, `EINVAL` for a partial sample, `ENOTSUP` while the speaker is off and `EIO` after a failure. |
| `/sys/audio/speaker/enable` | `1` starts playback, `0` stops it at once and frees the ring, dropping what waits; requires `TIKU_VFS_CAP_HW`.  A start while playing and a stop while idle change nothing. |
| `/sys/audio/speaker/rate` | 8000, 11025, 12000, 16000 (at boot), 22050, 24000, 32000, 44100 or 48000; requires `TIKU_VFS_CAP_HW`.  Another rate while playing is `EBUSY`. |
| `/sys/audio/speaker/volume` | Percent, 0 silent, 70 at boot; requires `TIKU_VFS_CAP_HW`.  It applies at once while playing and at each start; a value the port refuses is kept and reported as `EIO`. |
| `/sys/audio/speaker/master` | Percent of `volume` that is played, 0 silent, 100 at boot; requires `TIKU_VFS_CAP_HW`.  A program sets its own `volume`, and `master` scales all of them; it applies and refuses as `volume` does. |
| `/sys/audio/speaker/state` | `idle`, `running` or `failed`. |
| `/sys/audio/speaker/buffered`, `room` | Samples waiting, and samples a write may add now. |
| `/sys/audio/speaker/played`, `underruns`, `faults` | Since the last start: samples the port has taken, times the ring ran empty (the end of a sound included), and port errors. |

A POSIX writer sees `ENOTSUP` and `ERANGE` as `EIO`.  A writer sends
samples ahead of time and waits on `room`; playback takes no process, so
a busy kernel thread delays it only once the ring is empty.  An empty ring
plays silence.  A port error ends playback and leaves the port held until
the next stop or start.  The service's calls run on the kernel thread
except `tiku_speaker_next()`, which the port calls from its interrupt; a
worker reaches the nodes through the POSIX library.

A port supplies `tiku_speaker_arch_open()`, `_volume()` and `_close()`.
On the P4X Function EV board, `P4X_SPEAKER=1` selects `tiku_speaker_p4x.c`:
I2S0 feeds the ES8311's DAC, and the NS4150B amplifier is switched on
after the codec starts and off before it stops.  One percent of volume is
half a decibel.

The two directions share the codec and the clocks of I2S0
(`arch/esp32p4/tiku_i2s_bus_arch.h`).  The first device to start sets the
rate, and a second at another rate is refused with `EIO`.  The microphone
runs at 16 kHz alone, so the speaker plays at 16 kHz while it captures.

## Opus (`tiku_opus.c`)

`tiku_opus.h` is a mono 16 kHz, 24 kbit/s Ogg Opus encoder over
caller-owned state; `services/storage/tiku_media_record_opus.c` uses it
for the P4's recordings (`kernel/fs/media.md`).

## Proof

Host: `TikuBench/tests/host/kernel/test_mic.c` drives the capture process
over a scripted port, built with a 1300-sample ring so blocks straddle
its end; `mutations/kernel.py` model `mic`.  `test_speaker.c` plays a
1024-sample ring through a scripted port (model `speaker`), and
`test_es8311.c` runs the codec's two halves over a register file (model
`es8311`).  `test_esp32p4_i2s_bus.c` and `test_esp32p4_i2s_rx.c` model I2S0,
its clocks, the pads and the DMA.  `test_vfs_assembly.c` mounts a node
under `/dev` and boots the `mic` and `speaker` profiles.
