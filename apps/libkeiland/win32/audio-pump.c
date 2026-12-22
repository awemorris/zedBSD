/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pump of a Windows sound stream: the thread that takes the frames
 * from the stream's ring to its device (WASAPI, or a clock for null and
 * wav), carries out the controls, keeps the position heard, and follows
 * the default device.
 *
 * KEILAND_AUDIO, read once, names the sink: unset, empty or "auto" is
 * WASAPI (a clock that drops the frames while there is no device, tried
 * again each second and when the default device changes), "null" is the
 * clock only, and "wav:<absolute directory>" writes WAV files there.
 * With auto the open answers with the clock at once, and the watch of
 * the default device and WASAPI, whose first use may take long, are
 * started by the thread right after, so the open of a stream does not
 * wait for the device.
 *
 * Everything in audio_pump_state is this thread's alone.  A device call
 * is never made with the state lock or the position's lock held.
 */

#include "apps/libkeiland/win32/audio-win32.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The nanoseconds of a millisecond. */
#define PUMP_MS_NS		1000000LL

/* How long a running pump waits for the device before it looks again, in milliseconds. */
#define PUMP_RUN_WAIT_MS	10

/* The characters of KEILAND_AUDIO a value may have, with its NUL. */
#define PUMP_ENV_MAX		(AUDIO_DIRECTORY_MAX + 8U)

/* The bytes of a line the sound says. */
#define PUMP_LINE_MAX		(AUDIO_DIRECTORY_MAX * 4U + 128U)

/*
 * The sink KEILAND_AUDIO names, read once (sink_read under sink_once)
 * and only read after that.
 */
static INIT_ONCE sink_once = INIT_ONCE_STATIC_INIT;
static struct audio_sink sink_value;

static BOOL CALLBACK sink_read(PINIT_ONCE once, PVOID parameter, PVOID *context);
static int sink_absolute(const wchar_t *path);
static unsigned pump_open_first(struct kl_audio_stream *stream);
static unsigned pump_open_with(struct kl_audio_stream *stream, const struct audio_device_ops *ops, struct audio_device **device);
static void pump_install(struct kl_audio_stream *stream, const struct audio_device_ops *ops, struct audio_device *device);
static void pump_command(struct kl_audio_stream *stream, unsigned what, uint32_t request);
static void pump_step(struct kl_audio_stream *stream);
static void pump_carry(struct kl_audio_stream *stream, uint64_t frames);
static void pump_played(struct kl_audio_stream *stream, int exact);
static void pump_gone(struct kl_audio_stream *stream);
static void pump_reconsider(struct kl_audio_stream *stream, LONG mark);
static void pump_wait(struct kl_audio_stream *stream);
static void pump_tell_event(struct kl_audio_stream *stream, unsigned event);
static void pump_finish(struct kl_audio_stream *stream);

/*
 * Gives the counter's nanoseconds, in the unit of libbrowser's monotonic
 * clock (the times a position carries are compared with it).
 */
int64_t
audio_now_ns(
	void)
{
	LARGE_INTEGER counter;
	LARGE_INTEGER frequency;
	BOOL succeeded;
	int64_t nanoseconds;

	/* The counter's frequency; a system without a counter gives 0 as the browser's clock does. */
	succeeded = QueryPerformanceFrequency(&frequency);
	if (!succeeded)
		return 0;

	/* The counter. */
	succeeded = QueryPerformanceCounter(&counter);
	if (!succeeded)
		return 0;

	/* A counter that reads below its zero or does not count. */
	if (counter.QuadPart < 0 || frequency.QuadPart <= 0)
		return 0;

	/* The nanoseconds. */
	nanoseconds = audio_math_ns_from_counter((uint64_t)counter.QuadPart, (uint64_t)frequency.QuadPart);

	/* Succeeded: the counter's nanoseconds. */
	return nanoseconds;
}

/*
 * Says a line of the sound's state to the error output and the debugger.
 */
void
audio_say(
	const char *line)
{
	char text[PUMP_LINE_MAX + 2U];

	/* The line, ended. */
	snprintf(text, sizeof(text), "%s\n", line);

	/* The program's error output (a program with no console may have redirected it) and the debugger's. */
	fputs(text, stderr);
	fflush(stderr);
	OutputDebugStringA(text);
}

/*
 * Gives where the process's sound goes.
 */
const struct audio_sink *
audio_sink_get(
	void)
{
	BOOL done;

	/* KEILAND_AUDIO, read once. */
	done = InitOnceExecuteOnce(&sink_once, sink_read, NULL, NULL);
	(void)done;

	/* Succeeded: the sink. */
	return &sink_value;
}

/*
 * The thread of a stream.
 */
void
audio_pump_run(
	void *argument)
{
	struct kl_audio_stream *stream;
	struct audio_pump_state *pump;
	HRESULT com;
	unsigned error;
	unsigned pending;
	unsigned what;
	uint32_t request;
	unsigned closing;
	LONG mark;
	int64_t now;

	/* The stream this thread serves. */
	stream = argument;
	pump = &stream->pump;

	/* COM for WASAPI, which only the sink "auto" uses. */
	pump->com = 0U;
	if (pump->sink->kind == AUDIO_SINK_AUTO) {
		com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
		if (SUCCEEDED(com))
			pump->com = 1U;
	}

	/* The device the stream plays to. */
	error = pump_open_first(stream);

	/* The position heard starts at 0 with the time of now (a player compares its time with the clock's). */
	if (error == KL_AUDIO_ERROR_NONE)
		pump_played(stream, 1);

	/* The answer of the open, which the opening thread waits for. */
	AcquireSRWLockExclusive(&stream->state);

	if (error == KL_AUDIO_ERROR_NONE)
		stream->opened = 1U;
	else
		stream->open_error = error;

	ReleaseSRWLockExclusive(&stream->state);

	(void)SetEvent(stream->told);

	/* A stream whose device could not be opened ends here. */
	if (error != KL_AUDIO_ERROR_NONE) {
		pump_finish(stream);
		return;
	}

	/* Auto: the default device is watched from now, before WASAPI is first tried, so that one that comes later is found (its first start may be slow, so it waits for the answer). */
	if (pump->sink->kind == AUDIO_SINK_AUTO && pump->com)
		pump->watcher = audio_watcher_start(stream->wake);

	/* Serves the stream until it is closed. */
	for (;;) {
		/* What the application handed over: the close, or a control. */
		AcquireSRWLockExclusive(&stream->state);

		closing = stream->closing;
		pending = stream->command_pending;
		what = stream->command_what;
		request = stream->command_request;
		stream->command_pending = 0U;

		ReleaseSRWLockExclusive(&stream->state);

		/* Closed. */
		if (closing)
			break;

		/* A control. */
		if (pending)
			pump_command(stream, what, request);

		/* A device lost for good (no memory for a clock) ends the stream's service. */
		if (pump->device == NULL)
			break;

		/* A change of the default device, or the time to try WASAPI again. */
		mark = audio_watcher_take(pump->watcher);
		now = audio_now_ns();
		if (mark != 0 || (pump->on_fallback && now >= pump->retry_due_ns))
			pump_reconsider(stream, mark);

		/* The frames, while running. */
		pump_step(stream);

		/* The next thing to do: a frame wanted, a control, a close. */
		pump_wait(stream);
	}

	/* The device, the watch and COM are let go, and the pump's reference with them. */
	pump_finish(stream);
}

/* Reads KEILAND_AUDIO into sink_value; a value that is not valid plays to null, with one line. */
static BOOL CALLBACK
sink_read(
	PINIT_ONCE once,
	PVOID parameter,
	PVOID *context)
{
	wchar_t value[PUMP_ENV_MAX];
	char line[PUMP_LINE_MAX];
	const wchar_t *directory;
	DWORD length;
	DWORD attributes;
	int difference;
	int absolute;

	/* This function ignores what the once-call gives. */
	(void)once;
	(void)parameter;
	(void)context;

	/* The default is "auto": WASAPI. */
	memset(&sink_value, 0, sizeof(sink_value));
	sink_value.kind = AUDIO_SINK_AUTO;

	/* The value; not set or empty leaves the choice to auto. */
	length = GetEnvironmentVariableW(L"KEILAND_AUDIO", value, PUMP_ENV_MAX);
	if (length == 0U)
		return TRUE;

	/* A value that does not fit is not valid. */
	if (length >= PUMP_ENV_MAX) {
		sink_value.kind = AUDIO_SINK_NULL;
		audio_say("keiland: sound: KEILAND_AUDIO is not valid: playing to null");
		return TRUE;
	}

	/* The sink named auto. */
	difference = wcscmp(value, L"auto");
	if (difference == 0)
		return TRUE;

	/* The sink named null. */
	difference = wcscmp(value, L"null");
	if (difference == 0) {
		sink_value.kind = AUDIO_SINK_NULL;
		return TRUE;
	}

	/* A directory for wav: an absolute path of a directory that is there, short enough to keep. */
	difference = wcsncmp(value, L"wav:", 4U);
	if (difference == 0) {
		directory = value + 4;
		absolute = wcslen(directory) < AUDIO_DIRECTORY_MAX && sink_absolute(directory);
		attributes = INVALID_FILE_ATTRIBUTES;
		if (absolute)
			attributes = GetFileAttributesW(directory);
		if (absolute && attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
			sink_value.kind = AUDIO_SINK_WAV;
			memcpy(sink_value.directory, directory, (wcslen(directory) + 1U) * sizeof(wchar_t));
			return TRUE;
		}
	}

	/* Not a value that means anything: null, said once. */
	sink_value.kind = AUDIO_SINK_NULL;
	snprintf(line, sizeof(line), "keiland: sound: KEILAND_AUDIO=%ls is not valid: playing to null", value);
	audio_say(line);

	/* Succeeded: the sink is read. */
	return TRUE;
}

/* Tells whether a path is absolute: a drive and a separator, or two separators. */
static int
sink_absolute(
	const wchar_t *path)
{
	/* A drive letter, a colon and a separator. */
	if (path[0] != L'\0' && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/'))
		return 1;

	/* A network path. */
	if (path[0] == L'\\' && path[1] == L'\\')
		return 1;

	/* Succeeded: a path that is not absolute. */
	return 0;
}

/* Opens the stream's first device by the sink; gives KL_AUDIO_ERROR_*. */
static unsigned
pump_open_first(
	struct kl_audio_stream *stream)
{
	struct audio_pump_state *pump;
	struct audio_device *device;
	unsigned error;
	char line[PUMP_LINE_MAX];

	/* The pump's state. */
	pump = &stream->pump;
	device = NULL;

	/* Null: a clock that drops the frames. */
	if (pump->sink->kind == AUDIO_SINK_NULL) {
		error = pump_open_with(stream, &audio_clock_null_ops, &device);
		if (error != KL_AUDIO_ERROR_NONE)
			return error;

		/* The device is the stream's. */
		pump_install(stream, &audio_clock_null_ops, device);
		audio_say("keiland: sound: null");
		return KL_AUDIO_ERROR_NONE;
	}

	/* Wav: a clock that also writes WAV files. */
	if (pump->sink->kind == AUDIO_SINK_WAV) {
		error = pump_open_with(stream, &audio_clock_wav_ops, &device);
		if (error != KL_AUDIO_ERROR_NONE)
			return error;

		/* The device is the stream's. */
		pump_install(stream, &audio_clock_wav_ops, device);
		snprintf(line, sizeof(line), "keiland: sound: wav %ls", pump->sink->directory);
		audio_say(line);
		return KL_AUDIO_ERROR_NONE;
	}

	/* Auto: a clock answers the open at once (the first open of WASAPI may take longer than the open waits). */
	error = pump_open_with(stream, &audio_clock_null_ops, &device);
	if (error != KL_AUDIO_ERROR_NONE)
		return error;
	pump_install(stream, &audio_clock_null_ops, device);

	/* WASAPI is tried by the loop right away (and each second after, if it fails). */
	if (pump->com) {
		pump->on_fallback = 1U;
		pump->first_try = 1U;
		pump->retry_due_ns = audio_now_ns();
		return KL_AUDIO_ERROR_NONE;
	}

	/* Without COM there is no WASAPI: the clock stays. */
	audio_say("keiland: sound: null: no device");

	/* Succeeded: the stream plays to a clock. */
	return KL_AUDIO_ERROR_NONE;
}

/* Opens a device of a kind for the stream's format; gives KL_AUDIO_ERROR_*. */
static unsigned
pump_open_with(
	struct kl_audio_stream *stream,
	const struct audio_device_ops *ops,
	struct audio_device **device)
{
	struct audio_device_format format;
	unsigned error;

	/* What the device is opened for. */
	format.format = stream->format;
	format.channels = stream->channels;
	format.rate = stream->rate;
	format.frame_bytes = stream->frame_bytes;
	format.directory = stream->pump.sink->directory;

	/* The device. */
	*device = NULL;
	error = ops->open(&format, device);
	if (error != KL_AUDIO_ERROR_NONE)
		return error;

	/* Succeeded: the device is open. */
	return KL_AUDIO_ERROR_NONE;
}

/* Makes a device the stream's, closing the one it had. */
static void
pump_install(
	struct kl_audio_stream *stream,
	const struct audio_device_ops *ops,
	struct audio_device *device)
{
	struct audio_pump_state *pump;
	unsigned period;

	/* The old device goes. */
	pump = &stream->pump;
	if (pump->device != NULL)
		pump->ops->close(pump->device);

	/* The new one is the stream's from now, and its period is the stream's. */
	pump->ops = ops;
	pump->device = device;
	pump->installed_ns = audio_now_ns();
	period = ops->period(device);
	if (period == 0U)
		period = 1U;
	pump->period = period;
}

/* Carries out a control and answers it. */
static void
pump_command(
	struct kl_audio_stream *stream,
	unsigned what,
	uint32_t request)
{
	struct audio_pump_state *pump;
	uint64_t write;
	int status;

	/* The pump's state. */
	pump = &stream->pump;

	/* Which control. */
	switch (what) {
	case AUDIO_COMMAND_START:
		/* Running from now: a paused device resumes; a drain under way ends. */
		pump->running = 1U;
		pump->draining = 0U;
		pump->empty_told = 0U;
		status = pump->ops->pause(pump->device, 0);
		if (status < 0) {
			pump_gone(stream);
		}
		break;
	case AUDIO_COMMAND_STOP:
		/* A pause: what is written stays in the ring; the position heard stands. */
		pump->running = 0U;
		pump->draining = 0U;
		status = pump->ops->pause(pump->device, 1);
		if (status < 0) {
			pump_gone(stream);
		}
		pump_played(stream, 0);
		break;
	case AUDIO_COMMAND_FLUSH:
		/* What is written and not read is dropped, the device's too; a running stream keeps running, a drain ends. */
		status = pump->ops->drop(pump->device);
		if (status < 0) {
			pump_gone(stream);
		}

		/* The ring's frames from the write position on. */
		write = portable_atomic_load(&stream->written, PORTABLE_ACQUIRE);
		pump->read = write;
		portable_atomic_store(&stream->consumed, pump->read, PORTABLE_RELEASE);
		pump->silence_tail = 0U;
		pump_played(stream, 1);
		if (pump->draining) {
			pump->draining = 0U;
			pump->running = 0U;
		}
		break;
	case AUDIO_COMMAND_DRAIN:
		/* What is written plays out, then the stream stops. */
		pump->running = 1U;
		pump->draining = 1U;
		status = pump->ops->pause(pump->device, 0);
		if (status < 0) {
			pump_gone(stream);
		}
		break;
	default:
		break;
	}

	/* The answer, and the next underrun may be told. */
	AcquireSRWLockExclusive(&stream->state);

	stream->answer_request = request;
	stream->answer_error = KL_AUDIO_ERROR_NONE;
	stream->underrun_armed = 1U;

	ReleaseSRWLockExclusive(&stream->state);

	(void)SetEvent(stream->told);
}

/* Carries frames over while running, or silence when the ring ran dry, or finishes a drain. */
static void
pump_step(
	struct kl_audio_stream *stream)
{
	struct audio_pump_state *pump;
	uint64_t write;
	uint64_t frames;
	long avail;
	long done;
	int idle;
	int status;

	/* Only a running stream. */
	pump = &stream->pump;
	if (!pump->running || pump->device == NULL)
		return;

	/* The frames written: never more than the ring holds ahead of what was read. */
	write = portable_atomic_load(&stream->written, PORTABLE_ACQUIRE);
	if (write - pump->read > stream->capacity) {
		pump->read = write - stream->capacity;
		portable_atomic_store(&stream->consumed, pump->read, PORTABLE_RELEASE);
	}

	/* The frames waiting, carried over. */
	frames = write - pump->read;
	if (frames != 0U) {
		pump_carry(stream, frames);
		pump_played(stream, 0);
		return;
	}

	/* A drain: it ends once the device played out what it holds. */
	if (pump->draining) {
		idle = pump->ops->idle(pump->device);
		if (idle < 0) {
			pump_gone(stream);
			return;
		}
		if (idle != 0) {
			pump->running = 0U;
			pump->draining = 0U;
			status = pump->ops->pause(pump->device, 1);
			if (status < 0) {
				pump_gone(stream);
			}
			pump_played(stream, 1);
			pump_tell_event(stream, KL_AUDIO_EVENT_DRAINED);
		}

		/* Draining until then. */
		return;
	}

	/* The ring ran dry while running: an underrun, told when it begins and once after each control. */
	if (!pump->empty_told) {
		pump->empty_told = 1U;
		AcquireSRWLockExclusive(&stream->state);

		if (stream->underrun_armed) {
			stream->events |= KL_AUDIO_EVENT_UNDERRUN;
			stream->underrun_armed = 0U;
		}

		ReleaseSRWLockExclusive(&stream->state);
	}

	/* A period of silence keeps the device going (counted, so that the position heard leaves it out). */
	avail = pump->ops->avail(pump->device);
	if (avail < 0) {
		pump_gone(stream);
		return;
	}

	/* The silence, when the device has room for a period. */
	if ((unsigned long)avail >= pump->period) {
		done = pump->ops->silence(pump->device, pump->period);
		if (done < 0) {
			pump_gone(stream);
			return;
		}

		/* Counted at the tail. */
		pump->silence_tail += (uint64_t)done;
	}

	/* The position heard moves with the device. */
	pump_played(stream, 0);
}

/* Carries up to the frames waiting (as many as the device takes now) from the ring to the device. */
static void
pump_carry(
	struct kl_audio_stream *stream,
	uint64_t frames)
{
	struct audio_pump_state *pump;
	unsigned index;
	unsigned first;
	unsigned second;
	unsigned long count;
	long avail;
	long done_first;
	long done_second;
	uint64_t total;

	/* As many as the device takes now. */
	pump = &stream->pump;
	avail = pump->ops->avail(pump->device);
	if (avail < 0) {
		pump_gone(stream);
		return;
	}

	/* The frames, as many as fit. */
	count = (unsigned long)avail;
	if (count > frames)
		count = (unsigned long)frames;
	if (count == 0UL)
		return;

	/* The frames, in at most two parts around the ring's end. */
	audio_math_ring_split(pump->read, stream->capacity, (unsigned)count, &index, &first, &second);

	/* The first part. */
	total = 0U;
	done_first = pump->ops->write(pump->device, stream->ring + (size_t)index * stream->frame_bytes, first);
	if (done_first > 0)
		total += (uint64_t)done_first;

	/* The second part, when the first went in whole. */
	done_second = 0;
	if (done_first == (long)first && second != 0U) {
		done_second = pump->ops->write(pump->device, stream->ring, second);
		if (done_second > 0)
			total += (uint64_t)done_second;
	}

	/* What the device took is read. */
	pump->read += total;
	portable_atomic_store(&stream->consumed, pump->read, PORTABLE_RELEASE);

	/* Real frames again: the silence before them is no longer at the tail, and a new dry spell is a new underrun. */
	if (total > 0U) {
		pump->silence_tail = 0U;
		pump->empty_told = 0U;
	}

	/* A device that went is followed. */
	if (done_first < 0 || done_second < 0)
		pump_gone(stream);
}

/* Reckons the position heard and writes it with its time under the position's lock. */
static void
pump_played(
	struct kl_audio_stream *stream,
	int exact)
{
	struct audio_pump_state *pump;
	uint64_t estimate;
	long delay;
	int64_t now;

	/* What the device holds of the frames read. */
	pump = &stream->pump;
	delay = 0;
	if (!exact && pump->device != NULL)
		delay = pump->ops->delay(pump->device);
	if (delay < 0)
		delay = 0;

	/* The estimate, never back (this thread is the position's only writer, so reading it needs no lock). */
	estimate = audio_math_played(pump->read, (uint64_t)delay, pump->silence_tail, exact, stream->played);
	now = audio_now_ns();

	/* Written as one pair. */
	AcquireSRWLockExclusive(&stream->played_lock);

	stream->played = estimate;
	stream->played_ns = now;

	ReleaseSRWLockExclusive(&stream->played_lock);
}

/* The device went (unplugged, disabled, its service stopped): the sound moves to the default device, or to a clock. */
static void
pump_gone(
	struct kl_audio_stream *stream)
{
	struct audio_pump_state *pump;
	struct audio_device *device;
	unsigned error;
	int status;
	int fresh;
	int64_t lived;

	/* The device that went is closed. */
	pump = &stream->pump;
	pump->ops->close(pump->device);
	pump->device = NULL;
	pump->first_try = 0U;
	device = NULL;
	lived = audio_now_ns() - pump->installed_ns;

	/* Auto: the default device as it is now, unless the one that went had only just been opened (a device that fails at once goes to the clock, to be tried again a second later, and is not opened again and again). */
	error = KL_AUDIO_ERROR_NO_DEVICE;
	fresh = lived < (int64_t)AUDIO_RETRY_MS * PUMP_MS_NS;
	if (pump->sink->kind == AUDIO_SINK_AUTO && pump->com && !fresh)
		error = pump_open_with(stream, &audio_wasapi_ops, &device);
	if (error == KL_AUDIO_ERROR_NONE) {
		pump_install(stream, &audio_wasapi_ops, device);
		pump->on_fallback = 0U;
		audio_say("keiland: sound: moved to the default device");
	}

	/* No device: a clock takes the frames, and WASAPI is tried again later (not for wav, which does not come back). */
	if (error != KL_AUDIO_ERROR_NONE) {
		error = pump_open_with(stream, &audio_clock_null_ops, &device);
		if (error != KL_AUDIO_ERROR_NONE)
			return;

		/* The clock is the stream's. */
		pump_install(stream, &audio_clock_null_ops, device);
		pump->on_fallback = 0U;
		if (pump->sink->kind == AUDIO_SINK_AUTO && pump->com) {
			pump->on_fallback = 1U;
			pump->retry_due_ns = audio_now_ns() + (int64_t)AUDIO_RETRY_MS * PUMP_MS_NS;
		}
		if (pump->sink->kind == AUDIO_SINK_AUTO && pump->com && fresh)
			audio_say("keiland: sound: null: the device failed at once: retrying in a second");
		else if (pump->sink->kind == AUDIO_SINK_AUTO)
			audio_say("keiland: sound: null: no device");
		else
			audio_say("keiland: sound: device lost: playing to null");
	}

	/* A running stream runs on the new device, and the silence counted is the old device's. */
	pump->silence_tail = 0U;
	if (pump->running) {
		status = pump->ops->pause(pump->device, 0);
		(void)status;
	}
}

/* The default device may have changed, or it is time to try WASAPI again: moves to it when it opens. */
static void
pump_reconsider(
	struct kl_audio_stream *stream,
	LONG mark)
{
	struct audio_pump_state *pump;
	struct audio_device *device;
	unsigned error;
	int differs;
	int status;

	/* Only the sink auto follows the default device. */
	pump = &stream->pump;
	if (pump->sink->kind != AUDIO_SINK_AUTO || !pump->com)
		return;

	/* Playing to a clock for want of a device (or since the open): WASAPI again (at the next time, if it fails). */
	if (pump->on_fallback) {
		device = NULL;
		error = pump_open_with(stream, &audio_wasapi_ops, &device);
		if (error != KL_AUDIO_ERROR_NONE) {
			if (pump->first_try)
				audio_say("keiland: sound: null: no device");
			pump->first_try = 0U;
			pump->retry_due_ns = audio_now_ns() + (int64_t)AUDIO_RETRY_MS * PUMP_MS_NS;
			return;
		}

		/* The device is the stream's; the clock is closed only now that WASAPI opened (the first open was said by the device). */
		pump_install(stream, &audio_wasapi_ops, device);
		pump->on_fallback = 0U;
		pump->silence_tail = 0U;
		if (!pump->first_try)
			audio_say("keiland: sound: moved to the default device");
		pump->first_try = 0U;
		if (pump->running) {
			status = pump->ops->pause(pump->device, 0);
			(void)status;
		}
		return;
	}

	/* WASAPI in use and nothing changed. */
	if (mark == 0)
		return;

	/* The default device is another one than the stream plays on. */
	differs = audio_wasapi_default_differs(pump->device);
	if (!differs)
		return;

	/* The new device opened first; the old one stays when it does not. */
	device = NULL;
	error = pump_open_with(stream, &audio_wasapi_ops, &device);
	if (error != KL_AUDIO_ERROR_NONE)
		return;

	/* The stream moves to it. */
	pump_install(stream, &audio_wasapi_ops, device);
	pump->silence_tail = 0U;
	audio_say("keiland: sound: moved to the default device");
	if (pump->running) {
		status = pump->ops->pause(pump->device, 0);
		(void)status;
	}
}

/* Waits until the device wants frames, a control or a close comes, or a while has passed. */
static void
pump_wait(
	struct kl_audio_stream *stream)
{
	struct audio_pump_state *pump;
	HANDLE handles[2];
	HANDLE event;
	DWORD count;
	DWORD timeout;
	DWORD waited;
	int64_t now;
	int64_t left;

	/* The wake event, and the device's while it has one. */
	pump = &stream->pump;
	handles[0] = stream->wake;
	count = 1U;
	event = NULL;
	if (pump->device != NULL)
		event = pump->ops->event(pump->device);
	if (event != NULL) {
		handles[1] = event;
		count = 2U;
	}

	/* How long: a running stream looks again soon (the frames a client writes wake nothing); a clock without a device looks at the time to retry; a stopped one waits for a control. */
	timeout = INFINITE;
	if (pump->on_fallback) {
		now = audio_now_ns();
		left = (pump->retry_due_ns - now) / PUMP_MS_NS;
		timeout = 0U;
		if (left > 0)
			timeout = (DWORD)left;
	}
	if (pump->running)
		timeout = PUMP_RUN_WAIT_MS;

	/* The wait. */
	waited = WaitForMultipleObjects(count, handles, FALSE, timeout);
	(void)waited;
}

/* Tells the application an event for its next dispatch. */
static void
pump_tell_event(
	struct kl_audio_stream *stream,
	unsigned event)
{
	/* The event is kept until the application takes it. */
	AcquireSRWLockExclusive(&stream->state);

	stream->events |= event;

	ReleaseSRWLockExclusive(&stream->state);
}

/* Lets go of what the pump holds: the device, the watch, COM and its reference to the stream. */
static void
pump_finish(
	struct kl_audio_stream *stream)
{
	struct audio_pump_state *pump;

	/* The device. */
	pump = &stream->pump;
	if (pump->device != NULL) {
		pump->ops->close(pump->device);
		pump->device = NULL;
	}

	/* The watch of the default device. */
	if (pump->watcher != NULL) {
		audio_watcher_stop(pump->watcher);
		pump->watcher = NULL;
	}

	/* COM, if this thread used it. */
	if (pump->com) {
		CoUninitialize();
		pump->com = 0U;
	}

	/* The pump's hold on the stream, which may be the last. */
	audio_stream_release(stream);
}
