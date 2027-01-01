/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's sound output for the engine (shell_audio): the table of
 * <browser/browser.h> over one of libkeiland's sound streams.  The engine
 * opens at most one stream and makes every call from one thread, so the
 * table keeps no state of its own.  A stream whose sound service went keeps
 * working as a silent sink in libkeiland; its controls then answer EPIPE,
 * which is taken as done.
 */

#include "shell/internal.h"

#include <browser/browser.h>

#include <keiland/keiland.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int shell_audio_open(void *context, unsigned rate, unsigned channels, void **stream);
static void shell_audio_close(void *context, void *stream);
static int shell_audio_start(void *context, void *stream);
static int shell_audio_stop(void *context, void *stream);
static size_t shell_audio_write(void *context, void *stream, const int16_t *frames, size_t count);
static uint64_t shell_audio_heard(void *context, void *stream, int64_t *time_ns);
static uint64_t shell_audio_consumed(void *context, void *stream);

/*
 * The table the engine plays the media's sound through.  It is constant
 * and lives as long as the program.
 */
static const struct browser_audio shell_audio_table = {
	BROWSER_AUDIO_VERSION,
	NULL,
	shell_audio_open,
	shell_audio_close,
	shell_audio_start,
	shell_audio_stop,
	shell_audio_write,
	shell_audio_heard,
	shell_audio_consumed
};

/*
 * Reports the program's sound output table.
 */
const struct browser_audio *
shell_audio(void)
{
	/* The table is constant. */
	return &shell_audio_table;
}

/* Opens a stream of 16-bit samples, stopped; the reply is libkeiland's. */
static int
shell_audio_open(
	void *context,
	unsigned rate,
	unsigned channels,
	void **stream)
{
	struct kl_audio_format format;
	struct kl_audio_stream *opened;
	int error;

	UNUSED_PARAMETER(context);

	/* The format the engine asks for; the desktop chooses the ring. */
	memset(&format, 0, sizeof(format));
	format.format = KL_AUDIO_FORMAT_S16_LE;
	format.channels = channels;
	format.rate = rate;

	/* The stream. */
	opened = NULL;
	error = kl_audio_stream_open(&format, &opened);
	if (error != 0) {
		fprintf(stderr, "browser: cannot open a sound stream: %s\n", strerror(error));
		return error;
	}

	/* Succeeded: the stream is the engine's. */
	*stream = opened;
	return 0;
}

/* Closes a stream. */
static void
shell_audio_close(
	void *context,
	void *stream)
{
	UNUSED_PARAMETER(context);

	/* The stream goes. */
	kl_audio_stream_close((struct kl_audio_stream *)stream);
}

/* Starts a stream; a lost stream's sink took the control as well. */
static int
shell_audio_start(
	void *context,
	void *stream)
{
	int error;

	UNUSED_PARAMETER(context);

	/* The control. */
	error = kl_audio_stream_start((struct kl_audio_stream *)stream);
	if (error == EPIPE)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the device plays what is written. */
	return 0;
}

/* Stops a stream; a lost stream's sink took the control as well. */
static int
shell_audio_stop(
	void *context,
	void *stream)
{
	int error;

	UNUSED_PARAMETER(context);

	/* The control. */
	error = kl_audio_stream_stop((struct kl_audio_stream *)stream);
	if (error == EPIPE)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the stream holds what is written. */
	return 0;
}

/* Writes frames into the stream's ring without waiting; reports how many it took. */
static size_t
shell_audio_write(
	void *context,
	void *stream,
	const int16_t *frames,
	size_t count)
{
	unsigned events;
	size_t taken;

	UNUSED_PARAMETER(context);

	/* Takes in what the desktop told (a lost stream is a silent sink and needs nothing more). */
	events = 0;
	(void)kl_audio_stream_dispatch((struct kl_audio_stream *)stream, &events);

	/* The frames. */
	taken = kl_audio_stream_write((struct kl_audio_stream *)stream, frames, count);

	/* Succeeded: the frames the ring took. */
	return taken;
}

/* Reports the frames heard, and the monotonic time they were reckoned at. */
static uint64_t
shell_audio_heard(
	void *context,
	void *stream,
	int64_t *time_ns)
{
	uint64_t heard;

	UNUSED_PARAMETER(context);

	/* The position heard. */
	heard = kl_audio_stream_position((struct kl_audio_stream *)stream, time_ns);

	/* Succeeded: the frames heard. */
	return heard;
}

/* Reports the frames the device took from the ring. */
static uint64_t
shell_audio_consumed(
	void *context,
	void *stream)
{
	uint64_t consumed;

	UNUSED_PARAMETER(context);

	/* The device side's count. */
	consumed = kl_audio_stream_consumed((struct kl_audio_stream *)stream);

	/* Succeeded: the frames consumed. */
	return consumed;
}
