/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Plays a file, or a MediaSource's stores (libbrowser's page/mse.c), through
 * libmedia's engine into a sink that keeps every frame it is given, and
 * writes those frames (48 kHz, two channels of 16-bit samples) to a file.
 * The sink hears what it is written at once, so a playing is as fast as the
 * decoding, and the frames that came after the last flush are the sound from
 * the time the engine started at (or sought).
 *
 *   record OUT.raw file PATH [seek=T]
 *   record OUT.raw mse [container=mp4|webm] [pieces=N] [offset=S]
 *          [append=PATH] [remove=A:B] [change=mp4|webm] [seek=T] ...
 *
 * The mse steps are done in order (every append before the engine opens),
 * then the stream is ended and played.  The last line printed is
 * "record state=... error=... problem=... duration=... position=... frames=...".
 */

#include "page/mse.h"
#include "base/ranges.h"
#include "base/thread.h"
#include "userland/desktop/libmedia/media.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The frames kept, and the sink that keeps them. */
struct record {
	int16_t *frames;
	size_t count;
	size_t room;
	uint64_t written;
};

static struct record record;

static size_t record_write(void *context, const int16_t *frames, size_t count);
static uint64_t record_heard(void *context);
static void record_flush(void *context);
static void record_nothing(void *context);
static void record_wake(void *context);
static void record_log(void *context, const char *line);
static void record_sleep(void);
static unsigned char *record_load(const char *name, size_t *size);
static int record_mse(int argc, char **argv, const struct media_sound *sink, struct media_engine **engine, struct mse_source **source, double *seek);
static void record_play(struct media_engine *engine, double seek, const char *out);

/*
 * Plays the file or the stores the command line names.
 */
int
main(
	int argc,
	char **argv)
{
	struct media_sound sink;
	struct media_engine *engine;
	struct mse_source *source;
	double seek;
	int error;
	int compared;

	/* The threads the store's lock and the engine need. */
	if (argc < 4)
		return 2;
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;
	media_set_log(record_log, NULL);

	/* The sink that keeps what it is written. */
	memset(&sink, 0, sizeof(sink));
	sink.rate = 48000U;
	sink.write = record_write;
	sink.heard = record_heard;
	sink.flush = record_flush;
	sink.start = record_nothing;
	sink.stop = record_nothing;
	engine = NULL;
	source = NULL;
	seek = -1.0;

	/* A file, or the stores of a MediaSource. */
	compared = strcmp(argv[2], "file");
	if (compared == 0) {
		if (argc > 4 && strncmp(argv[4], "seek=", 5U) == 0)
			seek = atof(argv[4] + 5);
		error = media_engine_open(argv[3], NULL, &sink, MEDIA_SOUND, NULL, record_wake, NULL, &engine);
		if (error != 0) {
			printf("record open-error=%d\n", error);
			return 1;
		}
	} else {
		error = record_mse(argc - 3, argv + 3, &sink, &engine, &source, &seek);
		if (error != 0)
			return 1;
	}

	/* Plays it and writes what the sink was given. */
	record_play(engine, seek, argv[1]);
	media_engine_close(engine);
	if (source != NULL)
		mse_source_destroy(source);
	free(record.frames);
	return 0;
}

/* Keeps the frames written. */
static size_t
record_write(
	void *context,
	const int16_t *frames,
	size_t count)
{
	int16_t *grown;
	size_t room;

	/* Room for them. */
	(void)context;
	if (record.count + count > record.room) {
		room = (record.count + count) * 2U;
		grown = realloc(record.frames, room * 2U * sizeof(int16_t));
		if (grown == NULL)
			return 0U;
		record.frames = grown;
		record.room = room;
	}

	/* The frames, and the count of all written since the flush. */
	memcpy(record.frames + record.count * 2U, frames, count * 2U * sizeof(int16_t));
	record.count += count;
	__atomic_add_fetch(&record.written, count, __ATOMIC_SEQ_CST);
	return count;
}

/* Everything written is heard at once. */
static uint64_t
record_heard(
	void *context)
{
	(void)context;
	return __atomic_load_n(&record.written, __ATOMIC_SEQ_CST);
}

/* What was written and not heard is dropped; here all of it, as the engine asks only when it seeks. */
static void
record_flush(
	void *context)
{
	(void)context;
	record.count = 0U;
	__atomic_store_n(&record.written, 0U, __ATOMIC_SEQ_CST);
}

/* A sink that holds nothing back has nothing to start or stop. */
static void
record_nothing(
	void *context)
{
	(void)context;
}

/* The engine's state is polled. */
static void
record_wake(
	void *context)
{
	(void)context;
}

/* The library's lines, as they come. */
static void
record_log(
	void *context,
	const char *line)
{
	(void)context;
	printf("%s\n", line);
}

/* Waits two milliseconds. */
static void
record_sleep(void)
{
	struct timespec delay;

	delay.tv_sec = 0;
	delay.tv_nsec = 2000000L;
	nanosleep(&delay, NULL);
}

/* A whole file in memory. */
static unsigned char *
record_load(
	const char *name,
	size_t *size)
{
	FILE *stream;
	unsigned char *data;
	long length;

	/* The length, then the bytes. */
	stream = fopen(name, "rb");
	if (stream == NULL)
		return NULL;
	fseek(stream, 0L, SEEK_END);
	length = ftell(stream);
	fseek(stream, 0L, SEEK_SET);
	data = malloc((size_t)length + 1U);
	if (data != NULL && fread(data, 1U, (size_t)length, stream) != (size_t)length) {
		free(data);
		data = NULL;
	}
	fclose(stream);
	*size = (size_t)length;
	return data;
}

/*
 * Carries out the steps on a MediaSource's one SourceBuffer and opens the
 * engine over it.  Returns 0, or 1 after saying what failed.
 */
static int
record_mse(
	int argc,
	char **argv,
	const struct media_sound *sink,
	struct media_engine **engine,
	struct mse_source **source,
	double *seek)
{
	struct mse_buffer *buffer;
	struct mse_append append;
	struct media_feed feed;
	struct wb_ranges ranges;
	unsigned char *data;
	const char *step;
	char *colon;
	size_t size;
	size_t piece;
	size_t done;
	size_t now;
	double offset;
	double start;
	double end;
	int error;
	int index;
	unsigned container;

	/* The source and its buffer. */
	error = mse_source_create(source);
	if (error == 0)
		error = mse_buffer_add(*source, 64U * 1024U * 1024U, &buffer);
	if (error != 0) {
		printf("record source-error=%d\n", error);
		return 1;
	}
	piece = 0U;
	offset = 0.0;

	/* Each step in turn. */
	for (index = 0; index < argc; index++) {
		step = argv[index];
		if (strncmp(step, "container=", 10U) == 0 || strncmp(step, "change=", 7U) == 0) {
			container = strstr(step, "webm") != NULL ? MSE_CONTAINER_WEBM : MSE_CONTAINER_MP4;
			error = mse_buffer_set_container(buffer, container);

			/* change= also tells the buffer that the type changed (changeType). */
			if (step[1] == 'h')
				mse_buffer_change_type(buffer);
		} else if (strncmp(step, "pieces=", 7U) == 0) {
			piece = (size_t)strtoul(step + 7, NULL, 10);
		} else if (strncmp(step, "offset=", 7U) == 0) {
			offset = atof(step + 7);
		} else if (strncmp(step, "seek=", 5U) == 0) {
			*seek = atof(step + 5);
		} else if (strncmp(step, "remove=", 7U) == 0) {
			start = strtod(step + 7, &colon);
			end = atof(colon + 1);
			error = mse_buffer_erase(buffer, start, end, HUGE_VAL);
		} else if (strncmp(step, "append=", 7U) == 0) {
			data = record_load(step + 7, &size);
			if (data == NULL) {
				printf("record cannot read %s\n", step + 7);
				return 1;
			}
			for (done = 0U;
			     done < size && error == 0;
			     done += now) {
				now = size - done;
				if (piece != 0U && now > piece)
					now = piece;
				memset(&append, 0, sizeof(append));
				append.timestamp_offset = offset;
				append.window_start = 0.0;
				append.window_end = HUGE_VAL;
				error = mse_buffer_append(buffer, data + done, now, &append);
			}
			free(data);
		}
		if (error != 0) {
			printf("record step %s error=%d\n", step, error);
			return 1;
		}
	}

	/* What is buffered, then the stream ended. */
	wb_ranges_init(&ranges);
	error = mse_buffer_ranges(buffer, &ranges);
	if (error == 0) {
		printf("record buffered");
		for (done = 0U;
		     done < ranges.count;
		     done++)
			printf(" [%.6f,%.6f]", ranges.items[done * 2U], ranges.items[done * 2U + 1U]);
		printf("\n");
	}
	wb_ranges_release(&ranges);
	mse_source_end(*source, 1);

	/* The engine over the stores. */
	error = mse_source_feed(*source, &feed);
	if (error == 0)
		error = media_engine_open_feed(&feed, sink, MEDIA_SOUND, NULL, record_wake, NULL, engine);
	if (error != 0) {
		printf("record feed-error=%d\n", error);
		return 1;
	}
	mse_source_set_engine(*source, *engine);
	return 0;
}

/*
 * Waits for the engine to open, seeks when asked, plays to the end and
 * writes the frames.
 */
static void
record_play(
	struct media_engine *engine,
	double seek,
	const char *out)
{
	struct media_status status;
	FILE *stream;
	int waited;
	double position;

	/* Opened. */
	for (waited = 0; waited < 10000; waited++) {
		media_engine_status(engine, &status);
		if (status.state != MEDIA_OPENING)
			break;
		record_sleep();
	}

	/* The seek, done before the play. */
	if (seek >= 0.0 && status.state != MEDIA_FAILED) {
		media_engine_seek(engine, seek);
		for (waited = 0; waited < 10000; waited++) {
			media_engine_status(engine, &status);
			if (status.seeked >= 1U)
				break;
			record_sleep();
		}
	}

	/* To the end. */
	media_engine_play(engine);
	for (waited = 0; waited < 20000; waited++) {
		media_engine_status(engine, &status);
		if (status.state == MEDIA_ENDED || status.state == MEDIA_FAILED)
			break;
		record_sleep();
	}

	/* The frames, and where the playing got to. */
	position = media_engine_clock(engine);
	stream = fopen(out, "wb");
	if (stream != NULL) {
		if (record.count != 0U)
			fwrite(record.frames, 2U * sizeof(int16_t), record.count, stream);
		fclose(stream);
	}
	printf("record state=%u error=%d problem=%d duration=%.6f position=%.6f frames=%zu\n", status.state, status.error,
	    status.problem, status.duration, position, record.count);
}
