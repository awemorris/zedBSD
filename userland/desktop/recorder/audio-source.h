/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One stream of audiod's that the recorder records from -- the microphone
 * (CAPTURE) or the system's sound (MONITOR) -- on a connection of its own:
 * S16 stereo at 48 kHz in a ring of one second.
 */

#ifndef RECORDER_AUDIO_SOURCE_H
#define RECORDER_AUDIO_SOURCE_H

#include <stdint.h>

/* The stream's rate, its ring and its period (frames). */
#define AUDIO_SOURCE_RATE	48000U
#define AUDIO_SOURCE_BUFFER	48000U
#define AUDIO_SOURCE_PERIOD	1024U

/* One stream, open from audio_source_open to audio_source_close. */
struct audio_source;

/*
 * Makes and starts a stream of a direction (AUDIOD_CAPTURE or AUDIOD_MONITOR
 * of userland/base/audiod/protocol.h), never waiting longer than 200 ms in
 * all.  Returns 0 and *source; ENOTSUP when audiod has no monitor streams;
 * the errno value audiod refused with, or of what failed here.
 */
int audio_source_open(unsigned direction, struct audio_source **source);

/*
 * Takes samples that have come, without waiting: up to capacity stereo
 * frames, the first at *time_ns (CLOCK_MONOTONIC; for the system's sound the
 * time it is heard).  *count is 0 when none waited.  Returns 0, or an errno
 * value once the stream is gone (EPIPE: audiod's end closed).
 */
int audio_source_read(struct audio_source *source, int16_t *frames, uint32_t capacity, uint32_t *count, int64_t *time_ns);

/* The periods audiod had to drop because the ring was full. */
uint32_t audio_source_overruns(const struct audio_source *source);

/* Closes the stream (NULL is ignored). */
void audio_source_close(struct audio_source *source);

#endif
