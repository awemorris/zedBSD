/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The devices of the clock, for the pump (apps/keiland-linux/backend/audio/
 * pump.h) of libkeiland's layer for a plain Wayland compositor on Linux:
 * a device that takes the frames at the stream's rate by CLOCK_MONOTONIC
 * while it runs, as a sound card would, and holds at most 40 ms of them.
 * null drops what it takes; wav also appends it to a new WAV file in a
 * directory, keeping the file's header right after every write, so the
 * file is a whole WAV file even when the process ends in the middle.
 *
 * Every call of a device is made on its pump's thread only (pump.h).
 */

#include "apps/libkeiland/linux/audio-local.h"
#include "apps/keiland-linux/backend/audio/pump.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

/* The nanoseconds of a second. */
#define CLOCK_NS		1000000000ULL

/* The most a device holds: rate / CLOCK_HOLD_DIVISOR frames, 40 ms (the latency asked of alsa-lib's PCM). */
#define CLOCK_HOLD_DIVISOR	25U

/* A period: rate / CLOCK_PERIOD_DIVISOR frames (10 ms), at most CLOCK_PERIOD_MAX (the pump carries 1024 at a time). */
#define CLOCK_PERIOD_DIVISOR	100U
#define CLOCK_PERIOD_MAX	512U

/*
 * One device of the clock.
 *
 * The pump's open makes it and its close frees it; only the pump's thread
 * touches it.  The frames taken are base_consumed at base_ns, plus the
 * time since at the rate while running; written is every frame the pump
 * wrote.  timer ticks every period for the pump's wait.  fd and the counts
 * of the file are wav's (fd -1 for null).
 */
struct pump_device {
	unsigned format;
	unsigned channels;
	unsigned rate;
	unsigned frame_bytes;
	unsigned period;
	unsigned hold;

	unsigned running;
	int64_t base_ns;
	uint64_t base_consumed;
	uint64_t written;

	int timer;

	int fd;
	uint64_t data_bytes;
};

/*
 * The directory of the wav devices, kept for the process
 * (keiui_audio_clock_open): empty until the first wav stream is opened,
 * then the same for good.  Guarded by clock_lock; the pump's thread reads
 * it in its open after the stream's keiui_audio_clock_open set it.
 */
static pthread_mutex_t clock_lock = PTHREAD_MUTEX_INITIALIZER;
static char clock_directory[PATH_MAX];

/*
 * The number of the next WAV file of the process (stream-<pid>-<n>.wav),
 * taken with an atomic add by each wav device's open.
 */
static unsigned clock_files;

/* The device calls named by the tables below (declared first, as the tables need them). */
static unsigned clock_open_null(const struct kl_backend_audio_stream_format *format, struct pump_device **device, unsigned *device_format, unsigned *period_frames);
static unsigned clock_open_wav(const struct kl_backend_audio_stream_format *format, struct pump_device **device, unsigned *device_format, unsigned *period_frames);
static int clock_descriptors(struct pump_device *device, struct pollfd *descriptors, int capacity);
static long clock_avail(struct pump_device *device);
static long clock_write(struct pump_device *device, const void *frames, unsigned long count);
static long clock_delay(struct pump_device *device);
static void clock_pause(struct pump_device *device, int on);
static void clock_drop(struct pump_device *device);
static void clock_start(struct pump_device *device);
static int clock_idle(struct pump_device *device);
static void clock_close(struct pump_device *device);
static int64_t clock_now_ns(void);
static uint64_t clock_consumed(const struct pump_device *device, int64_t now);
static void clock_advance(struct pump_device *device);

/* The device calls of null: the frames are dropped. */
static const struct pump_device_ops clock_null_ops = {
	clock_open_null,
	clock_descriptors,
	clock_avail,
	clock_write,
	clock_delay,
	clock_pause,
	clock_drop,
	clock_start,
	clock_idle,
	clock_close
};

/* The device calls of wav: the frames are appended to the device's file. */
static const struct pump_device_ops clock_wav_ops = {
	clock_open_wav,
	clock_descriptors,
	clock_avail,
	clock_write,
	clock_delay,
	clock_pause,
	clock_drop,
	clock_start,
	clock_idle,
	clock_close
};

/*
 * Starts making a backend stream on a device of the clock (audio-local.h).
 */
struct kl_backend_audio_stream *
keiui_audio_clock_open(
	const struct kl_backend_audio_stream_format *format,
	const char *directory)
{
	struct kl_backend_audio_stream *stream;
	int same;

	/* Null: no directory to keep. */
	if (directory == NULL) {
		stream = kl_backend_audio_pump_open(&clock_null_ops, format);
		return stream;
	}

	/* A directory too long to be a path. */
	if (strlen(directory) >= PATH_MAX) {
		errno = EINVAL;
		return NULL;
	}

	/* The directory is the process's, kept by the first wav stream; a later one must be the same. */
	same = 1;
	pthread_mutex_lock(&clock_lock);

	if (clock_directory[0] == '\0')
		memcpy(clock_directory, directory, strlen(directory) + 1U);
	else if (strcmp(clock_directory, directory) != 0)
		same = 0;

	pthread_mutex_unlock(&clock_lock);

	/* Another directory than the one kept. */
	if (!same) {
		errno = EINVAL;
		return NULL;
	}

	/* The ring and the pump, which opens the device. */
	stream = kl_backend_audio_pump_open(&clock_wav_ops, format);

	/* Succeeded: the stream, or NULL with errno. */
	return stream;
}

/* Opens a device of null for a format. */
static unsigned
clock_open_null(
	const struct kl_backend_audio_stream_format *format,
	struct pump_device **result,
	unsigned *device_format,
	unsigned *period_frames)
{
	struct pump_device *device;
	struct itimerspec interval;
	uint64_t nanoseconds;
	int status;

	/* The record. */
	device = calloc(1, sizeof(*device));
	if (device == NULL)
		return KL_BACKEND_AUDIO_ERROR_NO_MEMORY;

	/* What is played, and the bytes of a frame. */
	device->format = format->format;
	device->channels = format->channels;
	device->rate = format->rate;
	device->frame_bytes = 4U * format->channels;
	if (format->format == KL_BACKEND_AUDIO_FORMAT_S16_LE)
		device->frame_bytes = 2U * format->channels;

	/* A period of 10 ms, at most what the pump carries at a time, and the most held. */
	device->period = format->rate / CLOCK_PERIOD_DIVISOR;
	if (device->period > CLOCK_PERIOD_MAX)
		device->period = CLOCK_PERIOD_MAX;
	if (device->period == 0U)
		device->period = 1U;
	device->hold = format->rate / CLOCK_HOLD_DIVISOR;
	if (device->hold == 0U)
		device->hold = 1U;

	/* The timer that wakes the pump once a period. */
	device->timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (device->timer < 0) {
		free(device);
		return KL_BACKEND_AUDIO_ERROR_NO_MEMORY;
	}

	nanoseconds = (uint64_t)device->period * CLOCK_NS / device->rate;
	memset(&interval, 0, sizeof(interval));
	interval.it_interval.tv_sec = (time_t)(nanoseconds / CLOCK_NS);
	interval.it_interval.tv_nsec = (long)(nanoseconds % CLOCK_NS);
	interval.it_value = interval.it_interval;
	status = timerfd_settime(device->timer, 0, &interval, NULL);
	if (status != 0) {
		(void)close(device->timer);
		free(device);
		return KL_BACKEND_AUDIO_ERROR_NO_MEMORY;
	}

	/* Stopped, with nothing taken and nothing written, and no file. */
	device->running = 0U;
	device->base_ns = clock_now_ns();
	device->base_consumed = 0U;
	device->written = 0U;
	device->fd = -1;

	/* Succeeded: the device takes the stream's format as it is. */
	*result = device;
	*device_format = format->format;
	*period_frames = device->period;
	return KL_BACKEND_AUDIO_ERROR_NONE;
}

/* Opens a device of wav for a format: a new file in the directory, with its header. */
static unsigned
clock_open_wav(
	const struct kl_backend_audio_stream_format *format,
	struct pump_device **device,
	unsigned *device_format,
	unsigned *period_frames)
{
	/* Not written yet. */
	(void)format;
	(void)device;
	(void)device_format;
	(void)period_frames;
	(void)clock_files;
	return KL_BACKEND_AUDIO_ERROR_UNSUPPORTED;
}

/* Gives the timer, emptied, as the one descriptor to wait on. */
static int
clock_descriptors(
	struct pump_device *device,
	struct pollfd *descriptors,
	int capacity)
{
	uint64_t ticks;
	ssize_t got;

	/* The ticks are read away, or the wait would return at once for ever (none yet is not a failure). */
	got = read(device->timer, &ticks, sizeof(ticks));
	(void)got;

	/* No room for the timer. */
	if (capacity < 1)
		return 0;

	/* Succeeded: the timer. */
	descriptors[0].fd = device->timer;
	descriptors[0].events = POLLIN;
	descriptors[0].revents = 0;
	return 1;
}

/* Gives the frames the device takes now: the most it holds less what it holds. */
static long
clock_avail(
	struct pump_device *device)
{
	uint64_t held;

	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);
	held = device->written - device->base_consumed;

	/* Succeeded: the room left. */
	if (device->hold > held)
		return (long)(device->hold - held);
	return 0;
}

/* Takes frames (wav appends them to its file); gives how many. */
static long
clock_write(
	struct pump_device *device,
	const void *frames,
	unsigned long count)
{
	uint64_t held;
	uint64_t room;

	/* What it holds, once the frames played so far are counted. */
	(void)frames;
	clock_advance(device);
	held = device->written - device->base_consumed;

	/* No more than the room. */
	room = 0U;
	if (device->hold > held)
		room = device->hold - held;
	if (count > room)
		count = (unsigned long)room;

	/* The frames are held until the clock takes them. */
	device->written += count;

	/* Succeeded: what was taken. */
	return (long)count;
}

/* Gives the frames the device holds and has not taken. */
static long
clock_delay(
	struct pump_device *device)
{
	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);

	/* Succeeded: what is held. */
	return (long)(device->written - device->base_consumed);
}

/* Stops (on 1) or runs (on 0) the clock of the device. */
static void
clock_pause(
	struct pump_device *device,
	int on)
{
	/* What was taken until now is kept, and the clock runs from now or not at all. */
	clock_advance(device);
	device->running = on ? 0U : 1U;
}

/* Drops what the device holds. */
static void
clock_drop(
	struct pump_device *device)
{
	/* What is held is taken at once. */
	clock_advance(device);
	device->base_consumed = device->written;
}

/* Starts the device playing what it holds (nothing to do: a running clock takes it). */
static void
clock_start(
	struct pump_device *device)
{
	/* The clock runs or stops by clock_pause only. */
	(void)device;
}

/* Tells whether the device holds nothing (1) or not (0). */
static int
clock_idle(
	struct pump_device *device)
{
	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);

	/* Succeeded: nothing is held. */
	return device->written == device->base_consumed;
}

/* Closes the device: the timer, the file (wav) and the record. */
static void
clock_close(
	struct pump_device *device)
{
	/* The timer, the file if there is one, and the record. */
	(void)close(device->timer);
	if (device->fd >= 0)
		(void)close(device->fd);
	free(device);
}

/* Gives the time of CLOCK_MONOTONIC in nanoseconds. */
static int64_t
clock_now_ns(
	void)
{
	struct timespec now;

	/* The clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: seconds and nanoseconds in one number. */
	return (int64_t)now.tv_sec * (int64_t)CLOCK_NS + (int64_t)now.tv_nsec;
}

/* Gives the frames the clock took by a time: what was taken at the base and what it ran since, no more than was written. */
static uint64_t
clock_consumed(
	const struct pump_device *device,
	int64_t now)
{
	uint64_t elapsed;
	uint64_t seconds;
	uint64_t fraction;
	uint64_t consumed;

	/* A stopped clock takes nothing more. */
	if (!device->running)
		return device->base_consumed;

	/* The time since the base, whole seconds apart so that the product cannot overflow. */
	elapsed = 0U;
	if (now > device->base_ns)
		elapsed = (uint64_t)(now - device->base_ns);
	seconds = elapsed / CLOCK_NS;
	fraction = elapsed % CLOCK_NS;
	consumed = device->base_consumed + seconds * device->rate + fraction * device->rate / CLOCK_NS;

	/* What was not written is not taken (a clock that ran dry does not save the time). */
	if (consumed > device->written)
		consumed = device->written;

	/* Succeeded: the frames taken. */
	return consumed;
}

/* Moves the base of the clock to now, with the frames taken until then. */
static void
clock_advance(
	struct pump_device *device)
{
	int64_t now;

	/* The frames taken until now become the base. */
	now = clock_now_ns();
	device->base_consumed = clock_consumed(device, now);
	device->base_ns = now;
}
