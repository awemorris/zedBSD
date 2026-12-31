/*
 * Checks a media element's sound played into a graph: the diverted source of
 * the engine's mixer (base/audio.c), which the test turns by hand with its
 * own clock, the tap and its node (webaudio/tap.c), the graph's lead time
 * and a live context that plays a tapped element (webaudio/live.c); and the
 * page's side, the reader and the mixer's thread at once.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/tap.h"
#include "webaudio/context.h"
#include "webaudio/graph.h"
#include "webaudio/live.h"
#include "webaudio/node.h"
#include "base/audio.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Nanoseconds in a millisecond. */
#define NS_PER_MS	1000000ULL

/* The step of the test's clock (ms), the mixer's own. */
#define STEP_MS		10U

/* Half a turn of a circle. */
#define PI		3.14159265358979323846

/* The frames a ramp's samples count before they start again. */
#define RAMP		30000U

/* The sine the sources play: its frequency and its samples' size. */
#define TONE		1000.0
#define TONE_SIZE	16000.0

/* How long the threaded part runs (ms). */
#define THREAD_MS	2000U

/* The test's clock. */
static uint64_t clock_ns;

/* The checks that failed. */
static int failures;

/* What the probe node heard in its last quantum. */
static uint32_t probe_channels;
static float probe_left[WEBAUDIO_QUANTUM];
static float probe_right[WEBAUDIO_QUANTUM];

/* The test's output of a mixer: it hears at the clock's pace and counts the sound in what it is given. */
struct output {
	uint64_t written;
	uint64_t consumed;
	uint64_t last_ns;
	int running;
	uint64_t loud;			/* frames given that are not silence */
};

/* One mixer, a tapped source of it and the tap. */
struct fixture {
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *source;
	struct webaudio_tap *tap;
	uint64_t written;		/* the frames given to the source */
};

/* What the threads of the threaded part share. */
struct shared {
	struct wb_audio_mixer *mixer;
	struct webaudio_tap *tap;
	struct webaudio_graph *graph;
	int stop;
};

static void check(int ok, const char *what);
static void check_value(double value, double wanted, double tolerance, const char *what);
static void probe_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void fixture_open(struct fixture *fixture);
static void fixture_close(struct fixture *fixture);
static void fixture_pump(struct fixture *fixture, unsigned milliseconds);
static void write_ramp(struct fixture *fixture, unsigned count);
static void write_tone(struct fixture *fixture, unsigned count);
static unsigned frame_index(float sample);
static void render(struct webaudio_graph *graph);
static void check_switch(void);
static void check_gain(void);
static void check_stops(void);
static void check_clock(void);
static void check_shortage(void);
static void check_lead(void);
static void check_node(void);
static void check_silences(void);
static void check_rates(void);
static void check_reopen(void);
static void check_lifetimes(void);
static void check_live(void);
static void check_threads(void);
static void *page_thread(void *argument);
static void *reader_thread(void *argument);
static int output_open(void *context, unsigned rate, unsigned channels, void **stream);
static void output_close(void *context, void *stream);
static int output_start(void *context, void *stream);
static int output_stop(void *context, void *stream);
static size_t output_write(void *context, void *stream, const int16_t *frames, size_t count);
static uint64_t output_heard(void *context, void *stream, int64_t *time_ns);
static uint64_t output_consumed(void *context, void *stream);
static void output_advance(struct output *output);

/* A node that keeps what enters it, computed whether anything hears it or not. */
static const struct webaudio_kind probe_kind = {
	"probe", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, probe_process, NULL, 0, 1
};

/*
 * Runs every check.
 */
int
main(
	void)
{
	int error;

	/* The engine takes the program's threads. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	check_switch();
	check_gain();
	check_stops();
	check_clock();
	check_shortage();
	check_lead();
	check_node();
	check_silences();
	check_rates();
	check_reopen();
	check_lifetimes();
	check_live();
	check_threads();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Prints one check and counts a failure. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* Checks a value against the one wanted. */
static void
check_value(
	double value,
	double wanted,
	double tolerance,
	const char *what)
{
	double difference;

	difference = fabs(value - wanted);
	if (difference > tolerance)
		printf("got %f, wanted %f\n", value, wanted);
	check(difference <= tolerance, what);
}

/* Keeps the input's channel count and its first two channels. */
static void
probe_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *input;
	uint32_t right;

	(void)quantum;

	input = &node->inputs[0].bus;
	probe_channels = input->channels;
	right = 0;
	if (input->channels > 1)
		right = 1;
	memcpy(probe_left, input->samples, sizeof(probe_left));
	memcpy(probe_right, input->samples + (size_t)right * WEBAUDIO_QUANTUM, sizeof(probe_right));
}

/* Makes a mixer with no output, a source of it that plays, diverted to a clean tap. */
static void
fixture_open(
	struct fixture *fixture)
{
	int error;

	memset(fixture, 0, sizeof(*fixture));
	clock_ns = 0;
	error = wb_audio_mixer_create(NULL, 0, &fixture->mixer);
	check(error == 0, "mixer");
	error = wb_audio_source_open(fixture->mixer, &fixture->source);
	check(error == 0, "source");
	error = webaudio_tap_create(&fixture->tap);
	check(error == 0, "tap");
	wb_audio_source_play(fixture->source, 1);
	wb_audio_source_divert(fixture->source, 1);
	webaudio_tap_source(fixture->tap, fixture->source);
	webaudio_tap_clean(fixture->tap, 1);
}

/* Lets go of a fixture. */
static void
fixture_close(
	struct fixture *fixture)
{
	webaudio_tap_source(fixture->tap, NULL);
	wb_audio_source_close(fixture->source);
	webaudio_tap_release(fixture->tap);
	wb_audio_mixer_destroy(fixture->mixer);
}

/* Moves the test's clock on, pumping the mixer at each step. */
static void
fixture_pump(
	struct fixture *fixture,
	unsigned milliseconds)
{
	unsigned passed;

	for (passed = 0; passed < milliseconds; passed += STEP_MS) {
		clock_ns += STEP_MS * NS_PER_MS;
		(void)wb_audio_mixer_pump(fixture->mixer, clock_ns);
	}
}

/* Writes frames whose left sample is the frame's number (modulo RAMP) and whose right is its negative. */
static void
write_ramp(
	struct fixture *fixture,
	unsigned count)
{
	int16_t frames[256 * 2];
	unsigned done;
	unsigned part;
	unsigned i;
	size_t taken;
	int value;

	for (done = 0; done < count; done += part) {
		part = count - done;
		if (part > 256U)
			part = 256U;
		for (i = 0; i < part; i++) {
			value = (int)((fixture->written + i) % RAMP);
			frames[i * 2U] = (int16_t)value;
			frames[i * 2U + 1U] = (int16_t)-value;
		}
		taken = wb_audio_source_write(fixture->source, frames, part);
		fixture->written += taken;
		if (taken < part)
			return;
	}
}

/* Writes up to count frames of the tone, going on where the last ones ended. */
static void
write_tone(
	struct fixture *fixture,
	unsigned count)
{
	int16_t frames[256 * 2];
	unsigned done;
	unsigned part;
	unsigned i;
	size_t taken;
	double wave;

	for (done = 0; done < count; done += part) {
		part = count - done;
		if (part > 256U)
			part = 256U;
		for (i = 0; i < part; i++) {
			wave = sin(2.0 * PI * TONE * (double)(fixture->written + i) / (double)WB_AUDIO_RATE);
			frames[i * 2U] = (int16_t)lround(TONE_SIZE * wave);
			frames[i * 2U + 1U] = frames[i * 2U];
		}
		taken = wb_audio_source_write(fixture->source, frames, part);
		fixture->written += taken;
		if (taken < part)
			return;
	}
}

/* The frame number a ramp's sample says. */
static unsigned
frame_index(
	float sample)
{
	long value;

	value = lroundf(sample * 32768.0f);

	/* Succeeded: the number. */
	return (unsigned)value;
}

/* Computes one quantum of a graph. */
static void
render(
	struct webaudio_graph *graph)
{
	float left[WEBAUDIO_QUANTUM];
	float right[WEBAUDIO_QUANTUM];
	float *planes[2];

	planes[0] = left;
	planes[1] = right;
	webaudio_graph_render(graph, planes);
}

/* A source moved between the mixer and a reader keeps what was heard; only the rest moves. */
static void
check_switch(
	void)
{
	struct fixture fixture;
	float frames[128 * 2];
	uint64_t heard;
	uint64_t after;
	size_t waiting;
	size_t taken;

	/* Played by the mixer first: 90 ms after the first pump it heard 4320 frames. */
	fixture_open(&fixture);
	wb_audio_source_divert(fixture.source, 0);
	write_ramp(&fixture, 24000);
	fixture_pump(&fixture, 100);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 4320.0, 1.0, "heard while mixed");

	/* Diverted while playing: heard stays, and what was mixed ahead goes back to the reader. */
	wb_audio_source_divert(fixture.source, 1);
	after = wb_audio_source_heard(fixture.source);
	check(after == heard, "divert keeps heard");
	waiting = wb_audio_source_waiting(fixture.source);
	check(waiting == (size_t)(24000 - heard), "divert puts the unheard back");
	check(wb_audio_source_audible(fixture.source) == 0, "a diverted source is not audible");
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 128, "take");
	check(frame_index(frames[0]) == (unsigned)heard, "the reader starts at the heard frame");
	check(frames[1] == -frames[0], "left and right side by side");

	/* Back to the mixer: heard does not go back, and goes on. */
	fixture_pump(&fixture, 20);
	heard = wb_audio_source_heard(fixture.source);
	wb_audio_source_divert(fixture.source, 0);
	after = wb_audio_source_heard(fixture.source);
	check(after == heard, "return keeps heard");
	check(wb_audio_source_take(fixture.source, frames, 128, 0) == 0, "a mixed source is not taken");

	/* The mixer sums it behind its 60 ms of lead: 100 ms on, 40 ms of it are heard. */
	fixture_pump(&fixture, 100);
	after = wb_audio_source_heard(fixture.source);
	check_value((double)(after - heard), 1920.0, 1.0, "the mixer plays on");

	fixture_close(&fixture);
}

/* The source's gain is applied to what the reader takes. */
static void
check_gain(
	void)
{
	struct fixture fixture;
	float frames[128 * 2];
	size_t taken;

	fixture_open(&fixture);
	write_ramp(&fixture, 24000);
	(void)wb_audio_source_take(fixture.source, frames, 128, 0);
	wb_audio_source_set_gain(fixture.source, 0.5f);
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 128, "take with a gain");
	check_value((double)frames[2], 129.0 * 0.5 / 32768.0, 1.0e-7, "the gain is applied");
	wb_audio_source_set_gain(fixture.source, 0.0f);
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 128 && frames[2] == 0.0f, "muted frames are 0 and go on");

	fixture_close(&fixture);
}

/* A held source gives nothing; after a flush the new frames come; at the end there are none. */
static void
check_stops(
	void)
{
	struct fixture fixture;
	float frames[128 * 2];
	uint64_t heard;
	uint64_t after;
	size_t taken;

	fixture_open(&fixture);
	write_ramp(&fixture, 1000);
	(void)wb_audio_source_take(fixture.source, frames, 128, 0);
	fixture_pump(&fixture, 20);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 128.0, 1.0, "heard what was taken");

	/* Held: nothing is taken and heard stands still. */
	wb_audio_source_play(fixture.source, 0);
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 0, "a held source gives nothing");
	fixture_pump(&fixture, 500);
	after = wb_audio_source_heard(fixture.source);
	check(after == heard, "a held source stands still");

	/* Flushed (a seek) and filled again: the new frames come. */
	wb_audio_source_flush(fixture.source);
	fixture.written = 10000;
	write_ramp(&fixture, 100);
	wb_audio_source_play(fixture.source, 1);
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 100, "take after a flush");
	check(frame_index(frames[0]) == 10000, "after a flush the new frames come");

	/* The end of what was written. */
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 0, "nothing after the end");

	fixture_close(&fixture);
}

/* A source nobody takes from for 200 ms goes on by the clock; the reader comes back at that place. */
static void
check_clock(
	void)
{
	struct fixture fixture;
	float frames[128 * 2];
	uint64_t heard;
	size_t taken;

	/* Mixed for 90 ms (4320 heard), then diverted at 100 ms with no reader. */
	fixture_open(&fixture);
	wb_audio_source_divert(fixture.source, 0);
	write_ramp(&fixture, 24000);
	fixture_pump(&fixture, 100);
	wb_audio_source_divert(fixture.source, 1);
	fixture_pump(&fixture, 190);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 4320.0, 1.0, "waits 200 ms for a reader");

	/* At 500 ms: 4320 and the 210 ms since the last tick that waited. */
	fixture_pump(&fixture, 210);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 14400.0, 1.0, "goes on by the clock");

	/* The reader comes back at that place, and the clock stops moving it. */
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 128 && frame_index(frames[0]) == 14400, "the reader comes back at the clock's place");
	fixture_pump(&fixture, 100);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 14528.0, 1.0, "with a reader the clock does not move it");

	fixture_close(&fixture);
}

/* Too few frames give silence for the rest, and nothing is passed over later. */
static void
check_shortage(
	void)
{
	struct fixture fixture;
	float frames[128 * 2];
	uint64_t heard;
	size_t taken;

	fixture_open(&fixture);
	write_ramp(&fixture, 100);
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 100, "as many as there are");
	write_ramp(&fixture, 1000);
	taken = wb_audio_source_take(fixture.source, frames, 128, 0);
	check(taken == 128 && frame_index(frames[0]) == 100, "the next take goes on where the short one ended");

	/* With no reader the clock stops at what was written. */
	fixture_pump(&fixture, 1000);
	heard = wb_audio_source_heard(fixture.source);
	check(heard == 1100, "the clock stops at the written frames");
	write_ramp(&fixture, 24000);
	fixture_pump(&fixture, 10);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 1580.0, 1.0, "no catching up after a shortage");

	fixture_close(&fixture);
}

/* Taken frames are heard after the reader's lead. */
static void
check_lead(
	void)
{
	struct fixture fixture;
	float frames[128 * 2];
	uint64_t heard;

	/* 100 ms of lead and 128 frames: heard is 0 until then, 1 at 100 ms, 128 after 103 ms. */
	fixture_open(&fixture);
	write_ramp(&fixture, 1000);
	(void)wb_audio_source_take(fixture.source, frames, 128, 100 * NS_PER_MS);
	fixture_pump(&fixture, 50);
	heard = wb_audio_source_heard(fixture.source);
	check(heard == 0, "not heard before the lead");
	fixture_pump(&fixture, 50);
	heard = wb_audio_source_heard(fixture.source);
	check_value((double)heard, 1.0, 1.0, "heard as the lead ends");
	fixture_pump(&fixture, 10);
	heard = wb_audio_source_heard(fixture.source);
	check(heard == 128, "all heard after the lead");

	fixture_close(&fixture);
}

/* The node gives two channels of the element's sound and counts as running while it sounds. */
static void
check_node(
	void)
{
	struct fixture fixture;
	struct webaudio_graph *graph;
	struct webaudio_node *media;
	struct webaudio_node *probe;
	uint64_t heard;
	size_t waiting;
	int error;

	fixture_open(&fixture);
	write_ramp(&fixture, 24000);
	error = webaudio_graph_create(48000.0, 2, &graph);
	check(error == 0, "graph");
	error = webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	check(error == 0, "media node");
	error = webaudio_node_create(graph, &probe_kind, &probe);
	check(error == 0, "probe node");
	error = webaudio_connect(media, 0, probe, 0);
	check(error == 0, "connect");
	check(webaudio_graph_active(graph) == 0, "a media node does not run before it sounds");

	render(graph);
	check(probe_channels == 2, "two channels while it sounds");
	check(frame_index(probe_left[0]) == 0 && frame_index(probe_left[127]) == 127, "the element's frames");
	check(probe_right[5] == -probe_left[5], "both channels");
	check(webaudio_graph_active(graph) == 1, "it counts as running while it sounds");
	render(graph);
	check(frame_index(probe_left[0]) == 128, "the next quantum goes on");

	/* A lead given to the graph moves the heard time. */
	webaudio_graph_set_lead(graph, 100 * NS_PER_MS);
	render(graph);
	heard = wb_audio_source_heard(fixture.source);
	check(heard <= 3, "heard waits for the graph's lead");
	fixture_pump(&fixture, 110);
	heard = wb_audio_source_heard(fixture.source);
	check(heard == 384, "all heard after the graph's lead");

	/* A script may not hear it: zeros, and the source goes on. */
	webaudio_tap_clean(fixture.tap, 0);
	waiting = wb_audio_source_waiting(fixture.source);
	render(graph);
	check(probe_channels == 2 && probe_left[1] == 0.0f && probe_right[1] == 0.0f, "another origin's sound is 0");
	check(wb_audio_source_waiting(fixture.source) == waiting - 128, "the other origin's sound goes on");

	webaudio_node_release(media);
	webaudio_node_release(probe);
	webaudio_graph_destroy(graph);
	fixture_close(&fixture);
}

/* Silence is one channel: held, after a seek the new frames, and at a disconnect the node stops running. */
static void
check_silences(
	void)
{
	struct fixture fixture;
	struct webaudio_graph *graph;
	struct webaudio_node *media;
	struct webaudio_node *probe;
	int error;

	fixture_open(&fixture);
	write_ramp(&fixture, 24000);
	(void)webaudio_graph_create(48000.0, 2, &graph);
	error = webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	check(error == 0, "media node");
	(void)webaudio_node_create(graph, &probe_kind, &probe);
	(void)webaudio_connect(media, 0, probe, 0);
	render(graph);

	wb_audio_source_play(fixture.source, 0);
	render(graph);
	check(probe_channels == 1 && probe_left[0] == 0.0f, "held is one channel of silence");
	check(webaudio_graph_active(graph) == 0, "held does not run");

	wb_audio_source_flush(fixture.source);
	fixture.written = 10000;
	write_ramp(&fixture, 1000);
	wb_audio_source_play(fixture.source, 1);
	render(graph);
	check(probe_channels == 2 && frame_index(probe_left[0]) == 10000, "after a seek the new frames");

	error = webaudio_disconnect(media, 0, probe, 0);
	check(error == 0, "disconnect");
	render(graph);
	render(graph);
	check(webaudio_graph_active(graph) == 0, "a disconnected node stops running");

	webaudio_node_release(media);
	webaudio_node_release(probe);
	webaudio_graph_destroy(graph);
	fixture_close(&fixture);
}

/* At another rate than the mixer's the tone keeps its pitch and its level. */
static void
check_rates(
	void)
{
	static const double rates[] = { 44100.0, 96000.0, 8000.0, 384000.0 };
	struct fixture fixture;
	struct webaudio_graph *graph;
	struct webaudio_node *media;
	struct webaudio_node *probe;
	double wanted;
	double worst;
	double difference;
	double taken;
	double expected;
	uint64_t frame;
	uint64_t quantum;
	uint64_t quanta;
	unsigned step;
	unsigned i;
	size_t r;
	int error;
	int channels_ok;

	for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
		fixture_open(&fixture);
		(void)webaudio_graph_create(rates[r], 2, &graph);
		error = webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
		check(error == 0, "media node at another rate");
		(void)webaudio_node_create(graph, &probe_kind, &probe);
		(void)webaudio_connect(media, 0, probe, 0);

		/* Half a second of the graph's frames, the source filled as it goes. */
		quanta = (uint64_t)(rates[r] / 2.0) / WEBAUDIO_QUANTUM;
		step = (unsigned)((double)WEBAUDIO_QUANTUM * 1000.0 / rates[r]) + STEP_MS;
		worst = 0.0;
		frame = 0;
		channels_ok = 1;
		for (quantum = 0; quantum < quanta; quantum++) {
			write_tone(&fixture, 8192);
			render(graph);
			if (probe_channels != 2)
				channels_ok = 0;
			for (i = 0; i < WEBAUDIO_QUANTUM; i++, frame++) {
				if (frame < 500)
					continue;
				wanted = TONE_SIZE / 32768.0 * sin(2.0 * PI * TONE * (double)frame / rates[r]);
				difference = fabs((double)probe_left[i] - wanted);
				if (difference > worst)
					worst = difference;
			}
			fixture_pump(&fixture, step);
		}
		printf("rate %.0f worst %f\n", rates[r], worst);
		check(worst < 0.02, "the tone at another rate");
		check(channels_ok, "two channels at another rate");

		/* The frames taken follow the frames given out. */
		taken = (double)(fixture.written - wb_audio_source_waiting(fixture.source));
		expected = (double)frame * (double)WB_AUDIO_RATE / rates[r];
		check_value(taken, expected, 2000.0, "frames taken at another rate");

		webaudio_node_release(media);
		webaudio_node_release(probe);
		webaudio_graph_destroy(graph);
		fixture_close(&fixture);
	}
}

/* A new source behind the same tap plays through the same node. */
static void
check_reopen(
	void)
{
	struct fixture fixture;
	struct webaudio_graph *graph;
	struct webaudio_node *media;
	struct webaudio_node *probe;
	int error;

	fixture_open(&fixture);
	write_ramp(&fixture, 24000);
	(void)webaudio_graph_create(48000.0, 2, &graph);
	(void)webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	(void)webaudio_node_create(graph, &probe_kind, &probe);
	(void)webaudio_connect(media, 0, probe, 0);
	render(graph);

	/* The element closes its engine and opens another. */
	webaudio_tap_source(fixture.tap, NULL);
	wb_audio_source_close(fixture.source);
	render(graph);
	check(probe_channels == 1, "silent without a source");
	error = wb_audio_source_open(fixture.mixer, &fixture.source);
	check(error == 0, "another source");
	wb_audio_source_divert(fixture.source, 1);
	webaudio_tap_source(fixture.tap, fixture.source);
	wb_audio_source_play(fixture.source, 1);
	fixture.written = 5000;
	write_ramp(&fixture, 1000);
	render(graph);
	check(probe_channels == 2 && frame_index(probe_left[0]) == 5000, "the new source sounds in the same node");

	webaudio_node_release(media);
	webaudio_node_release(probe);
	webaudio_graph_destroy(graph);
	fixture_close(&fixture);
}

/* The element or the node may go first; neither leaves anything behind. */
static void
check_lifetimes(
	void)
{
	struct fixture fixture;
	struct webaudio_graph *graph;
	struct webaudio_node *media;
	struct webaudio_node *probe;
	uint32_t count;
	int error;

	/* The element first: the node gives silence on its own hold of the tap. */
	fixture_open(&fixture);
	write_ramp(&fixture, 24000);
	(void)webaudio_graph_create(48000.0, 2, &graph);
	(void)webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	(void)webaudio_node_create(graph, &probe_kind, &probe);
	(void)webaudio_connect(media, 0, probe, 0);
	render(graph);
	fixture_close(&fixture);
	render(graph);
	check(probe_channels == 1, "the node outlives the element");
	webaudio_node_release(media);
	webaudio_node_release(probe);
	webaudio_graph_destroy(graph);

	/* The node first: let go while it sounds, it sounds on until the element stops, then goes. */
	fixture_open(&fixture);
	write_ramp(&fixture, 24000);
	(void)webaudio_graph_create(48000.0, 2, &graph);
	(void)webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	(void)webaudio_node_create(graph, &probe_kind, &probe);
	(void)webaudio_connect(media, 0, probe, 0);
	render(graph);
	count = webaudio_graph_count(graph);
	webaudio_node_release(media);
	render(graph);
	check(probe_channels == 2, "a node let go sounds on");
	wb_audio_source_play(fixture.source, 0);
	render(graph);
	check(webaudio_graph_count(graph) == count - 1, "a stopped node let go goes");
	webaudio_node_release(probe);
	webaudio_graph_destroy(graph);

	/* A graph destroyed under a sounding node lets the tap go. */
	wb_audio_source_play(fixture.source, 1);
	(void)webaudio_graph_create(48000.0, 2, &graph);
	error = webaudio_node_make(graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	check(error == 0, "media node in a graph that goes");
	(void)webaudio_node_create(graph, &probe_kind, &probe);
	(void)webaudio_connect(media, 0, probe, 0);
	render(graph);
	webaudio_graph_destroy(graph);

	/* A node with no tap is refused. */
	(void)webaudio_graph_create(48000.0, 2, &graph);
	error = webaudio_node_make(graph, &webaudio_kind_media, 0, 0, NULL, &media);
	check(error == EINVAL, "a media node needs a tap");
	webaudio_graph_destroy(graph);
	fixture_close(&fixture);
}

/* A live context plays a tapped element to the output, stays computed, and keeps the element's time behind what it took. */
static void
check_live(
	void)
{
	struct output output;
	struct browser_audio table;
	struct fixture fixture;
	struct webaudio_context *context;
	struct webaudio_live *live;
	struct webaudio_node *media;
	uint64_t loud;
	uint64_t heard;
	uint64_t taken;
	unsigned step;
	int error;

	/* A fixture whose mixer has an output that counts. */
	memset(&output, 0, sizeof(output));
	memset(&table, 0, sizeof(table));
	table.version = BROWSER_AUDIO_VERSION;
	table.context = &output;
	table.open = output_open;
	table.close = output_close;
	table.start = output_start;
	table.stop = output_stop;
	table.write = output_write;
	table.heard = output_heard;
	table.consumed = output_consumed;
	memset(&fixture, 0, sizeof(fixture));
	clock_ns = 0;
	(void)wb_audio_mixer_create(&table, 0, &fixture.mixer);
	(void)wb_audio_source_open(fixture.mixer, &fixture.source);
	(void)webaudio_tap_create(&fixture.tap);
	wb_audio_source_play(fixture.source, 1);
	wb_audio_source_divert(fixture.source, 1);
	webaudio_tap_source(fixture.tap, fixture.source);
	webaudio_tap_clean(fixture.tap, 1);

	error = webaudio_context_create(48000.0, 2, &context);
	check(error == 0, "context");
	error = webaudio_live_open(context, fixture.mixer, 0, &live);
	check(error == 0, "live");
	(void)webaudio_node_make(context->graph, &webaudio_kind_media, 0, 0, fixture.tap, &media);
	(void)webaudio_connect(media, 0, webaudio_graph_destination(context->graph), 0);
	webaudio_live_run(live, 1);

	/* Three seconds: the sound reaches the output all along (nothing else runs). */
	for (step = 0; step < 300; step++) {
		write_tone(&fixture, 4096);
		clock_ns += STEP_MS * NS_PER_MS;
		webaudio_live_pump(live, clock_ns);
		(void)wb_audio_mixer_pump(fixture.mixer, clock_ns);
	}
	loud = output.loud;
	for (step = 0; step < 100; step++) {
		write_tone(&fixture, 4096);
		clock_ns += STEP_MS * NS_PER_MS;
		webaudio_live_pump(live, clock_ns);
		(void)wb_audio_mixer_pump(fixture.mixer, clock_ns);
	}
	check(output.loud - loud > 40000, "the element is heard through the context");
	check(webaudio_live_sounding(live) == 1, "the context sounds with the element alone");

	/* The element's time stays behind what was taken, by about the context's lead. */
	taken = fixture.written - wb_audio_source_waiting(fixture.source);
	heard = wb_audio_source_heard(fixture.source);
	check(taken > heard + 1920 && taken < heard + 9600, "heard trails the taken frames by the lead");

	/* Held, the element gives nothing and the context falls silent. */
	wb_audio_source_play(fixture.source, 0);
	for (step = 0; step < 150; step++) {
		clock_ns += STEP_MS * NS_PER_MS;
		webaudio_live_pump(live, clock_ns);
		(void)wb_audio_mixer_pump(fixture.mixer, clock_ns);
	}
	check(webaudio_live_sounding(live) == 0, "a held element is no sound");

	webaudio_node_release(media);
	webaudio_live_close(live);
	webaudio_context_release(context);
	fixture_close(&fixture);
}

/* The page's side, the graph's reader and the mixer's thread at once, for two seconds. */
static void
check_threads(
	void)
{
	struct shared shared;
	struct webaudio_node *media;
	struct webaudio_node *probe;
	pthread_t page;
	pthread_t reader;
	struct timespec nap;
	unsigned passed;
	int error;

	memset(&shared, 0, sizeof(shared));
	error = wb_audio_mixer_create(NULL, WB_AUDIO_THREADED, &shared.mixer);
	check(error == 0, "threaded mixer");
	(void)webaudio_tap_create(&shared.tap);
	(void)webaudio_graph_create(44100.0, 2, &shared.graph);
	(void)webaudio_node_make(shared.graph, &webaudio_kind_media, 0, 0, shared.tap, &media);
	(void)webaudio_node_create(shared.graph, &probe_kind, &probe);
	(void)webaudio_connect(media, 0, probe, 0);

	error = pthread_create(&page, NULL, page_thread, &shared);
	check(error == 0, "page thread");
	error = pthread_create(&reader, NULL, reader_thread, &shared);
	check(error == 0, "reader thread");
	nap.tv_sec = 0;
	nap.tv_nsec = 10 * (long)NS_PER_MS;
	for (passed = 0; passed < THREAD_MS; passed += 10)
		(void)nanosleep(&nap, NULL);
	portable_atomic_store(&shared.stop, 1, PORTABLE_RELEASE);
	(void)pthread_join(page, NULL);
	(void)pthread_join(reader, NULL);
	check(1, "page, reader and mixer together");

	webaudio_node_release(media);
	webaudio_node_release(probe);
	webaudio_graph_destroy(shared.graph);
	webaudio_tap_release(shared.tap);
	wb_audio_mixer_destroy(shared.mixer);
}

/* The page's side: an engine after another on the same tap, played, held, sought and closed. */
static void *
page_thread(
	void *argument)
{
	struct shared *shared;
	struct wb_audio_source *source;
	struct timespec nap;
	int16_t frames[480 * 2];
	unsigned round;
	unsigned i;
	int stop;
	int error;

	shared = argument;
	memset(frames, 1, sizeof(frames));
	nap.tv_sec = 0;
	nap.tv_nsec = 2 * (long)NS_PER_MS;
	for (round = 0; ; round++) {
		stop = portable_atomic_load(&shared->stop, PORTABLE_ACQUIRE);
		if (stop)
			break;
		error = wb_audio_source_open(shared->mixer, &source);
		if (error != 0)
			break;
		wb_audio_source_play(source, 1);
		wb_audio_source_divert(source, 1);
		webaudio_tap_source(shared->tap, source);
		for (i = 0; i < 20; i++) {
			(void)wb_audio_source_write(source, frames, 480);
			wb_audio_source_set_gain(source, 0.5f);
			webaudio_tap_clean(shared->tap, (int)(i & 1U));
			(void)wb_audio_source_heard(source);
			if (i == 7)
				wb_audio_source_flush(source);
			if (i == 10)
				wb_audio_source_play(source, 0);
			if (i == 12)
				wb_audio_source_play(source, 1);
			if (i == 15 && (round & 1U) != 0)
				wb_audio_source_divert(source, 0);
			(void)nanosleep(&nap, NULL);
		}
		webaudio_tap_source(shared->tap, NULL);
		wb_audio_source_close(source);
	}

	/* The thread ends. */
	return NULL;
}

/* The graph's reader: quanta one after another, with a lead that changes. */
static void *
reader_thread(
	void *argument)
{
	struct shared *shared;
	struct timespec nap;
	unsigned round;
	int stop;

	shared = argument;
	nap.tv_sec = 0;
	nap.tv_nsec = (long)NS_PER_MS;
	for (round = 0; ; round++) {
		stop = portable_atomic_load(&shared->stop, PORTABLE_ACQUIRE);
		if (stop)
			break;
		webaudio_graph_set_lead(shared->graph, (round % 4U) * 20U * NS_PER_MS);
		render(shared->graph);
		(void)nanosleep(&nap, NULL);
	}

	/* The thread ends. */
	return NULL;
}

/* Opens the output's one stream. */
static int
output_open(
	void *context,
	unsigned rate,
	unsigned channels,
	void **stream)
{
	struct output *output;

	if (rate != WB_AUDIO_RATE || channels != WB_AUDIO_CHANNELS)
		return EINVAL;
	output = context;
	output->written = 0;
	output->consumed = 0;
	output->running = 0;
	*stream = output;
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

/* Plays. */
static int
output_start(
	void *context,
	void *stream)
{
	struct output *output;

	(void)stream;
	output = context;
	output->running = 1;
	output->last_ns = clock_ns;
	return 0;
}

/* Holds. */
static int
output_stop(
	void *context,
	void *stream)
{
	struct output *output;

	(void)stream;
	output = context;
	output_advance(output);
	output->running = 0;
	return 0;
}

/* Takes every frame and counts those that are not silence. */
static size_t
output_write(
	void *context,
	void *stream,
	const int16_t *frames,
	size_t count)
{
	struct output *output;
	size_t i;

	(void)stream;
	output = context;
	output_advance(output);
	for (i = 0; i < count; i++) {
		if (frames[i * 2U] > 100 || frames[i * 2U] < -100)
			output->loud++;
	}
	output->written += count;
	return count;
}

/* Reports the frames heard. */
static uint64_t
output_heard(
	void *context,
	void *stream,
	int64_t *time_ns)
{
	struct output *output;

	(void)stream;
	output = context;
	output_advance(output);
	if (time_ns != NULL)
		*time_ns = 0;
	return output->consumed;
}

/* Reports the frames taken. */
static uint64_t
output_consumed(
	void *context,
	void *stream)
{
	struct output *output;

	(void)stream;
	output = context;
	output_advance(output);
	return output->consumed;
}

/* Lets the output take what the time passed allows of what it was given. */
static void
output_advance(
	struct output *output)
{
	uint64_t passed;

	if (!output->running || clock_ns <= output->last_ns)
		return;
	passed = (clock_ns - output->last_ns) * (WB_AUDIO_RATE / 1000U) / NS_PER_MS;
	output->consumed += passed;
	if (output->consumed > output->written)
		output->consumed = output->written;
	output->last_ns = clock_ns;
}
