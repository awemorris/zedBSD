/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound's playback streams on alsa-lib's PCMs, by name.
 *
 * The compositor plays to the PCM "default" through
 * kl_backend_audio_stream_open (keiland-backend.h), which is
 * kl_backend_audio_stream_open_pcm with that name.  libkeiland's layer for
 * a plain Wayland compositor, which has no Keiland compositor to play
 * through, opens a stream of its own process on "default" or on "pulse"
 * (alsa-plugins' PCM of PulseAudio, which PipeWire's pipewire-pulse also
 * serves).  Only these two names are known: the pump's device calls take
 * no context of their own (pump.h), so each name has its own table of
 * calls in audio-stream-linux.c.
 */

#ifndef KL_BACKEND_AUDIO_ALSA_H
#define KL_BACKEND_AUDIO_ALSA_H

#include "userland/desktop/wayland/backend/keiland-backend.h"

/* The PCM the compositor's streams play to: alsa-lib's default device. */
#define KL_BACKEND_ALSA_PCM_DEFAULT	"default"

/* alsa-plugins' PCM of PulseAudio (pipewire-pulse serves it too). */
#define KL_BACKEND_ALSA_PCM_PULSE	"pulse"

/*
 * Starts making a playback stream on alsa-lib's PCM of a name.
 *
 * It does what kl_backend_audio_stream_open does on "default": the ring is
 * made at once, and the stream's pump opens the PCM on its own thread and
 * reports READY or FAILED through kl_backend_audio_stream_next.  A PCM
 * that refuses for a moment (KL_BACKEND_AUDIO_ERROR_UNAVAILABLE, or its
 * format refused) is tried again up to five times, 200 ms apart, so a
 * FAILED can come about a second after the call.  The opens of every PCM
 * are made one at a time, under alsa-lib's lock of this file.
 *
 * format is what the stream plays (not NULL), checked by the caller as
 * keiland-backend.h says (a format of KL_BACKEND_AUDIO_FORMAT_*, 1 or 2
 * channels, 8000 to 192000 frames a second); it is copied.  name is
 * KL_BACKEND_ALSA_PCM_DEFAULT or KL_BACKEND_ALSA_PCM_PULSE, compared as a
 * string; NULL and every other name are refused.
 *
 * Returns the stream, which the caller ends with
 * kl_backend_audio_stream_close; or NULL with errno: EINVAL for a name
 * that is not one of the two, ENOTSUP when alsa-lib is not there or lacks
 * one of the calls used, or the pump's errno (ENOMEM, or the error of the
 * memfd, the pipe or the thread) when the stream could not even start.
 */
struct kl_backend_audio_stream *kl_backend_audio_stream_open_pcm(const struct kl_backend_audio_stream_format *format, const char *name);

#endif
