/*
 * Checks the real-time playing of a context (webaudio/live.c) with its change
 * of rate (webaudio/resample.c), linked with the engine's mixer (base/audio.c),
 * the graph and the engine's threads over POSIX: what the mixer has not taken,
 * whether a graph runs, the change of rate, and lives turned by the test
 * (webaudio_live_pump) and by the engine's thread into a mixer whose output
 * records what it is given.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/live.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "webaudio/resample.h"
#include "webaudio/source.h"
#include "base/audio.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The mixer's rate. */
#define RATE		48000.0

/* Half a turn of a circle. */
#define PI		3.14159265358979323846

/* Nanoseconds in a millisecond. */
#define NS_PER_MS	1000000ULL

/* The frames the output records at most. */
#define RECORD_FRAMES	(48000U * 30U)

/* The step of the test's clock (ms), the mixer's own. */
#define STEP_MS		10U

/* The opens and closes of the thread's test. */
#define MANY		1000U

/*
 * The test's output: a device that hears what it is given at the clock's
 * pace while started, and records every frame written.
 */
struct output {
	int real;			/* its clock is the system's, else clock_ns */
	int running;
	int deaf;			/* it takes what it is given but reports none of it heard */
	int stuck;			/* it takes nothing */
	uint64_t last_ns;
	uint64_t consumed;		/* since the stream was opened */
	uint64_t written;		/* since the stream was opened */
	int16_t *record;		/* interleaved */
	size_t count;			/* frames recorded */
	unsigned starts;
	unsigned stops;
};

/* One context, a live of it and the mixer and output it plays into. */
struct fixture {
	struct output output;
	struct wb_audio_mixer *mixer;
	struct webaudio_context *context;
	struct webaudio_live *live;
	double total;			/* the last position's heard and waiting */
	double waiting;
	double heard;
};

/* The test's clock for the outputs that do not use the system's. */
static uint64_t clock_ns;

/* The checks that failed. */
static int failures;

/* The threads started with the name of the engine's Web Audio thread. */
static int webaudio_threads;

/* The table of threads the engine is given: the POSIX one, counting the starts. */
static struct browser_threads counting;

static void check(int ok, const char *what);
static int counting_start(void *context, const char *name, size_t stack_size, void (*run)(void *argument), void *argument, void **thread);
static uint64_t output_now(const struct output *output);
static void output_advance(struct output *output);
static int output_open(void *context, unsigned rate, unsigned channels, void **stream);
static void output_close(void *context, void *stream);
static int output_start(void *context, void *stream);
static int output_stop(void *context, void *stream);
static size_t output_write(void *context, void *stream, const int16_t *frames, size_t count);
static uint64_t output_heard(void *context, void *stream, int64_t *time_ns);
static uint64_t output_consumed(void *context, void *stream);
static void output_table(struct output *output, struct browser_audio *table);
static void fixture_open(struct fixture *fixture, double rate, unsigned mixer_flags, unsigned live_flags);
static void fixture_close(struct fixture *fixture);
static void fixture_position(struct fixture *fixture);
static void fixture_run(struct fixture *fixture, unsigned milliseconds, int pump_live);
static struct webaudio_node *oscillator(struct webaudio_context *context, double frequency, double when);
static struct webaudio_node *constant(struct webaudio_context *context, float value);
static size_t first_sound(const struct output *output, size_t from);
static int matches_sine(const struct output *output, size_t first, size_t count, double frequency, double tolerance);
static double snr(const float *samples, size_t count, double frequency, double rate);
static void check_waiting(void);
static void check_active(void);
static void check_resample(void);
static void check_refused(void);
static void check_play(void);
static void check_target(void);
static void check_hold(void);
static void check_rest(void);
static void check_rates(void);
static void check_samples(void);
static void check_blocked(void);
static int follows_sine(const struct output *output, double frequency, size_t *frames, size_t *gaps);
static void check_ended(void);
static void check_close(void);
static void check_thread(void);
static void check_many(void);
static void wait_for_references(struct webaudio_context *context);
static void sleep_ms(unsigned milliseconds);

/*
 * Runs every check.
 */
int
main(
	void)
{
	const struct browser_threads *posix;
	int error;

	/* The engine takes the program's threads, counting those it starts. */
	posix = browser_threads_posix();
	counting = *posix;
	counting.start = counting_start;
	error = browser_threads_set(&counting);
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	check_waiting();
	check_active();
	check_resample();
	check_refused();
	check_play();
	check_target();
	check_hold();
	check_rest();
	check_rates();
	check_samples();
	check_blocked();
	check_ended();
	check_close();
	check_thread();
	check_many();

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

/* Starts a thread through the POSIX table, counting the Web Audio one. */
static int
counting_start(
	void *context,
	const char *name,
	size_t stack_size,
	void (*run)(void *argument),
	void *argument,
	void **thread)
{
	const struct browser_threads *posix;
	int differs;

	differs = strcmp(name, "browser-webaudio");
	if (!differs)
		webaudio_threads++;
	posix = browser_threads_posix();
	return posix->start(context, name, stack_size, run, argument, thread);
}

/* Reports the output's time. */
static uint64_t
output_now(
	const struct output *output)
{
	if (output->real)
		return wb_os_monotonic_ns();
	return clock_ns;
}

/* Lets the output take what the time passed allows of what it was given. */
static void
output_advance(
	struct output *output)
{
	uint64_t now;
	uint64_t passed;

	now = output_now(output);
	if (output->running && now > output->last_ns) {
		passed = (now - output->last_ns) * 48U / NS_PER_MS;
		output->consumed += passed;
		if (output->consumed > output->written)
			output->consumed = output->written;
		output->last_ns += passed * NS_PER_MS / 48U;
	}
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

	output = context;
	if (rate != 48000U || channels != 2U)
		return EINVAL;
	output->consumed = 0;
	output->written = 0;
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
	output->last_ns = output_now(output);
	output->starts++;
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
	output->stops++;
	return 0;
}

/* Takes every frame and records it. */
static size_t
output_write(
	void *context,
	void *stream,
	const int16_t *frames,
	size_t count)
{
	struct output *output;
	size_t room;
	size_t kept;

	(void)stream;
	output = context;
	output_advance(output);
	if (output->stuck)
		return 0;
	room = RECORD_FRAMES - output->count;
	kept = count;
	if (kept > room)
		kept = room;
	memcpy(output->record + output->count * 2U, frames, kept * 2U * sizeof(int16_t));
	output->count += kept;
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
	if (output->deaf)
		return 0;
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

/* The table of the test's output. */
static void
output_table(
	struct output *output,
	struct browser_audio *table)
{
	memset(table, 0, sizeof(*table));
	table->version = BROWSER_AUDIO_VERSION;
	table->context = output;
	table->open = output_open;
	table->close = output_close;
	table->start = output_start;
	table->stop = output_stop;
	table->write = output_write;
	table->heard = output_heard;
	table->consumed = output_consumed;
}

/* Makes an output, a mixer over it, a context and its live. */
static void
fixture_open(
	struct fixture *fixture,
	double rate,
	unsigned mixer_flags,
	unsigned live_flags)
{
	struct browser_audio table;
	int error;

	memset(fixture, 0, sizeof(*fixture));
	fixture->output.real = 0;
	if ((mixer_flags & WB_AUDIO_THREADED) != 0)
		fixture->output.real = 1;
	fixture->output.record = calloc(RECORD_FRAMES * 2U, sizeof(int16_t));
	output_table(&fixture->output, &table);
	error = wb_audio_mixer_create(&table, mixer_flags, &fixture->mixer);
	check(error == 0, "mixer");
	error = webaudio_context_create(rate, 2, &fixture->context);
	check(error == 0, "context");
	error = webaudio_live_open(fixture->context, fixture->mixer, live_flags, &fixture->live);
	check(error == 0, "live");
}

/* Closes a fixture whose live is not yet closed, or is NULL after being closed. */
static void
fixture_close(
	struct fixture *fixture)
{
	webaudio_live_close(fixture->live);
	wait_for_references(fixture->context);
	wb_audio_mixer_destroy(fixture->mixer);
	webaudio_context_release(fixture->context);
	free(fixture->output.record);
}

/* Reads the position and checks that heard never passes what was computed. */
static void
fixture_position(
	struct fixture *fixture)
{
	struct webaudio_live_position position;
	double computed;
	uint64_t frames;

	webaudio_live_position(fixture->live, &position);
	frames = webaudio_graph_frame(fixture->context->graph);
	computed = (double)frames / fixture->context->rate;
	if (position.heard + position.waiting > computed + 1.0e-9 || position.heard < fixture->heard - 1.0e-9 || position.waiting < 0.0) {
		printf("FAIL position heard %f waiting %f computed %f before %f\n", position.heard, position.waiting, computed, fixture->heard);
		failures++;
	}
	fixture->heard = position.heard;
	fixture->waiting = position.waiting;
	fixture->total = position.heard + position.waiting;
}

/* Moves the test's clock on, turning the live (unless asked not to) and then the mixer at each step. */
static void
fixture_run(
	struct fixture *fixture,
	unsigned milliseconds,
	int pump_live)
{
	unsigned passed;

	for (passed = 0; passed < milliseconds; passed += STEP_MS) {
		clock_ns += STEP_MS * NS_PER_MS;
		if (pump_live)
			webaudio_live_pump(fixture->live, clock_ns);
		(void)wb_audio_mixer_pump(fixture->mixer, clock_ns);
		fixture_position(fixture);
	}
}

/* A sine oscillator connected to the destination, started. */
static struct webaudio_node *
oscillator(
	struct webaudio_context *context,
	double frequency,
	double when)
{
	struct webaudio_node *node;
	struct webaudio_param *param;
	int error;

	error = webaudio_node_create(context->graph, &webaudio_kind_oscillator, &node);
	check(error == 0, "oscillator");
	param = webaudio_node_param(node, 0);
	error = webaudio_param_write(param, (float)frequency);
	check(error == 0, "frequency");
	error = webaudio_connect(node, 0, webaudio_graph_destination(context->graph), 0);
	check(error == 0, "connect");
	error = webaudio_source_start(node, when);
	check(error == 0, "start");
	return node;
}

/* A constant source connected to the destination, started. */
static struct webaudio_node *
constant(
	struct webaudio_context *context,
	float value)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_create(context->graph, &webaudio_kind_constant, &node);
	check(error == 0, "constant");
	error = webaudio_param_write(webaudio_node_param(node, 0), value);
	check(error == 0, "offset");
	error = webaudio_connect(node, 0, webaudio_graph_destination(context->graph), 0);
	check(error == 0, "connect");
	error = webaudio_source_start(node, 0.0);
	check(error == 0, "start");
	return node;
}

/* The first frame from a place on that is not silent, or the count. */
static size_t
first_sound(
	const struct output *output,
	size_t from)
{
	size_t frame;

	for (frame = from; frame < output->count; frame++) {
		if (output->record[frame * 2U] != 0 || output->record[frame * 2U + 1U] != 0)
			return frame;
	}
	return output->count;
}

/* Whether count frames from a sine's second sample on (its first is 0) are that sine at full scale, both channels. */
static int
matches_sine(
	const struct output *output,
	size_t first,
	size_t count,
	double frequency,
	double tolerance)
{
	double want;
	size_t n;

	if (first == 0 || first - 1U + count > output->count) {
		printf("  only %zu frames recorded from %zu\n", output->count, first);
		return 0;
	}
	for (n = 0; n < count; n++) {
		want = sin(2.0 * PI * frequency * (double)n / RATE) * 32767.0;
		if (fabs((double)output->record[(first - 1U + n) * 2U] - want) > tolerance ||
		    fabs((double)output->record[(first - 1U + n) * 2U + 1U] - want) > tolerance) {
			printf("  frame %zu: %d, wanted %f\n", n, output->record[(first - 1U + n) * 2U], want);
			return 0;
		}
	}
	return 1;
}

/*
 * The signal to noise ratio (dB) of samples that should be a sine of a
 * frequency: the sine of that frequency that fits them best is the signal,
 * the rest the noise.
 */
static double
snr(
	const float *samples,
	size_t count,
	double frequency,
	double rate)
{
	double ss;
	double cc;
	double sc;
	double s;
	double c;
	double ys;
	double yc;
	double determinant;
	double a;
	double b;
	double signal;
	double noise;
	double fit;
	size_t n;

	ss = 0.0;
	cc = 0.0;
	sc = 0.0;
	ys = 0.0;
	yc = 0.0;
	for (n = 0; n < count; n++) {
		s = sin(2.0 * PI * frequency * (double)n / rate);
		c = cos(2.0 * PI * frequency * (double)n / rate);
		ss += s * s;
		cc += c * c;
		sc += s * c;
		ys += (double)samples[n] * s;
		yc += (double)samples[n] * c;
	}
	determinant = ss * cc - sc * sc;
	a = (ys * cc - yc * sc) / determinant;
	b = (yc * ss - ys * sc) / determinant;
	signal = 0.0;
	noise = 0.0;
	for (n = 0; n < count; n++) {
		fit = a * sin(2.0 * PI * frequency * (double)n / rate) + b * cos(2.0 * PI * frequency * (double)n / rate);
		signal += fit * fit;
		noise += ((double)samples[n] - fit) * ((double)samples[n] - fit);
	}
	return 10.0 * log10(signal / (noise + 1.0e-30));
}

/* What the mixer has not taken of a source. */
static void
check_waiting(
	void)
{
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *source;
	int16_t frames[2000 * 2];
	size_t waiting;
	int error;

	memset(frames, 0, sizeof(frames));
	error = wb_audio_mixer_create(NULL, 0, &mixer);
	check(error == 0, "waiting: mixer");
	error = wb_audio_source_open(mixer, &source);
	check(error == 0, "waiting: source");
	check(wb_audio_source_waiting(source) == 0, "waiting: nothing written");
	(void)wb_audio_source_write(source, frames, 2000);
	check(wb_audio_source_waiting(source) == 2000, "waiting: written and held");
	wb_audio_source_play(source, 1);
	(void)wb_audio_mixer_pump(mixer, NS_PER_MS);
	waiting = wb_audio_source_waiting(source);
	check(waiting == 0, "waiting: the mixer took its lead");
	(void)wb_audio_source_write(source, frames, 100);
	check(wb_audio_source_waiting(source) == 100, "waiting: written after the take");
	wb_audio_source_flush(source);
	check(wb_audio_source_waiting(source) == 0, "waiting: emptied");
	wb_audio_source_close(source);
	wb_audio_mixer_destroy(mixer);
}

/* Whether a graph runs. */
static void
check_active(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *node;
	float left[WEBAUDIO_QUANTUM];
	float right[WEBAUDIO_QUANTUM];
	float *planes[2];
	int error;

	planes[0] = left;
	planes[1] = right;
	error = webaudio_graph_create(RATE, 2, &graph);
	check(error == 0, "active: graph");
	check(webaudio_graph_active(graph) == 0, "active: an empty graph");
	error = webaudio_node_create(graph, &webaudio_kind_constant, &node);
	check(error == 0, "active: node");
	check(webaudio_graph_active(graph) == 0, "active: a source not started");
	(void)webaudio_source_start(node, 0.0);
	check(webaudio_graph_active(graph) == 1, "active: a source started");
	(void)webaudio_source_stop(node, 0.001);
	webaudio_graph_render(graph, planes);
	check(webaudio_graph_active(graph) == 0, "active: a source ended");
	webaudio_node_release(node);
	webaudio_graph_destroy(graph);
}

/* The change of rate keeps a tone, at 60 dB or better. */
static void
check_resample(
	void)
{
	const double rates[3] = { 44100.0, 96000.0, 22050.0 };
	const double tones[2] = { 1000.0, 10000.0 };
	struct webaudio_resample *resample;
	float left[WEBAUDIO_QUANTUM];
	float right[WEBAUDIO_QUANTUM];
	float *output;
	float *kept;
	double rate;
	double tone;
	double ratio;
	double expected;
	size_t room;
	size_t given;
	size_t total;
	size_t made;
	size_t take;
	size_t r;
	size_t t;
	size_t n;
	char what[128];
	int error;

	for (r = 0; r < 3; r++) {
		for (t = 0; t < 2; t++) {
			rate = rates[r];
			tone = tones[t];
			error = webaudio_resample_create(rate, RATE, &resample);
			check(error == 0, "resample: made");
			room = webaudio_resample_room(resample, WEBAUDIO_QUANTUM);
			output = calloc(room * 2U, sizeof(float));
			kept = calloc(100000, sizeof(float));
			given = 0;
			total = 0;
			while (total < 50000) {
				for (n = 0; n < WEBAUDIO_QUANTUM; n++) {
					left[n] = (float)(0.5 * sin(2.0 * PI * tone * (double)(given + n) / rate));
					right[n] = -left[n];
				}
				made = webaudio_resample_take(resample, left, right, WEBAUDIO_QUANTUM, output);
				if (made > room) {
					check(0, "resample: more than the room");
					break;
				}
				for (take = 0; take < made && total < 100000; take++) {
					kept[total] = output[take * 2U];
					if (fabs((double)output[take * 2U + 1U] + (double)output[take * 2U]) > 1.0e-6)
						check(0, "resample: the channels keep apart");
					total++;
				}
				given += WEBAUDIO_QUANTUM;
			}
			ratio = snr(kept + 1000, 48000, tone, RATE);
			expected = (double)given * RATE / rate;
			snprintf(what, sizeof(what), "resample: %.0f Hz at %.0f: %.1f dB, %zu of about %.0f frames", tone, rate, ratio, total, expected);
			check(ratio >= 60.0 && (double)total <= expected && (double)total > expected - 200.0 - 2.0 * rate / RATE * 32.0, what);
			webaudio_resample_destroy(resample);
			free(output);
			free(kept);
		}
	}

	/* Rates it cannot change between, and a reset. */
	error = webaudio_resample_create(0.0, RATE, &resample);
	check(error == EINVAL, "resample: a rate of 0 is refused");
	error = webaudio_resample_create(RATE * 100.0, RATE, &resample);
	check(error == EINVAL, "resample: too far down is refused");
}

/* Opens that are refused. */
static void
check_refused(
	void)
{
	struct wb_audio_mixer *mixer;
	struct webaudio_context *context;
	struct webaudio_context *mono;
	struct webaudio_live *live;
	int error;

	error = wb_audio_mixer_create(NULL, 0, &mixer);
	check(error == 0, "refused: mixer");
	error = webaudio_context_create(RATE, 2, &context);
	check(error == 0, "refused: context");
	error = webaudio_context_create(RATE, 1, &mono);
	check(error == 0, "refused: mono context");
	error = webaudio_live_open(context, mixer, 8U, &live);
	check(error == EINVAL && live == NULL, "refused: an unknown flag");
	error = webaudio_live_open(NULL, mixer, 0, &live);
	check(error == EINVAL, "refused: no context");
	error = webaudio_live_open(mono, mixer, 0, &live);
	check(error == EINVAL, "refused: a destination of one channel");
	check(mono->references == 1 && context->references == 1, "refused: nothing kept");
	webaudio_live_close(NULL);
	webaudio_context_release(context);
	webaudio_context_release(mono);
	wb_audio_mixer_destroy(mixer);
}

/* A tone comes out whole, held until run. */
static void
check_play(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;
	size_t first;
	int ok;

	fixture_open(&fixture, RATE, 0, 0);
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_pump(fixture.live, clock_ns);
	check(webaudio_graph_frame(fixture.context->graph) == 0 && !webaudio_live_sounding(fixture.live), "play: held until run");
	webaudio_live_run(fixture.live, 1);
	check(webaudio_live_sounding(fixture.live), "play: sounds once run");
	fixture_run(&fixture, 1200, 1);
	first = first_sound(&fixture.output, 0);
	ok = matches_sine(&fixture.output, first, 48000, 440.0, 100.0);
	check(ok, "play: a second of 440 Hz without a gap");
	check(fixture.total > 1.15 && fixture.total < 1.35 && fixture.waiting > 0.01 && fixture.waiting < 0.2, "play: the time goes on and little waits");
	webaudio_live_run(fixture.live, 0);
	check(!webaudio_live_sounding(fixture.live), "play: held does not sound");
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* The mean waiting over twenty turns. */
static double
mean_waiting(
	struct fixture *fixture)
{
	double sum;
	unsigned n;

	sum = 0.0;
	for (n = 0; n < 20; n++) {
		fixture_run(fixture, STEP_MS, 1);
		sum += fixture->waiting;
	}
	return sum / 20.0;
}

/* A source found empty makes the live keep more ahead, up to 80 ms. */
static void
check_target(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;
	double steady;
	double once;
	double twice;
	double thrice;

	fixture_open(&fixture, RATE, 0, 0);
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 500, 1);
	steady = mean_waiting(&fixture);
	fixture_run(&fixture, 300, 0);
	fixture_run(&fixture, 500, 1);
	once = mean_waiting(&fixture);
	fixture_run(&fixture, 300, 0);
	fixture_run(&fixture, 500, 1);
	twice = mean_waiting(&fixture);
	fixture_run(&fixture, 300, 0);
	fixture_run(&fixture, 500, 1);
	thrice = mean_waiting(&fixture);
	printf("  waiting %.4f %.4f %.4f %.4f s\n", steady, once, twice, thrice);
	check(once - steady > 0.012 && once - steady < 0.028, "target: a gap raises it from 20 to 40 ms");
	check(twice - once > 0.032 && twice - once < 0.048, "target: another from 40 to 80 ms");
	check(thrice - twice > -0.008 && thrice - twice < 0.008, "target: 80 ms is the most");
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* A held live keeps its time still and goes on where it was. */
static void
check_hold(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;
	double held;
	size_t count;
	size_t last;
	size_t n;
	int silent;

	fixture_open(&fixture, RATE, 0, 0);
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 500, 1);
	webaudio_live_run(fixture.live, 0);
	fixture_run(&fixture, STEP_MS, 1);
	held = fixture.total;
	fixture_run(&fixture, 500, 1);
	check(fabs(fixture.total - held) < 1.0e-9, "hold: the time stands still");
	count = fixture.output.count;
	silent = 1;
	last = count;
	if (last > 4800)
		last = 4800;
	for (n = count - last; n < count; n++) {
		if (fixture.output.record[n * 2U] != 0)
			silent = 0;
	}
	check(silent, "hold: nothing sounds");
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 500, 1);
	printf("  held %.4f went on to %.4f\n", held, fixture.total);
	/* The mixer's lead was taken back at the hold and sounds again, so up to 60 ms of it is not computed anew. */
	check(fixture.total - held > 0.43 && fixture.total - held < 0.52, "hold: the time goes on again");
	check(first_sound(&fixture.output, count) < fixture.output.count, "hold: it sounds again");
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* With nothing running for a second, the source is held and the time goes on by the clock. */
static void
check_rest(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;
	double began;
	size_t count;
	size_t first;
	int ok;

	fixture_open(&fixture, RATE, 0, 0);
	webaudio_live_run(fixture.live, 1);
	began = 0.0;
	fixture_run(&fixture, 500, 1);
	check(fixture.waiting > 0.01, "rest: writes silence for the first second");
	fixture_run(&fixture, 3000, 1);
	printf("  resting time %.4f\n", fixture.total - began);
	check(fixture.total - began > 3.3 && fixture.total - began < 3.6 && fixture.waiting < 1.0e-9, "rest: the time goes on by the clock");
	check(fixture.output.running == 0 && fixture.output.stops >= 1, "rest: the output stopped");
	check(!webaudio_live_sounding(fixture.live), "rest: nothing sounds");

	/* A source started is written from the next quantum, with nothing lost. */
	count = fixture.output.count;
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 300, 1);
	first = first_sound(&fixture.output, count);
	ok = matches_sine(&fixture.output, first, 4800, 440.0, 100.0);
	check(ok, "rest: the started tone comes out from its first sample");
	check(fixture.total > began + 3.7 && fixture.total < began + 4.1, "rest: the time goes on after it");
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* Contexts at other rates come out as the tone they hold, at 60 dB or better. */
static void
check_rates(
	void)
{
	const double rates[3] = { 22050.0, 44100.0, 96000.0 };
	struct fixture fixture;
	struct webaudio_node *node;
	float *samples;
	double ratio;
	size_t first;
	size_t n;
	size_t r;
	char what[128];

	for (r = 0; r < 3; r++) {
		fixture_open(&fixture, rates[r], 0, 0);
		node = oscillator(fixture.context, 1000.0, 0.0);
		webaudio_live_run(fixture.live, 1);
		fixture_run(&fixture, 1000, 1);
		first = first_sound(&fixture.output, 0);
		samples = calloc(24000, sizeof(float));
		for (n = 0; n < 24000 && first + 2000 + n < fixture.output.count; n++)
			samples[n] = (float)fixture.output.record[(first + 2000 + n) * 2U] / 32767.0f;
		ratio = snr(samples, n, 1000.0, RATE);
		snprintf(what, sizeof(what), "rates: a context at %.0f: %.1f dB, time %.3f", rates[r], ratio, fixture.total);
		check(n == 24000 && ratio >= 60.0 && fixture.total > 0.95 && fixture.total < 1.15, what);
		free(samples);
		webaudio_node_release(node);
		fixture_close(&fixture);
	}
}

/* Plays a constant graph for a while and reports the sample heard at its middle. */
static int
heard_sample(
	struct fixture *fixture)
{
	size_t first;

	webaudio_live_run(fixture->live, 1);
	fixture_run(fixture, 200, 1);
	first = first_sound(&fixture->output, 0);
	if (first + 1000 >= fixture->output.count)
		return 0;
	return fixture->output.record[(first + 1000) * 2U];
}

/* Floats become samples: cut at 1 and -1, the nearest whole, a NaN silent. */
static void
check_samples(
	void)
{
	const float values[4] = { 2.0f, -2.0f, 0.5f, -0.25f };
	const int wanted[4] = { 32767, -32767, 16384, -8192 };
	struct fixture fixture;
	struct webaudio_node *nodes[4];
	struct webaudio_node *gains[2];
	int sample;
	unsigned n;
	char what[128];
	int error;

	for (n = 0; n < 4; n++) {
		fixture_open(&fixture, RATE, 0, 0);
		nodes[0] = constant(fixture.context, values[n]);
		sample = heard_sample(&fixture);
		snprintf(what, sizeof(what), "samples: %g is %d (%d)", (double)values[n], wanted[n], sample);
		check(sample == wanted[n], what);
		webaudio_node_release(nodes[0]);
		fixture_close(&fixture);
	}

	/* Two infinities of opposite sign add to a NaN, which is silent. */
	fixture_open(&fixture, RATE, 0, 0);
	for (n = 0; n < 2; n++) {
		error = webaudio_node_create(fixture.context->graph, &webaudio_kind_constant, &nodes[n]);
		check(error == 0, "samples: nan source");
		error = webaudio_node_create(fixture.context->graph, &webaudio_kind_gain, &gains[n]);
		check(error == 0, "samples: nan gain");
		error = webaudio_param_write(webaudio_node_param(nodes[n], 0), n == 0 ? FLT_MAX : -FLT_MAX);
		check(error == 0, "samples: nan offset");
		error = webaudio_param_write(webaudio_node_param(gains[n], 0), FLT_MAX);
		check(error == 0, "samples: nan factor");
		(void)webaudio_connect(nodes[n], 0, gains[n], 0);
		(void)webaudio_connect(gains[n], 0, webaudio_graph_destination(fixture.context->graph), 0);
		(void)webaudio_source_start(nodes[n], 0.0);
	}
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 200, 1);
	check(first_sound(&fixture.output, 0) == fixture.output.count && fixture.output.count > 4800, "samples: a NaN is silent");
	for (n = 0; n < 2; n++) {
		webaudio_node_release(nodes[n]);
		webaudio_node_release(gains[n]);
	}
	fixture_close(&fixture);
}

/*
 * A device that reports nothing heard fills the source's ring, and one that
 * takes nothing stops the mixer's taking: the time stands still and nothing
 * is lost once it goes on.
 */
static void
check_blocked(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;
	double full;
	size_t frames;
	size_t gaps;
	int follows;

	fixture_open(&fixture, RATE, 0, 0);
	fixture.output.deaf = 1;
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_run(fixture.live, 1);
	/*
	 * The ring is full after about 0.45 s.  The mixer stops the output's stream
	 * 1 s after it took the last frame, so the device hears again before that.
	 */
	fixture_run(&fixture, 700, 1);
	full = (double)webaudio_graph_frame(fixture.context->graph) / RATE;
	fixture_run(&fixture, 300, 1);
	printf("  a deaf device: computed %.4f, then %.4f\n", full, (double)webaudio_graph_frame(fixture.context->graph) / RATE);
	check(full > 0.45 && full < 0.55 && (double)webaudio_graph_frame(fixture.context->graph) / RATE == full, "blocked: a full ring stops the computing");
	fixture.output.deaf = 0;
	fixture_run(&fixture, 500, 1);
	check((double)webaudio_graph_frame(fixture.context->graph) / RATE > full + 0.3, "blocked: it goes on once heard");
	follows = follows_sine(&fixture.output, 440.0, &frames, &gaps);
	check(follows && frames > 40000, "blocked: nothing computed was lost");
	webaudio_node_release(node);
	fixture_close(&fixture);

	fixture_open(&fixture, RATE, 0, 0);
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 500, 1);
	fixture.output.stuck = 1;
	fixture_run(&fixture, 200, 1);
	full = (double)webaudio_graph_frame(fixture.context->graph) / RATE;
	fixture_run(&fixture, 500, 1);
	check((double)webaudio_graph_frame(fixture.context->graph) / RATE == full, "blocked: a device that takes nothing stops the computing");
	fixture.output.stuck = 0;
	fixture_run(&fixture, 500, 1);
	check((double)webaudio_graph_frame(fixture.context->graph) / RATE > full + 0.3, "blocked: it goes on once taken");
	follows = follows_sine(&fixture.output, 440.0, &frames, &gaps);
	check(follows && frames > 40000, "blocked: nothing computed was lost after that");
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* An ended source is told of, and a closing context holds. */
static void
check_ended(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;
	uint32_t news;
	double closed;
	int error;

	fixture_open(&fixture, RATE, 0, 0);
	node = oscillator(fixture.context, 440.0, 0.0);
	error = webaudio_source_stop(node, 0.1);
	check(error == 0, "ended: stop");
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 400, 1);
	news = webaudio_context_take(fixture.context);
	check((news & WEBAUDIO_NEWS_ENDED) != 0, "ended: the news is told");
	check(webaudio_graph_ended(fixture.context->graph) == node, "ended: the source is given");
	webaudio_context_close(fixture.context);
	fixture_run(&fixture, STEP_MS, 1);
	closed = fixture.total;
	fixture_run(&fixture, 300, 1);
	check(fabs(fixture.total - closed) < 1.0e-9 && !webaudio_live_sounding(fixture.live), "ended: a closing context holds");
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* Close takes a live apart and lets the context go. */
static void
check_close(
	void)
{
	struct fixture fixture;
	struct webaudio_node *node;

	fixture_open(&fixture, RATE, 0, 0);
	check(fixture.context->references == 2, "close: the live keeps the context");
	node = oscillator(fixture.context, 440.0, 0.0);
	webaudio_live_run(fixture.live, 1);
	fixture_run(&fixture, 100, 1);
	webaudio_live_close(fixture.live);
	fixture.live = NULL;
	check(fixture.context->references == 1, "close: a live without a thread lets go at once");
	(void)wb_audio_mixer_pump(fixture.mixer, clock_ns);
	webaudio_node_release(node);
	fixture_close(&fixture);
}

/* Waits (5 seconds at most) until only the test holds a context. */
static void
wait_for_references(
	struct webaudio_context *context)
{
	int references;
	unsigned n;

	for (n = 0; n < 5000; n++) {
		references = portable_atomic_load(&context->references, PORTABLE_ACQUIRE);
		if (references == 1)
			return;
		sleep_ms(1);
	}
	check(0, "a context is let go");
}

/* Sleeps. */
static void
sleep_ms(
	unsigned milliseconds)
{
	struct timespec time;

	time.tv_sec = (time_t)(milliseconds / 1000U);
	time.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	nanosleep(&time, NULL);
}

/*
 * Walks what an output recorded, past the leading silence, as a sine: each
 * frame is the next one of the sine, or silence put in by a gap.  Reports
 * the frames of the sine and of the gaps, and whether nothing else was there.
 */
static int
follows_sine(
	const struct output *output,
	double frequency,
	size_t *frames,
	size_t *gaps)
{
	size_t n;
	size_t first;
	size_t k;
	double want;

	*frames = 0;
	*gaps = 0;
	first = first_sound(output, 0);
	if (first == 0 || first == output->count)
		return 0;
	k = 0;
	for (n = first - 1U; n < output->count; n++) {
		want = sin(2.0 * PI * frequency * (double)k / RATE) * 32767.0;
		if (fabs((double)output->record[n * 2U] - want) <= 100.0) {
			k++;
		} else if (output->record[n * 2U] == 0) {
			(*gaps)++;
		} else {
			printf("  frame %zu (%zu of the sine): %d, wanted %f\n", n, k, output->record[n * 2U], want);
			return 0;
		}
	}
	*frames = k;
	return 1;
}

/* The engine's thread plays two contexts for five seconds into a mixer of its own. */
static void
check_thread(
	void)
{
	struct output output;
	struct browser_audio table;
	struct wb_audio_mixer *mixer;
	struct webaudio_context *sounding;
	struct webaudio_context *idle;
	struct webaudio_live *first_live;
	struct webaudio_live *second_live;
	struct webaudio_live_position position;
	struct webaudio_live_position idle_position;
	struct webaudio_node *node;
	uint64_t began;
	uint64_t ended;
	double elapsed;
	size_t frames;
	size_t gaps;
	int follows;
	int error;

	memset(&output, 0, sizeof(output));
	output.real = 1;
	output.record = calloc(RECORD_FRAMES * 2U, sizeof(int16_t));
	output_table(&output, &table);
	error = wb_audio_mixer_create(&table, WB_AUDIO_THREADED, &mixer);
	check(error == 0, "thread: mixer");
	error = webaudio_context_create(RATE, 2, &sounding);
	check(error == 0, "thread: context");
	error = webaudio_context_create(RATE, 2, &idle);
	check(error == 0, "thread: idle context");
	node = oscillator(sounding, 440.0, 0.0);
	error = webaudio_live_open(sounding, mixer, WEBAUDIO_LIVE_THREADED, &first_live);
	check(error == 0, "thread: live");
	error = webaudio_live_open(idle, mixer, WEBAUDIO_LIVE_THREADED, &second_live);
	check(error == 0, "thread: second live");
	began = wb_os_monotonic_ns();
	webaudio_live_run(first_live, 1);
	webaudio_live_run(second_live, 1);
	sleep_ms(5000);
	webaudio_live_position(first_live, &position);
	webaudio_live_position(second_live, &idle_position);
	ended = wb_os_monotonic_ns();
	elapsed = (double)(ended - began) / 1.0e9;
	printf("  after %.3f s: heard %.3f waiting %.3f, idle heard %.3f\n", elapsed, position.heard, position.waiting, idle_position.heard);
	check(position.heard + position.waiting > elapsed - 0.3 && position.heard + position.waiting < elapsed + 0.3, "thread: five seconds of sound took about five seconds");
	check(idle_position.heard > elapsed - 0.3 && idle_position.heard < elapsed + 0.1, "thread: the idle context's time goes by the clock");
	check(webaudio_live_sounding(first_live) && !webaudio_live_sounding(second_live), "thread: one sounds, one does not");
	check(webaudio_threads == 1, "thread: one thread named browser-webaudio");
	webaudio_live_close(first_live);
	webaudio_live_close(second_live);
	wait_for_references(sounding);
	wait_for_references(idle);
	wb_audio_mixer_destroy(mixer);
	follows = follows_sine(&output, 440.0, &frames, &gaps);
	printf("  recorded %zu frames of the sine, %zu frames of gaps\n", frames, gaps);
	check(follows && frames > 4U * 48000U && gaps < 24000, "thread: the tone came out in order with few gaps");
	webaudio_node_release(node);
	webaudio_context_release(sounding);
	webaudio_context_release(idle);
	free(output.record);
}

/* Lives are opened and closed a thousand times while the thread works. */
static void
check_many(
	void)
{
	struct wb_audio_mixer *mixer;
	struct webaudio_context **contexts;
	struct webaudio_live *live;
	struct webaudio_node *node;
	unsigned n;
	int error;
	int ok;

	error = wb_audio_mixer_create(NULL, WB_AUDIO_THREADED, &mixer);
	check(error == 0, "many: mixer");
	contexts = calloc(MANY, sizeof(*contexts));
	ok = 1;
	for (n = 0; n < MANY; n++) {
		error = webaudio_context_create(RATE, 2, &contexts[n]);
		if (error != 0)
			ok = 0;
		error = webaudio_live_open(contexts[n], mixer, WEBAUDIO_LIVE_THREADED, &live);
		if (error != 0) {
			ok = 0;
			continue;
		}
		if (n % 2U == 0) {
			error = webaudio_node_create(contexts[n]->graph, &webaudio_kind_constant, &node);
			if (error == 0) {
				(void)webaudio_connect(node, 0, webaudio_graph_destination(contexts[n]->graph), 0);
				(void)webaudio_source_start(node, 0.0);
				webaudio_node_release(node);
			}
		}
		webaudio_live_run(live, 1);
		if (n % 3U == 0)
			webaudio_live_run(live, 1);
		if (n % 7U == 0)
			sleep_ms(1);
		if (n % 5U == 0)
			webaudio_live_run(live, 0);
		webaudio_live_close(live);
	}
	check(ok, "many: a thousand opened and closed");
	for (n = 0; n < MANY; n++) {
		wait_for_references(contexts[n]);
		webaudio_context_release(contexts[n]);
	}
	wb_audio_mixer_destroy(mixer);
	free(contexts);
	check(webaudio_threads == 1, "many: still one thread");
}
