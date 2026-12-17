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
	/* Not written yet. */
	(void)format;
	(void)directory;
	(void)clock_lock;
	(void)clock_directory;
	(void)clock_files;
	(void)clock_null_ops;
	(void)clock_wav_ops;
	errno = ENOSYS;
	return NULL;
}

/* Opens a device of null for a format. */
static unsigned
clock_open_null(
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
	return KL_BACKEND_AUDIO_ERROR_UNSUPPORTED;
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
	return KL_BACKEND_AUDIO_ERROR_UNSUPPORTED;
}

/* Gives the timer, emptied, as the one descriptor to wait on. */
static int
clock_descriptors(
	struct pump_device *device,
	struct pollfd *descriptors,
	int capacity)
{
	/* Not written yet. */
	(void)device;
	(void)descriptors;
	(void)capacity;
	return 0;
}

/* Gives the frames the device takes now: the most it holds less what it holds. */
static long
clock_avail(
	struct pump_device *device)
{
	/* Not written yet. */
	(void)device;
	return 0;
}

/* Takes frames (wav appends them to its file); gives how many. */
static long
clock_write(
	struct pump_device *device,
	const void *frames,
	unsigned long count)
{
	/* Not written yet. */
	(void)device;
	(void)frames;
	(void)count;
	return 0;
}

/* Gives the frames the device holds and has not taken. */
static long
clock_delay(
	struct pump_device *device)
{
	/* Not written yet. */
	(void)device;
	return 0;
}

/* Stops (on 1) or runs (on 0) the clock of the device. */
static void
clock_pause(
	struct pump_device *device,
	int on)
{
	/* Not written yet. */
	(void)device;
	(void)on;
}

/* Drops what the device holds. */
static void
clock_drop(
	struct pump_device *device)
{
	/* Not written yet. */
	(void)device;
}

/* Starts the device playing what it holds (nothing to do: a running clock takes it). */
static void
clock_start(
	struct pump_device *device)
{
	/* Not written yet. */
	(void)device;
}

/* Tells whether the device holds nothing (1) or not (0). */
static int
clock_idle(
	struct pump_device *device)
{
	/* Not written yet. */
	(void)device;
	return 1;
}

/* Closes the device: the timer, the file (wav) and the record. */
static void
clock_close(
	struct pump_device *device)
{
	/* Not written yet. */
	(void)device;
}
