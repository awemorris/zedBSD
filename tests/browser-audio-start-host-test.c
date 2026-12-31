/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the engine's mixer (base/audio.c) loses none of a sound's
 * first frames while the output opens and starts, over an output whose
 * calls wait: at a sound's start, when it goes on after the output was
 * stopped, and after an unmute (whose clock runs on); and that an output
 * that waits too long does not keep the media standing still.
 *
 * Frame i of a source is written as i / FRAMES_PER_STEP + 1, so that a
 * recorded sample tells which frames were played.
 */

#include "base/audio.h"
#include "base/os-time.h"
#include "base/thread.h"

#include <browser/browser.h>

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* POSIX threads as the engine's table (userland/tests/browser-threads/threads-posix.c). */
const struct browser_threads *browser_threads_posix(void);

/* The frames written with one value, and the frames the output records at most. */
#define FRAMES_PER_STEP	24U
#define RECORD_FRAMES	(48000U * 10U)

/* The slack of a clock read by a host that is busy (frames): 100 ms. */
#define SLACK_FRAMES	4800U

/*
 * The test's output: its open and start wait wait_ms, and it hears what it
 * is given at the system's clock while it runs.  The mixer's thread and the
 * test's share it under the lock.
 */
struct output {
	pthread_mutex_t lock;
	unsigned wait_ms;
	int running;
	uint64_t last_ns;
	uint64_t consumed;
	uint64_t written;
	int16_t record[RECORD_FRAMES];
	size_t count;
	unsigned opens;
	unsigned starts;
	unsigned stops;
};

/* The output every check uses, one after another. */
static struct output device;

/* The checks that failed. */
static int failures;

static void check(int ok, const char *what);
static void sleep_ms(unsigned milliseconds);
static void device_reset(unsigned wait_ms);
static void device_advance(void);
static size_t device_count(void);
static unsigned device_starts(void);
static unsigned device_stops(void);
static int output_open(void *context, unsigned rate, unsigned channels, void **stream);
static void output_close(void *context, void *stream);
static int output_start(void *context, void *stream);
static int output_stop(void *context, void *stream);
static size_t output_write(void *context, void *stream, const int16_t *frames, size_t count);
static uint64_t output_heard(void *context, void *stream, int64_t *time_ns);
static uint64_t output_consumed(void *context, void *stream);
static struct wb_audio_mixer *mixer_open(void);
static uint64_t source_fill(struct wb_audio_source *source, uint64_t written, uint64_t end);
static void wait_for_frames(size_t frames);
static size_t frames_missing(size_t from, uint64_t source_from, size_t frames);
static void check_start(void);
static void check_again(void);
static void check_unmute(void);
static void check_long(void);

/*
 * Runs every check.
 */
int
main(
	void)
{
	int error;

	/* The engine's threads, for the mixer's. */
	error = browser_threads_set(browser_threads_posix());
	check(error == 0, "threads");
	pthread_mutex_init(&device.lock, NULL);

	/* The checks. */
	check_start();
	check_again();
	check_unmute();
	check_long();

	/* Reports a failure. */
	if (failures != 0)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Records a check that failed. */
static void
check(
	int ok,
	const char *what)
{
	/* Nothing to say of one that held. */
	if (ok)
		return;
	printf("FAIL %s\n", what);
	failures++;
}

/* Waits. */
static void
sleep_ms(
	unsigned milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000U;
	time.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	nanosleep(&time, NULL);
}

/* Empties the output for another check. */
static void
device_reset(
	unsigned wait_ms)
{
	pthread_mutex_lock(&device.lock);

	device.wait_ms = wait_ms;
	device.running = 0;
	device.count = 0;
	device.opens = 0;
	device.starts = 0;
	device.stops = 0;

	pthread_mutex_unlock(&device.lock);
}

/* Hears the frames of the time that passed; the output's lock is held. */
static void
device_advance(
	void)
{
	uint64_t now;
	uint64_t passed;

	/* An output that stands still hears nothing. */
	now = wb_os_monotonic_ns();
	if (!device.running)
		return;

	/* At 48 frames a millisecond, up to what was written. */
	passed = (now - device.last_ns) * 48U / 1000000U;
	device.last_ns += passed * 1000000U / 48U;
	device.consumed += passed;
	if (device.consumed > device.written)
		device.consumed = device.written;
}

/* Reports the frames recorded. */
static size_t
device_count(
	void)
{
	size_t count;

	pthread_mutex_lock(&device.lock);
	count = device.count;
	pthread_mutex_unlock(&device.lock);
	return count;
}

/* Reports the starts. */
static unsigned
device_starts(
	void)
{
	unsigned starts;

	pthread_mutex_lock(&device.lock);
	starts = device.starts;
	pthread_mutex_unlock(&device.lock);
	return starts;
}

/* Reports the stops. */
static unsigned
device_stops(
	void)
{
	unsigned stops;

	pthread_mutex_lock(&device.lock);
	stops = device.stops;
	pthread_mutex_unlock(&device.lock);
	return stops;
}

/* Opens the output's one stream, after its wait. */
static int
output_open(
	void *context,
	unsigned rate,
	unsigned channels,
	void **stream)
{
	/* The one format. */
	if (rate != 48000U || channels != 2U)
		return EINVAL;

	/* The wait, then an empty stream. */
	sleep_ms(device.wait_ms);
	pthread_mutex_lock(&device.lock);

	device.consumed = 0;
	device.written = 0;
	device.running = 0;
	device.opens++;

	pthread_mutex_unlock(&device.lock);
	*stream = context;
	return 0;
}

/* Closes the stream. */
static void
output_close(
	void *context,
	void *stream)
{
	(void)context;
	(void)stream;
}

/* Plays, after its wait. */
static int
output_start(
	void *context,
	void *stream)
{
	(void)context;
	(void)stream;
	sleep_ms(device.wait_ms);
	pthread_mutex_lock(&device.lock);

	device.running = 1;
	device.last_ns = wb_os_monotonic_ns();
	device.starts++;

	pthread_mutex_unlock(&device.lock);
	return 0;
}

/* Holds. */
static int
output_stop(
	void *context,
	void *stream)
{
	(void)context;
	(void)stream;
	pthread_mutex_lock(&device.lock);

	device_advance();
	device.running = 0;
	device.stops++;

	pthread_mutex_unlock(&device.lock);
	return 0;
}

/* Takes every frame and records its left sample. */
static size_t
output_write(
	void *context,
	void *stream,
	const int16_t *frames,
	size_t count)
{
	size_t i;

	(void)context;
	(void)stream;
	pthread_mutex_lock(&device.lock);

	device_advance();
	for (i = 0; i < count; i++) {
		if (device.count < RECORD_FRAMES) {
			device.record[device.count] = frames[i * 2U];
			device.count++;
		}
	}
	device.written += count;

	pthread_mutex_unlock(&device.lock);
	return count;
}

/* Reports the frames heard. */
static uint64_t
output_heard(
	void *context,
	void *stream,
	int64_t *time_ns)
{
	uint64_t heard;

	(void)context;
	(void)stream;
	pthread_mutex_lock(&device.lock);

	device_advance();
	heard = device.consumed;

	pthread_mutex_unlock(&device.lock);
	if (time_ns != NULL)
		*time_ns = 0;
	return heard;
}

/* Reports the frames taken. */
static uint64_t
output_consumed(
	void *context,
	void *stream)
{
	uint64_t consumed;

	consumed = output_heard(context, stream, NULL);
	return consumed;
}

/* Makes a mixer with a thread of its own over the output. */
static struct wb_audio_mixer *
mixer_open(
	void)
{
	struct browser_audio table;
	struct wb_audio_mixer *mixer;
	int error;

	memset(&table, 0, sizeof(table));
	table.version = BROWSER_AUDIO_VERSION;
	table.context = &device;
	table.open = output_open;
	table.close = output_close;
	table.start = output_start;
	table.stop = output_stop;
	table.write = output_write;
	table.heard = output_heard;
	table.consumed = output_consumed;
	error = wb_audio_mixer_create(&table, WB_AUDIO_THREADED, &mixer);
	if (error != 0) {
		printf("FAIL mixer: %d\n", error);
		exit(1);
	}
	return mixer;
}

/* Writes a source's frames from written up to end, as many as it takes; returns how many it has. */
static uint64_t
source_fill(
	struct wb_audio_source *source,
	uint64_t written,
	uint64_t end)
{
	int16_t piece[480U * 2U];
	size_t count;
	size_t taken;
	size_t i;

	/* Pieces of 10 ms, until one is not taken whole. */
	taken = 480U;
	while (written < end && taken == 480U) {
		count = 480U;
		for (i = 0; i < count; i++) {
			piece[i * 2U] = (int16_t)((written + i) / FRAMES_PER_STEP + 1U);
			piece[i * 2U + 1U] = piece[i * 2U];
		}
		taken = wb_audio_source_write(source, piece, count);
		written += taken;
	}
	return written;
}

/* Waits until the output recorded so many frames, at most 5 s. */
static void
wait_for_frames(
	size_t frames)
{
	size_t count;
	unsigned tries;

	for (tries = 0; tries < 500U; tries++) {
		count = device_count();
		if (count >= frames)
			return;
		sleep_ms(10U);
	}
	check(0, "the output was written");
}

/* Counts the recorded frames that differ from the source's own. */
static size_t
frames_missing(
	size_t from,
	uint64_t source_from,
	size_t frames)
{
	size_t wrong;
	size_t i;
	int16_t expected;

	wrong = 0;
	pthread_mutex_lock(&device.lock);

	for (i = 0; i < frames; i++) {
		expected = (int16_t)((source_from + i) / FRAMES_PER_STEP + 1U);
		if (device.record[from + i] != expected)
			wrong++;
	}

	pthread_mutex_unlock(&device.lock);
	return wrong;
}

/* A sound's start: every frame is played from the first one, and the clock starts with the output. */
static void
check_start(
	void)
{
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *source;
	uint64_t heard;
	size_t wrong;

	device_reset(120U);
	mixer = mixer_open();
	check(wb_audio_source_open(mixer, &source) == 0, "start: source");
	(void)source_fill(source, 0, 9600U);
	wb_audio_source_play(source, 1);

	/* Within the open's and the start's waits nothing is heard. */
	sleep_ms(80U);
	if (device_starts() == 0U) {
		heard = wb_audio_source_heard(source);
		if (device_starts() == 0U)
			check(heard == 0, "start: nothing is heard before the output plays");
	}

	/* Every frame comes out, in order from the first. */
	wait_for_frames(9600U);
	wrong = frames_missing(0, 0, 9600U);
	printf("start: %zu of 9600 frames differ, the first sample is %d\n", wrong, device.record[0]);
	check(wrong == 0, "start: the sound is played from its first frame");
	wb_audio_source_close(source);
	wb_audio_mixer_destroy(mixer);
}

/* A sound held until the output stopped goes on from the frame it was heard to; a flushed one starts from its first. */
static void
check_again(
	void)
{
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *source;
	uint64_t written;
	uint64_t heard;
	size_t before;
	size_t wrong;
	unsigned tries;

	device_reset(60U);
	mixer = mixer_open();
	check(wb_audio_source_open(mixer, &source) == 0, "again: source");
	written = source_fill(source, 0, 19200U);
	wb_audio_source_play(source, 1);
	wait_for_frames(4800U);

	/* Held until the output is stopped. */
	wb_audio_source_play(source, 0);
	heard = wb_audio_source_heard(source);
	for (tries = 0; tries < 500U && device_stops() == 0U; tries++)
		sleep_ms(10U);
	check(device_stops() == 1U, "again: the output stopped");
	before = device_count();

	/* It goes on from where it was heard. */
	wb_audio_source_play(source, 1);
	wait_for_frames(before + 4800U);
	wrong = frames_missing(before, heard, 4800U);
	printf("again: %zu of 4800 frames differ from frame %llu on\n", wrong, (unsigned long long)heard);
	check(wrong == 0, "again: the sound goes on from the frame it was heard to");
	check(device_starts() == 2U, "again: the output started again");
	check(written >= heard + 4800U, "again: there was sound left");

	/* Flushed and stopped, as for another place of the media. */
	wb_audio_source_play(source, 0);
	wb_audio_source_flush(source);
	for (tries = 0; tries < 500U && device_stops() == 1U; tries++)
		sleep_ms(10U);
	before = device_count();
	(void)source_fill(source, 0, 9600U);
	wb_audio_source_play(source, 1);
	wait_for_frames(before + 4800U);
	wrong = frames_missing(before, 0, 4800U);
	printf("again: %zu of 4800 frames differ after a flush\n", wrong);
	check(wrong == 0, "again: a flushed sound is played from its first frame");
	wb_audio_source_close(source);
	wb_audio_mixer_destroy(mixer);
}

/* A muted source's clock runs on while the output opens for another one and for itself. */
static void
check_unmute(
	void)
{
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *muted;
	struct wb_audio_source *other;
	uint64_t written;
	uint64_t heard;
	uint64_t later;
	size_t wrong;

	device_reset(150U);
	mixer = mixer_open();
	check(wb_audio_source_open(mixer, &muted) == 0, "unmute: muted source");
	check(wb_audio_source_open(mixer, &other) == 0, "unmute: other source");
	wb_audio_source_set_gain(muted, 0.0f);
	written = source_fill(muted, 0, 48000U);
	wb_audio_source_play(muted, 1);
	sleep_ms(100U);
	written = source_fill(muted, written, 48000U);

	/* The other one's sound opens the output (300 ms); the muted one's clock goes on. */
	(void)source_fill(other, 0, 9600U);
	heard = wb_audio_source_heard(muted);
	wb_audio_source_play(other, 1);
	sleep_ms(200U);
	later = wb_audio_source_heard(muted);
	printf("unmute: the muted source heard %llu frames in 200 ms of the open\n", (unsigned long long)(later - heard));
	check(later > heard + 9600U - SLACK_FRAMES, "unmute: a muted source's clock runs on");

	/* The other's sound is whole all the same. */
	wait_for_frames(9600U);
	wrong = frames_missing(0, 0, 9600U);
	check(wrong == 0, "unmute: the other sound is played from its first frame");
	wb_audio_source_close(muted);
	wb_audio_source_close(other);
	wb_audio_mixer_destroy(mixer);
}

/* An output that waits longer than the hold costs the sound the rest of its wait, no more. */
static void
check_long(
	void)
{
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *source;
	uint64_t heard;
	uint64_t skipped;

	device_reset(WB_AUDIO_HOLD_MS + 300U);
	mixer = mixer_open();
	check(wb_audio_source_open(mixer, &source) == 0, "long: source");
	(void)source_fill(source, 0, 24000U);
	wb_audio_source_play(source, 1);

	/* Past the hold, the clock runs. */
	sleep_ms(WB_AUDIO_HOLD_MS + 200U);
	heard = wb_audio_source_heard(source);
	check(heard > 0, "long: the media does not stand still past the hold");

	/* What each of the two calls waited past its hold is lost: 300 ms of the open, of the start at least. */
	(void)source_fill(source, 24000U, 48000U);
	wait_for_frames(1U);
	skipped = (uint64_t)(device.record[0] - 1) * FRAMES_PER_STEP;
	printf("long: heard %llu 200 ms past the hold, the first frame played is %llu\n", (unsigned long long)heard,
	    (unsigned long long)skipped);
	check(skipped >= 14400U - SLACK_FRAMES, "long: the clock went on past the hold");
	wb_audio_source_close(source);
	wb_audio_mixer_destroy(mixer);
}
