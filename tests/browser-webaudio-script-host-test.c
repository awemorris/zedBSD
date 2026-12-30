/*
 * Checks the computing thread's side of the script processor
 * (webaudio/script.c), linked alone with its graph: the sizes and channels,
 * the blocks and the time their answers are played at, answers that come too
 * late, the ring when the script falls behind, the processor's running and
 * ending, and an input that nothing feeds.  The test plays the script itself:
 * its answer is the input plus 1.  The input is a ramp of frame / 65536, so
 * every expected sample follows from its frame.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/context.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/script.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rate every context of the test runs at. */
#define RATE		48000.0

/* The most frames a test renders. */
#define FRAMES		65536U

/* The largest block the test answers itself, and the channels it uses at most. */
#define BLOCK		1024U
#define CHANNELS	2U

/* The tag of the processor. */
#define TAG		7U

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

	bench = bench_make(1024, 1, 1, 0);
	render(bench, 7168);
	order = 1;
	for (number = 1; number <= 6; number++) {
		if (!take(bench) || taken.number != number)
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

	bench = bench_make(1024, 1, 1, 0);
	order = 1;
	for (number = 0; number < 6; number++) {
		render(bench, (uint32_t)(number + 1U) * 1024U);
		if (!take(bench) || taken.number != number)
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
