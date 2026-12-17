/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound of libkeiland's layer for a plain Wayland compositor on Linux:
 * what the layer's files give each other.  The names are not exported
 * (exports.map keeps only the public ones).
 *
 * There is no Keiland compositor to play through, so the process plays its
 * streams itself.  audio-local.c is the layer's transport of the playback
 * streams (userland/desktop/libkeiland/audio/audio-transport.h): it checks
 * what a stream asks for, counts the process's streams, and keeps the
 * compositor's state machine of a stream over a backend stream of its own
 * process.  audio-sink.c chooses where the process's sound goes (the
 * environment variable KEILAND_AUDIO) and opens a backend stream there.
 * audio-clock.c gives the devices that take the frames at the stream's
 * rate by the clock: null, which drops them, and wav, which also writes
 * them to a file.
 *
 * A backend stream is keiland-backend.h's: a ring in a sealed memfd and a
 * pump thread (apps/keiland-linux/backend/audio/pump.c) that carries the
 * frames from the ring to a device, alsa-lib's PCM
 * (apps/keiland-linux/backend/audio-stream-linux.c) or a clock's; what
 * comes of it is taken with kl_backend_audio_stream_next.
 */

#ifndef KEILAND_LINUX_AUDIO_LOCAL_H
#define KEILAND_LINUX_AUDIO_LOCAL_H

#include "userland/desktop/wayland/backend/keiland-backend.h"

/*
 * Opens a backend stream where the process's sound goes.
 *
 * KEILAND_AUDIO is read once in the process, at the first call: unset,
 * empty or "auto" (the first of pulse, alsa and null that makes a stream,
 * found at the first call and kept for the process), "pulse" (alsa-lib's
 * PCM "pulse"), "alsa" (alsa-lib's PCM "default"), "null" (the clock,
 * dropping the frames) or "wav:" with an absolute path of a directory (the
 * clock, writing the frames to a new file there).  Another value is
 * reported with one line on the standard error and plays to null.  The
 * sink chosen is reported with one line on the standard error when it is
 * chosen.
 *
 * format is what the stream plays (not NULL), already checked by the
 * caller as keiland-backend.h says.  On 0, *backend is the stream (its
 * READY or FAILED comes through kl_backend_audio_stream_next, unless it
 * already came: see first), owned by the caller, which ends it with
 * kl_backend_audio_stream_close.  first is filled on every return: its
 * what is 0 when nothing came of the stream yet, or the first report that
 * came (READY with its fd, now the caller's to close; or FAILED), which
 * the choosing of the auto sink took before the return and which the
 * caller handles before any report kl_backend_audio_stream_next gives.
 *
 * The first call of a process that plays to auto waits for the choice, at
 * most KEIUI_AUDIO_WAIT_MS (audio-transport.h) for pulse and alsa together
 * and then the moment null takes to start; the other calls wait for
 * nothing.  Calls from several threads are safe; one that comes while the
 * choice is being made waits for it.
 *
 * Returns 0; ENOTSUP when the sink chosen by name (pulse or alsa) cannot
 * be reached at all (no alsa-lib); ENOMEM; or the errno of a backend
 * stream that could not even start.  *backend is NULL on an error.
 */
int keiui_audio_sink_open(const struct kl_backend_audio_stream_format *format, struct kl_backend_audio_stream **backend, struct kl_backend_audio_stream_report *first);

/*
 * Starts making a backend stream on a device of the clock.
 *
 * The device takes the frames at the stream's rate, by CLOCK_MONOTONIC,
 * while the stream runs, and holds at most 40 ms of them (as alsa-lib's
 * PCM is asked to); what it takes is dropped (directory NULL: the sink
 * null) or appended to a new WAV file in the directory (the sink wav).
 * Its READY comes through kl_backend_audio_stream_next as soon as the
 * pump started the device; a wav device that cannot make its file reports
 * FAILED instead (KL_BACKEND_AUDIO_ERROR_NO_DEVICE when the directory is
 * gone, _UNAVAILABLE when it cannot be written, _NO_MEMORY).
 *
 * format is what the stream plays (not NULL), already checked by the
 * caller as keiland-backend.h says; it is copied.  directory is NULL, or
 * an absolute path of a directory, shorter than PATH_MAX (not checked
 * further here: audio-sink.c checks it when it reads KEILAND_AUDIO).  The
 * pump's device calls take no context of their own (pump.h), so the
 * directory is kept for the process: the first one given is copied, and
 * every later call gives the same one (KEILAND_AUDIO is read once).
 *
 * Returns the stream, which the caller ends with
 * kl_backend_audio_stream_close; or NULL with errno: EINVAL for a
 * directory longer than PATH_MAX or other than the one kept; ENOMEM; or
 * the pump's errno when the ring or the thread could not be made.
 */
struct kl_backend_audio_stream *keiui_audio_clock_open(const struct kl_backend_audio_stream_format *format, const char *directory);

#endif
