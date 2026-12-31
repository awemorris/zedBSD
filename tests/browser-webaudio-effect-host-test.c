/*
 * Checks the Web Audio nodes that sound on after their input (the graph's
 * lingering nodes and the delay) and those that move channels (the channel
 * splitter and merger and the stereo panner), linked alone.  Every expected
 * value is worked out by hand from the rules of the Web Audio specification.
 *   browser-webaudio-effect-host-test
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/effect.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rate every graph of the test runs at. */
#define RATE		48000.0

/* The quanta a test tail lasts once its input is silent. */
#define TAIL_QUANTA	3

/* The value a test tail gives. */
#define TAIL_VALUE	7.0f

/* The frames of the echo's delay of a quarter of a second, and of its longest delay. */
#define ECHO_FRAMES	12000
#define ECHO_LONGEST	1.0

/* The frames of the pattern a buffer source plays. */
#define PATTERN_FRAMES	1000

/*
 * A node of the test that sounds on: it passes its input on, and for
 * TAIL_QUANTA quanta after the input falls silent gives TAIL_VALUE.
 */
struct tail_node {
	struct webaudio_node node;
	int left;
};

/*
 * The allocations of the graph and the nodes left to succeed before the next
 * fails; -1 lets every one succeed.  Set by the memory check only.
 */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* What the probe node saw of its input last. */
static uint32_t probe_channels;
static int probe_silent;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static void check(int ok, const char *what);
static int allocation_allowed(void);
static void tail_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void pass_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void emit_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void probe_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(uint32_t channels);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_node *pulse_new(struct webaudio_graph *graph, float value, uint32_t quanta);
static void connect(struct webaudio_node *from, struct webaudio_node *to);
static void set_value(struct webaudio_node *node, float value);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static int all_are(const float *samples, float value);
static void check_linger(void);
static void check_linger_loop(void);
static void check_late_source(void);
static struct webaudio_node *buffer_new(struct webaudio_graph *graph, uint32_t channels, uint32_t length, float first, float second, int ramp);
static struct webaudio_node *delay_new(struct webaudio_graph *graph, double longest, float seconds);
static float pattern_at(int64_t frame);
static void check_echo(void);
static void check_in_and_out(void);
static void check_delay_frames(void);
static void check_delay_limits(void);
static void check_delay_change(void);
static void check_delay_channels(void);
static void check_delay_unheard(void);
static void check_delay_memory(void);
static void check_splitter(void);
static void check_merger(void);
static void check_panner(void);
static void check_panner_change(void);
static void check_channel_memory(void);
static struct webaudio_node *emit_new(struct webaudio_graph *graph, uint32_t channels);
static struct webaudio_node *make_new(struct webaudio_graph *graph, const struct webaudio_kind *kind, uint32_t inputs, uint32_t outputs);
static int near(float got, double wanted);

/* A node that sounds on after its input; through it a cycle may not go. */
static const struct webaudio_kind tail_kind = {
	"test-tail", 1, 1, sizeof(struct tail_node), 0, NULL, NULL, tail_process, NULL, 0, 0
};

/* The same, breaking a cycle. */
static const struct webaudio_kind echo_kind = {
	"test-echo", 1, 1, sizeof(struct tail_node), 1, NULL, NULL, tail_process, NULL, 0, 0
};

/* A node that passes its input on and breaks a cycle. */
static const struct webaudio_kind pass_kind = {
	"test-pass", 1, 1, sizeof(struct webaudio_node), 1, NULL, NULL, pass_process, NULL, 0, 0
};

/* A source of channels carrying 1, 2 ... (as many as channel_count). */
static const struct webaudio_kind emit_kind = {
	"test-emit", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, emit_process, NULL, 0, 0
};

/* A node that records what reaches it. */
static const struct webaudio_kind probe_kind = {
	"test-probe", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, probe_process, NULL, 0, 0
};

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

	check_linger();
	check_linger_loop();
	check_late_source();
	check_echo();
	check_in_and_out();
	check_delay_frames();
	check_delay_limits();
	check_delay_change();
	check_delay_channels();
	check_delay_unheard();
	check_delay_memory();
	check_splitter();
	check_merger();
	check_panner();
	check_panner_change();
	check_channel_memory();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for the graph unless the check asked for a failure. */
void *
webaudio_test_malloc(
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return malloc(size);
}

/* Allocates zeroed memory for the graph unless a failure was asked. */
void *
webaudio_test_calloc(
	size_t count,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return calloc(count, size);
}

/* Grows memory for the graph unless a failure was asked. */
void *
webaudio_test_realloc(
	void *pointer,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return realloc(pointer, size);
}

/* Counts down to the failing allocation. */
static int
allocation_allowed(
	void)
{
	/* No failure was asked. */
	if (allocations_left < 0)
		return 1;

	/* The one that fails, and every one after it. */
	if (allocations_left == 0)
		return 0;

	allocations_left--;
	return 1;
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

/* Passes the input on, and sounds on for a while after it falls silent. */
static void
tail_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct tail_node *tail;
	struct webaudio_bus *in;
	struct webaudio_bus *out;
	uint32_t frame;
	int error;

	(void)quantum;

	tail = (struct tail_node *)node;
	in = &node->inputs[0].bus;
	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, 1);
	if (error != 0)
		return;

	/* Sound in starts the tail again. */
	if (!in->silent) {
		webaudio_bus_silence(out);
		webaudio_bus_add(out, in, WEBAUDIO_SPEAKERS);
		tail->left = TAIL_QUANTA;
		webaudio_graph_linger(node);
		return;
	}

	/* The tail, and its end. */
	if (tail->left == 0) {
		webaudio_bus_silence(out);
		return;
	}
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		out->samples[frame] = TAIL_VALUE;
	out->silent = 0;
	tail->left--;
	if (tail->left == 0)
		webaudio_graph_finish(node);
}

/* Copies the input to the output. */
static void
pass_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *in;
	struct webaudio_bus *out;
	int error;

	(void)quantum;

	in = &node->inputs[0].bus;
	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, in->channels);
	if (error != 0)
		return;
	webaudio_bus_silence(out);
	webaudio_bus_add(out, in, WEBAUDIO_DISCRETE);
}

/* Puts 1 on the first channel, 2 on the second, and so on. */
static void
emit_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *out;
	uint32_t channel;
	uint32_t frame;
	int error;

	(void)quantum;

	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, node->channel_count);
	if (error != 0)
		return;
	for (channel = 0; channel < out->channels; channel++) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
			out->samples[channel * WEBAUDIO_QUANTUM + frame] = (float)(channel + 1);
	}
	out->silent = 0;
}

/* Records the input's channels and silence, and passes it on. */
static void
probe_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	probe_channels = node->inputs[0].bus.channels;
	probe_silent = node->inputs[0].bus.silent;
	pass_process(node, quantum);
}

/* Makes a graph, ending the test where that fails. */
static struct webaudio_graph *
graph_new(
	uint32_t channels)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(RATE, channels, &graph);
	if (error != 0) {
		printf("FAIL graph create %d\n", error);
		exit(1);
	}
	return graph;
}

/* Makes a node, ending the test where that fails. */
static struct webaudio_node *
node_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_create(graph, kind, &node);
	if (error != 0) {
		printf("FAIL node create %d\n", error);
		exit(1);
	}
	return node;
}

/* A constant source of one value that sounds for that many quanta from now. */
static struct webaudio_node *
pulse_new(
	struct webaudio_graph *graph,
	float value,
	uint32_t quanta)
{
	struct webaudio_node *node;
	uint64_t frame;
	int error;

	node = node_new(graph, &webaudio_kind_constant);
	set_value(node, value);
	frame = webaudio_graph_frame(graph);
	error = webaudio_source_start(node, 0.0);
	if (error == 0)
		error = webaudio_source_stop(node, (double)(frame + (uint64_t)quanta * WEBAUDIO_QUANTUM) / RATE);
	if (error != 0) {
		printf("FAIL source start %d\n", error);
		exit(1);
	}
	return node;
}

/* Connects the first output of a node to the first input of another. */
static void
connect(
	struct webaudio_node *from,
	struct webaudio_node *to)
{
	int error;

	error = webaudio_connect(from, 0, to, 0);
	if (error != 0) {
		printf("FAIL connect %d\n", error);
		exit(1);
	}
}

/* Sets the first parameter of a node from now on. */
static void
set_value(
	struct webaudio_node *node,
	float value)
{
	int error;

	error = webaudio_param_write(webaudio_node_param(node, 0), value);
	if (error != 0) {
		printf("FAIL param write %d\n", error);
		exit(1);
	}
}

/* Renders one quantum of a stereo graph. */
static void
render(
	struct webaudio_graph *graph,
	float out[2][WEBAUDIO_QUANTUM])
{
	float *channels[2];

	channels[0] = out[0];
	channels[1] = out[1];
	webaudio_graph_render(graph, channels);
}

/* Tells whether every sample of a quantum is value. */
static int
all_are(
	const float *samples,
	float value)
{
	uint32_t frame;

	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (samples[frame] != value)
			return 0;
	}
	return 1;
}

/* A node with sound left is kept and computed after its owner and its source let go, then goes. */
static void
check_linger(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *tail;
	struct webaudio_node *ended;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	tail = node_new(graph, &tail_kind);
	connect(source, tail);
	connect(tail, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(tail);

	render(graph, out);
	check(all_are(out[0], 1.0f), "linger: the input passes");
	check(webaudio_graph_count(graph) == 2, "linger: the source went, the node that sounds stays");
	render(graph, out);
	check(all_are(out[0], TAIL_VALUE), "linger: the tail sounds after the source went");
	render(graph, out);
	render(graph, out);
	check(all_are(out[0], TAIL_VALUE), "linger: to its end");
	check(webaudio_graph_count(graph) == 1, "linger: and the node goes");
	render(graph, out);
	check(all_are(out[0], 0.0f), "linger: then silence");
	webaudio_graph_destroy(graph);

	/* Held: it stays, is not told of, and lingers again when fed again. */
	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	tail = node_new(graph, &tail_kind);
	connect(source, tail);
	connect(tail, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	render(graph, out);
	render(graph, out);
	render(graph, out);
	render(graph, out);
	ended = webaudio_graph_ended(graph);
	check(ended == NULL, "linger: a held node that ran out is not told of");
	check(webaudio_graph_count(graph) == 2, "linger: and stays");
	source = pulse_new(graph, 2.0f, 1);
	connect(source, tail);
	webaudio_node_release(source);
	render(graph, out);
	check(all_are(out[0], 2.0f), "linger: fed again");
	webaudio_node_release(tail);
	render(graph, out);
	check(all_are(out[0], TAIL_VALUE), "linger: it lingers again, released");
	render(graph, out);
	render(graph, out);
	check(webaudio_graph_count(graph) == 1, "linger: and goes at its end");
	webaudio_graph_destroy(graph);
}

/* A loop through a lingering node is kept by it, not collected, and goes when it ends. */
static void
check_linger_loop(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *echo;
	struct webaudio_node *gain;
	float out[2][WEBAUDIO_QUANTUM];
	int quantum;

	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	echo = node_new(graph, &echo_kind);
	gain = node_new(graph, &webaudio_kind_gain);
	set_value(gain, 0.0f);
	connect(source, echo);
	connect(echo, gain);
	connect(gain, echo);
	connect(echo, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(echo);
	webaudio_node_release(gain);

	/* The echo reads the pulse a quantum after it; the gain of 0 keeps the loop silent. */
	render(graph, out);
	check(all_are(out[0], 0.0f), "loop: the input is a quantum late on a cycle");
	check(webaudio_graph_count(graph) == 3, "loop: the source went, the loop stays");
	render(graph, out);
	check(all_are(out[0], 1.0f), "loop: the released source's last quantum arrived");
	for (quantum = 0; quantum < TAIL_QUANTA; quantum++) {
		render(graph, out);
		check(all_are(out[0], TAIL_VALUE), "loop: the tail sounds");
	}
	render(graph, out);
	check(all_are(out[0], 0.0f), "loop: then silence");
	check(webaudio_graph_count(graph) == 1, "loop: and the loop went");
	webaudio_graph_destroy(graph);
}

/* A source that ends and goes is still heard by a node on a cycle, through a node that goes with it. */
static void
check_late_source(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_node *pass;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	gain = node_new(graph, &webaudio_kind_gain);
	set_value(gain, 0.5f);
	pass = node_new(graph, &pass_kind);
	connect(source, gain);
	connect(gain, pass);
	connect(pass, pass);
	connect(pass, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(gain);

	render(graph, out);
	check(webaudio_graph_count(graph) == 2, "late: the source and the gain went after their quantum");
	render(graph, out);
	check(all_are(out[0], 0.5f), "late: what they gave arrived");
	webaudio_node_release(pass);
	render(graph, out);
	webaudio_graph_destroy(graph);
}

/*
 * A running buffer source of that many frames: of one value for each channel
 * (first and second), or, for a ramp, frame i carrying i + 1.
 */
static struct webaudio_node *
buffer_new(
	struct webaudio_graph *graph,
	uint32_t channels,
	uint32_t length,
	float first,
	float second,
	int ramp)
{
	struct webaudio_buffer *buffer;
	struct webaudio_node *node;
	uint32_t frame;
	int error;

	error = webaudio_buffer_create(RATE, channels, length, &buffer);
	if (error != 0) {
		printf("FAIL buffer create %d\n", error);
		exit(1);
	}
	for (frame = 0; frame < length; frame++) {
		buffer->samples[0][frame] = first;
		if (ramp)
			buffer->samples[0][frame] = (float)(frame + 1U);
		if (channels > 1)
			buffer->samples[1][frame] = second;
	}

	node = node_new(graph, &webaudio_kind_buffer_source);
	webaudio_source_set_buffer(node, buffer);
	webaudio_buffer_release(buffer);
	error = webaudio_source_start(node, 0.0);
	if (error != 0) {
		printf("FAIL buffer start %d\n", error);
		exit(1);
	}
	return node;
}

/* A delay made for a longest delay, of so many seconds. */
static struct webaudio_node *
delay_new(
	struct webaudio_graph *graph,
	double longest,
	float seconds)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_make(graph, &webaudio_kind_delay, 0, 0, &longest, &node);
	if (error != 0) {
		printf("FAIL delay create %d\n", error);
		exit(1);
	}
	set_value(node, seconds);
	return node;
}

/* The pattern of the comparison: a value that is different from frame to frame, silence after. */
static float
pattern_at(
	int64_t frame)
{
	if (frame < 0 || frame >= PATTERN_FRAMES)
		return 0.0f;
	return (float)((int)((frame * 7919) % 201) - 100) / 128.0f;
}

/*
 * An impulse into a delay of a quarter of a second fed back through a gain of
 * one half, everything let go at once: an echo every 12000 frames, each half
 * the one before, until it is under -146 dB and the loop is gone.
 */
static void
check_echo(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	struct webaudio_node *gain;
	float out[2][WEBAUDIO_QUANTUM];
	double wanted;
	int64_t frame;
	uint32_t index;
	uint32_t count;
	int bad;
	int echoes;
	int faint;

	graph = graph_new(2);
	source = buffer_new(graph, 1, 1, 1.0f, 0.0f, 0);
	delay = delay_new(graph, ECHO_LONGEST, 0.25f);
	gain = node_new(graph, &webaudio_kind_gain);
	set_value(gain, 0.5f);
	connect(source, delay);
	connect(delay, gain);
	connect(gain, delay);
	connect(delay, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(delay);
	webaudio_node_release(gain);

	/* Renders until only the destination is left, checking every sample against the echoes. */
	frame = 0;
	bad = 0;
	echoes = 0;
	faint = 0;
	count = 4;
	while (count > 1 && frame < 800000) {
		render(graph, out);
		for (index = 0; index < WEBAUDIO_QUANTUM; index++, frame++) {
			wanted = 0.0;
			if (frame > 0 && frame % ECHO_FRAMES == 0)
				wanted = pow(0.5, (double)(frame / ECHO_FRAMES - 1));
			if ((double)out[0][index] != wanted || (double)out[1][index] != wanted)
				bad++;
			if (wanted >= 5.0e-8 && out[0][index] != 0.0f)
				echoes++;
			if (wanted > 0.0 && wanted < 5.0e-8 && out[0][index] != 0.0f)
				faint++;
		}
		count = webaudio_graph_count(graph);
	}
	check(bad == 0, "2: an echo of 1, 0.5, 0.25 ... every 12000 frames, nothing between");
	check(echoes == 25, "2: every echo above -146 dB was heard after its owners were gone");
	check(faint >= 1, "7: an echo under -146 dB is given unchanged while the ring still holds louder ones");
	check(count == 1, "2, 7: and then the loop is gone");
	check(frame >= 26 * ECHO_FRAMES && frame < 31 * ECHO_FRAMES, "7: one longest delay after the last audible echo");
	webaudio_graph_destroy(graph);
}

/*
 * The same delay out of a cycle and on a cycle whose feedback is 0 gives the
 * same samples, bit for bit; out of a cycle, a delay of whole frames gives the
 * input that many frames later.
 */
static void
check_in_and_out(
	void)
{
	static const float times[2] = { 0.01f, 0.0078125f };
	struct webaudio_graph *plain;
	struct webaudio_graph *looped;
	struct webaudio_node *source;
	struct webaudio_node *other;
	struct webaudio_node *delay;
	struct webaudio_node *cycled;
	struct webaudio_node *gain;
	struct webaudio_buffer *buffer;
	float out[2][WEBAUDIO_QUANTUM];
	float back[2][WEBAUDIO_QUANTUM];
	int64_t frame;
	uint32_t index;
	int quantum;
	int round;
	int different;
	int wrong;
	int heard;
	int same;
	int error;

	for (round = 0; round < 2; round++) {
		plain = graph_new(2);
		looped = graph_new(2);
		source = buffer_new(plain, 1, PATTERN_FRAMES, 0.0f, 0.0f, 0);
		other = buffer_new(looped, 1, PATTERN_FRAMES, 0.0f, 0.0f, 0);
		error = webaudio_buffer_create(RATE, 1, PATTERN_FRAMES, &buffer);
		if (error != 0) {
			printf("FAIL buffer create %d\n", error);
			exit(1);
		}
		for (frame = 0; frame < PATTERN_FRAMES; frame++)
			buffer->samples[0][frame] = pattern_at(frame);
		webaudio_source_set_buffer(source, buffer);
		webaudio_source_set_buffer(other, buffer);
		webaudio_buffer_release(buffer);
		delay = delay_new(plain, 0.01, times[round]);
		cycled = delay_new(looped, 0.01, times[round]);
		gain = node_new(looped, &webaudio_kind_gain);
		set_value(gain, 0.0f);
		connect(source, delay);
		connect(delay, webaudio_graph_destination(plain));
		connect(other, cycled);
		connect(cycled, gain);
		connect(gain, cycled);
		connect(cycled, webaudio_graph_destination(looped));
		webaudio_node_release(source);
		webaudio_node_release(other);

		different = 0;
		wrong = 0;
		heard = 0;
		frame = 0;
		for (quantum = 0; quantum < 20; quantum++) {
			render(plain, out);
			render(looped, back);
			same = memcmp(out, back, sizeof(out));
			if (same != 0)
				different++;
			for (index = 0; index < WEBAUDIO_QUANTUM; index++, frame++) {
				if (out[0][index] != 0.0f)
					heard++;
				if (round == 1 && out[0][index] != pattern_at(frame - 375))
					wrong++;
			}
		}
		check(different == 0 && heard > 900, "2 (#2): in a cycle of no feedback and out of one, bit for bit the same");
		if (round == 1)
			check(wrong == 0, "2 (#2): and exactly the input 375 frames later, no quantum more or less");
		webaudio_graph_destroy(plain);
		webaudio_graph_destroy(looped);
	}
}

/* A delay between two frames reads the line between them; a delay of 0 is the input itself. */
static void
check_delay_frames(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	float out[2][WEBAUDIO_QUANTUM];
	int wrong;
	uint32_t index;
	float wanted;

	/* 2^-10 seconds is 46.875 frames. */
	graph = graph_new(2);
	source = buffer_new(graph, 1, 1, 1.0f, 0.0f, 0);
	delay = delay_new(graph, 1.0, 0.0009765625f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	render(graph, out);
	wrong = 0;
	for (index = 0; index < WEBAUDIO_QUANTUM; index++) {
		wanted = 0.0f;
		if (index == 46)
			wanted = 0.125f;
		if (index == 47)
			wanted = 0.875f;
		if (out[0][index] != wanted)
			wrong++;
	}
	check(wrong == 0, "3: a delay between frames is a straight line between them");
	webaudio_graph_destroy(graph);

	graph = graph_new(2);
	source = buffer_new(graph, 1, 1, 1.0f, 0.0f, 0);
	delay = delay_new(graph, 1.0, 0.0f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	render(graph, out);
	check(out[0][0] == 1.0f && out[0][1] == 0.0f, "3: a delay of 0 is the input");
	webaudio_graph_destroy(graph);

	/* On a cycle, a delay of 0 is one quantum. */
	graph = graph_new(2);
	source = buffer_new(graph, 1, 1, 1.0f, 0.0f, 0);
	delay = delay_new(graph, 1.0, 0.0f);
	connect(source, delay);
	connect(delay, delay);
	connect(delay, webaudio_graph_destination(graph));
	render(graph, out);
	check(all_are(out[0], 0.0f), "4: on a cycle nothing comes within the quantum");
	render(graph, out);
	check(out[0][0] == 1.0f && out[0][1] == 0.0f, "4: it comes 128 frames later");
	webaudio_graph_destroy(graph);
}

/* A delay is held to the longest it was made for, which is checked. */
static void
check_delay_limits(
	void)
{
	static const double refused[4] = { 0.0, -1.0, 180.0, NAN };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t index;
	int64_t frame;
	int64_t first;
	int error;
	int ok;

	/* Asked for 1 second of a longest 0.01, it gives 480 frames. */
	graph = graph_new(2);
	source = buffer_new(graph, 1, 1, 1.0f, 0.0f, 0);
	delay = delay_new(graph, 0.01, 1.0f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	first = -1;
	frame = 0;
	while (frame < 1024) {
		render(graph, out);
		for (index = 0; index < WEBAUDIO_QUANTUM; index++, frame++) {
			if (first < 0 && out[0][index] != 0.0f)
				first = frame;
		}
	}
	check(first == 480, "5: the delay is held to the longest");
	webaudio_graph_destroy(graph);

	/* The longest is above 0 and below 180 seconds. */
	graph = graph_new(2);
	ok = 1;
	for (index = 0; index < 4; index++) {
		error = webaudio_node_make(graph, &webaudio_kind_delay, 0, 0, &refused[index], &delay);
		if (error != ERANGE || delay != NULL)
			ok = 0;
	}
	check(ok && webaudio_graph_count(graph) == 1, "5: a longest out of range is ERANGE");

	/* Made with no setting, the longest is a second. */
	source = buffer_new(graph, 1, 1, 1.0f, 0.0f, 0);
	delay = node_new(graph, &webaudio_kind_delay);
	set_value(delay, 1.0f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	first = -1;
	frame = 0;
	while (frame < 48128) {
		render(graph, out);
		for (index = 0; index < WEBAUDIO_QUANTUM; index++, frame++) {
			if (first < 0 && out[0][index] != 0.0f)
				first = frame;
		}
	}
	check(first == 48000, "5: the default longest is a second");
	webaudio_graph_destroy(graph);
}

/* delayTime changes within a quantum, frame by frame. */
static void
check_delay_change(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t index;
	int64_t frame;
	int64_t behind;
	float wanted;
	int wrong;
	int error;

	/* A ramp of frame + 1: 375 frames behind until frame 1088, 750 after. */
	graph = graph_new(2);
	source = buffer_new(graph, 1, 4000, 0.0f, 0.0f, 1);
	delay = delay_new(graph, 0.02, 0.0078125f);
	error = webaudio_param_set(webaudio_node_param(delay, 0), 0.015625f, 1088.0 / RATE);
	check(error == 0, "3: a change of delayTime scheduled");
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	wrong = 0;
	frame = 0;
	while (frame < 2048) {
		render(graph, out);
		for (index = 0; index < WEBAUDIO_QUANTUM; index++, frame++) {
			behind = 375;
			if (frame >= 1088)
				behind = 750;
			wanted = 0.0f;
			if (frame >= behind)
				wanted = (float)(frame - behind + 1);
			if (out[0][index] != wanted)
				wrong++;
		}
	}
	check(wrong == 0, "3: delayTime is read for each frame");
	webaudio_graph_destroy(graph);
}

/* The delay's channels follow the input, keep what is in it, and keep its own while the input is silent. */
static void
check_delay_channels(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	float out[2][WEBAUDIO_QUANTUM];
	int quantum;
	int error;

	/* Stereo 1 and 2, then mono 1: the stereo in the ring becomes their mean. */
	graph = graph_new(2);
	source = node_new(graph, &emit_kind);
	error = webaudio_node_set_channels(source, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	check(error == 0, "6: a stereo source");
	delay = delay_new(graph, 1.0, 0.0078125f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	render(graph, out);
	(void)webaudio_node_set_channels(source, 1, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	render(graph, out);
	render(graph, out);
	render(graph, out);
	check(out[0][0] == 1.5f && out[1][0] == 1.5f, "6: a change to mono mixes what is in the ring");
	webaudio_graph_destroy(graph);

	/* Mono 1, then stereo: what is in the ring goes to both. */
	graph = graph_new(2);
	source = node_new(graph, &emit_kind);
	(void)webaudio_node_set_channels(source, 1, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	delay = delay_new(graph, 1.0, 0.0078125f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	render(graph, out);
	(void)webaudio_node_set_channels(source, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	render(graph, out);
	render(graph, out);
	render(graph, out);
	check(out[0][0] == 1.0f && out[1][0] == 1.0f, "6: a change to stereo copies the mono in the ring to both");
	webaudio_graph_destroy(graph);

	/* A stereo sound that ended keeps its two sides to the end of the tail. */
	graph = graph_new(2);
	source = buffer_new(graph, 2, WEBAUDIO_QUANTUM, 0.5f, -0.25f, 0);
	delay = delay_new(graph, 0.02, 0.0078125f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	for (quantum = 0; quantum < 4; quantum++)
		render(graph, out);
	check(out[0][0] == 0.5f && out[1][0] == -0.25f, "6: the tail of a stereo sound stays stereo after its source");

	/* After the tail the ring takes the silent input's one channel. */
	for (quantum = 0; quantum < 20; quantum++)
		render(graph, out);
	check(all_are(out[0], 0.0f) && all_are(out[1], 0.0f), "6: and then silence");
	webaudio_graph_destroy(graph);
}

/*
 * A delay gives one channel of silence while every frame it reads is before
 * the sound that came in: at its start, after a longer delayTime, and again
 * for the next sound once it has fallen silent.
 */
static void
check_delay_unheard(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	struct webaudio_node *probe;
	float out[2][WEBAUDIO_QUANTUM];
	int quantum;
	int error;
	int mono;

	/* Stereo from frame 0 into a delay of 375 frames: quanta 0 and 1 read frames -375 to -120. */
	graph = graph_new(2);
	source = node_new(graph, &emit_kind);
	(void)webaudio_node_set_channels(source, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	delay = delay_new(graph, 2.0, 0.0078125f);
	probe = node_new(graph, &probe_kind);
	connect(source, delay);
	connect(delay, probe);
	connect(probe, webaudio_graph_destination(graph));
	render(graph, out);
	check(probe_channels == 1 && probe_silent, "10: the first quantum of a delay is one channel of silence");
	render(graph, out);
	check(probe_channels == 1 && probe_silent, "10: and the second, which reads before the sound");
	render(graph, out);
	check(probe_channels == 2 && !probe_silent, "10: the quantum that reads frame 0 has the sound's channels");
	check(out[0][119] == 1.0f && out[1][119] == 2.0f && out[0][118] == 0.0f, "10: at frame 375");

	/* A delay of one second from frame 1024 reads long before frame 0 again. */
	error = webaudio_param_set(webaudio_node_param(delay, 0), 1.0f, 1024.0 / RATE);
	check(error == 0, "10: a longer delayTime scheduled");
	for (quantum = 3; quantum < 8; quantum++)
		render(graph, out);
	check(probe_channels == 2, "10: still the sound's channels at frame 896");
	render(graph, out);
	check(probe_channels == 1 && probe_silent, "10: and one channel of silence once it reads before the sound");
	webaudio_graph_destroy(graph);

	/* A sound of one quantum, its tail, and another: the second starts as one channel again. */
	graph = graph_new(2);
	delay = delay_new(graph, 0.02, 0.0078125f);
	probe = node_new(graph, &probe_kind);
	connect(delay, probe);
	connect(probe, webaudio_graph_destination(graph));
	source = buffer_new(graph, 2, WEBAUDIO_QUANTUM, 0.5f, -0.25f, 0);
	connect(source, delay);
	webaudio_node_release(source);
	for (quantum = 0; quantum < 24; quantum++)
		render(graph, out);
	source = buffer_new(graph, 2, WEBAUDIO_QUANTUM, 0.5f, -0.25f, 0);
	connect(source, delay);
	webaudio_node_release(source);
	mono = 1;
	for (quantum = 0; quantum < 2; quantum++) {
		render(graph, out);
		if (probe_channels != 1 || !probe_silent)
			mono = 0;
	}
	check(mono, "10: a new sound after the tail is one channel of silence first");
	render(graph, out);
	check(probe_channels == 2 && !probe_silent, "10: then its two channels");
	webaudio_graph_destroy(graph);
}

/* A delay that cannot be made is ENOMEM; a ring that cannot grow is silence for a quantum. */
static void
check_delay_memory(
	void)
{
	static const double longest = 0.02;
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *delay;
	struct webaudio_node *made;
	float out[2][WEBAUDIO_QUANTUM];
	int error;
	int at;
	int refused;
	int created;

	graph = graph_new(2);
	refused = 0;
	created = 0;
	for (at = 0; at < 32; at++) {
		allocations_left = at;
		error = webaudio_node_make(graph, &webaudio_kind_delay, 0, 0, &longest, &made);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
			webaudio_node_release(made);
		}
	}
	check(refused > 0 && created > 0 && refused + created == 32, "11: a delay is made whole or ENOMEM");
	check(webaudio_graph_count(graph) == 1, "11: and leaves nothing");

	/* Stereo, then mono, then stereo again with no memory for the ring. */
	source = node_new(graph, &emit_kind);
	(void)webaudio_node_set_channels(source, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	delay = delay_new(graph, longest, 0.0f);
	connect(source, delay);
	connect(delay, webaudio_graph_destination(graph));
	render(graph, out);
	(void)webaudio_node_set_channels(source, 1, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	render(graph, out);
	(void)webaudio_node_set_channels(source, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	allocations_left = 0;
	render(graph, out);
	allocations_left = -1;
	check(all_are(out[0], 0.0f) && all_are(out[1], 0.0f), "11: a ring that cannot grow is silence");
	render(graph, out);
	check(all_are(out[0], 1.0f) && all_are(out[1], 2.0f), "11: and sounds once it can");
	webaudio_graph_destroy(graph);
}

/* A test source of so many channels carrying 1, 2 ... */
static struct webaudio_node *
emit_new(
	struct webaudio_graph *graph,
	uint32_t channels)
{
	struct webaudio_node *node;

	node = node_new(graph, &emit_kind);
	(void)webaudio_node_set_channels(node, channels, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	return node;
}

/* Makes a node with numbers of inputs and outputs, ending the test where that fails. */
static struct webaudio_node *
make_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind,
	uint32_t inputs,
	uint32_t outputs)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_make(graph, kind, inputs, outputs, NULL, &node);
	if (error != 0) {
		printf("FAIL node make %d\n", error);
		exit(1);
	}
	return node;
}

/* Tells whether a sample is a value worked out in double, to a float's precision. */
static int
near(
	float got,
	double wanted)
{
	double difference;

	difference = fabs((double)got - wanted);
	if (difference > 1.0e-6)
		return 0;
	return 1;
}

/* A splitter gives each channel of its input an output, silence past them; a merger puts them back. */
static void
check_splitter(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *splitter;
	struct webaudio_node *merger;
	struct webaudio_node *other;
	float samples[4][WEBAUDIO_QUANTUM];
	float *channels[4];
	uint32_t index;
	int error;

	/* Stereo 1 and 2 split four ways and merged back in reverse order. */
	graph = graph_new(4);
	source = emit_new(graph, 2);
	splitter = make_new(graph, &webaudio_kind_splitter, 0, 4);
	merger = make_new(graph, &webaudio_kind_merger, 4, 0);
	connect(source, splitter);
	for (index = 0; index < 4; index++) {
		error = webaudio_connect(splitter, index, merger, 3U - index);
		if (error != 0) {
			printf("FAIL connect %d\n", error);
			exit(1);
		}
	}
	connect(merger, webaudio_graph_destination(graph));
	for (index = 0; index < 4; index++)
		channels[index] = samples[index];
	webaudio_graph_render(graph, channels);
	check(all_are(samples[3], 1.0f) && all_are(samples[2], 2.0f), "8: each channel on its own output");
	check(all_are(samples[1], 0.0f) && all_are(samples[0], 0.0f), "8: a channel the input has not is silent");
	webaudio_graph_destroy(graph);

	/* Six outputs where no number is given, and up to 32. */
	graph = graph_new(2);
	splitter = node_new(graph, &webaudio_kind_splitter);
	other = node_new(graph, &probe_kind);
	error = webaudio_connect(splitter, 5, other, 0);
	check(error == 0, "8: six outputs by default");
	error = webaudio_connect(splitter, 6, other, 0);
	check(error == ERANGE, "8: and no seventh");
	splitter = make_new(graph, &webaudio_kind_splitter, 0, 32);
	error = webaudio_connect(splitter, 31, other, 0);
	check(error == 0, "8: 32 outputs when asked");
	error = webaudio_node_make(graph, &webaudio_kind_splitter, 0, 33, NULL, &splitter);
	check(error == ERANGE && splitter == NULL, "8: 33 is ERANGE");
	webaudio_graph_destroy(graph);
}

/* A merger makes its channels from its inputs, silence where none comes. */
static void
check_merger(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *merger;
	struct webaudio_node *probe;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	/* Nothing connected: two channels of silence, marked silent. */
	graph = graph_new(2);
	merger = make_new(graph, &webaudio_kind_merger, 2, 0);
	probe = node_new(graph, &probe_kind);
	connect(merger, probe);
	connect(probe, webaudio_graph_destination(graph));
	render(graph, out);
	check(probe_channels == 2 && probe_silent == 1, "9: nothing in, silence marked so");

	/* Stereo 1 and 2 into the second input: mixed to 1.5 on the right, the left silent. */
	source = emit_new(graph, 2);
	error = webaudio_connect(source, 0, merger, 1);
	check(error == 0, "9: connect to the second input");
	render(graph, out);
	check(probe_channels == 2 && probe_silent == 0, "9: the merged output sounds");
	check(all_are(out[0], 0.0f) && all_are(out[1], 1.5f), "9: an input mixed to mono, an unconnected one silent");

	/* Gone again: the channel falls silent and the mark comes back. */
	webaudio_node_release(source);
	render(graph, out);
	check(probe_silent == 1 && all_are(out[1], 0.0f), "9: silent again once the source went");
	webaudio_graph_destroy(graph);
}

/* The stereo panner's equal-power gains for mono and stereo inputs. */
static void
check_panner(
	void)
{
	static const float pans[5] = { 0.0f, -1.0f, 1.0f, -0.5f, 0.5f };
	static const double mono_left[5] = { 0.70710678118654752, 1.0, 0.0, 0.92387953251128676, 0.38268343236508977 };
	static const double mono_right[5] = { 0.70710678118654752, 0.0, 1.0, 0.38268343236508977, 0.92387953251128676 };
	static const double stereo_left[5] = { 1.0, 3.0, 0.0, 2.41421356237309505, 0.70710678118654752 };
	static const double stereo_right[5] = { 2.0, 0.0, 3.0, 1.41421356237309505, 2.70710678118654752 };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *panner;
	struct webaudio_node *probe;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t channels;
	uint32_t index;
	const double *left;
	const double *right;
	int ok;

	for (channels = 1; channels <= 2; channels++) {
		graph = graph_new(2);
		source = emit_new(graph, channels);
		panner = node_new(graph, &webaudio_kind_stereo_panner);
		probe = node_new(graph, &probe_kind);
		connect(source, panner);
		connect(panner, probe);
		connect(probe, webaudio_graph_destination(graph));
		left = mono_left;
		right = mono_right;
		if (channels == 2) {
			left = stereo_left;
			right = stereo_right;
		}

		ok = 1;
		for (index = 0; index < 5; index++) {
			set_value(panner, pans[index]);
			render(graph, out);
			if (probe_channels != 2 || !near(out[0][0], left[index]) || !near(out[1][0], right[index]))
				ok = 0;
			if (!near(out[0][127], left[index]) || !near(out[1][127], right[index]))
				ok = 0;
		}
		check(ok, "10: the equal-power gains, always two channels");

		/* The source goes: silence, still two channels and marked silent. */
		webaudio_node_release(source);
		render(graph, out);
		check(probe_silent == 1 && all_are(out[0], 0.0f) && all_are(out[1], 0.0f), "10: silence in is silence out");
		webaudio_graph_destroy(graph);
	}
}

/* pan is read frame by frame. */
static void
check_panner_change(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *panner;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	/* A straight line from -1 at frame 0 to 1 at frame 128. */
	graph = graph_new(2);
	source = emit_new(graph, 1);
	panner = node_new(graph, &webaudio_kind_stereo_panner);
	connect(source, panner);
	connect(panner, webaudio_graph_destination(graph));
	error = webaudio_param_set(webaudio_node_param(panner, 0), -1.0f, 0.0);
	if (error == 0)
		error = webaudio_param_linear(webaudio_node_param(panner, 0), 1.0f, 128.0 / RATE);
	check(error == 0, "10: a ramp of pan scheduled");
	render(graph, out);
	check(out[0][0] == 1.0f && out[1][0] == 0.0f, "10: all left at the start");
	check(near(out[0][32], 0.92387953251128676) && near(out[1][32], 0.38268343236508977), "10: a quarter of the way");
	check(near(out[0][64], 0.70710678118654752) && near(out[1][64], 0.70710678118654752), "10: the middle half way");
	webaudio_graph_destroy(graph);
}

/* The channel nodes are made whole or not at all, and a merger with no room is silent for a quantum. */
static void
check_channel_memory(
	void)
{
	const struct webaudio_kind *kinds[3];
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *merger;
	struct webaudio_node *made;
	float out[2][WEBAUDIO_QUANTUM];
	int error;
	int at;
	int kind;
	int refused;
	int created;

	kinds[0] = &webaudio_kind_splitter;
	kinds[1] = &webaudio_kind_merger;
	kinds[2] = &webaudio_kind_stereo_panner;
	graph = graph_new(2);
	for (kind = 0; kind < 3; kind++) {
		refused = 0;
		created = 0;
		for (at = 0; at < 32; at++) {
			allocations_left = at;
			error = webaudio_node_create(graph, kinds[kind], &made);
			allocations_left = -1;
			if (error == ENOMEM) {
				refused++;
			} else if (error == 0) {
				created++;
				webaudio_node_release(made);
			}
		}
		check(refused > 0 && created > 0 && refused + created == 32, "11: a channel node is made whole or ENOMEM");
	}
	check(webaudio_graph_count(graph) == 1, "11: and leaves nothing");

	/* The merger's output grows at its first quantum. */
	source = emit_new(graph, 1);
	merger = node_new(graph, &webaudio_kind_merger);
	connect(source, merger);
	connect(merger, webaudio_graph_destination(graph));
	allocations_left = 0;
	render(graph, out);
	allocations_left = -1;
	check(all_are(out[0], 0.0f), "11: a merger with no room is silent");
	render(graph, out);
	check(all_are(out[0], 1.0f), "11: and sounds once it has");
	webaudio_graph_destroy(graph);
}
