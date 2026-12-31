/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The convolver node of Web Audio (effect.h): its input put through an
 * impulse response, the sound of a room or of a body of an instrument, by
 * the convolution of convolve.c.
 *
 * A response is made ready on the caller's thread and then takes the old
 * one's place with the graph held only for the swap, so the sound's thread
 * never waits for it.  While the input is heard, or the response still
 * gives sound, the node lingers, so that the tail is heard to its end after
 * the sources and their owners are gone.
 *
 * With no response the node gives one channel of silence.  Else it gives one
 * channel only where the input and the response are of one channel.
 */

#include "webaudio/effect.h"
#include "webaudio/convolve.h"
#include "webaudio/node.h"
#include "webaudio/source.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The specification's calibration of a normalized response: its gain, its rate, and the least power. */
#define CONVOLVER_CALIBRATION		0.00125
#define CONVOLVER_CALIBRATION_RATE	44100.0
#define CONVOLVER_LEAST_POWER		0.000125

/*
 * A convolver node: the response made ready, the convolution running with it
 * and the response's channels.  The two pointers are NULL together for no
 * response, and both are read and replaced with the graph's lock held.
 */
struct convolver_node {
	struct webaudio_node node;
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	uint32_t channels;			/* of the response */
};

static int convolver_open(struct webaudio_node *node);
static void convolver_close(struct webaudio_node *node);
static void convolver_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static double convolver_scale(const struct webaudio_buffer *response);
static void convolver_drop(struct webaudio_response *response, struct webaudio_convolve *convolve);
static void convolver_mute(struct webaudio_node *node);

const struct webaudio_kind webaudio_kind_convolver = {
	"convolver", 1, 1, sizeof(struct convolver_node), 0, convolver_open, convolver_close, convolver_process, NULL, 0, 0
};

/*
 * Gives a convolver its impulse response, copied, or takes it away when
 * response is NULL.
 *
 * The response is made ready here, before the graph is held: its spectra
 * take a while for a long response.  What the old response was still giving
 * is dropped.  A response that cannot be made leaves the old one.
 */
int
webaudio_convolver_set(
	struct webaudio_node *node,
	const struct webaudio_buffer *response,
	int normalize)
{
	struct convolver_node *convolver;
	struct webaudio_response *made;
	struct webaudio_response *old;
	struct webaudio_convolve *running;
	struct webaudio_convolve *stopped;
	uint32_t channels;
	double scale;
	int error;

	/* Only a convolver has a response. */
	if (node->kind != &webaudio_kind_convolver)
		return EINVAL;

	/* Makes the new response ready and starts a convolution with it. */
	made = NULL;
	running = NULL;
	channels = 0;
	if (response != NULL) {
		/* A response has one, two or four channels and at least one frame. */
		channels = response->channels;
		if (channels != 1U && channels != 2U && channels != 4U)
			return EINVAL;
		if (response->length == 0U)
			return EINVAL;

		/* The loudness is evened only when asked. */
		scale = 1.0;
		if (normalize)
			scale = convolver_scale(response);

		error = webaudio_response_create((const float *const *)response->samples, channels, response->length, scale, &made);
		if (error != 0)
			return error;
		error = webaudio_convolve_create(made, &running);
		if (error != 0) {
			webaudio_response_destroy(made);
			return error;
		}
	}

	/* The next quantum is convolved with the new response. */
	convolver = (struct convolver_node *)node;
	webaudio_graph_lock(node->graph);

	old = convolver->response;
	stopped = convolver->convolve;
	convolver->response = made;
	convolver->convolve = running;
	convolver->channels = channels;

	/* What was sounding is gone; sound that comes in with the next quantum takes the end back. */
	if (node->lingering)
		webaudio_graph_finish(node);

	webaudio_graph_unlock(node->graph);

	convolver_drop(old, stopped);

	/* Succeeded: the node has the response. */
	return 0;
}

/* A new convolver takes at most two channels, mixed by the speakers rules, and has no response. */
static int
convolver_open(
	struct webaudio_node *node)
{
	node->channel_count = 2;
	node->count_mode = WEBAUDIO_COUNT_CLAMPED_MAX;
	node->interpretation = WEBAUDIO_SPEAKERS;

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Frees the response and the convolution. */
static void
convolver_close(
	struct webaudio_node *node)
{
	struct convolver_node *convolver;

	convolver = (struct convolver_node *)node;
	convolver_drop(convolver->response, convolver->convolve);
}

/* Convolves one quantum, and lingers while the input is heard or the response gives sound. */
static void
convolver_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	float sound[2U * WEBAUDIO_QUANTUM];
	struct convolver_node *convolver;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	const float *left;
	const float *right;
	uint32_t channels;
	uint32_t count;
	uint32_t index;
	int apart;
	int audible;
	int silent;
	int error;

	(void)quantum;
	convolver = (struct convolver_node *)node;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* The input goes through the response; even a sound too faint to be heard goes in. */
	channels = 0;
	if (convolver->convolve != NULL) {
		left = NULL;
		right = NULL;
		if (!input->silent) {
			left = input->samples;
			if (input->channels > 1U)
				right = input->samples + WEBAUDIO_QUANTUM;
		}

		/* A mono input read discrete leaves the right silent for a response of one channel. */
		apart = 0;
		if (node->interpretation == WEBAUDIO_DISCRETE && convolver->channels == 1U)
			apart = 1;
		channels = webaudio_convolve_run(convolver->convolve, left, right, apart, sound);
	}

	/*
	 * Keeps the node while sound comes in or comes out, and ends it after;
	 * an end asked by a change of response does not count against new
	 * sound.
	 */
	audible = webaudio_bus_audible(input);
	if (convolver->convolve != NULL && (audible || channels != 0U)) {
		node->finished = 0;
		webaudio_graph_linger(node);
	} else if (node->lingering) {
		webaudio_graph_finish(node);
	}

	/* Silence is one channel. */
	count = channels;
	if (count == 0U)
		count = 1U;
	error = webaudio_bus_set(output, count);
	if (error != 0) {
		convolver_mute(node);
		return;
	}
	if (channels == 0U) {
		webaudio_bus_silence(output);
		return;
	}
	memcpy(output->samples, sound, (size_t)channels * WEBAUDIO_QUANTUM * sizeof(float));

	/* An output of zeros is marked silent, so that what it feeds need not work. */
	silent = 1;
	for (index = 0; index < channels * WEBAUDIO_QUANTUM; index++) {
		if (output->samples[index] != 0.0f) {
			silent = 0;
			break;
		}
	}
	output->silent = silent;
}

/* The specification's scale of a response: an even loudness, whatever its samples are. */
static double
convolver_scale(
	const struct webaudio_buffer *response)
{
	double sum;
	double sample;
	double power;
	double scale;
	uint32_t channel;
	uint32_t frame;
	int finite;

	/* The root of the mean of the squares of every sample of every channel. */
	sum = 0.0;
	for (channel = 0; channel < response->channels; channel++) {
		for (frame = 0; frame < response->length; frame++) {
			sample = (double)response->samples[channel][frame];
			sum += sample * sample;
		}
	}
	power = sqrt(sum / ((double)response->channels * (double)response->length));

	/* A response of almost nothing is not made loud without end. */
	finite = isfinite(power);
	if (!finite || power < CONVOLVER_LEAST_POWER)
		power = CONVOLVER_LEAST_POWER;

	/* The calibration, made for the buffer's rate. */
	scale = CONVOLVER_CALIBRATION / power * (CONVOLVER_CALIBRATION_RATE / response->rate);

	/* Four channels give two paths into each side. */
	if (response->channels == 4U)
		scale *= 0.5;

	/* Reports the scale. */
	return scale;
}

/* Frees a convolution and then its response; either may be none. */
static void
convolver_drop(
	struct webaudio_response *response,
	struct webaudio_convolve *convolve)
{
	/* The convolution reads the response, so it goes first. */
	if (convolve != NULL)
		webaudio_convolve_destroy(convolve);
	if (response != NULL)
		webaudio_response_destroy(response);
}

/* Makes the output one channel of silence. */
static void
convolver_mute(
	struct webaudio_node *node)
{
	struct webaudio_bus *output;
	int error;

	/* One channel always fits, as every bus holds one from the start. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);
}
