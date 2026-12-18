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

/* Marks a parameter a device call has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The bytes of the buffer that holds a WAV header (the larger, with fact: 58). */
#define CLOCK_WAV_HEADER_MAX	64U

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
static unsigned clock_open_common(const struct kl_backend_audio_stream_format *format, struct pump_device **device, unsigned *device_format, unsigned *period_frames);
static void clock_put16(unsigned char *place, unsigned value);
static void clock_put32(unsigned char *place, uint32_t value);
static size_t clock_wav_header(const struct pump_device *device, unsigned char *header);
static int clock_wav_rewrite(struct pump_device *device);
static unsigned clock_wav_error(int error);
static int clock_wav_append(struct pump_device *device, const void *frames, unsigned long count);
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
	size_t length;
	int difference;
	int same;

	/* Null: no directory to keep. */
	if (directory == NULL) {
		stream = kl_backend_audio_pump_open(&clock_null_ops, format);
		return stream;
	}

	/* Measures the directory's name, which has to fit a path. */
	length = strlen(directory);

	/* A directory too long to be a path. */
	if (length >= PATH_MAX) {
		errno = EINVAL;
		return NULL;
	}

	/* The directory is the process's, kept by the first wav stream; a later one must be the same. */
	same = 1;
	pthread_mutex_lock(&clock_lock);

	if (clock_directory[0] == '\0') {
		memcpy(clock_directory, directory, length + 1U);
	} else {
		difference = strcmp(clock_directory, directory);
		if (difference != 0)
			same = 0;
	}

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

/* Makes a device of the clock for a format, with no file: what null and wav share. */
static unsigned
clock_open_common(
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

	/* A rate too low for a whole frame in a period still has one. */
	if (device->period == 0U)
		device->period = 1U;

	/* The most the device holds. */
	device->hold = format->rate / CLOCK_HOLD_DIVISOR;

	/* A rate too low for a whole frame in the hold still holds one. */
	if (device->hold == 0U)
		device->hold = 1U;

	/* The timer that wakes the pump once a period. */
	device->timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (device->timer < 0) {
		free(device);
		return KL_BACKEND_AUDIO_ERROR_NO_MEMORY;
	}

	/* Sets the timer to tick once a period, from now on. */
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

/* Opens a device of null for a format. */
static unsigned
clock_open_null(
	const struct kl_backend_audio_stream_format *format,
	struct pump_device **device,
	unsigned *device_format,
	unsigned *period_frames)
{
	unsigned error;

	/* A device with no file. */
	error = clock_open_common(format, device, device_format, period_frames);

	/* Succeeded, or the error. */
	return error;
}

/* Puts a 16-bit little-endian number at a place. */
static void
clock_put16(
	unsigned char *place,
	unsigned value)
{
	/* The low byte first. */
	place[0] = (unsigned char)(value & 0xffU);
	place[1] = (unsigned char)((value >> 8) & 0xffU);
}

/* Puts a 32-bit little-endian number at a place. */
static void
clock_put32(
	unsigned char *place,
	uint32_t value)
{
	/* The low byte first. */
	place[0] = (unsigned char)(value & 0xffU);
	place[1] = (unsigned char)((value >> 8) & 0xffU);
	place[2] = (unsigned char)((value >> 16) & 0xffU);
	place[3] = (unsigned char)((value >> 24) & 0xffU);
}

/*
 * Makes the header of the device's file for the data it holds so far, in
 * a buffer of CLOCK_WAV_HEADER_MAX bytes; gives the header's size: 44 for
 * PCM (S16, S32), 58 for float (with its fmt chunk's size field, and the
 * fact chunk that a format other than PCM carries).
 */
static size_t
clock_wav_header(
	const struct pump_device *device,
	unsigned char *header)
{
	uint32_t data;
	uint32_t at;
	uint32_t riff_overhead;
	uint32_t fmt_size;
	uint32_t format_tag;
	uint32_t sample_bits;
	int is_float;

	/* The data so far, in bytes (never past what the file can name: clock_write sees to it). */
	data = (uint32_t)device->data_bytes;
	is_float = device->format == KL_BACKEND_AUDIO_FORMAT_F32_LE;

	/* What the chunks before the data add to the RIFF size: PCM has 36 bytes of them, float 50 (the fmt chunk's size field and the fact chunk). */
	riff_overhead = 36U;
	fmt_size = 16U;
	format_tag = 1U;
	if (is_float) {
		riff_overhead = 50U;
		fmt_size = 18U;
		format_tag = 3U;
	}

	/* The bits of a sample, as the format has them. */
	sample_bits = 32U;
	if (device->format == KL_BACKEND_AUDIO_FORMAT_S16_LE)
		sample_bits = 16U;

	/* The RIFF chunk: its size is the file's less these 8 bytes, and the form is WAVE. */
	memcpy(header + 0, "RIFF", 4U);
	clock_put32(header + 4, riff_overhead + data);
	memcpy(header + 8, "WAVE", 4U);

	/* The fmt chunk: 16 bytes of PCM, or 18 with the size of what follows (none). */
	memcpy(header + 12, "fmt ", 4U);
	clock_put32(header + 16, fmt_size);
	clock_put16(header + 20, format_tag);
	clock_put16(header + 22, device->channels);
	clock_put32(header + 24, device->rate);
	clock_put32(header + 28, device->rate * device->frame_bytes);
	clock_put16(header + 32, device->frame_bytes);
	clock_put16(header + 34, sample_bits);
	at = 36U;

	/* Float: no extra bytes, and the fact chunk with the number of frames. */
	if (is_float) {
		clock_put16(header + 36, 0U);
		memcpy(header + 38, "fact", 4U);
		clock_put32(header + 42, 4U);
		clock_put32(header + 46, data / device->frame_bytes);
		at = 50U;
	}

	/* The data chunk's head: the file's data follows it. */
	memcpy(header + at, "data", 4U);
	clock_put32(header + at + 4U, data);

	/* Succeeded: the header's size in bytes. */
	return (size_t)at + 8U;
}

/* Writes the header of the device's file again, whole and in one write at the file's head; gives 0 or -errno. */
static int
clock_wav_rewrite(
	struct pump_device *device)
{
	unsigned char header[CLOCK_WAV_HEADER_MAX];
	size_t size;
	ssize_t put;

	/* One write for every number of the header, so that they always agree with each other. */
	size = clock_wav_header(device, header);
	put = pwrite(device->fd, header, size, 0);
	if (put < 0)
		return -errno;

	/* A write that took less than the whole header leaves the numbers disagreeing. */
	if ((size_t)put != size)
		return -EIO;

	/* Succeeded. */
	return 0;
}

/* Gives the backend's error for the errno of an open that failed. */
static unsigned
clock_wav_error(
	int error)
{
	/* No such directory (or not one). */
	if (error == ENOENT || error == ENOTDIR)
		return KL_BACKEND_AUDIO_ERROR_NO_DEVICE;

	/* No memory. */
	if (error == ENOMEM)
		return KL_BACKEND_AUDIO_ERROR_NO_MEMORY;

	/* Any other: the file cannot be had. */
	return KL_BACKEND_AUDIO_ERROR_UNAVAILABLE;
}

/* Opens a device of wav for a format: a new file in the directory, with its header. */
static unsigned
clock_open_wav(
	const struct kl_backend_audio_stream_format *format,
	struct pump_device **result,
	unsigned *device_format,
	unsigned *period_frames)
{
	struct pump_device *device;
	char directory[PATH_MAX];
	char path[PATH_MAX];
	unsigned number;
	unsigned error;
	off_t end;
	int length;
	int status;
	int fd;

	/* The directory, copied under the lock (set by the stream's open before the pump got here). */
	pthread_mutex_lock(&clock_lock);

	memcpy(directory, clock_directory, sizeof(directory));

	pthread_mutex_unlock(&clock_lock);

	/* No directory kept: the device has nowhere to write. */
	if (directory[0] == '\0')
		return KL_BACKEND_AUDIO_ERROR_NO_DEVICE;

	/* The device that takes and counts frames, as null does. */
	error = clock_open_common(format, &device, device_format, period_frames);
	if (error != KL_BACKEND_AUDIO_ERROR_NONE)
		return error;

	/* The name: this process's, and the next number of its files. */
	number = __atomic_fetch_add(&clock_files, 1U, __ATOMIC_RELAXED);
	length = snprintf(path, sizeof(path), "%s/stream-%ld-%u.wav", directory, (long)getpid(), number);
	if (length < 0 || (size_t)length >= sizeof(path)) {
		(void)close(device->timer);
		free(device);
		return KL_BACKEND_AUDIO_ERROR_UNAVAILABLE;
	}

	/* A new file: one that is there is not touched. */
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (fd < 0) {
		error = clock_wav_error(errno);
		(void)close(device->timer);
		free(device);
		return error;
	}

	/* The header with no data yet; a file that cannot have it is taken away again (it is the one just made). */
	device->fd = fd;
	device->data_bytes = 0U;
	status = clock_wav_rewrite(device);

	/* The frames follow the header (the header is written at a place, not at the offset of the file). */
	if (status == 0) {
		end = lseek(fd, 0, SEEK_END);
		if (end < 0)
			status = -errno;
	}

	/* A file that cannot take its header or its place is taken away again. */
	if (status != 0) {
		(void)close(fd);
		(void)unlink(path);
		(void)close(device->timer);
		free(device);
		return KL_BACKEND_AUDIO_ERROR_UNAVAILABLE;
	}

	/* Succeeded: the frames are written as they are (device_format is the stream's, from the common open). */
	*result = device;
	return KL_BACKEND_AUDIO_ERROR_NONE;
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
	uint64_t room;

	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);
	held = device->written - device->base_consumed;

	/* The room left: none when it holds all it can. */
	room = 0U;
	if (device->hold > held)
		room = device->hold - held;

	/* Succeeded: the room left. */
	return (long)room;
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
	int status;

	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);
	held = device->written - device->base_consumed;

	/* No more than the room. */
	room = 0U;
	if (device->hold > held)
		room = device->hold - held;

	/* What does not fit is left for the pump to offer again. */
	if (count > room)
		count = (unsigned long)room;

	/* Wav: the frames go to the file, and the header follows them; a failure is the device gone. */
	if (device->fd >= 0 && count != 0UL) {
		status = clock_wav_append(device, frames, count);
		if (status != 0)
			return status;
	}

	/* The frames are held until the clock takes them. */
	device->written += count;

	/* Succeeded: what was taken. */
	return (long)count;
}

/* Appends frames to the device's file and makes its header right; gives 0 or -errno (-EFBIG when the file would pass what WAV can name). */
static int
clock_wav_append(
	struct pump_device *device,
	const void *frames,
	unsigned long count)
{
	const unsigned char *at;
	uint64_t bytes;
	size_t left;
	ssize_t put;
	int status;

	/* No more than a WAV file can name: 4 GiB less the header. */
	bytes = (uint64_t)count * device->frame_bytes;
	if (device->data_bytes + bytes + CLOCK_WAV_HEADER_MAX > 0xffffffffULL)
		return -EFBIG;

	/* All of it, at the end of the file (the file offset follows each write). */
	at = frames;
	left = (size_t)bytes;
	while (left > 0U) {
		put = write(device->fd, at, left);

		/* A write the signal cut short is made again. */
		if (put < 0 && errno == EINTR)
			continue;

		/* A write that failed leaves the file as it is. */
		if (put < 0)
			return -errno;

		/* The part written is done with. */
		at += put;
		left -= (size_t)put;
	}

	/* The header counts them: the file is whole at any end. */
	device->data_bytes += bytes;
	status = clock_wav_rewrite(device);

	/* Succeeded, or the error. */
	return status;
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

	/* Pausing stops the clock; resuming runs it. */
	if (on)
		device->running = 0U;
	else
		device->running = 1U;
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
	UNUSED_PARAMETER(device);
}

/* Tells whether the device holds nothing (1) or not (0). */
static int
clock_idle(
	struct pump_device *device)
{
	int idle;

	/* What it holds, once the frames played so far are counted. */
	clock_advance(device);

	/* Idle when everything written has been taken. */
	idle = 0;
	if (device->written == device->base_consumed)
		idle = 1;

	/* Succeeded: whether nothing is held. */
	return idle;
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

	/* The record goes with them. */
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

	/* The time since the base. */
	elapsed = 0U;
	if (now > device->base_ns)
		elapsed = (uint64_t)(now - device->base_ns);

	/* The frames of it, counted from whole seconds apart so that the product cannot overflow. */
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
