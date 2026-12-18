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

static unsigned local_check(const struct kl_audio_format *format);
static int local_reserve(void);
static void local_unreserve(void);
static void local_release(struct keiui_audio_transport *transport);
static void local_take(struct keiui_audio_transport *transport);
static void local_report(struct keiui_audio_transport *transport, const struct kl_backend_audio_stream_report *report);
static void local_answer(struct keiui_audio_transport *transport, uint32_t request, unsigned error);
static void local_end(struct keiui_audio_transport *transport, enum local_state state, unsigned what, unsigned error);
static void local_tell(struct keiui_audio_transport *transport, unsigned what, unsigned error, uint32_t request, uint32_t count);
static void local_push(struct keiui_audio_transport *transport, const struct kl_backend_audio_stream_report *report);
static void local_pass_on(struct keiui_audio_transport *transport);
static void local_drop_told(struct keiui_audio_transport *transport);
static void local_wait(struct keiui_audio_transport *transport, int timeout_ms);

/*
 * Starts making a stream on the process's own sink (audio-transport.h).
 */
int
keiui_audio_transport_open(
	struct kl_audio_stream *stream,
	const struct kl_audio_format *format,
	struct keiui_audio_transport **transport)
{
	struct kl_backend_audio_stream_format backend_format;
	struct kl_backend_audio_stream_report first;
	struct keiui_audio_transport *record;
	unsigned checked;
	int error;

	/* The streams that ended on their own are let go first, so that their pumps do not pile up. */
	kl_backend_audio_stream_reap();

	/* What the stream asks for, checked as the compositor checks it. */
	checked = local_check(format);
	if (checked != KL_AUDIO_ERROR_NONE)
		return EINVAL;

	/* The record, which the caller closes whatever follows. */
	record = calloc(1, sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/* Initializes the record as a stream waiting to be made, and hands it to the caller. */
	record->owner = stream;
	record->state = LOCAL_PENDING;
	*transport = record;

	/* One of the process's streams. */
	error = local_reserve();
	if (error != 0)
		return error;

	/* The backend's format: the same five fields. */
	backend_format.format = format->format;
	backend_format.channels = format->channels;
	backend_format.rate = format->rate;
	backend_format.buffer_frames = format->buffer_frames;
	backend_format.period_frames = format->period_frames;

	/* The backend stream on the process's sink. */
	error = keiui_audio_sink_open(&backend_format, &record->backend, &first);
	if (error != 0) {
		local_unreserve();

		/* An error the callers know stays. */
		if (error == ENOTSUP ||
		    error == ENOMEM ||
		    error == EINVAL)
			return error;

		/* A failure of a pipe, a memfd or a thread is a lack of memory. */
		return ENOMEM;
	}

	/* What the sink took of the stream's first report while choosing, handled as any report. */
	if (first.what != 0U)
		local_report(record, &first);

	/* Succeeded: the stream is under way. */
	return 0;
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
	int error;

	/* What came of the backend stream since the last call, so that its queue has room. */
	local_take(transport);

	/* The stream is gone. */
	if (transport->state == LOCAL_LOST)
		return EPIPE;

	/* A control the stream cannot take now is answered as the compositor answers it. */
	if (transport->state == LOCAL_PENDING ||
	    transport->state == LOCAL_FAILED ||
	    transport->backend == NULL ||
	    transport->waiting) {
		local_answer(transport, request, KL_AUDIO_ERROR_STATE);
		return 0;
	}

	/* The backend's stream takes the control. */
	error = kl_backend_audio_stream_control(transport->backend, control, request);
	if (error == EAGAIN)
		return EAGAIN;

	/* The backend's stream ended: the stream is lost. */
	if (error == ENOTCONN) {
		local_release(transport);
		transport->state = LOCAL_LOST;
		return EPIPE;
	}

	/* Another refusal. */
	if (error != 0)
		return EIO;

	/* Succeeded: the control's result is awaited. */
	transport->waiting = 1U;
	transport->waiting_request = request;
	transport->waiting_what = control;
	return 0;
}

/*
 * Takes what came of the backend stream and tells it (audio-transport.h).
 */
int
keiui_audio_transport_read(
	struct keiui_audio_transport *transport,
	int timeout_ms)
{
	/* What came since the last call. */
	local_take(transport);

	/* Something already queued is told at once, without a wait. */
	if (transport->told_count != 0U) {
		local_pass_on(transport);
		return 0;
	}

	/* Nothing to wait for. */
	if (timeout_ms == 0)
		return 0;

	/* A wait for the backend stream, then what it brought. */
	local_wait(transport, timeout_ms);
	local_take(transport);
	local_pass_on(transport);

	/* Succeeded: the process's own stream does not end by a connection. */
	return 0;
}

/*
 * Lets the backend stream go without waiting (audio-transport.h).
 */
void
keiui_audio_transport_abandon(
	struct keiui_audio_transport *transport)
{
	/* The backend stream goes, and nothing more is told. */
	local_release(transport);
	transport->state = LOCAL_LOST;
	local_drop_told(transport);
}

/*
 * Lets the record of a stream go (audio-transport.h).
 */
void
keiui_audio_transport_close(
	struct keiui_audio_transport *transport)
{
	/* No record was made. */
	if (transport == NULL)
		return;

	/* The backend stream if it is still held, what was not told, and the record. */
	local_release(transport);
	local_drop_told(transport);
	kl_backend_audio_stream_reap();
	free(transport);
}

/* Checks what a stream asks for as the compositor does; gives KL_AUDIO_ERROR_NONE or _INVALID. */
static unsigned
local_check(
	const struct kl_audio_format *format)
{
	uint64_t bytes;
	unsigned sample_bytes;

	/* A format the streams carry. */
	if (format->format < KL_AUDIO_WIRE_FORMAT_S16_LE || format->format > KL_AUDIO_WIRE_FORMAT_F32_LE)
		return KL_AUDIO_ERROR_INVALID;

	/* A count of channels the streams carry. */
	if (format->channels < 1U || format->channels > KL_AUDIO_CHANNELS_MAX)
		return KL_AUDIO_ERROR_INVALID;

	/* The rates the streams carry. */
	if (format->rate < KL_AUDIO_RATE_MIN || format->rate > KL_AUDIO_RATE_MAX)
		return KL_AUDIO_ERROR_INVALID;

	/* The sink's choice of the ring. */
	if (format->buffer_frames == 0U)
		return KL_AUDIO_ERROR_NONE;

	/* A ring of at least 10 ms, and of two periods when a period is asked for. */
	if (format->buffer_frames < format->rate / 100U)
		return KL_AUDIO_ERROR_INVALID;

	/* A period that two of do not fit in the ring. */
	if (format->period_frames != 0U && format->buffer_frames / 2U < format->period_frames)
		return KL_AUDIO_ERROR_INVALID;

	/* The bytes of a sample. */
	sample_bytes = 4U;
	if (format->format == KL_AUDIO_WIRE_FORMAT_S16_LE)
		sample_bytes = 2U;

	/* At most the ring's limit of bytes. */
	bytes = (uint64_t)format->buffer_frames * sample_bytes * format->channels;
	if (bytes > KL_AUDIO_RING_BYTES_MAX)
		return KL_AUDIO_ERROR_INVALID;

	/* Succeeded: the stream may be made. */
	return KL_AUDIO_ERROR_NONE;
}

/* Takes one of the process's streams, unless the limits are reached; gives 0 or EMFILE. */
static int
local_reserve(
	void)
{
	int error;

	/* The check and the count are one step, so that streams opened together cannot pass the limit. */
	error = 0;
	pthread_mutex_lock(&local_count_lock);

	if (local_count >= KL_AUDIO_STREAMS_PER_PROCESS || local_count >= KL_AUDIO_STREAMS_MAX)
		error = EMFILE;
	else
		local_count++;

	pthread_mutex_unlock(&local_count_lock);

	/* Succeeded: whether the stream is counted. */
	return error;
}

/* Gives one of the process's streams back. */
static void
local_unreserve(
	void)
{
	/* One fewer, unless none is counted. */
	pthread_mutex_lock(&local_count_lock);

	if (local_count != 0U)
		local_count--;

	pthread_mutex_unlock(&local_count_lock);
}

/* Lets the backend stream of a record go: the one place that does, so that it is closed once. */
static void
local_release(
	struct keiui_audio_transport *transport)
{
	/* Not held. */
	if (transport->backend == NULL)
		return;

	/* The backend stream, and the stream it counted. */
	kl_backend_audio_stream_close(transport->backend);
	transport->backend = NULL;
	local_unreserve();

	/* Its pump may have ended already. */
	kl_backend_audio_stream_reap();
}

/* Takes what the backend stream has reported and handles each report. */
static void
local_take(
	struct keiui_audio_transport *transport)
{
	struct kl_backend_audio_stream_report report;
	int found;

	/* Each report, until none is left or the stream ended (its backend let go). */
	while (transport->backend != NULL) {
		found = kl_backend_audio_stream_next(transport->backend, &report);
		if (!found)
			break;

		/* The report is handled as the compositor's state machine handles it. */
		local_report(transport, &report);
	}
}

/* Handles one report of the backend stream as the compositor's state machine does. */
static void
local_report(
	struct keiui_audio_transport *transport,
	const struct kl_backend_audio_stream_report *report)
{
	/* Which thing. */
	switch (report->what) {
	case KL_BACKEND_AUDIO_READY:
		/* The ring, once, to a stream that waits for it (a stray one's descriptor is closed). */
		if (transport->state != LOCAL_PENDING) {
			(void)close(report->fd);
			break;
		}

		/* Ready: stopped until started. */
		local_push(transport, report);
		transport->state = LOCAL_STOPPED;
		break;
	case KL_BACKEND_AUDIO_FAILED:
		/* The stream could not be made. */
		local_end(transport, LOCAL_FAILED, KL_BACKEND_AUDIO_FAILED, report->error);
		break;
	case KL_BACKEND_AUDIO_RESULT:
		/* A control's answer; one to no control awaited is passed over. */
		if (transport->waiting && transport->waiting_request == report->request)
			local_answer(transport, report->request, report->error);

		break;
	case KL_BACKEND_AUDIO_DRAINED:
		/* The drain of a draining stream is complete; any other is stale. */
		if (transport->state != LOCAL_DRAINING)
			break;

		/* A complete drain leaves the stream stopped, and it is told. */
		transport->state = LOCAL_STOPPED;
		local_tell(transport, KL_BACKEND_AUDIO_DRAINED, KL_BACKEND_AUDIO_ERROR_NONE, report->request, 0U);
		break;
	case KL_BACKEND_AUDIO_UNDERRUN:
		/* Told once after each control, while running. */
		if (transport->state != LOCAL_RUNNING || !transport->underrun_armed)
			break;

		/* The underrun is told once, and not again until a control re-arms it. */
		transport->underrun_armed = 0U;
		local_tell(transport, KL_BACKEND_AUDIO_UNDERRUN, KL_BACKEND_AUDIO_ERROR_NONE, 0U, report->count);
		break;
	case KL_BACKEND_AUDIO_LOST:
		/* The stream is gone. */
		local_end(transport, LOCAL_LOST, KL_BACKEND_AUDIO_LOST, report->error);
		break;
	default:
		break;
	}
}

/* Answers the control awaited, moves the stream when it succeeded, and tells the result. */
static void
local_answer(
	struct keiui_audio_transport *transport,
	uint32_t request,
	unsigned error)
{
	unsigned awaited;

	/* Whether the request names the control awaited. */
	awaited = 0U;
	if (transport->waiting && transport->waiting_request == request)
		awaited = 1U;

	/* Its wait is over, and a control that succeeded moves the stream. */
	if (awaited) {
		transport->waiting = 0U;

		/* A control that succeeded moves the stream to where it leads. */
		if (error == KL_AUDIO_ERROR_NONE) {
			/* Which control it was. */
			switch (transport->waiting_what) {
			case KL_BACKEND_AUDIO_START:
				transport->state = LOCAL_RUNNING;
				break;
			case KL_BACKEND_AUDIO_STOP:
				transport->state = LOCAL_STOPPED;
				break;
			case KL_BACKEND_AUDIO_DRAIN:
				transport->state = LOCAL_DRAINING;
				break;
			default:
				break;
			}
		}

		/* A drain's flush ends the drain however it was answered. */
		if (transport->waiting_what == KL_BACKEND_AUDIO_FLUSH && transport->state == LOCAL_DRAINING)
			transport->state = LOCAL_STOPPED;

		/* An underrun may be told once again after a control. */
		transport->underrun_armed = 1U;
	}

	/* The result. */
	local_tell(transport, KL_BACKEND_AUDIO_RESULT, error, request, 0U);
}

/* Ends a stream with failed or lost: its backend let go, the end told, nothing more after it. */
static void
local_end(
	struct keiui_audio_transport *transport,
	enum local_state state,
	unsigned what,
	unsigned error)
{
	/* A control not answered yet is answered first: its stream is gone. */
	if (transport->waiting)
		local_answer(transport, transport->waiting_request, KL_AUDIO_ERROR_GONE);

	/* The backend stream, where the stream is now, and the end. */
	local_release(transport);
	transport->state = state;
	local_tell(transport, what, error, 0U, 0U);
}

/* Queues one thing to tell; the numbers are the ones the report of that kind carries. */
static void
local_tell(
	struct keiui_audio_transport *transport,
	unsigned what,
	unsigned error,
	uint32_t request,
	uint32_t count)
{
	struct kl_backend_audio_stream_report report;

	/* The report. */
	memset(&report, 0, sizeof(report));
	report.what = what;
	report.error = error;
	report.request = request;
	report.count = count;
	report.fd = -1;

	/* Queued. */
	local_push(transport, &report);
}

/*
 * Puts a report at the end of the queue.  A queue that is full cannot
 * happen (its size is the most a stream can have told); if it does, what
 * was queued is dropped, the control awaited is answered gone, and the
 * stream is lost, so that nothing is told out of order.
 */
static void
local_push(
	struct keiui_audio_transport *transport,
	const struct kl_backend_audio_stream_report *report)
{
	unsigned slot;

	/* Queued at the end. */
	if (transport->told_count < LOCAL_TOLD_MAX) {
		slot = (transport->told_first + transport->told_count) % LOCAL_TOLD_MAX;
		transport->told[slot] = *report;
		transport->told_count++;
		return;
	}

	/* Full: the report's descriptor is not kept, the queue is dropped, and the stream is lost. */
	if (report->fd >= 0)
		(void)close(report->fd);

	/* What was queued is dropped. */
	local_drop_told(transport);

	/* The control awaited is answered gone. */
	if (transport->waiting)
		local_answer(transport, transport->waiting_request, KL_AUDIO_ERROR_GONE);

	/* The backend stream goes, and the loss is the one thing told. */
	local_release(transport);
	transport->state = LOCAL_LOST;
	local_tell(transport, KL_BACKEND_AUDIO_LOST, KL_AUDIO_ERROR_BROKEN, 0U, 0U);
}

/* Tells audio.c everything queued, in order. */
static void
local_pass_on(
	struct keiui_audio_transport *transport)
{
	struct kl_backend_audio_stream_report report;

	/* Each report is taken off the queue before it is told. */
	while (transport->told_count != 0U) {
		report = transport->told[transport->told_first];
		transport->told_first = (transport->told_first + 1U) % LOCAL_TOLD_MAX;
		transport->told_count--;

		/* Told as audio-transport.h says. */
		switch (report.what) {
		case KL_BACKEND_AUDIO_READY:
			keiui_audio_told_ready(transport->owner, report.fd, report.bytes, report.capacity_frames, report.period_frames);
			break;
		case KL_BACKEND_AUDIO_FAILED:
			keiui_audio_told_failed(transport->owner, report.error);
			break;
		case KL_BACKEND_AUDIO_RESULT:
			keiui_audio_told_result(transport->owner, report.request, report.error);
			break;
		case KL_BACKEND_AUDIO_DRAINED:
			keiui_audio_told_drained(transport->owner, report.request);
			break;
		case KL_BACKEND_AUDIO_UNDERRUN:
			keiui_audio_told_underrun(transport->owner, report.count);
			break;
		case KL_BACKEND_AUDIO_LOST:
			keiui_audio_told_lost(transport->owner, report.error);
			break;
		default:
			break;
		}
	}
}

/* Empties the queue without telling it: a ring waiting there is closed. */
static void
local_drop_told(
	struct keiui_audio_transport *transport)
{
	struct kl_backend_audio_stream_report *report;

	/* Each report; only a READY holds a descriptor. */
	while (transport->told_count != 0U) {
		report = &transport->told[transport->told_first];
		if (report->what == KL_BACKEND_AUDIO_READY && report->fd >= 0)
			(void)close(report->fd);

		/* The report leaves the queue. */
		transport->told_first = (transport->told_first + 1U) % LOCAL_TOLD_MAX;
		transport->told_count--;
	}
}

/* Waits for the backend stream to report something, at most timeout_ms. */
static void
local_wait(
	struct keiui_audio_transport *transport,
	int timeout_ms)
{
	struct pollfd descriptor;
	struct timespec step;
	short events;
	int slept;
	int waited;
	int fd;

	/* The descriptor whose events bring the reports, when there is one. */
	fd = -1;
	events = 0;
	if (transport->backend != NULL)
		fd = kl_backend_audio_stream_descriptor(transport->backend, &events);

	/* A descriptor: a wait on it (a signal ends the wait, which is not a failure). */
	if (fd >= 0) {
		descriptor.fd = fd;
		descriptor.events = events;
		descriptor.revents = 0;
		(void)poll(&descriptor, 1, timeout_ms);
		return;
	}

	/* No descriptor: the reports are looked for every few milliseconds, until one is queued or the time is up. */
	step.tv_sec = 0;
	step.tv_nsec = (long)LOCAL_LOOK_MS * 1000000L;
	for (waited = 0;
	     waited < timeout_ms && transport->told_count == 0U;
	     waited += LOCAL_LOOK_MS) {
		slept = nanosleep(&step, NULL);
		if (slept != 0)
			break;

		/* What the backend stream reported meanwhile is taken. */
		local_take(transport);
	}
}
