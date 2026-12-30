/*
 * Checks the computing thread's side of the script processor
 * (webaudio/script.c), linked alone with its graph: the sizes and channels,
 * the blocks and the time their answers are played at, answers that come too
 * late, the ring when the script falls behind, the processor's running and
 * ending, the news of its blocks played in real time, an input that nothing
 * feeds, and an offline computing (webaudio/offline.c) that waits for the
 * answers, against a script that stops, closes its context or answers from
 * another thread after random pauses.  The test plays the script itself:
 * its answer is the input plus 1.  The input is a ramp of frame / 65536, so
 * every expected sample follows from its frame.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "base/audio.h"
#include "webaudio/context.h"
#include "webaudio/graph.h"
#include "webaudio/live.h"
#include "webaudio/node.h"
#include "webaudio/offline.h"
#include "webaudio/script.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The rate every context of the test runs at. */
#define RATE		48000.0

/* The most frames a test renders. */
#define FRAMES		65536U

/* The largest block the test answers itself, and the channels it uses at most. */
#define BLOCK		1024U
#define CHANNELS	2U

/* The tag of the processor. */
#define TAG		7U

/* The longest wait for news or a thread, in milliseconds, before the check fails. */
#define WAIT_MS		20000U

/* The times the offline computing is answered from another thread, and the longest pause before an answer (us). */
#define ROUNDS		200U
#define PAUSE_US	200U

/* One context with a processor from a ramp to the destination, and what was rendered. */
struct bench {
	struct webaudio_context *context;
	struct webaudio_node *processor;
	struct webaudio_node *source;
	struct webaudio_buffer *ramp;
	uint32_t size;
	uint32_t inputs;
	uint32_t outputs;
	uint32_t rendered;		/* the frames in heard */
	float heard[CHANNELS][FRAMES];
};

/* An offline rendering of a ramp through a processor, and the thread that answers it. */
struct offline_bench {
	struct webaudio_context *context;
	struct webaudio_node *processor;
	struct webaudio_node *source;
	struct webaudio_buffer *ramp;
	struct webaudio_buffer *result;
	uint32_t size;
	uint32_t seed;			/* of the answering thread's pauses */
	int done;			/* atomic: the answering thread ends */
};

/* The checks that failed. */
static int failures;

/* The blocks of one answer, and the times and numbers last taken. */
static float block_input[CHANNELS][BLOCK];
static float block_output[CHANNELS][BLOCK];
static struct webaudio_script_block taken;

static void check(int ok, const char *what);
static struct bench *bench_make(uint32_t size, uint32_t inputs, uint32_t outputs, int waits);
static void bench_let_go(struct bench *bench);
static void render(struct bench *bench, uint32_t frames);
static int take(struct bench *bench);
static void answer(struct bench *bench, uint64_t number);
static void answer_all(struct bench *bench);
static int silent_range(const struct bench *bench, uint32_t first, uint32_t last);
static int delayed_range(const struct bench *bench, uint32_t first, uint32_t last, uint32_t delay);
static void check_sizes(void);
static void check_in_time(void);
static void check_late(void);
static void check_full(void);
static void check_all_taken(void);
static void check_channels(void);
static void check_no_input(void);
static void check_running(void);
static void check_news(void);
static void check_due_first(void);
static void offline_make(struct offline_bench *bench, uint32_t size, uint32_t length);
static void offline_let_go(struct offline_bench *bench);
static void offline_answer_one(struct offline_bench *bench, const struct webaudio_script_block *block, float *input);
static uint32_t offline_wait_news(struct offline_bench *bench, uint32_t wanted);
static int offline_wait_alone(struct offline_bench *bench);
static int offline_result_right(const struct offline_bench *bench, uint32_t length);
static void pause_us(uint32_t microseconds);
static void offline_answering(void *argument);
static void check_offline_waits(void);
static void check_offline_stop(void);
static void check_offline_close(void);
static void check_offline_race(void);

/*
 * Runs every check.
 */
int
main(
	void)
{
	int error;

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	check_sizes();
	check_in_time();
	check_late();
	check_full();
	check_all_taken();
	check_channels();
	check_no_input();
	check_running();
	check_news();
	check_due_first();
	check_offline_waits();
	check_offline_stop();
	check_offline_close();
	check_offline_race();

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
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Makes a context of as many channels as the processor gives (1 for none), a ramp source into a started processor into the destination. */
static struct bench *
bench_make(
	uint32_t size,
	uint32_t inputs,
	uint32_t outputs,
	int waits)
{
	struct webaudio_script_setting setting;
	struct webaudio_node *destination;
	struct bench *bench;
	uint32_t channels;
	uint32_t channel;
	uint32_t frame;
	int error;

	bench = calloc(1, sizeof(*bench));
	if (bench == NULL) {
		printf("FAIL bench\n");
		exit(1);
	}
	bench->size = size;
	bench->inputs = inputs;
	bench->outputs = outputs;
	channels = outputs;
	if (channels == 0)
		channels = 1;
	setting.size = size;
	setting.inputs = inputs;
	setting.outputs = outputs;
	setting.waits = waits;
	error = webaudio_context_create(RATE, channels, &bench->context);
	if (error == 0)
		error = webaudio_node_make(bench->context->graph, &webaudio_kind_script, 0, 0, &setting, &bench->processor);
	if (error == 0)
		error = webaudio_node_create(bench->context->graph, &webaudio_kind_buffer_source, &bench->source);
	if (error == 0)
		error = webaudio_buffer_create(RATE, inputs > 1 ? inputs : 1, FRAMES, &bench->ramp);
	if (error != 0) {
		printf("FAIL bench %d\n", error);
		exit(1);
	}

	/* The first channel rises, the second falls. */
	for (frame = 0; frame < FRAMES; frame++) {
		for (channel = 0; channel < bench->ramp->channels; channel++) {
			bench->ramp->samples[channel][frame] = (float)frame / 65536.0f;
			if (channel == 1)
				bench->ramp->samples[channel][frame] = -(float)frame / 65536.0f;
		}
	}
	webaudio_source_set_buffer(bench->source, bench->ramp);
	bench->processor->tag = TAG;
	destination = webaudio_graph_destination(bench->context->graph);
	(void)webaudio_connect(bench->source, 0, bench->processor, 0);
	(void)webaudio_connect(bench->processor, 0, destination, 0);
	(void)webaudio_source_start(bench->source, 0.0);
	webaudio_script_start(bench->processor);
	return bench;
}

/* Lets go of everything a bench made. */
static void
bench_let_go(
	struct bench *bench)
{
	webaudio_node_release(bench->source);
	webaudio_node_release(bench->processor);
	webaudio_buffer_release(bench->ramp);
	webaudio_context_release(bench->context);
	free(bench);
}

/* Renders up to a frame (a multiple of the quantum) and keeps what the destination gave. */
static void
render(
	struct bench *bench,
	uint32_t frames)
{
	float quantum[CHANNELS][WEBAUDIO_QUANTUM];
	float *planes[CHANNELS];
	uint32_t channels;
	uint32_t channel;

	channels = bench->context->channels;
	for (channel = 0; channel < CHANNELS; channel++)
		planes[channel] = quantum[channel];
	while (bench->rendered < frames) {
		webaudio_graph_render(bench->context->graph, planes);
		for (channel = 0; channel < channels; channel++)
			memcpy(bench->heard[channel] + bench->rendered, quantum[channel], sizeof(quantum[channel]));
		bench->rendered += WEBAUDIO_QUANTUM;
	}
}

/* Takes the oldest block waiting into block_input and taken; 1 when there was one. */
static int
take(
	struct bench *bench)
{
	float *input[CHANNELS];
	uint32_t channel;
	int error;

	for (channel = 0; channel < CHANNELS; channel++)
		input[channel] = block_input[channel];
	error = webaudio_script_take(bench->processor, &taken, input);
	return error == 0;
}

/* Answers a block taken: channel 0 is the input plus 1; a second channel gets the first input channel. */
static void
answer(
	struct bench *bench,
	uint64_t number)
{
	const float *output[CHANNELS];
	uint32_t channel;
	uint32_t frame;

	for (frame = 0; frame < bench->size; frame++) {
		block_output[0][frame] = block_input[0][frame] + 1.0f;
		if (bench->inputs > 1)
			block_output[0][frame] = block_input[1][frame];
		block_output[1][frame] = block_input[0][frame] + 1.0f;
	}
	for (channel = 0; channel < CHANNELS; channel++)
		output[channel] = block_output[channel];
	webaudio_script_answer(bench->processor, number, output);
}

/* Takes and answers every waiting block. */
static void
answer_all(
	struct bench *bench)
{
	while (take(bench))
		answer(bench, taken.number);
}

/* Whether channel 0 is silence from first up to last. */
static int
silent_range(
	const struct bench *bench,
	uint32_t first,
	uint32_t last)
{
	uint32_t frame;

	for (frame = first; frame < last; frame++) {
		if (bench->heard[0][frame] != 0.0f)
			return 0;
	}
	return 1;
}

/* Whether channel 0 from first up to last is the ramp delay frames before, plus 1. */
static int
delayed_range(
	const struct bench *bench,
	uint32_t first,
	uint32_t last,
	uint32_t delay)
{
	uint32_t frame;

	for (frame = first; frame < last; frame++) {
		if (bench->heard[0][frame] != (float)(frame - delay) / 65536.0f + 1.0f) {
			printf("frame %u: %f\n", frame, (double)bench->heard[0][frame]);
			return 0;
		}
	}
	return 1;
}

/* The sizes and channel numbers taken and refused. */
static void
check_sizes(void)
{
	static const uint32_t good[] = { 256, 512, 1024, 2048, 4096, 8192, 16384 };
	static const uint32_t bad[] = { 0, 128, 255, 257, 1000, 32768 };
	struct webaudio_script_setting setting;
	struct webaudio_context *context;
	struct webaudio_node *node;
	uint32_t index;
	int error;
	int all;

	error = webaudio_context_create(RATE, 2, &context);
	check(error == 0, "1: context");
	setting.inputs = 2;
	setting.outputs = 2;
	setting.waits = 0;

	all = 1;
	for (index = 0; index < sizeof(good) / sizeof(good[0]); index++) {
		setting.size = good[index];
		error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
		if (error != 0)
			all = 0;
		else
			webaudio_node_release(node);
	}
	check(all, "1: every power of two from 256 to 16384 is taken");

	all = 1;
	for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
		setting.size = bad[index];
		error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
		if (error != ERANGE || node != NULL)
			all = 0;
	}
	check(all, "1: other sizes are refused");

	setting.size = 256;
	setting.inputs = 33;
	error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
	check(error == ERANGE, "1: 33 input channels are refused");
	setting.inputs = 2;
	setting.outputs = 33;
	error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
	check(error == ERANGE, "1: 33 output channels are refused");
	setting.inputs = 0;
	setting.outputs = 0;
	error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
	check(error == EINVAL, "1: no channel at all is refused");
	setting.outputs = 32;
	error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
	check(error == 0, "1: 0 in and 32 out are taken");
	webaudio_node_release(node);
	setting.inputs = 32;
	setting.outputs = 0;
	error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &node);
	check(error == 0, "1: 32 in and 0 out are taken");
	webaudio_node_release(node);
	error = webaudio_node_create(context->graph, &webaudio_kind_script, &node);
	check(error == EINVAL, "1: a processor needs a setting");

	webaudio_context_release(context);
}

/* Blocks of 1024 answered at once are heard 4096 frames later (1024 plus 3 blocks, 60 ms being 2880 frames). */
static void
check_in_time(void)
{
	struct bench *bench;
	uint32_t frame;
	uint64_t next;
	int all;
	int times;

	bench = bench_make(1024, 1, 1, 0);
	next = 0;
	all = 1;
	times = 1;
	for (frame = 128; frame <= 16384; frame += 128) {
		render(bench, frame);
		while (take(bench)) {
			if (taken.number != next || frame != (uint32_t)(next + 1U) * 1024U)
				all = 0;
			if (taken.time != (double)(next * 1024U + 4096U) / RATE)
				times = 0;
			if (block_input[0][0] != (float)(next * 1024U) / 65536.0f)
				all = 0;
			next++;
			answer(bench, taken.number);
		}
	}
	check(all && next == 16, "2: a block waits once 1024 frames are in, numbered from 0");
	check(times, "4: each is played at its first frame plus 4096, in seconds");
	check(silent_range(bench, 0, 4096), "3: silence for 4096 frames");
	check(delayed_range(bench, 4096, 16384, 4096), "3: then the input of 4096 frames before, plus 1");
	bench_let_go(bench);

	/* At 256 the 60 ms take 12 blocks more than one. */
	bench = bench_make(256, 1, 1, 0);
	render(bench, 256);
	check(take(bench) && taken.time == (double)(13U * 256U) / RATE, "3: at 256 frames the delay is 3328");
	bench_let_go(bench);

	/* At 16384 one block more covers the 60 ms. */
	bench = bench_make(16384, 1, 1, 0);
	render(bench, 16384);
	check(webaudio_script_waiting(bench->context->graph) == TAG, "3: a block of 16384 waits");
	check(webaudio_script_take(bench->processor, &taken, NULL) == 0 && taken.time == (double)(2U * 16384U) / RATE, "3: its delay is 32768");
	bench_let_go(bench);

	/* Offline the delay is two blocks. */
	bench = bench_make(512, 1, 1, 1);
	render(bench, 512);
	check(take(bench) && taken.time == (double)1024U / RATE, "3: offline the delay is two blocks");
	bench_let_go(bench);
}

/* A late answer is dropped, its block silent, and the later blocks keep their times; an answer at the last moment is played. */
static void
check_late(void)
{
	struct bench *bench;
	uint64_t held;
	float kept[BLOCK];
	uint32_t frame;

	bench = bench_make(1024, 1, 1, 0);
	render(bench, 2048);

	/* Block 0 is taken at 2048 but answered only at 4096, the last moment; block 1 is held past its time. */
	check(take(bench) && taken.number == 0, "5: block 0");
	memcpy(kept, block_input[0], sizeof(kept));
	check(take(bench) && taken.number == 1, "5: block 1");
	held = taken.number;
	render(bench, 4096);
	memcpy(block_input[0], kept, sizeof(kept));
	answer(bench, 0);
	for (frame = 4224; frame <= 6144; frame += 128) {
		render(bench, frame);
		answer_all(bench);
	}
	answer(bench, held);
	for (; frame <= 9216; frame += 128) {
		render(bench, frame);
		answer_all(bench);
	}
	check(delayed_range(bench, 4096, 5120, 4096), "5: an answer at its first frame's last moment is played");
	check(silent_range(bench, 5120, 6144), "5: the block not answered in time is silence");
	check(delayed_range(bench, 6144, 9216, 4096), "5: the blocks after keep their times");

	/* A quantum later than the last moment is too late for the whole block. */
	bench_let_go(bench);
	bench = bench_make(1024, 1, 1, 0);
	render(bench, 1024);
	check(take(bench) && taken.number == 0, "5: a block to answer too late");
	render(bench, 4224);
	answer(bench, 0);
	render(bench, 5120);
	check(silent_range(bench, 4096, 5120), "5: a late answer is dropped whole");
	bench_let_go(bench);
}

/* A script that takes nothing: the ring of 6 slots gives up the oldest block it has not taken. */
static void
check_full(void)
{
	struct bench *bench;
	uint64_t number;
	int order;
	int got;

	bench = bench_make(1024, 1, 1, 0);
	render(bench, 7168);
	order = 1;
	for (number = 1; number <= 6; number++) {
		got = take(bench);
		if (!got || taken.number != number)
			order = 0;
		if (block_input[0][0] != (float)(number * 1024U) / 65536.0f)
			order = 0;
	}
	check(order, "6: the oldest block was given up, the rest wait in order");
	check(!take(bench), "6: no more wait");
	check(silent_range(bench, 0, 7168), "6: silence for blocks never answered");
	bench_let_go(bench);
}

/* A script that takes every block and answers none: a block with no slot is given up, its number with it. */
static void
check_all_taken(void)
{
	struct bench *bench;
	uint64_t number;
	int order;
	int got;

	bench = bench_make(1024, 1, 1, 0);
	order = 1;
	for (number = 0; number < 6; number++) {
		render(bench, (uint32_t)(number + 1U) * 1024U);
		got = take(bench);
		if (!got || taken.number != number)
			order = 0;
	}
	check(order, "6: the script takes six blocks");
	render(bench, 7168);
	check(!take(bench), "6: with every slot taken, the block gathered is given up");

	/* An answer frees a slot; the next block has a number past the one given up. */
	answer(bench, 0);
	render(bench, 8192);
	check(take(bench) && taken.number == 7, "6: the block after it is number 7");
	check(taken.time == (double)(7U * 1024U + 4096U) / RATE, "4: with its own time");
	bench_let_go(bench);
}

/* Two channels in and out, each in its place, and a mono input spread to two. */
static void
check_channels(void)
{
	struct bench *bench;
	uint32_t frame;
	int all;

	bench = bench_make(1024, 2, 2, 0);
	for (frame = 128; frame <= 8192; frame += 128) {
		render(bench, frame);
		answer_all(bench);
	}
	all = 1;
	for (frame = 4096; frame < 8192; frame++) {
		if (bench->heard[0][frame] != -(float)(frame - 4096U) / 65536.0f)
			all = 0;
		if (bench->heard[1][frame] != (float)(frame - 4096U) / 65536.0f + 1.0f)
			all = 0;
	}
	check(all, "2: each output channel has what the script put there");
	bench_let_go(bench);

	/* A processor with no output channels gives silence. */
	bench = bench_make(1024, 1, 0, 0);
	for (frame = 128; frame <= 8192; frame += 128) {
		render(bench, frame);
		answer_all(bench);
	}
	check(silent_range(bench, 0, 8192), "2: no output channel is silence");
	bench_let_go(bench);
}

/* With nothing connected to the input the blocks go on with silence. */
static void
check_no_input(void)
{
	struct bench *bench;
	uint32_t frame;
	int all;
	int silent;

	bench = bench_make(1024, 1, 1, 0);
	(void)webaudio_disconnect(bench->source, 0, bench->processor, 0);
	silent = 1;
	for (frame = 128; frame <= 8192; frame += 128) {
		render(bench, frame);
		while (take(bench)) {
			if (block_input[0][0] != 0.0f || block_input[0][1023] != 0.0f)
				silent = 0;
			answer(bench, taken.number);
		}
	}
	all = 1;
	for (frame = 4096; frame < 8192; frame++) {
		if (bench->heard[0][frame] != 1.0f)
			all = 0;
	}
	check(silent, "9: the input is silence");
	check(all, "9: the answers are played all the same");
	bench_let_go(bench);
}

/* A processor runs while anything enters or leaves it, ends when nothing does, and runs again from an empty ring. */
static void
check_running(void)
{
	struct webaudio_script_setting setting;
	struct webaudio_context *context;
	struct webaudio_node *processor;
	struct webaudio_node *source;
	struct webaudio_node *destination;
	struct bench *bench;
	float quantum[2][WEBAUDIO_QUANTUM];
	float *planes[2];
	uint32_t index;
	int error;

	planes[0] = quantum[0];
	planes[1] = quantum[1];
	error = webaudio_context_create(RATE, 2, &context);
	setting.size = 256;
	setting.inputs = 1;
	setting.outputs = 1;
	setting.waits = 0;
	if (error == 0)
		error = webaudio_node_make(context->graph, &webaudio_kind_script, 0, 0, &setting, &processor);
	if (error == 0)
		error = webaudio_node_create(context->graph, &webaudio_kind_constant, &source);
	check(error == 0, "8: made");
	processor->tag = TAG;
	destination = webaudio_graph_destination(context->graph);
	(void)webaudio_source_start(source, 0.0);

	/* Connected to nothing it ends in its first quantum, which the script hears of. */
	webaudio_script_start(processor);
	check(webaudio_graph_active(context->graph), "8: started, it runs");
	webaudio_graph_render(context->graph, planes);
	check(webaudio_graph_ended(context->graph) == processor, "8: with no connection it ends and is told of");
	check(webaudio_graph_ended(context->graph) == NULL, "8: once");

	/* With an input alone it runs, heard by nobody, and its blocks go on. */
	(void)webaudio_connect(source, 0, processor, 0);
	webaudio_script_start(processor);
	for (index = 0; index < 2; index++)
		webaudio_graph_render(context->graph, planes);
	check(webaudio_script_waiting(context->graph) == TAG, "8: an input alone keeps it running and filling");
	check(webaudio_graph_ended(context->graph) == NULL, "8: it has not ended");

	/* Disconnected it ends; its blocks go with it. */
	(void)webaudio_disconnect(source, 0, processor, 0);
	webaudio_graph_render(context->graph, planes);
	check(webaudio_script_waiting(context->graph) == 0, "8: an ended one has no block waiting");

	/* Run again and ended again before the script asks, it is told of once. */
	(void)webaudio_connect(processor, 0, destination, 0);
	webaudio_script_start(processor);
	for (index = 0; index < 2; index++)
		webaudio_graph_render(context->graph, planes);
	check(webaudio_script_waiting(context->graph) == TAG, "8: an output alone keeps it running");
	check(webaudio_script_take(processor, &taken, NULL) == 0, "8: and its block is taken");
	(void)webaudio_disconnect(processor, 0, destination, 0);
	webaudio_graph_render(context->graph, planes);
	check(webaudio_graph_ended(context->graph) == processor && webaudio_graph_ended(context->graph) == NULL, "8: told of once");

	/* The answer of a block of an earlier run is dropped; blocks 0 and 1 were the earlier runs'. */
	(void)webaudio_connect(processor, 0, destination, 0);
	webaudio_script_start(processor);
	webaudio_graph_render(context->graph, planes);
	webaudio_script_answer(processor, taken.number, NULL);
	check(webaudio_script_take(processor, &taken, NULL) == ENOENT, "8: a new run begins with a new block");
	webaudio_graph_render(context->graph, planes);
	check(webaudio_script_take(processor, &taken, NULL) == 0 && taken.number == 2, "8: numbered past the blocks of earlier runs");

	webaudio_node_release(source);
	webaudio_node_release(processor);
	webaudio_context_release(context);

	/* A released one runs as long as it is connected, then goes. */
	bench = bench_make(256, 1, 1, 0);
	webaudio_node_release(bench->processor);
	render(bench, 512);
	check(webaudio_graph_count(bench->context->graph) == 3, "8: a released one that is connected stays");
	(void)webaudio_disconnect(bench->source, 0, webaudio_graph_destination(bench->context->graph), 0);
	webaudio_node_release(bench->source);
	webaudio_buffer_release(bench->ramp);
	webaudio_context_release(bench->context);
	free(bench);
}

/* A live computes without waiting for the script and tells it of each block. */
static void
check_news(void)
{
	struct wb_audio_mixer *mixer;
	struct webaudio_live *live;
	struct bench *bench;
	uint64_t clock;
	uint32_t news;
	uint32_t step;
	int error;

	/* A live plays a context of two channels. */
	bench = bench_make(1024, 1, 2, 0);
	error = wb_audio_mixer_create(NULL, 0, &mixer);
	if (error == 0)
		error = webaudio_live_open(bench->context, mixer, 0, &live);
	check(error == 0, "2: a live of the context");
	if (error != 0)
		exit(1);
	webaudio_live_run(live, 1);
	clock = 1000000000ULL;
	news = 0;
	for (step = 0; step < 30; step++) {
		webaudio_live_pump(live, clock);
		(void)wb_audio_mixer_pump(mixer, clock);
		clock += 10000000ULL;
		news |= webaudio_context_take(bench->context);
	}
	check((news & WEBAUDIO_NEWS_SCRIPT) != 0, "2: a block filled is news");
	check(webaudio_script_waiting(bench->context->graph) == TAG, "2: and waits for the script");
	webaudio_live_close(live);
	wb_audio_mixer_destroy(mixer);
	bench_let_go(bench);
}

/* The block due first is the one offered, whichever its processor. */
static void
check_due_first(void)
{
	struct webaudio_script_setting setting;
	struct webaudio_node *slow;
	struct bench *bench;
	int error;

	bench = bench_make(1024, 1, 1, 0);
	setting.size = 256;
	setting.inputs = 1;
	setting.outputs = 1;
	setting.waits = 0;
	error = webaudio_node_make(bench->context->graph, &webaudio_kind_script, 0, 0, &setting, &slow);
	check(error == 0, "a second processor");
	slow->tag = TAG + 1U;
	(void)webaudio_connect(bench->source, 0, slow, 0);
	webaudio_script_start(slow);
	render(bench, 1024);
	check(webaudio_script_waiting(bench->context->graph) == TAG + 1U, "the block due first (256 plus 12 blocks before 4096) is offered");
	while (webaudio_script_take(slow, &taken, NULL) == 0)
		continue;
	check(webaudio_script_waiting(bench->context->graph) == TAG, "then the other processor's");
	webaudio_node_release(slow);
	bench_let_go(bench);
}

/* Makes an offline context of one channel: a ramp into a processor of 256 to 1024 frames into the destination, and a buffer of length frames. */
static void
offline_make(
	struct offline_bench *bench,
	uint32_t size,
	uint32_t length)
{
	struct webaudio_script_setting setting;
	struct webaudio_node *destination;
	uint32_t frame;
	int error;

	memset(bench, 0, sizeof(*bench));
	bench->size = size;
	setting.size = size;
	setting.inputs = 1;
	setting.outputs = 1;
	setting.waits = 1;
	error = webaudio_context_create(RATE, 1, &bench->context);
	if (error == 0)
		error = webaudio_node_make(bench->context->graph, &webaudio_kind_script, 0, 0, &setting, &bench->processor);
	if (error == 0)
		error = webaudio_node_create(bench->context->graph, &webaudio_kind_buffer_source, &bench->source);
	if (error == 0)
		error = webaudio_buffer_create(RATE, 1, length, &bench->ramp);
	if (error == 0)
		error = webaudio_buffer_create(RATE, 1, length, &bench->result);
	if (error != 0) {
		printf("FAIL offline %d\n", error);
		exit(1);
	}
	for (frame = 0; frame < length; frame++)
		bench->ramp->samples[0][frame] = (float)frame / 65536.0f;
	webaudio_source_set_buffer(bench->source, bench->ramp);
	bench->processor->tag = TAG;
	destination = webaudio_graph_destination(bench->context->graph);
	(void)webaudio_connect(bench->source, 0, bench->processor, 0);
	(void)webaudio_connect(bench->processor, 0, destination, 0);
	(void)webaudio_source_start(bench->source, 0.0);
	webaudio_script_start(bench->processor);
}

/* Lets go of an offline bench as a page that goes does. */
static void
offline_let_go(
	struct offline_bench *bench)
{
	webaudio_context_close(bench->context);
	webaudio_node_release(bench->source);
	webaudio_node_release(bench->processor);
	webaudio_buffer_release(bench->ramp);
	webaudio_buffer_release(bench->result);
	webaudio_context_release(bench->context);
}

/* Answers a taken block with its input plus 1 and tells the computing. */
static void
offline_answer_one(
	struct offline_bench *bench,
	const struct webaudio_script_block *block,
	float *input)
{
	float output[BLOCK];
	const float *outputs[1];
	uint32_t frame;

	for (frame = 0; frame < bench->size; frame++)
		output[frame] = input[frame] + 1.0f;
	outputs[0] = output;
	webaudio_script_answer(bench->processor, block->number, outputs);
	webaudio_offline_answered(bench->context);
}

/* Waits for news holding every bit wanted, takes all of it and gives it; 0 when they never came. */
static uint32_t
offline_wait_news(
	struct offline_bench *bench,
	uint32_t wanted)
{
	uint32_t gathered;
	uint32_t waited;

	gathered = 0;
	for (waited = 0; waited < WAIT_MS; waited++) {
		gathered |= webaudio_context_take(bench->context);
		if ((gathered & wanted) == wanted)
			return gathered;
		pause_us(1000);
	}
	return 0;
}

/* Waits until no thread holds the context: the caller's hold is the only one. */
static int
offline_wait_alone(
	struct offline_bench *bench)
{
	uint32_t waited;
	int references;

	for (waited = 0; waited < WAIT_MS; waited++) {
		references = portable_atomic_load(&bench->context->references, PORTABLE_ACQUIRE);
		if (references == 1)
			return 1;
		pause_us(1000);
	}
	return 0;
}

/* Whether the result is silence for two blocks and then the ramp of two blocks before, plus 1. */
static int
offline_result_right(
	const struct offline_bench *bench,
	uint32_t length)
{
	uint32_t delay;
	uint32_t frame;
	float expected;

	delay = 2U * bench->size;
	for (frame = 0; frame < length; frame++) {
		expected = 0.0f;
		if (frame >= delay)
			expected = (float)(frame - delay) / 65536.0f + 1.0f;
		if (bench->result->samples[0][frame] != expected) {
			printf("frame %u: %f\n", frame, (double)bench->result->samples[0][frame]);
			return 0;
		}
	}
	return 1;
}

/* Sleeps about that long. */
static void
pause_us(
	uint32_t microseconds)
{
	struct timespec pause;

	pause.tv_sec = 0;
	pause.tv_nsec = (long)microseconds * 1000;
	(void)nanosleep(&pause, NULL);
}

/* The script on a thread of its own: it answers what waits after a random pause. */
static void
offline_answering(
	void *argument)
{
	struct offline_bench *bench;
	struct webaudio_script_block block;
	float input[BLOCK];
	float *inputs[1];
	int done;
	int error;

	bench = argument;
	inputs[0] = input;
	for (;;) {
		done = portable_atomic_load(&bench->done, PORTABLE_ACQUIRE);
		if (done)
			break;
		error = webaudio_script_take(bench->processor, &block, inputs);
		if (error != 0) {
			pause_us(20);
			continue;
		}
		bench->seed = bench->seed * 1103515245U + 12345U;
		pause_us((bench->seed >> 16) % PAUSE_US);
		offline_answer_one(bench, &block, input);
	}
}

/* Blocks of 512 answered with input plus 1: the computing waits for each, off its thread, unseen by the page. */
static void
check_offline_waits(void)
{
	struct offline_bench bench;
	struct webaudio_script_block block;
	float input[BLOCK];
	float *inputs[1];
	uint64_t number;
	uint32_t news;
	int error;
	int right;

	offline_make(&bench, 512, 4096);
	inputs[0] = input;
	error = webaudio_offline_start(bench.context, bench.result);
	check(error == 0, "7: started");

	/* The computing stops before frame 1024, where block 0's answer is needed. */
	news = offline_wait_news(&bench, WEBAUDIO_NEWS_SCRIPT);
	check(news != 0, "7: the block is news");
	check(offline_wait_alone(&bench), "7: its thread is given back");
	check(webaudio_graph_frame(bench.context->graph) == 1024, "7: it stands before the frame that needs the answer");
	check(webaudio_offline_busy(bench.context), "7: it is busy");
	check(!webaudio_offline_stopped(bench.context), "7: the page does not see a stop");
	check((news & WEBAUDIO_NEWS_SUSPENDED) == 0, "7: nor any news of one");

	/* An answer to nothing taken is dropped, and nothing goes on. */
	webaudio_script_answer(bench.processor, 1, NULL);
	webaudio_offline_answered(bench.context);
	check(webaudio_offline_resume(bench.context) == 0, "7: a resume of one that does not stop does nothing");
	check(webaudio_graph_frame(bench.context->graph) == 1024, "7: it still waits");

	/* Each answer lets it go on to the next block's answer. */
	right = 1;
	for (number = 0; number < 6; number++) {
		error = webaudio_script_take(bench.processor, &block, inputs);
		if (error != 0 || block.number != number)
			right = 0;
		offline_answer_one(&bench, &block, input);
		if (number < 5) {
			check(offline_wait_alone(&bench), "7: waits again");
			if (webaudio_graph_frame(bench.context->graph) != (number + 3U) * 512U)
				right = 0;
		}
	}
	check(right, "7: one block at a time, before the frame that needs it");
	news = offline_wait_news(&bench, WEBAUDIO_NEWS_COMPLETE);
	check(news != 0, "7: complete");
	check(offline_result_right(&bench, 4096), "3: offline, 1024 frames of silence then the input plus 1");
	offline_let_go(&bench);
}

/* A suspend at the frame the computing would wait at comes first; after the resume it waits. */
static void
check_offline_stop(void)
{
	struct offline_bench bench;
	struct webaudio_script_block block;
	float input[BLOCK];
	float *inputs[1];
	uint32_t news;
	int error;

	offline_make(&bench, 512, 2048);
	inputs[0] = input;
	check(webaudio_offline_suspend(bench.context, 1024) == 0, "7: a suspend where the answer is needed");
	error = webaudio_offline_start(bench.context, bench.result);
	news = offline_wait_news(&bench, WEBAUDIO_NEWS_SUSPENDED);
	check(error == 0 && news != 0 && webaudio_offline_stopped(bench.context), "7: the stop is told first");
	check(webaudio_graph_frame(bench.context->graph) == 1024, "7: at 1024");

	check(webaudio_offline_resume(bench.context) == 0, "7: resumed");
	check(offline_wait_alone(&bench), "7: then it waits for the answer");
	check(webaudio_offline_busy(bench.context) && !webaudio_offline_stopped(bench.context), "7: busy, not stopped");
	check(webaudio_graph_frame(bench.context->graph) == 1024, "7: still at 1024");
	while (webaudio_script_take(bench.processor, &block, inputs) == 0)
		offline_answer_one(&bench, &block, input);
	(void)offline_wait_alone(&bench);
	while (webaudio_script_take(bench.processor, &block, inputs) == 0)
		offline_answer_one(&bench, &block, input);
	news = offline_wait_news(&bench, WEBAUDIO_NEWS_COMPLETE);
	check(news != 0 && offline_result_right(&bench, 2048), "7: then the whole of it");
	offline_let_go(&bench);
}

/* Closing a context whose computing waits ends it; nothing is held. */
static void
check_offline_close(void)
{
	struct offline_bench bench;
	int error;

	offline_make(&bench, 256, 4096);
	error = webaudio_offline_start(bench.context, bench.result);
	check(error == 0 && offline_wait_alone(&bench), "10: started and waiting");
	(void)webaudio_context_take(bench.context);
	check(webaudio_offline_busy(bench.context), "10: busy while it waits");
	webaudio_context_close(bench.context);
	check(!webaudio_offline_busy(bench.context), "10: a closing one is not busy");
	webaudio_offline_answered(bench.context);
	check(offline_wait_alone(&bench), "10: nothing holds it");
	check(!webaudio_offline_busy(bench.context), "10: not busy after the end");
	check(webaudio_offline_resume(bench.context) == EINVAL, "10: the computing is over");
	offline_let_go(&bench);

	/* Released while it waits, its memory goes with it. */
	offline_make(&bench, 256, 4096);
	error = webaudio_offline_start(bench.context, bench.result);
	check(error == 0 && offline_wait_alone(&bench), "10: another waiting");
	offline_let_go(&bench);
}

/* Answered from another thread after random pauses, every rendering is the same. */
static void
check_offline_race(void)
{
	struct offline_bench bench;
	struct wb_thread thread;
	uint32_t round;
	uint32_t news;
	uint32_t wrong;
	int error;

	wrong = 0;
	for (round = 0; round < ROUNDS; round++) {
		offline_make(&bench, 256, 4096);
		bench.seed = round + 1U;
		error = wb_thread_start("answering", 0, offline_answering, &bench, &thread);
		if (error == 0)
			error = webaudio_offline_start(bench.context, bench.result);
		if (error != 0) {
			printf("FAIL round %u: %d\n", round, error);
			exit(1);
		}
		news = offline_wait_news(&bench, WEBAUDIO_NEWS_COMPLETE);
		portable_atomic_store(&bench.done, 1, PORTABLE_RELEASE);
		wb_thread_join(&thread);
		if (news == 0 || !offline_result_right(&bench, 4096))
			wrong++;
		offline_let_go(&bench);
	}
	check(wrong == 0, "7: 200 renderings answered at random times are all right");
}
