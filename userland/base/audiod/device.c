/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound device side of audiod.
 *
 * With the OSS mmap interface audiod mixes straight into the mapped ring a
 * little ahead of the device's frontier; without it, it writes a period at
 * a time and keeps a few periods queued.  Without any device the streams
 * still move, one period per period of time, into nothing.
 *
 * Once nothing has needed the device for a while, audiod stops it (it
 * rests) and waits for the clients only; the next sound starts it again.
 */

#include "userland/base/audiod/audiod.h"

#include <uapi/audio.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* How long nothing must need the device before it rests (ns). */
#define DEVICE_REST_NS		5000000000LL

/* How long after a refused start the next one is tried (ns). */
#define DEVICE_RETRY_NS		100000000LL

/*
 * What a device's formats are looked for in: the sample encodings, the
 * rates and the channel counts the kernel is asked to set.
 */
static const uint32_t probe_encodings[] = {
	KERN_AUDIO_FORMAT_S16_LE,
	KERN_AUDIO_FORMAT_S24_3LE,
	KERN_AUDIO_FORMAT_S24_LE,
	KERN_AUDIO_FORMAT_S32_LE,
	KERN_AUDIO_FORMAT_U8
};
static const uint32_t probe_rates[] = {
	48000U, 44100U, 96000U, 88200U, 192000U, 176400U, 384000U,
	32000U, 22050U, 16000U, 11025U, 8000U
};
static const uint32_t probe_channels[] = { 2U, 1U, 4U, 6U, 8U, 3U, 5U, 7U };

static void fill_mapped(struct audiod_device *device);
static void fill_written(struct audiod_device *device);
static void read_capture(struct audiod_device *device);
static void finish_drains(struct audiod_device *device);
static int allocate_buffers(struct audiod_device *device);
static int allocate_capture_buffers(struct audiod_device *device);
static void open_output_unit(struct audiod_device *device, unsigned unit, const struct audio_format *wanted);
static void close_output_unit(struct audiod_device *device);
static int capture_halt(struct audiod_device *device);
static void capture_resume(struct audiod_device *device, int was_started);
static uint32_t list_formats(int fd, uint32_t direction, unsigned long set_request, unsigned long get_request, const struct audio_format *current, struct audiod_hw_format *formats);
static uint32_t probe_formats(int fd, unsigned long set_request, unsigned long get_request, const struct audio_format *current, struct audiod_hw_format *formats);
static int format_listed(const struct audiod_hw_format *formats, uint32_t count, uint32_t format, uint32_t channels, uint32_t rate);
static void capture_follow_playback(struct audiod_device *device);
static void capture_choose(struct audiod_device *device, int fd, int shared);
static void streams_follow(struct audiod_device *device);
static void feedback_track(struct audiod_device *device, uint64_t period_byte);
static void feedback_played(struct audiod_device *device);
static int device_busy(const struct audiod_device *device);
static void device_rest(struct audiod_device *device);
static int device_wake(struct audiod_device *device, int64_t now_ns);
static void drains_restart(void);

/*
 * Opens /dev/dsp0 and /dev/mixer0.  A missing device is not an error:
 * audiod then runs on its own clock at 48 kHz stereo.
 */
int
audiod_device_open(
	struct audiod_device *device)
{
	int error;

	/* The defaults without a device: 48 kHz stereo S16, 8 fragments of 4096 bytes. */
	memset(device, 0, sizeof(*device));
	device->dsp = -1;
	device->mixer = -1;
	device->unit = -1;
	device->capture_dsp = -1;
	device->capture_unit = -1;
	device->format = AUDIOD_FORMAT_S16_LE;
	device->channels = 2;
	device->rate = 48000;
	device->fragment_bytes = 4096;
	device->fragment_count = 8;

	/* Opens /dev/dsp0 and /dev/mixer0 when present, recording beside playing when it records. */
	open_output_unit(device, 0U, NULL);
	capture_follow_playback(device);
	if (device->dsp >= 0 && device->capture) {
		device->capture_dsp = device->dsp;
		device->capture_unit = 0;
		capture_choose(device, device->dsp, 1);
	}

	/* The frame and period sizes, and the buffers for them. */
	device->frame_bytes = audiod_frame_bytes(device->format, device->channels);
	device->period_frames = device->fragment_bytes / device->frame_bytes;
	error = allocate_buffers(device);
	if (error != 0)
		return -1;

	/* The clock of a device-less run, and the grace before the first rest. */
	device->timer_next_ns = audiod_now_ns();
	device->busy_ns = device->timer_next_ns;

	/* The volume audiod applies itself until the device takes one: full and unmuted. */
	device->soft_left = 100U;
	device->soft_right = 100U;
	device->soft_muted = 0U;

	/* The feedback sound for the device's rate; without it AUDIOD_FEEDBACK plays nothing. */
	(void)audiod_feedback_make(device);

	/* Succeeded: the device (or the clock without one) is ready. */
	return 0;
}

/*
 * Probes /dev/dspN to see whether it exists and supports output and/or
 * input, in any format the device has.  Returns 0 if the device node
 * opened, or why it did not: ENOENT or ENODEV for a device that is not
 * there (or whose hardware went away), EBUSY for one another program holds
 * open.
 */
int
audiod_device_probe(
	unsigned unit,
	int *has_output,
	int *has_input)
{
	struct audio_space space;
	char path[32];
	int fd;

	/* O_RDWR takes every direction the device has. */
	*has_output = 0;
	*has_input = 0;
	(void)snprintf(path, sizeof(path), "/dev/dsp%u", unit);
	fd = open(path, O_RDWR | O_NONBLOCK);
	if (fd < 0)
		return errno;

	/* Each direction answers its space only when the open has it. */
	if (ioctl(fd, KERN_AUDIO_GET_OSPACE, &space) == 0)
		*has_output = 1;
	if (ioctl(fd, KERN_AUDIO_GET_ISPACE, &space) == 0)
		*has_input = 1;

	(void)close(fd);
	return 0;
}

/*
 * Switches the active playback device to /dev/dspN and /dev/mixerN.
 */
int
audiod_device_switch_output(
	struct audiod_device *device,
	unsigned unit)
{
	char path[32];
	uint32_t left;
	uint32_t right;
	uint32_t muted;
	int old_capture_shared;
	int was_started;
	int error;

	if ((int)unit == device->unit && device->dsp >= 0)
		return 0;

	/* Preserves the active volume before closing the old mixer, and whether it recorded. */
	audiod_device_get_volume(device, &left, &right, &muted);
	was_started = capture_halt(device);

	/*
	 * A capture that shared the old unit's descriptor goes on alone on that
	 * unit, opened once the playback has let it go; a capture alone on the
	 * new unit is closed so that the playback can open it, and shares it.
	 */
	old_capture_shared = (device->capture_dsp >= 0 && device->capture_dsp == device->dsp);
	close_output_unit(device);
	if (old_capture_shared) {
		device->capture_dsp = -1;
		if (device->capture_unit >= 0 && device->capture_unit != (int)unit) {
			(void)snprintf(path, sizeof(path), "/dev/dsp%d", device->capture_unit);
			device->capture_dsp = open(path, O_RDONLY | O_NONBLOCK);
		}
		if (device->capture_dsp >= 0) {
			capture_choose(device, device->capture_dsp, 0);
		} else if (device->capture_unit != (int)unit) {
			device->capture = 0;
			device->capture_unit = -1;
		}
	}
	if (device->capture_unit == (int)unit && device->capture_dsp >= 0) {
		(void)close(device->capture_dsp);
		device->capture_dsp = -1;
	}
	device->format = AUDIOD_FORMAT_S16_LE;
	device->channels = 2;
	device->rate = 48000;
	device->fragment_bytes = 4096;
	device->fragment_count = 8;
	device->written = 0;
	device->consumed = 0;

	open_output_unit(device, unit, NULL);
	if (device->dsp < 0)
		return ENOENT;

	/* If capture is on the same unit, it records through the new dsp fd in its own format. */
	if (device->capture_unit == (int)unit && device->capture) {
		if (device->capture_dsp >= 0 && device->capture_dsp != device->dsp)
			(void)close(device->capture_dsp);
		device->capture_dsp = device->dsp;
		capture_choose(device, device->dsp, 1);
	}
	if (device->capture_dsp < 0)
		capture_follow_playback(device);

	device->frame_bytes = audiod_frame_bytes(device->format, device->channels);
	device->period_frames = device->fragment_bytes / device->frame_bytes;
	error = allocate_buffers(device);
	if (error != 0)
		return ENOMEM;

	free(device->feedback);
	device->feedback = NULL;
	device->feedback_length = 0U;
	device->feedback_next = 0U;
	(void)audiod_feedback_make(device);

	audiod_device_set_volume(device, left, right, muted);
	streams_follow(device);
	capture_resume(device, was_started);
	return 0;
}

/*
 * Lets go of /dev/dspN after its hardware went away (poll's hangup, or a
 * request refused with ENODEV): its playback and its capture close, and
 * without the playback audiod goes on with its own clock at 48 kHz stereo
 * until another device is chosen.  Returns 0, or ENOMEM when the clock's
 * period buffers cannot be had.
 */
int
audiod_device_lose(
	struct audiod_device *device,
	unsigned unit)
{
	uint32_t left;
	uint32_t right;
	uint32_t muted;
	int output;
	int input;
	int error;

	/* What audiod has of the unit. */
	output = (int)unit == device->unit && device->dsp >= 0;
	input = (int)unit == device->capture_unit && device->capture_dsp >= 0;

	/* The capture first, which may share the playback's descriptor; silence follows the playback's clock. */
	if (input) {
		if (device->capture_dsp != device->dsp)
			(void)close(device->capture_dsp);
		device->capture_dsp = -1;
		device->capture_unit = -1;
		device->capture = 0;
		device->capture_started = 0;
		device->capture_fill = 0U;
		capture_follow_playback(device);
		error = allocate_capture_buffers(device);
		if (error != 0)
			return ENOMEM;
		streams_follow(device);
	}
	if (!output)
		return 0;

	/* The playback, keeping the volume in force for the next device. */
	audiod_device_get_volume(device, &left, &right, &muted);
	close_output_unit(device);
	device->format = AUDIOD_FORMAT_S16_LE;
	device->channels = 2;
	device->rate = 48000;
	device->fragment_bytes = 4096;
	device->fragment_count = 8;
	device->format_count = 0U;
	device->written = 0;
	device->consumed = 0;
	device->frame_bytes = audiod_frame_bytes(device->format, device->channels);
	device->period_frames = device->fragment_bytes / device->frame_bytes;
	if (device->capture_dsp < 0)
		capture_follow_playback(device);
	error = allocate_buffers(device);
	if (error != 0)
		return ENOMEM;
	device->timer_next_ns = audiod_now_ns();
	audiod_device_set_volume(device, left, right, muted);

	/* The streams follow the clock's rate. */
	streams_follow(device);

	/* Succeeded: the unit is let go. */
	return 0;
}

/*
 * Switches the active capture device to /dev/dspN, recording in the
 * format the device has for capture.
 */
int
audiod_device_switch_input(
	struct audiod_device *device,
	unsigned unit)
{
	struct audio_space space;
	char path[32];
	int was_started;
	int error;
	int fd;

	if ((int)unit == device->capture_unit && device->capture_dsp >= 0)
		return 0;

	/* Lets go of the old capture; until the new one, silence on the playback's clock. */
	was_started = capture_halt(device);
	if (device->capture_dsp >= 0 && device->capture_dsp != device->dsp)
		(void)close(device->capture_dsp);
	device->capture_dsp = -1;
	device->capture_unit = -1;
	device->capture = 0;
	device->capture_fill = 0U;
	capture_follow_playback(device);

	/* The playback's unit records through the playback's descriptor; another unit opens alone. */
	fd = -1;
	if ((int)unit == device->unit && device->dsp >= 0) {
		if (ioctl(device->dsp, KERN_AUDIO_GET_ISPACE, &space) != 0)
			return ENODEV;
		fd = device->dsp;
	} else {
		(void)snprintf(path, sizeof(path), "/dev/dsp%u", unit);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			return errno;
		if (ioctl(fd, KERN_AUDIO_GET_ISPACE, &space) != 0) {
			(void)close(fd);
			return ENODEV;
		}
	}

	/* Its format, the period buffers for it, and the streams' rates from it. */
	device->capture_dsp = fd;
	device->capture_unit = (int)unit;
	device->capture = 1;
	capture_choose(device, fd, fd == device->dsp);
	error = allocate_capture_buffers(device);
	if (error != 0)
		return ENOMEM;
	streams_follow(device);
	capture_resume(device, was_started);
	return 0;
}

/*
 * Switches the active /dev/dspN playback format (format, channels, rate).
 * A capture on the same unit goes on through the reopened descriptor, in
 * the format it chooses again there.
 */
int
audiod_device_set_format(
	struct audiod_device *device,
	uint32_t format,
	uint32_t channels,
	uint32_t rate)
{
	struct audio_format wanted;
	uint32_t left;
	uint32_t right;
	uint32_t muted;
	int unit;
	int capture_shared;
	int was_started;
	int found;
	int error;

	if (device->dsp < 0 || device->unit < 0)
		return ENODEV;
	if (device->format == format && device->channels == channels && device->rate == rate)
		return 0;

	/* Only a format the device has. */
	found = format_listed(device->formats, device->format_count, format, channels, rate);
	if (!found)
		return EINVAL;

	/* The volume and the recording kept across the reopen. */
	unit = device->unit;
	audiod_device_get_volume(device, &left, &right, &muted);
	was_started = capture_halt(device);

	/* The unit reopened in the new format. */
	capture_shared = device->capture_dsp >= 0 && device->capture_dsp == device->dsp;
	close_output_unit(device);
	if (capture_shared)
		device->capture_dsp = -1;
	device->written = 0;
	device->consumed = 0;
	memset(&wanted, 0, sizeof(wanted));
	wanted.format = format;
	wanted.channels = channels;
	wanted.rate = rate;
	open_output_unit(device, (unsigned)unit, &wanted);
	if (device->dsp < 0) {
		if (capture_shared) {
			device->capture = 0;
			device->capture_unit = -1;
			capture_follow_playback(device);
		}
		return ENODEV;
	}

	/* A capture on this unit records through the new descriptor. */
	if (capture_shared && device->capture) {
		device->capture_dsp = device->dsp;
		capture_choose(device, device->dsp, 1);
	}
	if (device->capture_dsp < 0)
		capture_follow_playback(device);

	device->frame_bytes = audiod_frame_bytes(device->format, device->channels);
	device->period_frames = device->fragment_bytes / device->frame_bytes;
	error = allocate_buffers(device);
	if (error != 0)
		return ENOMEM;

	free(device->feedback);
	device->feedback = NULL;
	device->feedback_length = 0U;
	device->feedback_next = 0U;
	(void)audiod_feedback_make(device);

	audiod_device_set_volume(device, left, right, muted);
	streams_follow(device);
	capture_resume(device, was_started);
	return 0;
}

/* Reports the descriptor to poll and what to wait for, or -1. */
int
audiod_device_fd(
	const struct audiod_device *device,
	short *events)
{
	uint64_t ahead;

	if (device->dsp < 0)
		return -1;

	/*
	 * The mapped ring is ready once its frontier moves.  A written ring
	 * has room nearly always, so it is waited on only while audiod keeps
	 * fewer periods queued than it wants; otherwise the timeout wakes it.
	 * A resting playback has no frontier: only a recording is waited for.
	 */
	*events = 0;
	ahead = (uint64_t)audiod_route_fill_fragments() * device->fragment_bytes;
	if (!device->resting && (device->map != NULL || device->written - device->consumed < ahead))
		*events = POLLOUT;
	if (device->capture_started && device->capture_dsp == device->dsp)
		*events |= POLLIN;
	return device->dsp;
}

/*
 * Reports the separate capture descriptor to poll when capture uses another
 * device, or -1: for what it recorded once it records, and before that for
 * its hangup only, so that a device pulled out is let go of.
 */
int
audiod_device_capture_fd(
	const struct audiod_device *device,
	short *events)
{
	if (device->capture_dsp < 0 || device->capture_dsp == device->dsp)
		return -1;
	*events = 0;
	if (device->capture_started)
		*events = POLLIN;
	return device->capture_dsp;
}

/* Reports how long poll may wait: forever with a device or at rest, a period without. */
int
audiod_device_timeout_ms(
	const struct audiod_device *device)
{
	int64_t left;
	int busy;

	/* At rest with nothing to play, only a client wakes audiod; a running device wakes poll itself. */
	if (device->resting) {
		busy = device_busy(device);
		if (!busy)
			return -1;
	} else if (device->dsp >= 0) {
		if (device->map != NULL)
			return 1000;
		return (int)((uint64_t)device->period_frames * 1000U / device->rate / 2U) + 1;
	}

	/* The time left until the next period, or the next start. */
	left = device->timer_next_ns - audiod_now_ns();
	if (left <= 0)
		return 0;
	return (int)(left / 1000000) + 1;
}

/* Moves the device along: mixes what is due and hands on what was recorded. */
void
audiod_device_service(
	struct audiod_device *device,
	short revents)
{
	int64_t period_ns;
	int64_t now_ns;
	int busy;
	int woken;

	/* Notes when the device was last needed. */
	now_ns = audiod_now_ns();
	busy = device_busy(device);
	if (busy)
		device->busy_ns = now_ns;

	/*
	 * Long enough with nothing to do: stops it, where it has a clock of its
	 * own to stop.  A recording begun at rest and not needed since is
	 * stopped the same way.
	 */
	if ((!device->resting || device->capture_started) && now_ns - device->busy_ns >= DEVICE_REST_NS &&
	    (device->dsp < 0 || device->map != NULL))
		device_rest(device);

	/* At rest: the playback moves only once something needs it and it starts again. */
	if (device->resting) {
		woken = -1;
		if (busy && now_ns >= device->timer_next_ns)
			woken = device_wake(device, now_ns);
		if (woken != 0) {
			/* A recording runs on its own meanwhile, and what it has is taken. */
			if (device->capture_started && (revents & POLLIN) != 0)
				read_capture(device);
			return;
		}
	}

	/* Mixes what is due: on the clock of audiod without a device, else into the device's ring. */
	if (device->dsp < 0) {
		/* Without a device each period of time consumes one period. */
		period_ns = (int64_t)device->period_frames * 1000000000 / device->rate;
		while (audiod_now_ns() >= device->timer_next_ns) {
			audiod_mix_period(device, device->scratch);
			device->written += device->fragment_bytes;
			device->consumed = device->written;
			device->timer_next_ns += period_ns;

			/* Capture streams get silence at the same rate, unless a device records. */
			if (device->capture_dsp < 0) {
				memset(device->capture_raw, 0, device->capture_fragment_bytes);
				audiod_capture_period(device, device->capture_raw);
			}
		}
	} else if (device->map != NULL) {
		fill_mapped(device);
	} else {
		fill_written(device);
	}
	if (device->capture_started && (revents & POLLIN) != 0)
		read_capture(device);
	finish_drains(device);
}

/*
 * Tells whether something needs the device running: the feedback sound
 * still playing, a running stream that can be played or recorded, or a
 * call's voice.  A held stream waits for a choice that may take hours,
 * and a broken one is never touched again.
 */
static int
device_busy(
	const struct audiod_device *device)
{
	struct audiod_client *client;
	struct audiod_stream *stream;
	int flows;

	/* The feedback sound's frames still to mix. */
	if (device->feedback_next < device->feedback_length)
		return 1;

	/* Each stream of each client, playing and recording; a monitor takes what is played and asks nothing of the device. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (stream->direction == AUDIOD_MONITOR)
				continue;
			if (stream->running && !stream->broken && !stream->held)
				return 1;
		}
	}

	/* A call. */
	flows = audiod_route_call_flows();
	return flows;
}

/*
 * Stops the device while nothing needs it: playback and capture stop, the
 * ring is left silent, and the positions start from zero again.  When the
 * device refuses, nothing changes and the next period asks again.
 */
static void
device_rest(
	struct audiod_device *device)
{
	int error;

	/* The playback, and a capture that shares its descriptor. */
	if (device->dsp >= 0) {
		error = ioctl(device->dsp, KERN_AUDIO_FLUSH);
		if (error != 0)
			return;
	}

	/* A capture on a descriptor of its own. */
	if (device->capture_dsp >= 0 && device->capture_dsp != device->dsp)
		(void)ioctl(device->capture_dsp, KERN_AUDIO_FLUSH);

	/* Nothing recording, nothing mixed. */
	(void)capture_halt(device);
	device->written = 0;
	device->consumed = 0;
	drains_restart();
	device->timer_next_ns = 0;
	device->resting = 1;
}

/*
 * Starts a resting device.  What the device takes first is mixed before
 * it starts (some drivers convert the first fragment when they start), and
 * the very first fragment is silence, which gives the codec time.  Returns
 * 0, or -1 when the device refuses to start; it is tried again later, and
 * what was mixed waits in the ring.
 */
static int
device_wake(
	struct audiod_device *device,
	int64_t now_ns)
{
	uint32_t bits;
	int error;

	/* A device is filled and started; without one there is only the clock. */
	if (device->dsp >= 0) {
		/* A first silent fragment, unless an earlier try has mixed already. */
		if (device->written == 0)
			device->written = device->fragment_bytes;
		fill_mapped(device);

		/* Starts the playback; the capture starts with its first read. */
		bits = KERN_AUDIO_TRIGGER_OUTPUT;
		error = ioctl(device->dsp, KERN_AUDIO_SET_TRIGGER, &bits);
		if (error != 0) {
			device->timer_next_ns = now_ns + DEVICE_RETRY_NS;
			return -1;
		}
	}

	/* Running: the clock of a device-less run starts now. */
	device->timer_next_ns = now_ns;
	device->resting = 0;
	return 0;
}

/*
 * Starts the device recording, once: the first read starts it, and poll
 * then reports each recorded period.
 */
void
audiod_device_start_capture(
	struct audiod_device *device)
{
	if (device->capture_dsp < 0 || !device->capture || device->capture_started)
		return;
	device->capture_started = 1;
	read_capture(device);
}

/*
 * Notes that the capture descriptor is about to change: the recording that
 * ran on the old one is not running on the new one, which starts only with
 * its first read.  Returns whether it was recording.
 */
static int
capture_halt(
	struct audiod_device *device)
{
	int was_started;

	/* Not recording until the new descriptor is read. */
	was_started = device->capture_started;
	device->capture_started = 0;
	device->capture_fill = 0U;
	return was_started;
}

/* Records on the new capture descriptor when audiod was recording before the change. */
static void
capture_resume(
	struct audiod_device *device,
	int was_started)
{
	/* Started again from its first read, when it was recording. */
	if (was_started)
		audiod_device_start_capture(device);
}

/*
 * Sets the device volume, in percent: the device's own volume when it has
 * one, otherwise audiod applies it to what it mixes (before, a
 * device without a volume ignored the request).
 */
void
audiod_device_set_volume(
	struct audiod_device *device,
	uint32_t left,
	uint32_t right,
	uint32_t muted)
{
	struct audio_volume volume;
	int error;

	/* Kept for audiod's own volume and for the reports. */
	device->soft_left = left;
	device->soft_right = right;
	device->soft_muted = muted;

	/* The device's own volume, when it takes one. */
	error = -1;
	if (device->mixer >= 0) {
		volume.left = left;
		volume.right = right;
		volume.muted = muted;
		volume.reserved = 0;
		error = ioctl(device->mixer, KERN_AUDIO_SET_VOLUME, &volume);
	}

	/* Taken: audiod leaves what it mixes as it is. */
	if (error == 0) {
		device->soft = 0;
		return;
	}

	/* Otherwise audiod applies it. */
	device->soft = 1;
}

/* Reads the device volume, in percent; full and unmuted without a mixer. */
void
audiod_device_get_volume(
	struct audiod_device *device,
	uint32_t *left,
	uint32_t *right,
	uint32_t *muted)
{
	struct audio_volume volume;
	int error;

	/* Full and unmuted, unless something says otherwise. */
	*left = 100;
	*right = 100;
	*muted = 0;

	/* The volume audiod applies itself is the one in force. */
	if (device->soft) {
		*left = device->soft_left;
		*right = device->soft_right;
		*muted = device->soft_muted;
		return;
	}

	/* Otherwise the device's own, when it reports one. */
	if (device->mixer < 0)
		return;
	error = ioctl(device->mixer, KERN_AUDIO_GET_VOLUME, &volume);
	if (error == 0) {
		*left = volume.left;
		*right = volume.right;
		*muted = volume.muted;
	}
}

/*
 * Plays the feedback sound from its start (AUDIOD_FEEDBACK):
 * a sound still playing starts again, so quick changes never overlap.
 * Without a device, or without the sound, nothing plays.
 */
void
audiod_device_feedback(
	struct audiod_device *device)
{
	/* Nothing to play, or nowhere to play it. */
	if (device->feedback == NULL || device->dsp < 0)
		return;

	/* From its first frame, mixed from the next period on (mix.c). */
	device->feedback_next = 0;

	/* Its way to the device, when timed. */
	device->feedback_asked_ns = audiod_now_ns();
	device->feedback_step = 1U;
	audiod_timing("feedback asked at_ms=%lld consumed=%llu written=%llu", (long long)(device->feedback_asked_ns / 1000000),
	    (unsigned long long)device->consumed, (unsigned long long)device->written);
}

/*
 * Writes one line of the feedback sound's timing to the file
 * AUDIOD_TIMING_LOG names; nothing without it.
 */
void
audiod_timing(
	const char *format,
	...)
{
	static FILE *file;
	static int opened;
	const char *path;
	va_list arguments;

	/* The file, opened once. */
	if (!opened) {
		opened = 1;
		path = getenv("AUDIOD_TIMING_LOG");
		if (path != NULL)
			file = fopen(path, "a");
	}

	/* Nothing asked for. */
	if (file == NULL)
		return;

	/* The line. */
	fprintf(file, "AUDIOD timing ");
	va_start(arguments, format);
	vfprintf(file, format, arguments);
	va_end(arguments);
	fprintf(file, "\n");
	fflush(file);
}

/*
 * Notes the device byte of the feedback sound's first frame once the period
 * that starts it is placed at a device byte, and logs when the device takes
 * that byte.
 */
static void
feedback_track(
	struct audiod_device *device,
	uint64_t period_byte)
{
	int64_t now_ns;

	/* The period just placed started the sound. */
	now_ns = audiod_now_ns();
	if (device->feedback_step == 2U) {
		device->feedback_byte = period_byte;
		device->feedback_step = 3U;
		audiod_timing("feedback mixed at_ms=%lld byte=%llu consumed=%llu ahead_ms=%llu", (long long)(now_ns / 1000000),
		    (unsigned long long)period_byte, (unsigned long long)device->consumed,
		    (unsigned long long)((period_byte - device->consumed) * 1000U / ((uint64_t)device->rate * device->frame_bytes)));
	}
}

/* Logs when the device has taken the feedback sound's first byte, estimated back from the byte it is at. */
static void
feedback_played(
	struct audiod_device *device)
{
	uint64_t past_ms;
	int64_t now_ns;

	/* Only a sound mixed and not yet reached. */
	if (device->feedback_step != 3U || device->consumed < device->feedback_byte)
		return;

	/* The time the device reached the byte: now less the bytes it has taken since. */
	now_ns = audiod_now_ns();
	past_ms = (device->consumed - device->feedback_byte) * 1000U / ((uint64_t)device->rate * device->frame_bytes);
	device->feedback_step = 0U;
	audiod_timing("feedback played at_ms=%lld seen_ms=%lld asked_ms=%lld byte=%llu consumed=%llu",
	    (long long)(now_ns / 1000000 - (int64_t)past_ms), (long long)(now_ns / 1000000),
	    (long long)(device->feedback_asked_ns / 1000000), (unsigned long long)device->feedback_byte,
	    (unsigned long long)device->consumed);
}

/*
 * Mixes into the mapped ring up to a few fragments ahead of the hardware
 * position, and silences bytes the hardware has already consumed so an
 * underrun loops silence rather than stale audio.  If audiod fell behind
 * the hardware position, it starts again at the next fragment boundary.
 */
static void
fill_mapped(
	struct audiod_device *device)
{
	struct audio_mmap_position position;
	uint64_t clear_from;
	uint64_t clear_bytes;
	uint64_t target;
	uint32_t offset;
	uint32_t first;
	int error;

	/*
	 * Asks where the hardware is.  A refused request leaves the ring and the
	 * positions as they are; hardware that went away is let go of at poll's
	 * hangup.
	 */
	error = ioctl(device->dsp, KERN_AUDIO_GET_OPTR, &position);
	if (error != 0)
		return;

	/* Silences the range the hardware has consumed since the last check. */
	if (position.bytes > device->consumed) {
		clear_bytes = position.bytes - device->consumed;

		/* A gap of a ring or more leaves nothing of it to keep. */
		if (clear_bytes >= device->map_bytes) {
			memset(device->map, 0, device->map_bytes);
		} else {
			clear_from = device->consumed;
			offset = (uint32_t)(clear_from % device->map_bytes);
			first = device->map_bytes - offset;

			/* The first piece stops at the range's end when that comes first. */
			if (first > clear_bytes)
				first = (uint32_t)clear_bytes;

			/* Silences the first piece. */
			memset(device->map + offset, 0, first);

			/* The rest of the range wrapped to the start of the ring. */
			if (clear_bytes > first)
				memset(device->map, 0, (size_t)(clear_bytes - first));
		}
	}

	/* Takes the new position as consumed. */
	device->consumed = position.bytes;

	/* A writer that fell behind starts again at the next fragment boundary. */
	if (device->written < position.bytes) {
		device->written = ((position.bytes + device->fragment_bytes - 1U) /
		    device->fragment_bytes) * device->fragment_bytes;
	}

	/* Logs when the hardware has reached the feedback sound. */
	feedback_played(device);

	/* Mixes fragments until the ring holds the wanted lead. */
	target = position.bytes + audiod_route_fill_fragments() * device->fragment_bytes;
	while (device->written < target) {
		audiod_mix_period(device,
				  device->map + device->written % device->map_bytes);
		feedback_track(device, device->written);
		device->written += device->fragment_bytes;
	}
}

/* Writes periods while the device holds fewer than a few. */
static void
fill_written(
	struct audiod_device *device)
{
	struct audio_space space;
	ssize_t count;
	uint64_t ahead;

	for (;;) {
		if (ioctl(device->dsp, KERN_AUDIO_GET_OSPACE, &space) != 0)
			return;
		device->consumed = space.transferred;
		feedback_played(device);
		ahead = (uint64_t)audiod_route_fill_fragments() * device->fragment_bytes;
		if (space.bytes < device->fragment_bytes || device->written - space.transferred >= ahead)
			return;
		audiod_mix_period(device, device->scratch);
		feedback_track(device, device->written);
		count = write(device->dsp, device->scratch, device->fragment_bytes);
		if (count != (ssize_t)device->fragment_bytes)
			return;
		device->written += device->fragment_bytes;
	}
}

/*
 * Reads what has been recorded and hands each whole period to the capture
 * streams.  A read returns what has arrived, which may be less than a
 * period, so the period is gathered across reads.
 */
static void
read_capture(
	struct audiod_device *device)
{
	ssize_t count;

	if (device->capture_dsp < 0)
		return;
	for (;;) {
		count = read(device->capture_dsp, device->capture_raw + device->capture_fill,
		    device->capture_fragment_bytes - device->capture_fill);
		if (count <= 0)
			return;
		device->capture_fill += (uint32_t)count;
		if (device->capture_fill == device->capture_fragment_bytes) {
			audiod_capture_period(device, device->capture_raw);
			device->capture_fill = 0;
		}
	}
}

/* Reports each drain whose sound the device has played. */
static void
finish_drains(
	struct audiod_device *device)
{
	struct audiod_client *client;
	struct audiod_stream *stream;

	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (!stream->draining || stream->drain_target == 0 ||
			    device->consumed < stream->drain_target)
				continue;
			stream->draining = 0;
			stream->drain_target = 0;
			stream->running = 0;
			stream->shm->state = AUDIOD_STATE_STOPPED;
			audiod_send_event(stream, AUDIOD_DRAINED, stream->drain_serial);
		}
	}
}

/* Allocates or reallocates the period buffers, the playback's and the capture's. */
static int
allocate_buffers(
	struct audiod_device *device)
{
	int error;

	/* The playback's period, in the device's format and as the stereo mix. */
	free(device->scratch);
	free(device->mix);
	free(device->monitor);
	device->scratch = malloc(device->fragment_bytes);
	device->mix = malloc((size_t)device->period_frames * 2U * sizeof(*device->mix));
	device->monitor = malloc((size_t)device->period_frames * 2U * sizeof(*device->monitor));
	if (device->scratch == NULL ||
	    device->mix == NULL ||
	    device->monitor == NULL)
		return -1;
	memset(device->scratch, 0, device->fragment_bytes);

	/* The capture's. */
	error = allocate_capture_buffers(device);
	if (error != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/*
 * Allocates the capture's period buffers for its format: one recorded
 * period as it comes, and the same as stereo samples.
 */
static int
allocate_capture_buffers(
	struct audiod_device *device)
{
	/* The capture's frame and period. */
	device->capture_frame_bytes = audiod_frame_bytes(device->capture_format, device->capture_channels);
	device->capture_period_frames = device->capture_fragment_bytes / device->capture_frame_bytes;
	device->capture_fill = 0U;

	/* The buffers. */
	free(device->capture_raw);
	free(device->capture_frames);
	device->capture_raw = malloc(device->capture_fragment_bytes);
	device->capture_frames = malloc((size_t)device->capture_period_frames * 2U * sizeof(*device->capture_frames));
	if (device->capture_raw == NULL || device->capture_frames == NULL)
		return -1;

	/* Succeeded. */
	return 0;
}

/*
 * Lists the formats one direction of an open /dev/dspN takes, as the
 * kernel lists them (KERN_AUDIO_GET_FORMAT_ENTRY); a kernel without that
 * request is asked to set each candidate instead (probe_formats).  Returns
 * how many were found.
 */
static uint32_t
list_formats(
	int fd,
	uint32_t direction,
	unsigned long set_request,
	unsigned long get_request,
	const struct audio_format *current,
	struct audiod_hw_format *formats)
{
	struct audio_format_entry entry;
	uint32_t count;
	int error;

	/* Each entry until the list ends. */
	count = 0U;
	while (count < AUDIOD_FORMATS_MAX) {
		memset(&entry, 0, sizeof(entry));
		entry.direction = direction;
		entry.index = count;
		error = ioctl(fd, KERN_AUDIO_GET_FORMAT_ENTRY, &entry);
		if (error != 0)
			break;
		formats[count].format = entry.format.format;
		formats[count].channels = entry.format.channels;
		formats[count].rate = entry.format.rate;
		count++;
	}

	/* An older kernel without the list. */
	if (count == 0U && errno == ENOTTY)
		return probe_formats(fd, set_request, get_request, current, formats);

	/* Succeeded: the list, possibly empty. */
	return count;
}

/*
 * Lists the formats one direction of an open /dev/dspN takes, the one in
 * effect first, by asking the kernel to set each candidate and reading
 * back what it set (set_request and get_request are KERN_AUDIO_SET_FORMAT
 * and GET_FORMAT for playback or a capture-only open, SET_IFORMAT and
 * GET_IFORMAT for capture beside playback), then sets the one in effect
 * again.  Returns how many were found.
 */
static uint32_t
probe_formats(
	int fd,
	unsigned long set_request,
	unsigned long get_request,
	const struct audio_format *current,
	struct audiod_hw_format *formats)
{
	struct audio_format probe;
	struct audio_format taken;
	size_t encoding;
	size_t rate;
	size_t channels;
	uint32_t count;

	/* The format in effect. */
	formats[0].format = current->format;
	formats[0].channels = current->channels;
	formats[0].rate = current->rate;
	count = 1U;

	/* Every candidate the direction takes as asked. */
	for (encoding = 0U; encoding < sizeof(probe_encodings) / sizeof(probe_encodings[0]); encoding++) {
		for (rate = 0U; rate < sizeof(probe_rates) / sizeof(probe_rates[0]); rate++) {
			for (channels = 0U; channels < sizeof(probe_channels) / sizeof(probe_channels[0]); channels++) {
				if (count >= AUDIOD_FORMATS_MAX)
					break;
				if (format_listed(formats, count, probe_encodings[encoding], probe_channels[channels], probe_rates[rate]))
					continue;

				memset(&probe, 0, sizeof(probe));
				probe.format = probe_encodings[encoding];
				probe.channels = probe_channels[channels];
				probe.rate = probe_rates[rate];
				if (ioctl(fd, set_request, &probe) != 0)
					continue;
				memset(&taken, 0, sizeof(taken));
				if (ioctl(fd, get_request, &taken) != 0 || taken.format != probe_encodings[encoding] ||
				    taken.channels != probe_channels[channels] || taken.rate != probe_rates[rate])
					continue;

				formats[count].format = taken.format;
				formats[count].channels = taken.channels;
				formats[count].rate = taken.rate;
				count++;
			}
		}
	}

	/* The format in effect, again. */
	probe = *current;
	probe.reserved = 0U;
	(void)ioctl(fd, set_request, &probe);
	return count;
}

/* Tells whether a list has a format. */
static int
format_listed(
	const struct audiod_hw_format *formats,
	uint32_t count,
	uint32_t format,
	uint32_t channels,
	uint32_t rate)
{
	uint32_t index;

	/* Looks for the exact entry. */
	for (index = 0U; index < count; index++) {
		if (formats[index].format == format && formats[index].channels == channels && formats[index].rate == rate)
			return 1;
	}

	/* Not there. */
	return 0;
}

/*
 * Makes the capture's format the playback's: without a device that
 * records, capture streams get silence on the playback's clock.
 */
static void
capture_follow_playback(
	struct audiod_device *device)
{
	/* The playback's format and fragment, and no list of the capture's own. */
	device->capture_format = device->format;
	device->capture_channels = device->channels;
	device->capture_rate = device->rate;
	device->capture_fragment_bytes = device->fragment_bytes;
	device->capture_format_count = 0U;
}

/*
 * Chooses the capture's format on fd: the formats it has (on fd beside
 * playback, shared, through GET_IFORMAT and SET_IFORMAT; alone through
 * GET_FORMAT and SET_FORMAT), and of them the one nearest the playback's
 * (its encoding and rate, stereo before mono), else the one in effect.  A
 * kernel without GET_IFORMAT records beside playback in the playback's
 * format.
 */
static void
capture_choose(
	struct audiod_device *device,
	int fd,
	int shared)
{
	struct audio_format current;
	struct audio_format wanted[4];
	struct audio_buffer_info info;
	unsigned long set_request;
	unsigned long get_request;
	size_t index;
	int error;

	/* The requests of this descriptor's capture. */
	set_request = KERN_AUDIO_SET_FORMAT;
	get_request = KERN_AUDIO_GET_FORMAT;
	if (shared) {
		set_request = KERN_AUDIO_SET_IFORMAT;
		get_request = KERN_AUDIO_GET_IFORMAT;
	}

	/* The format in effect; a kernel without the capture's own records as the playback does. */
	memset(&current, 0, sizeof(current));
	error = ioctl(fd, get_request, &current);
	if (error != 0) {
		capture_follow_playback(device);
		return;
	}

	/* What the capture has. */
	device->capture_format_count = list_formats(fd, KERN_AUDIO_DIRECTION_CAPTURE, set_request, get_request, &current, device->capture_formats);

	/* The nearest to the playback's, so that a call's voice needs no second rate. */
	memset(wanted, 0, sizeof(wanted));
	wanted[0].format = device->format;
	wanted[0].channels = 2U;
	wanted[0].rate = device->rate;
	wanted[1] = wanted[0];
	wanted[1].channels = 1U;
	wanted[2].format = KERN_AUDIO_FORMAT_S16_LE;
	wanted[2].channels = 2U;
	wanted[2].rate = device->rate;
	wanted[3] = wanted[2];
	wanted[3].channels = 1U;
	for (index = 0U; index < sizeof(wanted) / sizeof(wanted[0]); index++) {
		if (!format_listed(device->capture_formats, device->capture_format_count, wanted[index].format, wanted[index].channels,
		    wanted[index].rate))
			continue;
		if (ioctl(fd, set_request, &wanted[index]) == 0)
			break;
	}
	(void)ioctl(fd, get_request, &current);

	/* The format and the fragment it records in. */
	device->capture_format = current.format;
	device->capture_channels = current.channels;
	device->capture_rate = current.rate;
	device->capture_fragment_bytes = device->fragment_bytes;
	if (ioctl(fd, KERN_AUDIO_GET_BUFFER, &info) == 0 && info.fragment_bytes != 0U)
		device->capture_fragment_bytes = info.fragment_bytes;
}

/* Gives every stream its rate step from the device's playback or capture rate. */
static void
streams_follow(
	struct audiod_device *device)
{
	struct audiod_client *client;
	struct audiod_stream *stream;

	/* Each stream of each client. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next)
			audiod_stream_rates(stream, device);
	}
}

/*
 * Opens /dev/dspN and /dev/mixerN for playback, in wanted when given,
 * else in the device's own format, stereo when it has one: a device that
 * plays only mono or more channels is played in its own, and audiod
 * converts the stereo mix to it.  Notes whether the unit records too.
 */
static void
open_output_unit(
	struct audiod_device *device,
	unsigned unit,
	const struct audio_format *wanted)
{
	struct audio_format format;
	struct audio_buffer_info info;
	struct audio_caps caps;
	struct audio_space space;
	char path[32];
	uint32_t bits;
	uint32_t index;
	void *map;
	int records;
	int error;

	/* The unit, if it plays. */
	(void)snprintf(path, sizeof(path), "/dev/dsp%u", unit);
	device->dsp = open(path, O_RDWR | O_NONBLOCK);
	if (device->dsp >= 0 && ioctl(device->dsp, KERN_AUDIO_GET_OSPACE, &space) != 0) {
		(void)close(device->dsp);
		device->dsp = -1;
	}

	if (device->dsp >= 0) {
		/* The format asked for, or the device's own. */
		memset(&format, 0, sizeof(format));
		if (wanted != NULL) {
			format = *wanted;
			format.reserved = 0U;
			(void)ioctl(device->dsp, KERN_AUDIO_SET_FORMAT, &format);
		}
		error = ioctl(device->dsp, KERN_AUDIO_GET_FORMAT, &format);

		/* What the playback has, and stereo when the device's own is not and it has stereo. */
		device->format_count = 0U;
		if (error == 0)
			device->format_count = list_formats(device->dsp, KERN_AUDIO_DIRECTION_PLAYBACK, KERN_AUDIO_SET_FORMAT, KERN_AUDIO_GET_FORMAT, &format,
			    device->formats);
		if (error == 0 && wanted == NULL && format.channels != 2U) {
			for (index = 0U; index < device->format_count; index++) {
				if (device->formats[index].channels != 2U)
					continue;
				format.format = device->formats[index].format;
				format.channels = 2U;
				format.rate = device->formats[index].rate;
				format.reserved = 0U;
				(void)ioctl(device->dsp, KERN_AUDIO_SET_FORMAT, &format);
				break;
			}
			error = ioctl(device->dsp, KERN_AUDIO_GET_FORMAT, &format);
		}

		/* The ring's shape. */
		if (error == 0)
			error = ioctl(device->dsp, KERN_AUDIO_GET_BUFFER, &info);

		if (error != 0) {
			close(device->dsp);
			device->dsp = -1;
			device->format_count = 0U;
		} else {
			device->unit = (int)unit;
			device->format = format.format;
			device->channels = format.channels;
			device->rate = format.rate;
			device->fragment_bytes = info.fragment_bytes;
			device->fragment_count = info.fragment_count;

			/* Whether it records too, unless a capture is open elsewhere. */
			records = ioctl(device->dsp, KERN_AUDIO_GET_ISPACE, &space) == 0;
			if (device->capture_dsp < 0)
				device->capture = records;
		}
	}

	error = -1;
	if (device->dsp >= 0)
		error = ioctl(device->dsp, KERN_AUDIO_GET_CAPS, &caps);
	if (error == 0 && (caps.caps & KERN_AUDIO_CAP_MMAP) != 0) {
		map = mmap(NULL, caps.mmap_bytes, PROT_READ | PROT_WRITE,
		    MAP_SHARED, device->dsp, 0);
		if (map != MAP_FAILED) {
			device->map = map;
			device->map_bytes = caps.mmap_bytes;
			device->lead_bytes = caps.mmap_lead_bytes;
			bits = KERN_AUDIO_TRIGGER_OUTPUT;
			error = ioctl(device->dsp, KERN_AUDIO_SET_TRIGGER, &bits);
			if (error != 0) {
				munmap(device->map, device->map_bytes);
				device->map = NULL;
			}
		}
	}

	(void)snprintf(path, sizeof(path), "/dev/mixer%u", unit);
	device->mixer = -1;
	if (device->dsp >= 0)
		device->mixer = open(path, O_RDWR);
}

/* Closes the active playback device and mixer. */
static void
close_output_unit(
	struct audiod_device *device)
{
	if (device->map != NULL) {
		(void)munmap(device->map, device->map_bytes);
		device->map = NULL;
		device->map_bytes = 0U;
		device->lead_bytes = 0U;
	}
	if (device->dsp >= 0) {
		(void)close(device->dsp);
		device->dsp = -1;
	}
	if (device->mixer >= 0) {
		(void)close(device->mixer);
		device->mixer = -1;
	}
	device->unit = -1;

	/* What follows runs from now, not from a time before the rest. */
	device->timer_next_ns = audiod_now_ns();
	device->resting = 0;

	/* The next device counts its bytes from zero. */
	drains_restart();
}

/*
 * Forgets where each drain was to end, for when the device's byte count
 * starts over: the next period that finds a draining stream empty says it
 * again in the new count.
 */
static void
drains_restart(
	void)
{
	struct audiod_client *client;
	struct audiod_stream *stream;

	/* Each stream of each client; the drain itself goes on. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next)
			stream->drain_target = 0;
	}
}
