/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound's playback streams of libkeiland's Windows layer
 * (kl_audio_stream_*), as an application's threads call them.
 *
 * A stream is a ring of frames in the process's own memory and a thread,
 * the pump (audio-pump.c), that takes the frames from the ring to a
 * device.  A control is handed to the pump and answered by it; the
 * frames and the positions are read and written without waiting.  No
 * call waits for a device: a stream is closed at once and the pump ends
 * by itself.
 */

#include "apps/libkeiland/win32/audio-win32.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The public formats are the wire's. */
_Static_assert(KL_AUDIO_FORMAT_S16_LE == KL_AUDIO_WIRE_FORMAT_S16_LE, "S16_LE");
_Static_assert(KL_AUDIO_FORMAT_S32_LE == KL_AUDIO_WIRE_FORMAT_S32_LE, "S32_LE");
_Static_assert(KL_AUDIO_FORMAT_F32_LE == KL_AUDIO_WIRE_FORMAT_F32_LE, "F32_LE");

/* The name of the pump's thread. */
#define STREAM_THREAD_NAME	"keiland-audio"

/*
 * How many streams the process has open: counted when one is opened,
 * given back when it is closed.  It is changed with the interlocked
 * operations and never goes above the process's limit by more than the
 * opens in flight, which give it back.
 */
static volatile LONG stream_count;

static int stream_control(struct kl_audio_stream *stream, unsigned what);
static int stream_wait_open(struct kl_audio_stream *stream);
static int stream_errno(uint32_t error);
static uint64_t stream_ms(void);

/*
 * Opens a stream and waits until its pump has opened the device.
 */
int
kl_audio_stream_open(
	const struct kl_audio_format *format,
	struct kl_audio_stream **result)
{
	struct kl_audio_stream *stream;
	struct kl_thread_options options;
	struct kl_thread *thread;
	unsigned checked;
	LONG count;
	size_t bytes;
	int error;

	/* A format and a place for the stream. */
	if (format == NULL || result == NULL)
		return EINVAL;

	/* The caller finds no stream where none is made. */
	*result = NULL;

	/* What the stream asks for, checked as the compositor checks it. */
	checked = audio_math_check(format->format, format->channels, format->rate, format->buffer_frames, format->period_frames);
	if (checked != KL_AUDIO_ERROR_NONE)
		return EINVAL;

	/* One of the process's streams, unless the limit is reached. */
	count = InterlockedIncrement(&stream_count);
	if (count > (LONG)KL_AUDIO_STREAMS_PER_PROCESS) {
		(void)InterlockedDecrement(&stream_count);
		return EMFILE;
	}

	/* The record. */
	stream = calloc(1, sizeof(*stream));
	if (stream == NULL) {
		(void)InterlockedDecrement(&stream_count);
		return ENOMEM;
	}

	/* What the stream plays and the frames its ring holds. */
	stream->format = format->format;
	stream->channels = format->channels;
	stream->rate = format->rate;
	stream->frame_bytes = audio_math_frame_bytes(format->format, format->channels);
	stream->capacity = audio_math_capacity(format->buffer_frames, format->rate);

	/* The ring. */
	bytes = (size_t)stream->capacity * stream->frame_bytes;
	stream->ring = calloc(1, bytes);
	if (stream->ring == NULL) {
		free(stream);
		(void)InterlockedDecrement(&stream_count);
		return ENOMEM;
	}

	/* The event that wakes the pump. */
	stream->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
	if (stream->wake == NULL) {
		free(stream->ring);
		free(stream);
		(void)InterlockedDecrement(&stream_count);
		return ENOMEM;
	}

	/* The event that wakes the thread that waits for the pump. */
	stream->told = CreateEventW(NULL, FALSE, FALSE, NULL);
	if (stream->told == NULL) {
		(void)CloseHandle(stream->wake);
		free(stream->ring);
		free(stream);
		(void)InterlockedDecrement(&stream_count);
		return ENOMEM;
	}

	/* The lock that makes the controls one at a time. */
	error = kl_mutex_init(&stream->control);
	if (error != 0) {
		(void)CloseHandle(stream->told);
		(void)CloseHandle(stream->wake);
		free(stream->ring);
		free(stream);
		(void)InterlockedDecrement(&stream_count);
		return error;
	}

	/* The locks of the state and the position, and the record's other fields as a new stream has them. */
	InitializeSRWLock(&stream->state);
	InitializeSRWLock(&stream->played_lock);
	stream->references = 2;
	stream->pump.sink = audio_sink_get();

	/* The pump, a thread that keeps time. */
	memset(&options, 0, sizeof(options));
	options.name = STREAM_THREAD_NAME;
	options.run = audio_pump_run;
	options.argument = stream;
	options.priority = KL_THREAD_PRIORITY_HIGH;
	thread = NULL;
	error = kl_thread_start(&options, &thread);
	if (error != 0) {
		/* No pump: only the application holds the stream. */
		stream->references = 1;
		kl_audio_stream_close(stream);
		return error;
	}

	/* The thread is let go: it ends by itself when the stream is closed. */
	(void)kl_thread_detach(thread);

	/* The pump's answer: the device opened, or why not. */
	error = stream_wait_open(stream);
	if (error != 0) {
		kl_audio_stream_close(stream);
		return error;
	}

	/* Succeeded: the stream is the caller's, stopped. */
	*result = stream;
	return 0;
}

/*
 * Closes a stream: the pump ends by itself and the record goes with it.
 */
void
kl_audio_stream_close(
	struct kl_audio_stream *stream)
{
	/* Nothing to close. */
	if (stream == NULL)
		return;

	/* The pump is told to end; it is not waited for. */
	AcquireSRWLockExclusive(&stream->state);

	stream->closing = 1U;

	ReleaseSRWLockExclusive(&stream->state);

	/* The pump wakes to see it. */
	(void)SetEvent(stream->wake);

	/* The process has one stream fewer. */
	(void)InterlockedDecrement(&stream_count);

	/* The application's hold on the record. */
	audio_stream_release(stream);
}

/*
 * Starts the device reading the ring.
 */
int
kl_audio_stream_start(
	struct kl_audio_stream *stream)
{
	int error;

	/* start: the stream runs from now. */
	error = stream_control(stream, AUDIO_COMMAND_START);
	if (error != 0)
		return error;

	/* Succeeded: running. */
	return 0;
}

/*
 * Stops the device reading the ring (a pause).
 */
int
kl_audio_stream_stop(
	struct kl_audio_stream *stream)
{
	int error;

	/* stop: what is written stays. */
	error = stream_control(stream, AUDIO_COMMAND_STOP);
	if (error != 0)
		return error;

	/* Succeeded: stopped. */
	return 0;
}

/*
 * Drops what is written and not read.
 */
int
kl_audio_stream_flush(
	struct kl_audio_stream *stream)
{
	int error;

	/* flush: a running stream keeps running. */
	error = stream_control(stream, AUDIO_COMMAND_FLUSH);
	if (error != 0)
		return error;

	/* Succeeded: the ring is empty. */
	return 0;
}

/*
 * Plays what is written, then stops; KL_AUDIO_EVENT_DRAINED tells the end.
 */
int
kl_audio_stream_drain(
	struct kl_audio_stream *stream)
{
	int error;

	/* drain: the stream runs until the ring is played out. */
	error = stream_control(stream, AUDIO_COMMAND_DRAIN);
	if (error != 0)
		return error;

	/* Succeeded: draining. */
	return 0;
}

/*
 * Writes frames into the ring, as many as there is room for.
 */
size_t
kl_audio_stream_write(
	struct kl_audio_stream *stream,
	const void *frames,
	size_t count)
{
	const unsigned char *source;
	uint64_t written;
	uint64_t consumed;
	uint64_t held;
	size_t room;
	unsigned index;
	unsigned first;
	unsigned second;

	/* The room: the ring less what is written and not consumed. */
	written = portable_atomic_load(&stream->written, PORTABLE_ACQUIRE);
	consumed = portable_atomic_load(&stream->consumed, PORTABLE_ACQUIRE);
	held = written - consumed;
	room = 0U;
	if (held < stream->capacity)
		room = (size_t)(stream->capacity - held);

	/* A full ring takes nothing. */
	if (room == 0U)
		return 0U;

	/* The frames that fit, in at most two parts (the ring wraps). */
	if (count > room)
		count = room;
	audio_math_ring_split(written, stream->capacity, (unsigned)count, &index, &first, &second);

	/* The first part, up to the ring's end. */
	source = frames;
	memcpy(stream->ring + (size_t)index * stream->frame_bytes, source, (size_t)first * stream->frame_bytes);

	/* The rest, from the ring's start. */
	if (second != 0U)
		memcpy(stream->ring, source + (size_t)first * stream->frame_bytes, (size_t)second * stream->frame_bytes);

	/* The frames published: the pump may read them now. */
	portable_atomic_store(&stream->written, written + count, PORTABLE_RELEASE);

	/* Succeeded: the frames written. */
	return count;
}

/*
 * Gives the frames written.
 */
uint64_t
kl_audio_stream_written(
	const struct kl_audio_stream *stream)
{
	uint64_t written;

	/* The writer's count. */
	written = portable_atomic_load(&stream->written, PORTABLE_ACQUIRE);

	/* Succeeded: the frames written. */
	return written;
}

/*
 * Gives the frames the pump took from the ring.
 */
uint64_t
kl_audio_stream_consumed(
	const struct kl_audio_stream *stream)
{
	uint64_t consumed;

	/* The pump's read position. */
	consumed = portable_atomic_load(&stream->consumed, PORTABLE_ACQUIRE);

	/* Succeeded: the frames consumed. */
	return consumed;
}

/*
 * Gives the position heard, and when it was reckoned.
 */
uint64_t
kl_audio_stream_position(
	const struct kl_audio_stream *stream,
	int64_t *time_ns)
{
	struct kl_audio_stream *shared;
	uint64_t played;
	uint64_t floor;
	int64_t when;

	/* The lock of a position is taken for reading; the stream itself is not changed. */
	shared = (struct kl_audio_stream *)stream;

	/* The pump's reckoning, as one pair. */
	AcquireSRWLockShared(&shared->played_lock);

	played = shared->played;
	when = shared->played_ns;

	ReleaseSRWLockShared(&shared->played_lock);

	/* Never behind what a flush dropped (the pump reckons the position only as it plays); the floor is now's. */
	floor = portable_atomic_load(&stream->flush_floor, PORTABLE_ACQUIRE);
	if (played < floor) {
		played = floor;
		when = audio_now_ns();
	}

	/* The time, when asked for. */
	if (time_ns != NULL)
		*time_ns = when;

	/* Succeeded: the position heard. */
	return played;
}

/*
 * Gives the ring's frames.
 */
unsigned
kl_audio_stream_capacity(
	const struct kl_audio_stream *stream)
{
	/* Succeeded: the ring's frames. */
	return stream->capacity;
}

/*
 * Takes what the pump told, without waiting.
 */
int
kl_audio_stream_dispatch(
	struct kl_audio_stream *stream,
	unsigned *events)
{
	unsigned taken;
	int status;

	/* Another thread holds the stream: nothing is taken now. */
	if (events != NULL)
		*events = 0U;
	status = kl_mutex_try(&stream->control);
	if (status != 0)
		return 0;

	/* The events the pump gathered, given once. */
	AcquireSRWLockExclusive(&stream->state);

	taken = stream->events;
	stream->events = 0U;

	ReleaseSRWLockExclusive(&stream->state);

	kl_mutex_unlock(&stream->control);

	/* The events, when asked for. */
	if (events != NULL)
		*events = taken;

	/* Succeeded: the events taken (a stream is never lost on Windows, where the sound is in the process). */
	return 0;
}

/*
 * Lets go of one reference to a stream; the last frees it.
 */
void
audio_stream_release(
	struct kl_audio_stream *stream)
{
	LONG left;

	/* One reference less. */
	left = InterlockedDecrement(&stream->references);
	if (left != 0)
		return;

	/* The last reference: everything the stream owns. */
	kl_mutex_destroy(&stream->control);
	(void)CloseHandle(stream->told);
	(void)CloseHandle(stream->wake);
	free(stream->ring);
	free(stream);
}

/* Hands a control to the pump and waits for its answer; gives 0 or the errno. */
static int
stream_control(
	struct kl_audio_stream *stream,
	unsigned what)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t request;
	unsigned answered;
	unsigned error;
	uint64_t consumed;
	DWORD remaining;
	DWORD waited;
	int result;

	/* One control at a time. */
	kl_mutex_lock(&stream->control);

	/* The control handed over, unless the last one is still not taken. */
	AcquireSRWLockExclusive(&stream->state);

	if (stream->command_pending) {
		ReleaseSRWLockExclusive(&stream->state);
		kl_mutex_unlock(&stream->control);
		return EAGAIN;
	}

	stream->next_request++;
	request = stream->next_request;
	stream->command_what = what;
	stream->command_request = request;
	stream->command_pending = 1U;

	ReleaseSRWLockExclusive(&stream->state);

	/* The pump wakes to take it. */
	(void)SetEvent(stream->wake);

	/* Waits for the answer to this control, at most the transport's limit. */
	deadline = stream_ms() + (uint64_t)KEIUI_AUDIO_WAIT_MS;
	answered = 0U;
	error = KL_AUDIO_ERROR_NONE;
	result = 0;
	for (;;) {
		/* Whether the pump answered this control. */
		AcquireSRWLockExclusive(&stream->state);

		if (stream->answer_request == request) {
			answered = 1U;
			error = stream->answer_error;
		}

		ReleaseSRWLockExclusive(&stream->state);

		/* Answered. */
		if (answered)
			break;

		/*
		 * No time left: the caller is told, and the control stays handed
		 * over, so the pump still carries it out when it comes to it (a
		 * pump held up by a slow device catches up with it).  The stream
		 * is not lost as on Linux, where a time out makes the stream lost
		 * and the next control answer EPIPE: here the next control answers
		 * EAGAIN until the pump took this one.
		 */
		now = stream_ms();
		if (now >= deadline) {
			result = ETIMEDOUT;
			break;
		}

		/* A wait for the pump to tell, for what time is left. */
		remaining = (DWORD)(deadline - now);
		waited = WaitForSingleObject(stream->told, remaining);
		(void)waited;
	}

	/* The answer's error. */
	if (answered)
		result = stream_errno(error);

	/* A flush that succeeded leaves the position no lower than what was consumed. */
	if (answered && result == 0 && what == AUDIO_COMMAND_FLUSH) {
		consumed = portable_atomic_load(&stream->consumed, PORTABLE_ACQUIRE);
		portable_atomic_store(&stream->flush_floor, consumed, PORTABLE_RELEASE);
	}

	kl_mutex_unlock(&stream->control);

	/* Succeeded, or the errno. */
	return result;
}

/* Waits until the pump opened the device or failed to; gives 0 or the errno. */
static int
stream_wait_open(
	struct kl_audio_stream *stream)
{
	uint64_t deadline;
	uint64_t now;
	unsigned opened;
	unsigned error;
	DWORD remaining;
	DWORD waited;

	/* The most the open waits for the pump. */
	deadline = stream_ms() + (uint64_t)KEIUI_AUDIO_WAIT_MS;

	/* Looks at the pump's answer until it comes or time is out. */
	for (;;) {
		/* The pump's answer so far. */
		AcquireSRWLockExclusive(&stream->state);

		opened = stream->opened;
		error = stream->open_error;

		ReleaseSRWLockExclusive(&stream->state);

		/* The device opened. */
		if (opened)
			return 0;

		/* The device could not be opened: why. */
		if (error != KL_AUDIO_ERROR_NONE)
			return stream_errno(error);

		/* No time left. */
		now = stream_ms();
		if (now >= deadline)
			return ETIMEDOUT;

		/* A wait for the pump to tell, for what time is left. */
		remaining = (DWORD)(deadline - now);
		waited = WaitForSingleObject(stream->told, remaining);
		(void)waited;
	}
}

/* Gives the errno of an error of the wire (kl-audio-protocol.h). */
static int
stream_errno(
	uint32_t error)
{
	/* Each error of the wire. */
	switch (error) {
	case KL_AUDIO_ERROR_NONE:
		return 0;
	case KL_AUDIO_ERROR_INVALID:
		return EINVAL;
	case KL_AUDIO_ERROR_NO_DEVICE:
		return ENODEV;
	case KL_AUDIO_ERROR_UNAVAILABLE:
		return EAGAIN;
	case KL_AUDIO_ERROR_UNSUPPORTED:
		return ENOTSUP;
	case KL_AUDIO_ERROR_NO_MEMORY:
		return ENOMEM;
	case KL_AUDIO_ERROR_TOO_MANY:
		return EMFILE;
	case KL_AUDIO_ERROR_STATE:
		return EBUSY;
	case KL_AUDIO_ERROR_GONE:
		return EPIPE;
	case KL_AUDIO_ERROR_BROKEN:
		return EPROTO;
	default:
		break;
	}

	/* Any other failure. */
	return EIO;
}

/* Gives a millisecond clock that never goes back (for the waits' deadlines). */
static uint64_t
stream_ms(
	void)
{
	/* The system's tick count. */
	return (uint64_t)GetTickCount64();
}
