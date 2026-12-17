/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The playback streams' transport of libkeiland's layer for a plain
 * Wayland compositor on Linux: the process plays its streams itself.
 *
 * Each stream has a backend stream of the process's own sink
 * (audio-sink.c), whose reports go through the state machine of the
 * compositor's userland/desktop/wayland/audio-stream.c before they are
 * told to audio.c: the same checks of what a stream asks for, the same
 * limit of a process's streams, READY only while pending, DRAINED only
 * while draining, an underrun told once after each control, and a
 * control's failure answered as the compositor answers it.  The two are
 * the same rules written twice: a change to one is a change to both.
 *
 * What the state machine decides to tell is queued, and the queue is
 * passed on only inside keiui_audio_transport_read, as audio-transport.h
 * asks.
 */

#include <keiland/keiland.h>

#include "userland/desktop/libkeiland/audio/audio-transport.h"
#include "userland/desktop/libkeiland/audio/kl-audio-protocol.h"
#include "apps/libkeiland/linux/audio-local.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * The queue of what is to be told: at most one each of READY, FAILED and
 * LOST, the result of the one control awaited and of a control refused in
 * the meantime, one DRAINED and one UNDERRUN, so seven; eight leaves room.
 */
#define LOCAL_TOLD_MAX		8U

/* How often a backend stream whose reports come without a descriptor is looked at (ms). */
#define LOCAL_LOOK_MS		5

/* The controls are the backend's, so that a control is passed on as it is. */
_Static_assert(KEIUI_AUDIO_CONTROL_START == KL_BACKEND_AUDIO_START, "start");
_Static_assert(KEIUI_AUDIO_CONTROL_STOP == KL_BACKEND_AUDIO_STOP, "stop");
_Static_assert(KEIUI_AUDIO_CONTROL_FLUSH == KL_BACKEND_AUDIO_FLUSH, "flush");
_Static_assert(KEIUI_AUDIO_CONTROL_DRAIN == KL_BACKEND_AUDIO_DRAIN, "drain");

/* The backend's errors are the wire's, so that an error is told as it is. */
_Static_assert(KL_BACKEND_AUDIO_ERROR_NONE == KL_AUDIO_ERROR_NONE, "NONE");
_Static_assert(KL_BACKEND_AUDIO_ERROR_INVALID == KL_AUDIO_ERROR_INVALID, "INVALID");
_Static_assert(KL_BACKEND_AUDIO_ERROR_NO_DEVICE == KL_AUDIO_ERROR_NO_DEVICE, "NO_DEVICE");
_Static_assert(KL_BACKEND_AUDIO_ERROR_UNAVAILABLE == KL_AUDIO_ERROR_UNAVAILABLE, "UNAVAILABLE");
_Static_assert(KL_BACKEND_AUDIO_ERROR_UNSUPPORTED == KL_AUDIO_ERROR_UNSUPPORTED, "UNSUPPORTED");
_Static_assert(KL_BACKEND_AUDIO_ERROR_NO_MEMORY == KL_AUDIO_ERROR_NO_MEMORY, "NO_MEMORY");
_Static_assert(KL_BACKEND_AUDIO_ERROR_TOO_MANY == KL_AUDIO_ERROR_TOO_MANY, "TOO_MANY");
_Static_assert(KL_BACKEND_AUDIO_ERROR_STATE == KL_AUDIO_ERROR_STATE, "STATE");
_Static_assert(KL_BACKEND_AUDIO_ERROR_GONE == KL_AUDIO_ERROR_GONE, "GONE");
_Static_assert(KL_BACKEND_AUDIO_ERROR_BROKEN == KL_AUDIO_ERROR_BROKEN, "BROKEN");
_Static_assert(KL_BACKEND_AUDIO_ERROR_FAILED == KL_AUDIO_ERROR_FAILED, "FAILED");

/* The ring's page and version are the wire's, so that audio.c maps the backend's ring as it is. */
_Static_assert(KL_BACKEND_AUDIO_RING_HEADER == KL_AUDIO_RING_HEADER, "ring header");
_Static_assert(KL_BACKEND_AUDIO_RING_VERSION == KL_AUDIO_RING_VERSION_VALUE, "ring version");

/* The formats are the backend's, so that a format is asked for as it is. */
_Static_assert(KL_AUDIO_FORMAT_S16_LE == KL_BACKEND_AUDIO_FORMAT_S16_LE, "S16_LE");
_Static_assert(KL_AUDIO_FORMAT_S32_LE == KL_BACKEND_AUDIO_FORMAT_S32_LE, "S32_LE");
_Static_assert(KL_AUDIO_FORMAT_F32_LE == KL_BACKEND_AUDIO_FORMAT_F32_LE, "F32_LE");

/*
 * Where a stream is, as the compositor's state machine has it: pending
 * until READY or FAILED; stopped, running or draining after READY; failed
 * or lost at the end (nothing is told after either).
 */
enum local_state {
	LOCAL_PENDING,
	LOCAL_STOPPED,
	LOCAL_RUNNING,
	LOCAL_DRAINING,
	LOCAL_FAILED,
	LOCAL_LOST
};

/*
 * The layer's record of one stream (audio-transport.h).
 *
 * keiui_audio_transport_open makes it and keiui_audio_transport_close
 * frees it; audio.c serializes every call on it, so it has no lock of its
 * own.  backend is the process's own backend stream, NULL before the sink
 * opened one and after it was let go; while it is not NULL the record
 * holds one of the process's streams (local_count).  told is a ring of
 * told_count reports from told_first, the things to tell audio.c at the
 * next read, in order; a READY there holds its fd until it is told.
 */
struct keiui_audio_transport {
	struct kl_audio_stream *owner;
	struct kl_backend_audio_stream *backend;
	enum local_state state;

	/* The one control awaited (waiting 1): its request and its KL_BACKEND_AUDIO_START ... _DRAIN. */
	unsigned waiting;
	uint32_t waiting_request;
	unsigned waiting_what;

	/* Whether an underrun may be told (set by each control's answer, cleared by the underrun told). */
	unsigned underrun_armed;

	struct kl_backend_audio_stream_report told[LOCAL_TOLD_MAX];
	unsigned told_first;
	unsigned told_count;
};

/*
 * How many backend streams the process holds: a stream is counted from
 * its open's check to the moment its backend stream is let go.  Guarded
 * by local_count_lock, which is held only to check and change it.
 */
static pthread_mutex_t local_count_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned local_count;

/*
 * Starts making a stream on the process's own sink (audio-transport.h).
 */
int
keiui_audio_transport_open(
	struct kl_audio_stream *stream,
	const struct kl_audio_format *format,
	struct keiui_audio_transport **transport)
{
	/* Not written yet. */
	(void)stream;
	(void)format;
	(void)transport;
	(void)local_count_lock;
	(void)local_count;
	return ENOSYS;
}

/*
 * Passes a control to the backend stream (audio-transport.h).
 */
int
keiui_audio_transport_send(
	struct keiui_audio_transport *transport,
	unsigned control,
	uint32_t request)
{
	/* Not written yet. */
	(void)transport;
	(void)control;
	(void)request;
	return ENOSYS;
}

/*
 * Takes what came of the backend stream and tells it (audio-transport.h).
 */
int
keiui_audio_transport_read(
	struct keiui_audio_transport *transport,
	int timeout_ms)
{
	/* Not written yet. */
	(void)transport;
	(void)timeout_ms;
	return 0;
}

/*
 * Lets the backend stream go without waiting (audio-transport.h).
 */
void
keiui_audio_transport_abandon(
	struct keiui_audio_transport *transport)
{
	/* Not written yet. */
	(void)transport;
}

/*
 * Lets the record of a stream go (audio-transport.h).
 */
void
keiui_audio_transport_close(
	struct keiui_audio_transport *transport)
{
	/* Not written yet. */
	(void)transport;
}
