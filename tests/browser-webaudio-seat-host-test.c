/*
 * Checks the handing of a context's computing to another thread: a threaded
 * live (webaudio/live.c) and an offline rendering (webaudio/offline.c) taken
 * over and given back, and the seat of an audio worklet (webaudio/seat.c)
 * that does both, linked alone with the graph, the engine's mixer and the
 * engine's threads over POSIX.  With the argument "races", another thread
 * takes over and gives back while the engine computes, and the calls that
 * end a context are made in random orders.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/context.h"
#include "webaudio/graph.h"
#include "webaudio/live.h"
#include "webaudio/node.h"
#include "webaudio/offline.h"
#include "webaudio/param.h"
#include "webaudio/seat.h"
#include "webaudio/source.h"
#include "webaudio/worklet.h"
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

/* The rate every context of the test runs at, the mixer's. */
#define RATE		48000.0

/* Half a turn of a circle. */
#define PI		3.14159265358979323846

/* Nanoseconds in a millisecond. */
#define NS_PER_MS	1000000ULL

/* The frames the output records at most. */
#define RECORD_FRAMES	(48000U * 30U)

/* The frames of the offline renderings compared with a reference. */
#define SHORT_FRAMES	(WEBAUDIO_QUANTUM * 400U)

/* The frames of a rendering long enough to be left in the middle of: two minutes. */
#define LONG_FRAMES	(48000U * 120U)

/* The longest wait for anything, in milliseconds, before the check fails. */
#define WAIT_MS		20000U

/* The handovers of the offline races and the rounds of the ending races. */
#define OFFLINE_RACES	100U
#define ENDING_RACES	500U

/*
 * The test's output: a device that hears what it is given at the system
 * clock's pace while started, and records every frame written.  Only the
 * mixer's thread calls it; the record is read after the mixer is gone.
 */
struct output {
	int running;
	uint64_t last_ns;
	uint64_t consumed;		/* since the stream was opened */
	uint64_t written;		/* since the stream was opened */
	int16_t *record;		/* interleaved */
	size_t count;			/* frames recorded */
};

/* What a wake is: a flag and a condition, which is all a wake may touch. */
struct waker {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	int flag;
	int count;			/* the wakes there were */
};

/*
 * The runner of worklet nodes: it counts its calls and remembers their
 * thread, holds a call while its gate is closed, and writes 0.25 everywhere.
 */
struct recorder {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	int closed;			/* the gate */
	int inside;			/* calls in run */
	int runs;
	int afters;
	int gones;
	uint32_t gone_tag;
	pthread_t expected;		/* the only thread that may run it, when watched */
	int watched;
	int strangers;			/* runs on another thread */
};

/* One context playing a tone into a mixer, and its threaded live. */
struct player {
	struct output output;
	struct wb_audio_mixer *mixer;
	struct webaudio_context *context;
	struct webaudio_node *tone;
	struct webaudio_live *live;
};

/* One offline context and its buffer: a tone through a ramped gain, and maybe a worklet node of 0.25. */
struct offline_case {
	struct webaudio_context *context;
	struct webaudio_buffer *buffer;
	struct webaudio_node *tone;
	struct webaudio_node *gain;
	struct webaudio_node *worklet;	/* or NULL */
};

/* What the taking thread of the live races is given. */
struct live_race {
	struct webaudio_seat *seat;
	unsigned milliseconds;
	unsigned handovers;
};

/* What the taking thread of the offline races is given. */
struct offline_race {
	struct webaudio_seat *seat;
	struct webaudio_context *context;
	unsigned handovers;
	uint32_t random;
};

/* The checks that failed. */
static int failures;

/* The threads started with the name of the engine's offline thread. */
static int offline_starts;

/* The table of threads the engine is given: the POSIX one, counting the starts. */
static struct browser_threads counting;

static void check(int ok, const char *what);
static int counting_start(void *context, const char *name, size_t stack_size, void (*run)(void *argument), void *argument, void **thread);
static void output_advance(struct output *output);
static int output_open(void *context, unsigned rate, unsigned channels, void **stream);
static void output_close(void *context, void *stream);
static int output_start(void *context, void *stream);
static int output_stop(void *context, void *stream);
static size_t output_write(void *context, void *stream, const int16_t *frames, size_t count);
static uint64_t output_heard(void *context, void *stream, int64_t *time_ns);
static uint64_t output_consumed(void *context, void *stream);
static void output_table(struct output *output, struct browser_audio *table);
static size_t first_sound(const struct output *output, size_t from);
static int follows_sine(const struct output *output, double frequency, size_t *frames, size_t *gaps);
static void sleep_ms(unsigned milliseconds);
static void waker_init(struct waker *waker);
static void waker_destroy(struct waker *waker);
static void waker_wake(void *owner);
static int waker_count(struct waker *waker);
static void waker_wait(struct waker *waker, uint64_t until_ns);
static void recorder_init(struct recorder *recorder);
static void recorder_destroy(struct recorder *recorder);
static void recorder_table(struct recorder *recorder, struct webaudio_runner *runner);
static int recorder_run(void *owner, const struct webaudio_worklet_call *call);
static void recorder_after(void *owner);
static void recorder_gone(void *owner, uint32_t tag);
static void recorder_gate(struct recorder *recorder, int closed);
static int recorder_wait_inside(struct recorder *recorder, int count);
static int recorder_runs(struct recorder *recorder);
static struct webaudio_node *worklet_add(struct webaudio_graph *graph, uint32_t tag, int connected);
static void player_open(struct player *player, int sounding, int running);
static void player_close(struct player *player);
static uint64_t player_frame(const struct player *player);
static void references_wait(struct webaudio_context *context, int wanted);
static void offline_open(struct offline_case *made, uint32_t length, int with_worklet);
static void offline_close(struct offline_case *made);
static void offline_reference(struct offline_case *made, int with_worklet);
static int offline_same(const struct offline_case *left, const struct offline_case *right);
static uint32_t news_wait(struct webaudio_context *context, uint32_t wanted);
static void turns_for(struct webaudio_seat *seat, struct waker *waker, unsigned milliseconds);
static void live_turns_for(struct webaudio_live *live, struct waker *waker, unsigned milliseconds, uint32_t *last);
static int offline_turns(struct webaudio_context *context, struct waker *waker);
static uint32_t random_next(uint32_t *state);
static void check_live_continuity(void);
static void check_live_engine_stops(void);
static void check_live_turning(void);
static void check_live_turns(void);
static void check_live_run_wakes(void);
static void check_live_close(void);
static void check_live_hold(void);
static void check_offline_before_start(void);
static void check_offline_queued(void);
static void check_offline_computing(void);
static void check_offline_stopped(void);
static void check_offline_waiting(void);
static void check_offline_turn(void);
static void check_offline_give(void);
static void check_offline_closing(void);
static void check_offline_refused(void);
static void check_seat_end(void);
static void check_seat_live_after(void);
static void check_seat_left(void);
static void check_seat_release(void);
static void check_seat_absent(void);
static void check_seat_offline(void);
static void check_seat_offline_leave(void);
static void *live_race_run(void *argument);
static void race_live(void);
static void *offline_race_run(void *argument);
static void race_offline(void);
static void race_ending(void);

/*
 * Runs every check, or the races.
 */
int
main(
	int count,
	char **arguments)
{
	const struct browser_threads *posix;
	int error;
	int races;

	/* The engine takes the program's threads, counting the offline ones it starts. */
	posix = browser_threads_posix();
	counting = *posix;
	counting.start = counting_start;
	error = browser_threads_set(&counting);
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	races = 0;
	if (count > 1)
		races = !strcmp(arguments[1], "races");

	/* The races alone, or everything else. */
	if (races) {
		race_live();
		race_offline();
		race_ending();
	} else {
		check_live_continuity();
		check_live_engine_stops();
		check_live_turning();
		check_live_turns();
		check_live_run_wakes();
		check_live_close();
		check_live_hold();
		check_offline_before_start();
		check_offline_queued();
		check_offline_computing();
		check_offline_stopped();
		check_offline_waiting();
		check_offline_turn();
		check_offline_give();
		check_offline_closing();
		check_offline_refused();
		check_seat_end();
		check_seat_live_after();
		check_seat_left();
		check_seat_release();
		check_seat_absent();
		check_seat_offline();
		check_seat_offline_leave();
	}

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
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* Starts a thread through the POSIX table, counting the offline ones. */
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

	differs = strcmp(name, "browser-webaudio-offline");
	if (!differs)
		(void)portable_atomic_add_fetch(&offline_starts, 1, PORTABLE_RELAXED);
	posix = browser_threads_posix();
	return posix->start(context, name, stack_size, run, argument, thread);
}

/* Lets the output take what the time passed allows of what it was given. */
static void
output_advance(
	struct output *output)
{
	uint64_t now;
	uint64_t passed;

	now = wb_os_monotonic_ns();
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
	output->last_ns = wb_os_monotonic_ns();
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

/*
 * Walks what an output recorded, past the leading silence, as a sine: each
 * frame is the next one of the sine, or silence put in by a gap.  Reports the
 * frames of the sine and of the gaps, and whether nothing else was there: a
 * frame computed twice or left out would put the sine out of phase.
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

/* Makes a wake. */
static void
waker_init(
	struct waker *waker)
{
	memset(waker, 0, sizeof(*waker));
	pthread_mutex_init(&waker->mutex, NULL);
	pthread_cond_init(&waker->cond, NULL);
}

/* Ends a wake. */
static void
waker_destroy(
	struct waker *waker)
{
	pthread_cond_destroy(&waker->cond);
	pthread_mutex_destroy(&waker->mutex);
}

/* The wake: a flag and a condition. */
static void
waker_wake(
	void *owner)
{
	struct waker *waker;

	waker = owner;
	pthread_mutex_lock(&waker->mutex);
	waker->flag = 1;
	waker->count++;
	pthread_cond_broadcast(&waker->cond);
	pthread_mutex_unlock(&waker->mutex);
}

/* The wakes there were. */
static int
waker_count(
	struct waker *waker)
{
	int count;

	pthread_mutex_lock(&waker->mutex);
	count = waker->count;
	pthread_mutex_unlock(&waker->mutex);
	return count;
}

/* Sleeps until a wake or a monotonic time, one second at the most, and takes the wake. */
static void
waker_wait(
	struct waker *waker,
	uint64_t until_ns)
{
	struct timespec time;
	uint64_t now;
	uint64_t wait;

	now = wb_os_monotonic_ns();
	wait = 0;
	if (until_ns > now)
		wait = until_ns - now;
	if (wait > 1000U * NS_PER_MS)
		wait = 1000U * NS_PER_MS;
	clock_gettime(CLOCK_REALTIME, &time);
	time.tv_sec += (time_t)(wait / 1000000000ULL);
	time.tv_nsec += (long)(wait % 1000000000ULL);
	if (time.tv_nsec >= 1000000000L) {
		time.tv_sec++;
		time.tv_nsec -= 1000000000L;
	}

	pthread_mutex_lock(&waker->mutex);
	while (!waker->flag) {
		if (pthread_cond_timedwait(&waker->cond, &waker->mutex, &time) != 0)
			break;
	}
	waker->flag = 0;
	pthread_mutex_unlock(&waker->mutex);
}

/* Makes a runner that records, its gate open. */
static void
recorder_init(
	struct recorder *recorder)
{
	memset(recorder, 0, sizeof(*recorder));
	pthread_mutex_init(&recorder->mutex, NULL);
	pthread_cond_init(&recorder->cond, NULL);
}

/* Ends a runner. */
static void
recorder_destroy(
	struct recorder *recorder)
{
	pthread_cond_destroy(&recorder->cond);
	pthread_mutex_destroy(&recorder->mutex);
}

/* The calls of a recording runner. */
static void
recorder_table(
	struct recorder *recorder,
	struct webaudio_runner *runner)
{
	runner->run = recorder_run;
	runner->after = recorder_after;
	runner->gone = recorder_gone;
	runner->owner = recorder;
}

/* Waits while the gate is closed, then writes 0.25 to every output. */
static int
recorder_run(
	void *owner,
	const struct webaudio_worklet_call *call)
{
	struct recorder *recorder;
	pthread_t self;
	uint32_t output;
	size_t sample;

	recorder = owner;
	self = pthread_self();
	pthread_mutex_lock(&recorder->mutex);
	recorder->runs++;
	if (recorder->watched && !pthread_equal(self, recorder->expected))
		recorder->strangers++;
	recorder->inside++;
	pthread_cond_broadcast(&recorder->cond);
	while (recorder->closed)
		pthread_cond_wait(&recorder->cond, &recorder->mutex);
	recorder->inside--;
	pthread_mutex_unlock(&recorder->mutex);

	for (output = 0; output < call->output_count; output++) {
		for (sample = 0; sample < (size_t)call->outputs[output].channels * WEBAUDIO_QUANTUM; sample++)
			call->outputs[output].samples[sample] = 0.25f;
	}
	return 1;
}

/* Counts the ends of quanta. */
static void
recorder_after(
	void *owner)
{
	struct recorder *recorder;

	recorder = owner;
	pthread_mutex_lock(&recorder->mutex);
	recorder->afters++;
	pthread_mutex_unlock(&recorder->mutex);
}

/* Counts the nodes gone. */
static void
recorder_gone(
	void *owner,
	uint32_t tag)
{
	struct recorder *recorder;

	recorder = owner;
	pthread_mutex_lock(&recorder->mutex);
	recorder->gones++;
	recorder->gone_tag = tag;
	pthread_mutex_unlock(&recorder->mutex);
}

/* Closes or opens the gate. */
static void
recorder_gate(
	struct recorder *recorder,
	int closed)
{
	pthread_mutex_lock(&recorder->mutex);
	recorder->closed = closed;
	pthread_cond_broadcast(&recorder->cond);
	pthread_mutex_unlock(&recorder->mutex);
}

/* Waits (WAIT_MS at most) until that many calls are in run. */
static int
recorder_wait_inside(
	struct recorder *recorder,
	int count)
{
	unsigned n;
	int inside;

	for (n = 0; n < WAIT_MS; n++) {
		pthread_mutex_lock(&recorder->mutex);
		inside = recorder->inside;
		pthread_mutex_unlock(&recorder->mutex);
		if (inside >= count)
			return 1;
		sleep_ms(1);
	}
	return 0;
}

/* The calls of run there were. */
static int
recorder_runs(
	struct recorder *recorder)
{
	int runs;

	pthread_mutex_lock(&recorder->mutex);
	runs = recorder->runs;
	pthread_mutex_unlock(&recorder->mutex);
	return runs;
}

/* A worklet node of one output and no input, started and connected when asked; its processor is not made. */
static struct webaudio_node *
worklet_add(
	struct webaudio_graph *graph,
	uint32_t tag,
	int connected)
{
	struct webaudio_worklet_setting setting;
	struct webaudio_node *node;
	int error;

	memset(&setting, 0, sizeof(setting));
	setting.outputs = 1;
	setting.tag = tag;
	error = webaudio_node_make(graph, &webaudio_kind_worklet, 0, 1, &setting, &node);
	if (error != 0) {
		printf("FAIL worklet node %d\n", error);
		exit(1);
	}
	if (connected) {
		error = webaudio_connect(node, 0, webaudio_graph_destination(graph), 0);
		if (error != 0)
			check(0, "worklet connect");
		webaudio_worklet_start(node);
	}
	return node;
}

/* A context playing a 440 Hz sine (or nothing) into a threaded mixer through a threaded live, running or held. */
static void
player_open(
	struct player *player,
	int sounding,
	int running)
{
	struct browser_audio table;
	struct webaudio_param *param;
	int error;

	memset(player, 0, sizeof(*player));
	player->output.record = calloc(RECORD_FRAMES * 2U, sizeof(int16_t));
	output_table(&player->output, &table);
	error = wb_audio_mixer_create(&table, WB_AUDIO_THREADED, &player->mixer);
	if (error == 0)
		error = webaudio_context_create(RATE, 2, &player->context);
	if (error != 0 || player->output.record == NULL) {
		printf("FAIL player %d\n", error);
		exit(1);
	}
	if (sounding) {
		error = webaudio_node_create(player->context->graph, &webaudio_kind_oscillator, &player->tone);
		check(error == 0, "player: oscillator");
		param = webaudio_node_param(player->tone, 0);
		(void)webaudio_param_write(param, 440.0f);
		(void)webaudio_connect(player->tone, 0, webaudio_graph_destination(player->context->graph), 0);
		(void)webaudio_source_start(player->tone, 0.0);
	}
	error = webaudio_live_open(player->context, player->mixer, WEBAUDIO_LIVE_THREADED, &player->live);
	if (error != 0) {
		printf("FAIL live %d\n", error);
		exit(1);
	}
	webaudio_live_run(player->live, running);
}

/* Closes a player's live (NULL once closed), waits for every hold but the test's and frees the rest. */
static void
player_close(
	struct player *player)
{
	if (player->live != NULL)
		webaudio_live_close(player->live);
	references_wait(player->context, 1);
	wb_audio_mixer_destroy(player->mixer);
	if (player->tone != NULL)
		webaudio_node_release(player->tone);
	webaudio_context_release(player->context);
	free(player->output.record);
}

/* The frames a player's context has computed. */
static uint64_t
player_frame(
	const struct player *player)
{
	return webaudio_graph_frame(player->context->graph);
}

/* Waits (WAIT_MS at most) until a context has that many holders. */
static void
references_wait(
	struct webaudio_context *context,
	int wanted)
{
	unsigned n;
	int references;

	for (n = 0; n < WAIT_MS; n++) {
		references = portable_atomic_load(&context->references, PORTABLE_ACQUIRE);
		if (references == wanted)
			return;
		sleep_ms(1);
	}
	printf("  %d holders, wanted %d\n", references, wanted);
	check(0, "a context's holders");
}

/* A tone of 330 Hz through a gain ramping from 0 to 1 over 0.5 s, and a worklet node of 0.25 when asked. */
static void
offline_open(
	struct offline_case *made,
	uint32_t length,
	int with_worklet)
{
	struct webaudio_param *param;
	int error;

	memset(made, 0, sizeof(*made));
	error = webaudio_context_create(RATE, 2, &made->context);
	if (error == 0)
		error = webaudio_node_create(made->context->graph, &webaudio_kind_oscillator, &made->tone);
	if (error == 0)
		error = webaudio_node_create(made->context->graph, &webaudio_kind_gain, &made->gain);
	if (error == 0)
		error = webaudio_buffer_create(RATE, 2, length, &made->buffer);
	if (error != 0) {
		printf("FAIL offline %d\n", error);
		exit(1);
	}
	param = webaudio_node_param(made->tone, 0);
	(void)webaudio_param_write(param, 330.0f);
	param = webaudio_node_param(made->gain, 0);
	(void)webaudio_param_write(param, 0.0f);
	error = webaudio_param_set(param, 0.0f, 0.0);
	if (error == 0)
		error = webaudio_param_linear(param, 1.0f, 0.5);
	check(error == 0, "offline: ramp");
	(void)webaudio_connect(made->tone, 0, made->gain, 0);
	(void)webaudio_connect(made->gain, 0, webaudio_graph_destination(made->context->graph), 0);
	(void)webaudio_source_start(made->tone, 0.0);
	if (with_worklet)
		made->worklet = worklet_add(made->context->graph, 1, 1);
}

/* Lets an offline case go once nothing else holds its context. */
static void
offline_close(
	struct offline_case *made)
{
	references_wait(made->context, 1);
	webaudio_node_release(made->tone);
	webaudio_node_release(made->gain);
	if (made->worklet != NULL)
		webaudio_node_release(made->worklet);
	webaudio_context_release(made->context);
	webaudio_buffer_release(made->buffer);
}

/* Computes a case's twin on an engine thread, with its worklet run there: what a computing taken over must give. */
static void
offline_reference(
	struct offline_case *made,
	int with_worklet)
{
	static struct recorder recorder;
	static int ready;
	struct webaudio_runner runner;
	int error;

	offline_open(made, SHORT_FRAMES, with_worklet);
	if (!ready) {
		recorder_init(&recorder);
		ready = 1;
	}
	if (with_worklet) {
		recorder_table(&recorder, &runner);
		webaudio_graph_set_runner(made->context->graph, &runner);
		webaudio_worklet_made(made->context->graph, 1);
	}
	error = webaudio_offline_start(made->context, made->buffer);
	check(error == 0, "reference: start");
	(void)news_wait(made->context, WEBAUDIO_NEWS_COMPLETE);
	references_wait(made->context, 1);
}

/* Whether two cases' buffers hold the same bits. */
static int
offline_same(
	const struct offline_case *left,
	const struct offline_case *right)
{
	uint32_t channel;
	int differs;

	for (channel = 0; channel < left->buffer->channels; channel++) {
		differs = memcmp(left->buffer->samples[channel], right->buffer->samples[channel], (size_t)left->buffer->length * sizeof(float));
		if (differs)
			return 0;
	}
	return 1;
}

/* Waits (WAIT_MS at most) for news of a context and takes it. */
static uint32_t
news_wait(
	struct webaudio_context *context,
	uint32_t wanted)
{
	uint32_t news;
	uint32_t all;
	unsigned n;

	all = 0;
	for (n = 0; n < WAIT_MS; n++) {
		news = webaudio_context_take(context);
		all |= news;
		if ((all & wanted) == wanted)
			return all;
		sleep_ms(1);
	}
	check(0, "news in time");
	return all;
}

/* Turns a seat's live for a while, as the worklet's thread would. */
static void
turns_for(
	struct webaudio_seat *seat,
	struct waker *waker,
	unsigned milliseconds)
{
	uint64_t end;
	uint64_t now;
	uint64_t next;

	end = wb_os_monotonic_ns() + (uint64_t)milliseconds * NS_PER_MS;
	for (;;) {
		now = wb_os_monotonic_ns();
		if (now >= end)
			return;
		next = webaudio_seat_turn(seat, now, now + 8U * NS_PER_MS);
		if (next == WEBAUDIO_SEAT_OVER)
			return;
		if (next > end)
			next = end;
		waker_wait(waker, next);
	}
}

/* Turns a live taken for a while, and reports what its last turn said. */
static void
live_turns_for(
	struct webaudio_live *live,
	struct waker *waker,
	unsigned milliseconds,
	uint32_t *last)
{
	uint64_t end;
	uint64_t now;
	uint64_t next;
	uint32_t wait;

	end = wb_os_monotonic_ns() + (uint64_t)milliseconds * NS_PER_MS;
	wait = WEBAUDIO_LIVE_NEVER;
	for (;;) {
		now = wb_os_monotonic_ns();
		if (now >= end)
			break;
		wait = webaudio_live_turn(live, now);
		if (wait == WEBAUDIO_LIVE_OVER)
			break;
		next = end;
		if (wait != WEBAUDIO_LIVE_NEVER && now + wait * NS_PER_MS < end)
			next = now + wait * NS_PER_MS;
		waker_wait(waker, next);
	}
	if (last != NULL)
		*last = wait;
}

/* Turns an offline context taken until there is nothing left to compute; 1 when it completed in time. */
static int
offline_turns(
	struct webaudio_context *context,
	struct waker *waker)
{
	uint64_t end;
	uint64_t now;
	uint32_t news;
	int more;

	end = wb_os_monotonic_ns() + (uint64_t)WAIT_MS * NS_PER_MS;
	for (;;) {
		now = wb_os_monotonic_ns();
		more = webaudio_offline_turn(context, now + 8U * NS_PER_MS);
		news = webaudio_context_pending(context);
		if (news & WEBAUDIO_NEWS_COMPLETE)
			return 1;
		if (now >= end)
			return 0;
		if (!more)
			waker_wait(waker, now + 10U * NS_PER_MS);
	}
}

/* A small generator, the same every run. */
static uint32_t
random_next(
	uint32_t *state)
{
	*state = *state * 1103515245U + 12345U;
	return (*state >> 16) & 0x7fffU;
}

/* A sounding live taken over by a seat and given back loses no frame and computes none twice. */
static void
check_live_continuity(
	void)
{
	struct player player;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct waker waker;
	size_t frames;
	size_t gaps;
	int follows;
	int error;

	player_open(&player, 1, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	sleep_ms(300);

	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "1: seat");
	webaudio_seat_set_live(seat, player.live);
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "1: sits, the live handed over before (12)");
	turns_for(seat, &waker, 1000);
	webaudio_seat_leave(seat);
	sleep_ms(500);
	webaudio_seat_release(seat);
	webaudio_live_close(player.live);
	player.live = NULL;
	references_wait(player.context, 1);
	wb_audio_mixer_destroy(player.mixer);

	follows = follows_sine(&player.output, 440.0, &frames, &gaps);
	printf("  %zu frames of the sine, %zu of gaps\n", frames, gaps);
	check(follows && frames > 48000U && gaps < 4800U, "1: taken and given back, no frame lost and none twice");

	webaudio_node_release(player.tone);
	webaudio_context_release(player.context);
	free(player.output.record);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A live taken is computed by the engine's thread no more; given back, it is. */
static void
check_live_engine_stops(
	void)
{
	struct player player;
	struct waker waker;
	uint64_t first;
	uint64_t second;
	int error;

	player_open(&player, 1, 1);
	waker_init(&waker);
	sleep_ms(100);
	error = webaudio_live_take(player.live, waker_wake, &waker);
	check(error == 0, "1: take");
	error = webaudio_live_take(player.live, waker_wake, &waker);
	check(error == EBUSY, "1: one taker at a time");
	sleep_ms(100);
	first = player_frame(&player);
	sleep_ms(300);
	second = player_frame(&player);
	check(first == second, "1: the engine's thread computes a live taken no more");

	webaudio_live_give(player.live);
	sleep_ms(300);
	second = player_frame(&player);
	check(second > first, "5: given back without a close, the engine's thread goes on");
	player_close(&player);
	waker_destroy(&waker);
}

/* A turn of a live taken computes nothing while the engine's thread is still turning it. */
static void
check_live_turning(
	void)
{
	struct player player;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_node *node;
	struct waker waker;
	uint64_t before;
	uint64_t after;
	uint32_t wait;
	uint32_t last;
	int inside;
	int error;

	player_open(&player, 0, 0);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	recorder_gate(&recorder, 1);
	webaudio_graph_set_runner(player.context->graph, &runner);
	node = worklet_add(player.context->graph, 1, 1);
	webaudio_worklet_made(player.context->graph, 1);
	webaudio_live_run(player.live, 1);

	inside = recorder_wait_inside(&recorder, 1);
	check(inside, "1: the engine's thread is in a turn");
	error = webaudio_live_take(player.live, waker_wake, &waker);
	check(error == 0, "1: taken in the engine's turn");
	before = player_frame(&player);
	wait = webaudio_live_turn(player.live, wb_os_monotonic_ns());
	after = player_frame(&player);
	check(wait == 1 && before == after, "1: while the engine's turn goes on, a turn computes nothing and says 1 ms");

	recorder_gate(&recorder, 0);
	live_turns_for(player.live, &waker, 500, &last);
	after = player_frame(&player);
	check(after > before && last != WEBAUDIO_LIVE_OVER, "1: then the taker's turns compute");

	webaudio_live_give(player.live);
	webaudio_graph_set_runner(player.context->graph, NULL);
	webaudio_node_release(node);
	player_close(&player);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* The turns of a live taken do the engine's thread's work: the waits, a rest and the news. */
static void
check_live_turns(
	void)
{
	struct player player;
	struct waker waker;
	uint32_t wait;
	uint32_t news;
	int error;

	player_open(&player, 1, 0);
	waker_init(&waker);
	error = webaudio_source_stop(player.tone, 0.2);
	check(error == 0, "2: stop");
	error = webaudio_live_take(player.live, waker_wake, &waker);
	check(error == 0, "2: take");
	wait = webaudio_live_turn(player.live, wb_os_monotonic_ns());
	check(wait == WEBAUDIO_LIVE_NEVER, "2: a held live wants no turn");

	webaudio_live_run(player.live, 1);
	wait = webaudio_live_turn(player.live, wb_os_monotonic_ns());
	check(wait >= 1U && wait <= 10U, "2: a sounding live wants a turn soon");
	live_turns_for(player.live, &waker, 500, NULL);
	news = webaudio_context_take(player.context);
	check((news & WEBAUDIO_NEWS_ENDED) != 0, "2: the news of an ended source is told");

	live_turns_for(player.live, &waker, 1500, &wait);
	check(wait == 50U, "2: with nothing running it rests");
	webaudio_live_give(player.live);
	player_close(&player);
	waker_destroy(&waker);
}

/* A live taken, asked to run or hold, wakes its taker; the engine's thread is not stirred. */
static void
check_live_run_wakes(
	void)
{
	struct player player;
	struct waker waker;
	uint64_t first;
	uint64_t second;
	int before;
	int error;

	player_open(&player, 1, 0);
	waker_init(&waker);
	error = webaudio_live_take(player.live, waker_wake, &waker);
	check(error == 0, "3: take");
	sleep_ms(100);
	first = player_frame(&player);
	before = waker_count(&waker);
	webaudio_live_run(player.live, 1);
	check(waker_count(&waker) == before + 1, "3: run wakes the taker");
	sleep_ms(200);
	second = player_frame(&player);
	check(first == second, "3: run does not stir the engine's thread");
	webaudio_live_give(player.live);
	player_close(&player);
	waker_destroy(&waker);
}

/* A live taken and closed: a wake, OVER, and the engine's thread takes it apart once given back. */
static void
check_live_close(
	void)
{
	struct player player;
	struct waker waker;
	uint32_t wait;
	int before;
	int references;
	int error;

	player_open(&player, 1, 1);
	waker_init(&waker);
	error = webaudio_live_take(player.live, waker_wake, &waker);
	check(error == 0, "4: take");
	before = waker_count(&waker);
	webaudio_live_close(player.live);
	check(waker_count(&waker) == before + 1, "4: close wakes the taker");
	sleep_ms(100);
	references = portable_atomic_load(&player.context->references, PORTABLE_ACQUIRE);
	check(references == 2, "4: a live taken is not taken apart");
	wait = webaudio_live_turn(player.live, wb_os_monotonic_ns());
	check(wait == WEBAUDIO_LIVE_OVER, "4: its turn says OVER");
	webaudio_live_give(player.live);
	player.live = NULL;
	references_wait(player.context, 1);
	check(1, "4: given back, the engine's thread takes it apart");
	player_close(&player);
	waker_destroy(&waker);
}

/* A held live stays after its close, silent and computed no more, until the last drop; the thread sleeps. */
static void
check_live_hold(
	void)
{
	struct player player;
	struct timespec began;
	struct timespec ended;
	struct wb_audio_mixer *mixer;
	struct webaudio_context *context;
	struct webaudio_live *live;
	uint64_t first;
	uint64_t second;
	double spent;
	int references;
	int error;

	player_open(&player, 1, 1);
	error = webaudio_live_keep(player.live);
	check(error == 0, "live: keep");
	sleep_ms(100);
	webaudio_live_close(player.live);
	sleep_ms(100);
	references = portable_atomic_load(&player.context->references, PORTABLE_ACQUIRE);
	check(references == 2, "live: a held live stays after its close");
	first = player_frame(&player);
	sleep_ms(200);
	second = player_frame(&player);
	check(first == second, "live: a closed one that is held is computed no more");
	webaudio_live_drop(player.live);
	player.live = NULL;
	references_wait(player.context, 1);
	check(1, "live: the last drop takes it apart");
	player_close(&player);

	/* With an unthreaded mixer nothing but the engine's lives' thread could run during the sleep. */
	error = wb_audio_mixer_create(NULL, 0, &mixer);
	check(error == 0, "live: idle mixer");
	error = webaudio_context_create(RATE, 2, &context);
	check(error == 0, "live: idle context");
	error = webaudio_live_open(context, mixer, WEBAUDIO_LIVE_THREADED, &live);
	check(error == 0, "live: idle live");
	(void)webaudio_live_keep(live);
	webaudio_live_run(live, 1);
	sleep_ms(100);
	webaudio_live_close(live);
	sleep_ms(100);
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &began);
	sleep_ms(500);
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ended);
	spent = (double)(ended.tv_sec - began.tv_sec) + (double)(ended.tv_nsec - began.tv_nsec) / 1.0e9;
	printf("  %.4f s of CPU in 0.5 s\n", spent);
	check(spent < 0.1, "live: a held closed live does not keep the engine's thread busy");
	webaudio_live_drop(live);
	references_wait(context, 1);
	webaudio_context_release(context);
	wb_audio_mixer_destroy(mixer);
}

/* A context taken before its start makes no thread and wakes the taker, which computes it. */
static void
check_offline_before_start(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct waker waker;
	int starts;
	int done;
	int busy;
	int error;

	offline_reference(&reference, 0);
	offline_open(&made, SHORT_FRAMES, 0);
	waker_init(&waker);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "6: take before the start");
	starts = portable_atomic_load(&offline_starts, PORTABLE_ACQUIRE);
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "6: start");
	busy = webaudio_offline_busy(made.context);
	check(busy, "6: busy while it waits for its taker");
	sleep_ms(50);
	check(portable_atomic_load(&offline_starts, PORTABLE_ACQUIRE) == starts && waker_count(&waker) == 1, "6: the start makes no thread and wakes the taker");
	done = offline_turns(made.context, &waker);
	check(done && offline_same(&made, &reference), "6: the taker computes the same bits");
	webaudio_offline_give(made.context);
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
}

/* A rendering waiting in the queue is taken out of it and computed by the taker while the threads are busy. */
static void
check_offline_queued(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct offline_case busy[2];
	struct recorder recorder;
	struct webaudio_runner runner;
	struct waker waker;
	int inside;
	int done;
	int index;
	int error;

	offline_reference(&reference, 0);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	recorder_gate(&recorder, 1);
	waker_init(&waker);
	for (index = 0; index < 2; index++) {
		offline_open(&busy[index], SHORT_FRAMES, 1);
		webaudio_graph_set_runner(busy[index].context->graph, &runner);
		webaudio_worklet_made(busy[index].context->graph, 1);
		error = webaudio_offline_start(busy[index].context, busy[index].buffer);
		check(error == 0, "7: busy start");
	}
	inside = recorder_wait_inside(&recorder, 2);
	check(inside, "7: both threads compute");

	offline_open(&made, SHORT_FRAMES, 0);
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "7: queued start");
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0 && waker_count(&waker) == 1, "7: taken out of the queue, the taker woken");
	done = offline_turns(made.context, &waker);
	check(done && offline_same(&made, &reference), "7: a queued one is computed by the taker, the same bits");
	webaudio_offline_give(made.context);

	recorder_gate(&recorder, 0);
	for (index = 0; index < 2; index++) {
		(void)news_wait(busy[index].context, WEBAUDIO_NEWS_COMPLETE);
		offline_close(&busy[index]);
	}
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A rendering on a thread is let go at its next quantum, and the taker computes the rest. */
static void
check_offline_computing(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct waker waker;
	uint64_t frame;
	int inside;
	int more;
	int done;
	int error;

	offline_reference(&reference, 1);
	offline_open(&made, SHORT_FRAMES, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	recorder_gate(&recorder, 1);
	waker_init(&waker);
	webaudio_graph_set_runner(made.context->graph, &runner);
	webaudio_worklet_made(made.context->graph, 1);
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "7: start");
	inside = recorder_wait_inside(&recorder, 1);
	check(inside, "7: a thread computes");
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "7: taken while computing");
	more = webaudio_offline_turn(made.context, wb_os_monotonic_ns() + 8U * NS_PER_MS);
	check(more == 0, "7: nothing to compute until the thread lets go");
	recorder_gate(&recorder, 0);
	waker_wait(&waker, wb_os_monotonic_ns() + (uint64_t)WAIT_MS * NS_PER_MS);
	frame = webaudio_graph_frame(made.context->graph);
	check(waker_count(&waker) == 1 && frame == WEBAUDIO_QUANTUM, "7: the thread lets go at the next quantum and wakes");
	done = offline_turns(made.context, &waker);
	check(done && offline_same(&made, &reference), "7: the taker computes the rest, the same bits");
	webaudio_offline_give(made.context);
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A stopped rendering is taken, resumed to its taker, and computed the same. */
static void
check_offline_stopped(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct waker waker;
	int starts;
	int done;
	int more;
	int error;

	offline_reference(&reference, 0);
	offline_open(&made, SHORT_FRAMES, 0);
	waker_init(&waker);
	error = webaudio_offline_suspend(made.context, WEBAUDIO_QUANTUM * 100U);
	check(error == 0, "7: suspend");
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "7: start");
	(void)news_wait(made.context, WEBAUDIO_NEWS_SUSPENDED);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "7: taken at a stop");
	more = webaudio_offline_turn(made.context, wb_os_monotonic_ns() + NS_PER_MS);
	check(more == 0 && waker_count(&waker) == 0, "8: stopped, nothing to compute");
	starts = portable_atomic_load(&offline_starts, PORTABLE_ACQUIRE);
	error = webaudio_offline_resume(made.context);
	check(error == 0 && waker_count(&waker) == 1, "7: resume wakes the taker");
	check(portable_atomic_load(&offline_starts, PORTABLE_ACQUIRE) == starts, "7: resume makes no thread");
	done = offline_turns(made.context, &waker);
	check(done && offline_same(&made, &reference), "7: from a stop, the same bits");
	webaudio_offline_give(made.context);
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
}

/* A rendering waiting for a processor is taken, answered to its taker, and computed the same. */
static void
check_offline_waiting(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct waker waker;
	int done;
	int error;

	offline_reference(&reference, 1);
	offline_open(&made, SHORT_FRAMES, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	webaudio_graph_set_runner(made.context->graph, &runner);
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "7: start");
	sleep_ms(50);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0 && waker_count(&waker) == 0, "7: taken while it waits for a script");
	webaudio_worklet_made(made.context->graph, 1);
	webaudio_offline_answered(made.context);
	check(waker_count(&waker) == 1, "7: the answer wakes the taker");
	done = offline_turns(made.context, &waker);
	check(done && offline_same(&made, &reference) && recorder_runs(&recorder) == (int)(SHORT_FRAMES / WEBAUDIO_QUANTUM), "7: from a wait, the same bits");
	webaudio_offline_give(made.context);
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A turn computes until its time: 1 with more to compute, 0 with nothing to do. */
static void
check_offline_turn(
	void)
{
	struct offline_case made;
	struct waker waker;
	uint64_t frame;
	uint64_t now;
	int more;
	int done;
	int error;

	offline_open(&made, LONG_FRAMES, 0);
	waker_init(&waker);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "8: take");
	more = webaudio_offline_turn(made.context, wb_os_monotonic_ns() + NS_PER_MS);
	check(more == 0, "8: not started, nothing to compute");
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "8: start");
	more = webaudio_offline_turn(made.context, 0);
	check(more == 1 && webaudio_graph_frame(made.context->graph) == 0, "8: a time of 0 computes nothing");
	more = webaudio_offline_turn(made.context, 1);
	check(more == 1 && webaudio_graph_frame(made.context->graph) == 0, "8: a time passed computes nothing");
	now = wb_os_monotonic_ns();
	more = webaudio_offline_turn(made.context, now + 2U * NS_PER_MS);
	frame = webaudio_graph_frame(made.context->graph);
	check(more == 1 && frame > 0 && frame < LONG_FRAMES, "8: a short turn computes some and more is left");
	done = offline_turns(made.context, &waker);
	check(done, "8: computed to the end");
	more = webaudio_offline_turn(made.context, wb_os_monotonic_ns() + NS_PER_MS);
	check(more == 0, "8: over, nothing to compute");
	webaudio_offline_give(made.context);
	offline_close(&made);
	waker_destroy(&waker);
}

/* Given back with more to compute, the engine's threads finish it. */
static void
check_offline_give(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct waker waker;
	uint32_t news;
	int error;

	offline_reference(&reference, 0);
	offline_open(&made, SHORT_FRAMES, 0);
	waker_init(&waker);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "9: take");
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "9: start");
	webaudio_offline_give(made.context);
	news = news_wait(made.context, WEBAUDIO_NEWS_COMPLETE);
	check((news & WEBAUDIO_NEWS_COMPLETE) != 0, "9: given back, a thread finishes it");
	references_wait(made.context, 1);
	check(offline_same(&made, &reference), "9: the same bits");
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
}

/* A context closed while it is taken ends at the taker's turn, with no COMPLETE. */
static void
check_offline_closing(
	void)
{
	struct offline_case made;
	struct waker waker;
	uint32_t news;
	int more;
	int busy;
	int error;

	offline_open(&made, LONG_FRAMES, 0);
	waker_init(&waker);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "10: take");
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "10: start");
	(void)webaudio_offline_turn(made.context, wb_os_monotonic_ns() + NS_PER_MS);
	webaudio_context_close(made.context);
	more = webaudio_offline_turn(made.context, wb_os_monotonic_ns() + NS_PER_MS);
	news = webaudio_context_take(made.context);
	busy = webaudio_offline_busy(made.context);
	check(more == 0 && (news & WEBAUDIO_NEWS_COMPLETE) == 0 && !busy, "10: closed, it ends at the taker's turn with no news of the end");
	webaudio_offline_give(made.context);
	offline_close(&made);
	waker_destroy(&waker);
}

/* A second taker is refused, and giving back one not taken does nothing. */
static void
check_offline_refused(
	void)
{
	struct offline_case made;
	struct waker waker;
	int error;

	offline_open(&made, SHORT_FRAMES, 0);
	waker_init(&waker);
	webaudio_offline_give(made.context);
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == 0, "offline: take");
	error = webaudio_offline_take(made.context, waker_wake, &waker);
	check(error == EBUSY, "offline: one taker at a time");
	webaudio_offline_give(made.context);
	offline_close(&made);
	waker_destroy(&waker);
}

/* The page's end wakes a sitter, whose turn says OVER; with nobody sitting nothing happens. */
static void
check_seat_end(
	void)
{
	struct player player;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct waker waker;
	uint64_t next;
	uint64_t now;
	int before;
	int error;

	player_open(&player, 1, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "11: seat");
	check(webaudio_seat_context(seat) == player.context, "11: the seat's context");
	webaudio_seat_end(seat);
	check(waker_count(&waker) == 0, "11: with nobody sitting, end wakes nobody");
	webaudio_seat_release(seat);

	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "11: another seat");
	webaudio_seat_set_live(seat, player.live);
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "11: sit");
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == EBUSY, "11: one sitter at a time");
	before = waker_count(&waker);
	webaudio_seat_end(seat);
	check(waker_count(&waker) == before + 1, "11: end wakes the sitter");
	now = wb_os_monotonic_ns();
	next = webaudio_seat_turn(seat, now, now);
	check(next == WEBAUDIO_SEAT_OVER, "11: its turn says OVER");
	webaudio_seat_leave(seat);
	webaudio_seat_release(seat);
	player_close(&player);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A live handed over after the sitter sat is taken over too. */
static void
check_seat_live_after(
	void)
{
	struct player player;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct waker waker;
	uint64_t first;
	uint64_t second;
	int before;
	int error;

	player_open(&player, 1, 0);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "12: seat");
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "12: sit with no live");
	before = waker_count(&waker);
	webaudio_seat_set_live(seat, player.live);
	check(waker_count(&waker) == before + 1, "12: a live handed to a sitter wakes it");
	sleep_ms(100);
	first = player_frame(&player);
	webaudio_live_run(player.live, 1);
	sleep_ms(200);
	second = player_frame(&player);
	check(first == second, "12: the engine's thread computes it no more");
	turns_for(seat, &waker, 300);
	second = player_frame(&player);
	check(second > first, "12: the sitter's turns compute it");
	webaudio_seat_end(seat);
	webaudio_seat_leave(seat);
	webaudio_seat_release(seat);
	player_close(&player);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A live handed over after the sitter got up is left to the engine's thread. */
static void
check_seat_left(
	void)
{
	struct player player;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct waker waker;
	uint64_t first;
	uint64_t second;
	int error;

	player_open(&player, 1, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "13: seat");
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "13: sit");
	webaudio_seat_leave(seat);
	webaudio_seat_leave(seat);
	webaudio_seat_set_live(seat, player.live);
	first = player_frame(&player);
	sleep_ms(300);
	second = player_frame(&player);
	check(second > first, "13: after the sitter got up, a live stays with the engine's thread");
	webaudio_seat_release(seat);
	player_close(&player);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* The last release frees the context and the seat, whichever side releases last, the live closed before. */
static void
check_seat_release(
	void)
{
	struct player player;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct webaudio_seat *held;
	struct waker waker;
	int page_first;
	int references;
	int error;

	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	for (page_first = 0; page_first < 2; page_first++) {
		player_open(&player, 1, 1);
		error = webaudio_seat_open(player.context, 0, &seat);
		check(error == 0, "14: seat");
		held = webaudio_seat_keep(seat);
		webaudio_seat_set_live(seat, player.live);
		webaudio_live_close(player.live);
		player.live = NULL;
		sleep_ms(100);
		references = portable_atomic_load(&player.context->references, PORTABLE_ACQUIRE);
		check(references == 3, "14: a live closed by the page stays with the seat");

		error = webaudio_seat_sit(held, &runner, waker_wake, &waker);
		check(error == 0, "14: sits after the page closed the live");
		turns_for(held, &waker, 100);
		if (page_first) {
			webaudio_seat_end(seat);
			webaudio_seat_release(seat);
			webaudio_seat_leave(held);
			webaudio_seat_release(held);
		} else {
			webaudio_seat_leave(held);
			webaudio_seat_release(held);
			webaudio_seat_end(seat);
			webaudio_seat_release(seat);
		}
		references_wait(player.context, 1);
		check(1, "14: the last release lets the context go");
		player_close(&player);
	}
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/*
 * While nobody turns the seat, a quantum the engine's thread computes leaves
 * the worklet out: no run, no end of a quantum, no node gone and no wait let
 * go.  The runs that follow are all on the sitter's thread.
 */
static void
check_seat_absent(
	void)
{
	struct player player;
	struct recorder gate;
	struct recorder recorder;
	struct webaudio_runner gated;
	struct webaudio_runner runner;
	struct webaudio_node *playing;
	struct webaudio_node *unmade;
	struct webaudio_seat *seat;
	struct waker waker;
	int inside;
	int blocked;
	int error;

	player_open(&player, 0, 0);
	recorder_init(&gate);
	recorder_table(&gate, &gated);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	recorder.expected = pthread_self();
	recorder.watched = 1;
	waker_init(&waker);

	/* The engine's thread stands in a quantum of another runner while the seat is sat on. */
	recorder_gate(&gate, 1);
	webaudio_graph_set_runner(player.context->graph, &gated);
	playing = worklet_add(player.context->graph, 1, 1);
	webaudio_worklet_made(player.context->graph, 1);
	webaudio_live_run(player.live, 1);
	inside = recorder_wait_inside(&gate, 1);
	check(inside, "seat: the engine's thread computes");
	unmade = worklet_add(player.context->graph, 2, 0);
	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "seat: seat");
	webaudio_seat_set_live(seat, player.live);
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "seat: sit");
	recorder_gate(&gate, 0);
	sleep_ms(100);

	check(player_frame(&player) > WEBAUDIO_QUANTUM, "seat: the engine's turn computed on");
	check(recorder_runs(&recorder) == 0 && recorder.afters == 0 && recorder.gones == 0, "seat: the engine's quanta run no worklet of the sitter's");
	blocked = webaudio_graph_blocked(player.context->graph);
	check(blocked, "seat: a processor not made is still waited for");
	webaudio_node_release(unmade);
	check(recorder.gones == 1 && recorder.gone_tag == 2, "seat: a node gone is told on any thread");
	turns_for(seat, &waker, 300);
	check(recorder.runs > 0 && recorder.afters > 0 && recorder.strangers == 0, "seat: the sitter's turns run it on its thread");

	webaudio_seat_end(seat);
	webaudio_seat_leave(seat);
	webaudio_seat_release(seat);
	webaudio_node_release(playing);
	player_close(&player);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
	recorder_destroy(&gate);
}

/* An offline seat takes the rendering, runs its worklet on the sitter's thread, and gives it back. */
static void
check_seat_offline(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct waker waker;
	uint64_t now;
	uint64_t next;
	uint32_t news;
	int error;

	offline_reference(&reference, 1);
	offline_open(&made, SHORT_FRAMES, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	recorder.expected = pthread_self();
	recorder.watched = 1;
	waker_init(&waker);
	error = webaudio_seat_open(made.context, 1, &seat);
	check(error == 0, "seat offline: seat");
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "seat offline: sit");
	webaudio_worklet_made(made.context->graph, 1);
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0 && waker_count(&waker) == 1, "seat offline: the start wakes the sitter");

	now = wb_os_monotonic_ns();
	next = webaudio_seat_turn(seat, now, 0);
	check(next == now && webaudio_graph_frame(made.context->graph) == 0, "seat offline: no time, nothing computed, a turn wanted now");
	for (;;) {
		now = wb_os_monotonic_ns();
		next = webaudio_seat_turn(seat, now, now + 8U * NS_PER_MS);
		news = webaudio_context_pending(made.context);
		if (news & WEBAUDIO_NEWS_COMPLETE)
			break;
		if (next != now)
			break;
	}
	check((news & WEBAUDIO_NEWS_COMPLETE) != 0 && next == UINT64_MAX, "seat offline: computed to the end, then no turn wanted");
	check(recorder.strangers == 0 && offline_same(&made, &reference), "seat offline: run on the sitter's thread, the same bits");
	webaudio_seat_leave(seat);
	webaudio_seat_release(seat);
	offline_close(&made);
	offline_close(&reference);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* A sitter getting up lets go the waits for its processors, and the engine's threads finish the rendering. */
static void
check_seat_offline_leave(
	void)
{
	struct offline_case made;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct webaudio_seat *seat;
	struct waker waker;
	uint64_t now;
	uint32_t news;
	int blocked;
	int error;

	offline_open(&made, SHORT_FRAMES, 1);
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	error = webaudio_seat_open(made.context, 1, &seat);
	check(error == 0, "seat leave: seat");
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	check(error == 0, "seat leave: sit");
	error = webaudio_offline_start(made.context, made.buffer);
	check(error == 0, "seat leave: start");
	now = wb_os_monotonic_ns();
	(void)webaudio_seat_turn(seat, now, now + NS_PER_MS);
	blocked = webaudio_graph_blocked(made.context->graph);
	check(blocked && webaudio_graph_frame(made.context->graph) == 0, "seat leave: it waits for the processor");
	webaudio_seat_leave(seat);
	news = news_wait(made.context, WEBAUDIO_NEWS_COMPLETE);
	check((news & WEBAUDIO_NEWS_COMPLETE) != 0 && recorder_runs(&recorder) == 0, "seat leave: the engine's threads finish it");
	webaudio_seat_release(seat);
	offline_close(&made);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
}

/* Sits and gets up again and again, turning for 1 to 50 ms and away for 1 to 50 ms. */
static void *
live_race_run(
	void *argument)
{
	struct live_race *race;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct waker waker;
	uint64_t end;
	uint32_t random;
	int error;

	race = argument;
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	random = 1;
	end = wb_os_monotonic_ns() + (uint64_t)race->milliseconds * NS_PER_MS;
	while (wb_os_monotonic_ns() < end) {
		error = webaudio_seat_sit(race->seat, &runner, waker_wake, &waker);
		if (error != 0) {
			check(0, "race live: sit");
			break;
		}
		turns_for(race->seat, &waker, 1U + random_next(&random) % 50U);
		webaudio_seat_leave(race->seat);
		race->handovers++;
		sleep_ms(1U + random_next(&random) % 50U);
	}
	waker_destroy(&waker);
	recorder_destroy(&recorder);
	return NULL;
}

/* A live taken and given back again and again loses no frame and computes none twice. */
static void
race_live(
	void)
{
	struct player player;
	struct live_race race;
	struct webaudio_seat *seat;
	pthread_t taker;
	size_t frames;
	size_t gaps;
	int follows;
	int error;

	player_open(&player, 1, 1);
	error = webaudio_seat_open(player.context, 0, &seat);
	check(error == 0, "race live: seat");
	webaudio_seat_set_live(seat, player.live);
	memset(&race, 0, sizeof(race));
	race.seat = seat;
	race.milliseconds = 6000;
	pthread_create(&taker, NULL, live_race_run, &race);
	pthread_join(taker, NULL);
	webaudio_seat_release(seat);
	webaudio_live_close(player.live);
	player.live = NULL;
	references_wait(player.context, 1);
	wb_audio_mixer_destroy(player.mixer);

	follows = follows_sine(&player.output, 440.0, &frames, &gaps);
	printf("  %u handovers, %zu frames of the sine, %zu of gaps\n", race.handovers, frames, gaps);
	check(follows && race.handovers > 40U && frames > 4U * 48000U && gaps < 48000U, "race live: no frame lost and none twice");
	webaudio_node_release(player.tone);
	webaudio_context_release(player.context);
	free(player.output.record);
}

/* Sits, turns for a little and gets up until the rendering is complete. */
static void *
offline_race_run(
	void *argument)
{
	struct offline_race *race;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct waker waker;
	uint64_t now;
	uint64_t end;
	uint64_t over;
	uint32_t news;
	int error;

	race = argument;
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	over = wb_os_monotonic_ns() + (uint64_t)WAIT_MS * NS_PER_MS;
	for (;;) {
		news = webaudio_context_pending(race->context);
		if (news & WEBAUDIO_NEWS_COMPLETE)
			break;
		if (wb_os_monotonic_ns() > over) {
			check(0, "race offline: complete in time");
			break;
		}
		error = webaudio_seat_sit(race->seat, &runner, waker_wake, &waker);
		if (error != 0) {
			check(0, "race offline: sit");
			break;
		}
		end = wb_os_monotonic_ns() + (uint64_t)(random_next(&race->random) % 500U) * 1000ULL;
		for (;;) {
			now = wb_os_monotonic_ns();
			if (now >= end)
				break;
			(void)webaudio_seat_turn(race->seat, now, now + 200000ULL);
		}
		webaudio_seat_leave(race->seat);
		race->handovers++;
		now = wb_os_monotonic_ns();
		waker_wait(&waker, now + (uint64_t)(random_next(&race->random) % 500U) * 1000ULL);
	}
	waker_destroy(&waker);
	recorder_destroy(&recorder);
	return NULL;
}

/* A rendering taken and given back again and again gives the same bits, a hundred times. */
static void
race_offline(
	void)
{
	struct offline_case reference;
	struct offline_case made;
	struct offline_race race;
	struct webaudio_seat *seat;
	pthread_t taker;
	unsigned round;
	unsigned handovers;
	unsigned same;
	int error;

	offline_reference(&reference, 0);
	handovers = 0;
	same = 0;
	for (round = 0; round < OFFLINE_RACES; round++) {
		offline_open(&made, SHORT_FRAMES, 0);
		error = webaudio_seat_open(made.context, 1, &seat);
		check(error == 0, "race offline: seat");
		memset(&race, 0, sizeof(race));
		race.seat = seat;
		race.context = made.context;
		race.random = round + 7U;
		error = webaudio_offline_start(made.context, made.buffer);
		if (error != 0)
			check(0, "race offline: start");
		pthread_create(&taker, NULL, offline_race_run, &race);
		pthread_join(taker, NULL);
		webaudio_seat_release(seat);
		references_wait(made.context, 1);
		if (offline_same(&made, &reference))
			same++;
		handovers += race.handovers;
		offline_close(&made);
	}
	printf("  %u handovers over %u renderings, %u the same\n", handovers, OFFLINE_RACES, same);
	check(same == OFFLINE_RACES && handovers >= OFFLINE_RACES, "race offline: every rendering the same bits");
	offline_close(&reference);
}

/* The worklet's thread of one round of the endings: sits, turns until the page is done, and leaves. */
static void *
ending_run(
	void *argument)
{
	struct webaudio_seat *seat;
	struct recorder recorder;
	struct webaudio_runner runner;
	struct waker waker;
	uint64_t now;
	uint64_t next;
	uint64_t over;
	int error;

	seat = argument;
	recorder_init(&recorder);
	recorder_table(&recorder, &runner);
	waker_init(&waker);
	error = webaudio_seat_sit(seat, &runner, waker_wake, &waker);
	if (error != 0)
		check(0, "race end: sit");
	over = wb_os_monotonic_ns() + (uint64_t)WAIT_MS * NS_PER_MS;
	for (;;) {
		now = wb_os_monotonic_ns();
		if (now > over) {
			check(0, "race end: the end reaches the sitter");
			break;
		}
		next = webaudio_seat_turn(seat, now, now + NS_PER_MS);
		if (next == WEBAUDIO_SEAT_OVER)
			break;
		if (next > now + 2U * NS_PER_MS)
			next = now + 2U * NS_PER_MS;
		waker_wait(&waker, next);
	}
	webaudio_seat_leave(seat);
	webaudio_seat_release(seat);
	waker_destroy(&waker);
	recorder_destroy(&recorder);
	return NULL;
}

/* The page's steps of a round: handing over, closing, ending and letting go. */
enum ending_step {
	ENDING_GIVE,		/* set_live, or the offline start */
	ENDING_CLOSE_LIVE,	/* the page's live_close */
	ENDING_CLOSE_CONTEXT,
	ENDING_END,		/* seat end, then the page's release of the seat */
	ENDING_RELEASE,		/* the page's release of its context */
	ENDING_STEPS
};

/* The page's calls made in random orders against a sitting and a leaving thread: nothing leaks and nothing is used after. */
static void
race_ending(
	void)
{
	struct wb_audio_mixer *mixer;
	struct webaudio_context *context;
	struct webaudio_live *live;
	struct webaudio_seat *seat;
	struct webaudio_buffer *buffer;
	struct webaudio_node *node;
	enum ending_step steps[ENDING_STEPS];
	enum ending_step step;
	pthread_t sitter;
	uint32_t random;
	unsigned round;
	unsigned n;
	unsigned other;
	unsigned give;
	unsigned first;
	int offline;
	int error;

	error = wb_audio_mixer_create(NULL, 0, &mixer);
	check(error == 0, "race end: mixer");
	random = 99;
	for (round = 0; round < ENDING_RACES; round++) {
		offline = (int)(random_next(&random) % 3U == 0U);
		error = webaudio_context_create(RATE, 2, &context);
		if (error == 0)
			error = webaudio_node_create(context->graph, &webaudio_kind_constant, &node);
		if (error != 0) {
			check(0, "race end: context");
			break;
		}
		(void)webaudio_connect(node, 0, webaudio_graph_destination(context->graph), 0);
		(void)webaudio_source_start(node, 0.0);
		webaudio_node_release(node);
		live = NULL;
		buffer = NULL;
		if (offline) {
			error = webaudio_buffer_create(RATE, 2, 48000, &buffer);
		} else {
			error = webaudio_live_open(context, mixer, WEBAUDIO_LIVE_THREADED, &live);
		}
		if (error != 0) {
			check(0, "race end: live");
			break;
		}
		if (live != NULL)
			webaudio_live_run(live, 1);
		(void)webaudio_context_keep(context);
		error = webaudio_seat_open(context, offline, &seat);
		if (error != 0) {
			check(0, "race end: seat");
			break;
		}
		(void)webaudio_seat_keep(seat);
		pthread_create(&sitter, NULL, ending_run, seat);

		/* A random order, but that the live is handed over (and the rendering started) before the page closes, ends or lets go. */
		for (n = 0; n < ENDING_STEPS; n++)
			steps[n] = (enum ending_step)n;
		for (n = ENDING_STEPS - 1U; n > 0; n--) {
			other = random_next(&random) % (n + 1U);
			step = steps[n];
			steps[n] = steps[other];
			steps[other] = step;
		}
		for (give = 0; steps[give] != ENDING_GIVE; give++)
			;
		for (first = 0; first < give; first++) {
			if (steps[first] == ENDING_CLOSE_LIVE || steps[first] == ENDING_END || steps[first] == ENDING_RELEASE)
				break;
		}
		if (first < give) {
			steps[give] = steps[first];
			steps[first] = ENDING_GIVE;
		}

		for (n = 0; n < ENDING_STEPS; n++) {
			if (random_next(&random) % 4U == 0U)
				sleep_ms(random_next(&random) % 4U);
			switch (steps[n]) {
			case ENDING_GIVE:
				if (offline) {
					error = webaudio_offline_start(context, buffer);
					if (error != 0)
						check(0, "race end: start");
				} else {
					webaudio_seat_set_live(seat, live);
				}
				break;
			case ENDING_CLOSE_LIVE:
				webaudio_live_close(live);
				break;
			case ENDING_CLOSE_CONTEXT:
				webaudio_context_close(context);
				webaudio_offline_answered(context);
				break;
			case ENDING_END:
				webaudio_seat_end(seat);
				webaudio_seat_release(seat);
				break;
			case ENDING_RELEASE:
				webaudio_context_release(context);
				break;
			default:
				break;
			}
		}
		pthread_join(sitter, NULL);

		/* A closed context lets an offline rendering end; a live or a computing lets go in time. */
		references_wait(context, 1);
		webaudio_context_release(context);
		webaudio_buffer_release(buffer);
	}
	check(round == ENDING_RACES, "race end: every order ran");
	wb_audio_mixer_destroy(mixer);
}
