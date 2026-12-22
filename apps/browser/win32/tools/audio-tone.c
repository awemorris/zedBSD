/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A console program that plays a tone through libkeiland's sound streams
 * and checks what the stream tells: a 440 Hz tone for one second, a stop
 * (half a second of silence, the position standing), a start for a second,
 * a flush, and a drain that ends with the stream's own event.  It prints
 * the positions every 250 ms, and ends with "audio-tone: PASS" and exit
 * code 0, or "audio-tone: FAIL" and 1.  What it plays is to be heard: the
 * program cannot tell that the sound came out.
 *
 *     audio-tone.exe
 *
 * KEILAND_AUDIO=null plays to a clock only, and
 * KEILAND_AUDIO=wav:C:\some\directory writes a WAV file there.
 */

#include <keiland/keiland.h>

#include <windows.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The stream's format: 48000 Hz, two channels of 16 bits. */
#define TONE_RATE		48000U
#define TONE_FRAMES_AT_ONCE	960U

/* The tone's frequency in Hz and its loudness (a quarter of the full scale). */
#define TONE_HERTZ		440.0
#define TONE_LEVEL		8000.0

/* How often the positions are printed (ms). */
#define TONE_REPORT_MS		250U

/* The most the drain is waited for (ms). */
#define TONE_DRAIN_MS		5000U

/* Where in the tone's wave the next frame is, in radians; kept between writes so that the tone has no clicks. */
static double tone_phase;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static int tone_play(struct kl_audio_stream *stream, unsigned milliseconds);
static void tone_wait(struct kl_audio_stream *stream, unsigned milliseconds);
static void tone_report(struct kl_audio_stream *stream, const char *what);
static void tone_check(int condition, const char *name);
static uint64_t tone_ms(void);
static int tone_fill(struct kl_audio_stream *stream);

/*
 * Plays the tone and prints the result.
 */
int
main(
	void)
{
	struct kl_audio_format format;
	struct kl_audio_stream *stream;
	uint64_t position_stopped;
	uint64_t position_after;
	uint64_t position_before_start;
	uint64_t written;
	uint64_t deadline;
	unsigned events;
	unsigned seen;
	int error;

	/* The stream's format: the one the browser uses. */
	memset(&format, 0, sizeof(format));
	format.format = KL_AUDIO_FORMAT_S16_LE;
	format.channels = 2U;
	format.rate = TONE_RATE;
	format.buffer_frames = 0U;
	format.period_frames = 0U;

	/* Opens the stream, stopped. */
	stream = NULL;
	error = kl_audio_stream_open(&format, &stream);
	printf("audio-tone: open: %d, ring %u frames\n", error, stream != NULL ? kl_audio_stream_capacity(stream) : 0U);
	tone_check(error == 0, "the stream opens");
	if (error != 0) {
		printf("audio-tone: FAIL\n");
		return 1;
	}

	/* One second of the tone. */
	error = kl_audio_stream_start(stream);
	tone_check(error == 0, "start");
	tone_play(stream, 1000U);

	/* A stop: the position stands for half a second. */
	error = kl_audio_stream_stop(stream);
	tone_check(error == 0, "stop");
	position_stopped = kl_audio_stream_position(stream, NULL);
	tone_report(stream, "stopped");
	tone_wait(stream, 500U);
	position_after = kl_audio_stream_position(stream, NULL);
	tone_check(position_after == position_stopped, "the position stands while stopped");

	/* Another second of the tone after a start: the position goes on from where it stood. */
	position_before_start = position_after;
	error = kl_audio_stream_start(stream);
	tone_check(error == 0, "start again");
	tone_play(stream, 1000U);
	position_after = kl_audio_stream_position(stream, NULL);
	tone_check(position_after > position_before_start + TONE_RATE / 4U, "the position advances while running");

	/* A flush: what is written and not read is dropped, and the stream runs on. */
	error = kl_audio_stream_flush(stream);
	tone_check(error == 0, "flush");
	tone_check(kl_audio_stream_consumed(stream) == kl_audio_stream_written(stream), "a flush leaves nothing in the ring");
	tone_check(kl_audio_stream_position(stream, NULL) >= position_after, "the position does not go back at a flush");
	tone_report(stream, "flushed");

	/* Half a second more, then a drain that plays it out and ends with the stream's own event. */
	tone_phase = 0.0;
	deadline = tone_ms() + 500U;
	while (tone_ms() < deadline) {
		tone_fill(stream);
		Sleep(5U);
	}
	error = kl_audio_stream_drain(stream);
	tone_check(error == 0, "drain");
	seen = 0U;
	deadline = tone_ms() + TONE_DRAIN_MS;
	while (!seen && tone_ms() < deadline) {
		events = 0U;
		error = kl_audio_stream_dispatch(stream, &events);
		tone_check(error == 0, "dispatch");
		if ((events & KL_AUDIO_EVENT_DRAINED) != 0U)
			seen = 1U;
		else
			Sleep(10U);
	}
	tone_check(seen, "the drain's end is told");
	written = kl_audio_stream_written(stream);
	tone_report(stream, "drained");
	tone_check(kl_audio_stream_position(stream, NULL) == written, "a drained stream has played all it was written");

	/* Closes the stream and tells the result. */
	kl_audio_stream_close(stream);
	printf("audio-tone: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("audio-tone: FAIL\n");
		return 1;
	}

	/* Succeeded: every check held. */
	printf("audio-tone: PASS\n");
	return 0;
}

/* Writes the tone as the ring takes it for a time, printing the positions as it goes; gives 0. */
static int
tone_play(
	struct kl_audio_stream *stream,
	unsigned milliseconds)
{
	uint64_t start;
	uint64_t now;
	uint64_t reported;

	/* Writes whenever the ring has room, looking again every few milliseconds. */
	start = tone_ms();
	reported = 0U;
	for (;;) {
		now = tone_ms();
		if (now - start >= milliseconds)
			break;
		tone_fill(stream);
		if (now - start >= reported + TONE_REPORT_MS) {
			reported += TONE_REPORT_MS;
			tone_report(stream, "playing");
		}
		Sleep(5U);
	}

	/* Succeeded. */
	return 0;
}

/* Waits for a time, printing the positions every 250 ms. */
static void
tone_wait(
	struct kl_audio_stream *stream,
	unsigned milliseconds)
{
	uint64_t start;
	uint64_t now;
	uint64_t reported;

	/* The positions as time goes. */
	start = tone_ms();
	reported = 0U;
	for (;;) {
		now = tone_ms();
		if (now - start >= milliseconds)
			break;
		if (now - start >= reported + TONE_REPORT_MS) {
			reported += TONE_REPORT_MS;
			tone_report(stream, "waiting");
		}
		Sleep(5U);
	}
}

/* Prints the stream's positions. */
static void
tone_report(
	struct kl_audio_stream *stream,
	const char *what)
{
	int64_t when;
	uint64_t position;

	/* The three positions and the time the last was reckoned. */
	when = 0;
	position = kl_audio_stream_position(stream, &when);
	printf("audio-tone: %-8s written %llu consumed %llu position %llu time_ns %lld\n",
	       what,
	       (unsigned long long)kl_audio_stream_written(stream),
	       (unsigned long long)kl_audio_stream_consumed(stream),
	       (unsigned long long)position,
	       (long long)when);
}

/* Counts a check and prints a failed one. */
static void
tone_check(
	int condition,
	const char *name)
{
	/* One check more. */
	checks++;

	/* A failed one is told by its name. */
	if (!condition) {
		failures++;
		printf("audio-tone: FAILED CHECK: %s\n", name);
	}
}

/* Gives the milliseconds of a clock that never goes back. */
static uint64_t
tone_ms(
	void)
{
	/* The system's tick count. */
	return (uint64_t)GetTickCount64();
}

/* Writes as much of the tone as the ring has room for; gives 0. */
static int
tone_fill(
	struct kl_audio_stream *stream)
{
	int16_t frames[TONE_FRAMES_AT_ONCE * 2U];
	size_t room;
	size_t count;
	size_t taken;
	size_t index;
	double step;
	double value;

	/* The room: the ring less what it holds. */
	room = (size_t)(kl_audio_stream_capacity(stream) - (kl_audio_stream_written(stream) - kl_audio_stream_consumed(stream)));
	if (room > TONE_FRAMES_AT_ONCE)
		room = TONE_FRAMES_AT_ONCE;
	count = room;
	if (count == 0U)
		return 0;

	/* The frames of the tone: both channels the same. */
	step = 2.0 * 3.14159265358979323846 * TONE_HERTZ / (double)TONE_RATE;
	for (index = 0U; index < count; index++) {
		value = sin(tone_phase) * TONE_LEVEL;
		frames[index * 2U] = (int16_t)value;
		frames[index * 2U + 1U] = (int16_t)value;
		tone_phase += step;
	}

	/* The frames written; a part that did not fit is the next call's (the phase has moved, which a rare click costs). */
	taken = kl_audio_stream_write(stream, frames, count);
	(void)taken;

	/* Succeeded. */
	return 0;
}
