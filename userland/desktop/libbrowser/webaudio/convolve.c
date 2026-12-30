/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The convolution of Web Audio (convolve.h), by overlap-save in three stages
 * of growing blocks, each a stretch of the impulse response cut into parts of
 * the stage's block.
 *
 * Stage 0 takes blocks of one quantum and works all of each in its quantum,
 * so nothing is late.  A stage of longer blocks begins two of its blocks into
 * the response, so that the output a block of input takes part in is first
 * needed a whole block after that input is complete; its work (the transform
 * of the block, the sums of the parts and the transform back) is spread over
 * the quanta between.
 *
 * Each stage keeps the spectra of the latest blocks, one for each part of the
 * response it holds.  The left and right of a block are transformed at once,
 * the left as the real part and the right as the imaginary, and only the
 * bins 0 to the block's size are kept.  Silent blocks are neither transformed
 * nor summed, and a stage with none left gives nothing.
 */

#include "webaudio/convolve.h"
#include "webaudio/fourier.h"
#include "webaudio/graph.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The stages of the longest response. */
#define CONVOLVE_STAGES		3U

/* The frames of silence past the response before the state is all forgotten: two of the longest blocks. */
#define CONVOLVE_DRAIN		(2U * 8192U)

/* The marks of a block of input: it holds sound, and its left and right differ. */
#define CONVOLVE_SOUND		1U
#define CONVOLVE_STEREO		2U

/* The stretch of a response one stage takes, in parts of its block. */
struct convolve_plan {
	uint32_t block;		/* frames of a part and of a block of input */
	uint32_t start;		/* the first frame of the response the stage takes */
	uint32_t most;		/* parts at the most */
};

/* One way a channel of input goes through a channel of response into a channel of output. */
struct convolve_path {
	uint32_t input;
	uint32_t response;
	uint32_t output;
};

/*
 * A response made ready: for each stage, the spectra of its parts, made once
 * and only read after.  The spectra are part after part, channel after
 * channel, the bins 0 to the block's size, a real and an imaginary each, and
 * are already scaled, with the transform's size divided out.
 */
struct webaudio_response {
	uint32_t channels;
	uint32_t length;
	uint32_t stages;
	uint32_t parts[CONVOLVE_STAGES];
	float *spectra[CONVOLVE_STAGES];
};

/*
 * One stage of a running convolution.  input is the previous block and the one
 * coming in, of left and then of right.  history is the spectra of the latest
 * blocks as a ring of parts entries, newest the last written, with their marks
 * beside.  play holds the block being given and next the one being made; both
 * are left and then right.
 */
struct convolve_stage {
	uint32_t block;
	uint32_t parts;
	const float *spectra;		/* the response's */
	float *input;			/* 2 channels of 2 blocks */
	float *history;			/* parts entries of 2 channels of bins pairs */
	unsigned char *marks;		/* of each entry of the history */
	double *sum;			/* 2 channels of bins pairs */
	float *play;			/* 2 channels of a block */
	float *next;
	uint32_t newest;
	uint32_t play_channels;		/* 0, 1 or 2: what play holds, 0 being silence */
	uint32_t next_channels;
	int sound[2];			/* whether the previous and the coming block hold sound */
	int stereo[2];			/* and whether their sides differ */
	int live;			/* a block of the history holds sound */
	int mono;			/* and none of them differs between sides */
};

/*
 * A running convolution: its stages, the quantum it is at (which places the
 * stages' work), how long the input has been silent, and the place the
 * transforms work in.
 */
struct webaudio_convolve {
	const struct webaudio_response *response;
	struct convolve_stage stage[CONVOLVE_STAGES];
	uint32_t stages;
	uint64_t quantum;
	uint64_t quiet;			/* frames of silence since the last sound, while not idle */
	int idle;			/* nothing is inside: silence in gives silence at once */
	double *real;			/* the longest transform's points */
	double *imaginary;
};

/* The stretches of a response the stages take, in order. */
static const struct convolve_plan convolve_plans[CONVOLVE_STAGES] = {
	{ 128U, 0U, 16U },
	{ 1024U, 2048U, 14U },
	{ 8192U, 16384U, UINT32_MAX }
};

/* The paths of a response of one channel, the first alone while the input's sides are the same. */
static const struct convolve_path convolve_paths_one[] = {
	{ 0U, 0U, 0U },
	{ 1U, 0U, 1U }
};

/* The paths of a response of two channels: each side through its own. */
static const struct convolve_path convolve_paths_two[] = {
	{ 0U, 0U, 0U },
	{ 1U, 1U, 1U }
};

/* The paths of a response of four channels: each side into both. */
static const struct convolve_path convolve_paths_four[] = {
	{ 0U, 0U, 0U },
	{ 1U, 2U, 0U },
	{ 0U, 1U, 1U },
	{ 1U, 3U, 1U }
};

static int response_stage(struct webaudio_response *response, const float *const *samples, double scale, uint32_t stage, double *real, double *imaginary);
static int convolve_stage_create(struct convolve_stage *stage, const struct webaudio_response *response, uint32_t index);
static void convolve_stage_destroy(struct convolve_stage *stage);
static void convolve_stage_clear(struct convolve_stage *stage);
static void convolve_stage_run(struct webaudio_convolve *convolve, struct convolve_stage *stage, const float *left, const float *right, int apart);
static void convolve_stage_take(struct convolve_stage *stage, uint32_t offset, const float *left, const float *right, int apart);
static void convolve_stage_open(struct webaudio_convolve *convolve, struct convolve_stage *stage);
static void convolve_stage_multiply(const struct webaudio_convolve *convolve, struct convolve_stage *stage, uint32_t from, uint32_t to);
static uint32_t convolve_stage_close(struct webaudio_convolve *convolve, const struct convolve_stage *stage, float *block);
static void convolve_stage_add(const struct convolve_stage *stage, uint32_t offset, float *output);
static void convolve_split(const double *real, const double *imaginary, uint32_t size, float *left, float *right);

/*
 * Makes ready a response of 1, 2 or 4 channels.
 *
 * The samples are turned into spectra, each sample times scale; nothing of
 * them is kept.
 */
int
webaudio_response_create(
	const float *const *samples,
	uint32_t channels,
	uint32_t length,
	double scale,
	struct webaudio_response **response)
{
	struct webaudio_response *made;
	double *real;
	double *imaginary;
	uint32_t stage;
	uint32_t largest;
	int error;

	/* A response has one, two or four channels and at least one frame. */
	if (channels != 1U && channels != 2U && channels != 4U)
		return EINVAL;
	if (length == 0U)
		return EINVAL;

	/* Allocates the response. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->channels = channels;
	made->length = length;

	/* The place the transforms work in, of the longest stage's size. */
	largest = 2U * convolve_plans[CONVOLVE_STAGES - 1U].block;
	real = malloc((size_t)largest * sizeof(*real));
	if (real == NULL) {
		free(made);
		return ENOMEM;
	}
	imaginary = malloc((size_t)largest * sizeof(*imaginary));
	if (imaginary == NULL) {
		free(real);
		free(made);
		return ENOMEM;
	}

	/* Makes the spectra of every stage the response reaches. */
	error = 0;
	for (stage = 0; stage < CONVOLVE_STAGES; stage++) {
		if (length <= convolve_plans[stage].start)
			break;
		error = response_stage(made, samples, scale, stage, real, imaginary);
		if (error != 0)
			break;
		made->stages = stage + 1U;
	}
	free(real);
	free(imaginary);

	/* A stage that could not be made takes the response with it. */
	if (error != 0) {
		webaudio_response_destroy(made);
		return error;
	}

	/* Succeeded: the response is ready. */
	*response = made;
	return 0;
}

/*
 * Frees a response; no convolution of it is used after.
 */
void
webaudio_response_destroy(
	struct webaudio_response *response)
{
	uint32_t stage;

	/* Frees the spectra of each stage and then the response. */
	for (stage = 0; stage < CONVOLVE_STAGES; stage++)
		free(response->spectra[stage]);
	free(response);
}

/*
 * Reports the frames of a response.
 */
uint32_t
webaudio_response_length(
	const struct webaudio_response *response)
{
	/* The frames it was made of. */
	return response->length;
}

/*
 * Starts a convolution with a response, with nothing inside.
 *
 * Everything a run needs is allocated here.
 */
int
webaudio_convolve_create(
	const struct webaudio_response *response,
	struct webaudio_convolve **convolve)
{
	struct webaudio_convolve *made;
	uint32_t stage;
	uint32_t largest;
	int error;

	/* Allocates the convolution. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->response = response;
	made->stages = response->stages;
	made->idle = 1;

	/* The place the transforms work in, of the longest stage the response has. */
	largest = 2U * convolve_plans[response->stages - 1U].block;
	made->real = malloc((size_t)largest * sizeof(*made->real));
	if (made->real == NULL) {
		webaudio_convolve_destroy(made);
		return ENOMEM;
	}
	made->imaginary = malloc((size_t)largest * sizeof(*made->imaginary));
	if (made->imaginary == NULL) {
		webaudio_convolve_destroy(made);
		return ENOMEM;
	}

	/* Makes the state of each stage. */
	for (stage = 0; stage < response->stages; stage++) {
		error = convolve_stage_create(&made->stage[stage], response, stage);
		if (error != 0) {
			webaudio_convolve_destroy(made);
			return error;
		}
	}

	/* Succeeded: the convolution waits for its first input. */
	*convolve = made;
	return 0;
}

/*
 * Frees a convolution; its response is left.
 */
void
webaudio_convolve_destroy(
	struct webaudio_convolve *convolve)
{
	uint32_t stage;

	/* Frees each stage, the work place and then the convolution. */
	for (stage = 0; stage < CONVOLVE_STAGES; stage++)
		convolve_stage_destroy(&convolve->stage[stage]);
	free(convolve->real);
	free(convolve->imaginary);
	free(convolve);
}

/*
 * Takes a quantum of input and gives the quantum of output.
 *
 * Once the input has been silent long enough for every tail to have ended, the
 * state is forgotten and silence costs nothing.  Nothing is allocated.
 */
uint32_t
webaudio_convolve_run(
	struct webaudio_convolve *convolve,
	const float *left,
	const float *right,
	int apart,
	float *output)
{
	struct convolve_stage *stage;
	uint32_t index;
	uint32_t channels;
	uint32_t blocks;
	uint32_t offset;
	uint64_t limit;

	/* The output begins as silence; the stages add to it. */
	memset(output, 0, 2U * WEBAUDIO_QUANTUM * sizeof(float));

	/* Silence into an empty convolution gives silence; silence that has lasted past every tail empties it. */
	if (left == NULL) {
		if (convolve->idle)
			return 0;
		convolve->quiet += WEBAUDIO_QUANTUM;
		limit = (uint64_t)convolve->response->length + CONVOLVE_DRAIN;
		if (convolve->quiet > limit) {
			webaudio_convolve_clear(convolve);
			return 0;
		}
	} else {
		convolve->quiet = 0;
		convolve->idle = 0;
	}

	/* Runs each stage for the quantum and adds what it is giving. */
	channels = 0;
	for (index = 0; index < convolve->stages; index++) {
		stage = &convolve->stage[index];
		convolve_stage_run(convolve, stage, left, right, apart);
		blocks = stage->block / WEBAUDIO_QUANTUM;
		offset = (uint32_t)(convolve->quantum % blocks) * WEBAUDIO_QUANTUM;
		convolve_stage_add(stage, offset, output);
		if (stage->play_channels > channels)
			channels = stage->play_channels;
	}
	convolve->quantum++;

	/* Succeeded: reports the channels given. */
	return channels;
}

/*
 * Forgets what came in, as a new convolution would be.
 */
void
webaudio_convolve_clear(
	struct webaudio_convolve *convolve)
{
	uint32_t stage;

	/* Empties each stage and begins the count of quanta again. */
	for (stage = 0; stage < convolve->stages; stage++)
		convolve_stage_clear(&convolve->stage[stage]);
	convolve->quantum = 0;
	convolve->quiet = 0;
	convolve->idle = 1;
}

/* Makes the spectra of the parts of a response that a stage takes. */
static int
response_stage(
	struct webaudio_response *response,
	const float *const *samples,
	double scale,
	uint32_t stage,
	double *real,
	double *imaginary)
{
	const struct convolve_plan *plan;
	uint32_t parts;
	uint32_t part;
	uint32_t channel;
	uint32_t block;
	uint32_t size;
	uint32_t bins;
	uint32_t frame;
	uint64_t at;
	double factor;
	float *spectrum;

	plan = &convolve_plans[stage];
	block = plan->block;
	size = 2U * block;
	bins = block + 1U;

	/* The parts the response reaches, up to the stage's most. */
	parts = (response->length - plan->start - 1U) / block + 1U;
	if (parts > plan->most)
		parts = plan->most;

	/* Allocates the spectra of every part and channel. */
	response->spectra[stage] = calloc(parts, (size_t)response->channels * bins * 2U * sizeof(float));
	if (response->spectra[stage] == NULL)
		return ENOMEM;
	response->parts[stage] = parts;

	/* Transforms each part, padded with a block of zeros, the size divided out of it here. */
	factor = scale / (double)size;
	for (part = 0; part < parts; part++) {
		for (channel = 0; channel < response->channels; channel++) {
			memset(real, 0, (size_t)size * sizeof(*real));
			memset(imaginary, 0, (size_t)size * sizeof(*imaginary));
			for (frame = 0; frame < block; frame++) {
				at = (uint64_t)plan->start + (uint64_t)part * block + frame;
				if (at >= response->length)
					break;
				real[frame] = (double)samples[channel][at] * factor;
			}
			webaudio_fourier(real, imaginary, size, 0);
			spectrum = response->spectra[stage] + ((size_t)part * response->channels + channel) * bins * 2U;
			convolve_split(real, imaginary, size, spectrum, NULL);
		}
	}

	/* Succeeded: the stage's spectra are made. */
	return 0;
}

/* Allocates the state of one stage, all of it silent. */
static int
convolve_stage_create(
	struct convolve_stage *stage,
	const struct webaudio_response *response,
	uint32_t index)
{
	uint32_t block;
	uint32_t bins;
	uint32_t parts;

	block = convolve_plans[index].block;
	bins = block + 1U;
	parts = response->parts[index];
	stage->block = block;
	stage->parts = parts;
	stage->spectra = response->spectra[index];

	/* The previous block and the coming one, of both sides. */
	stage->input = calloc(4U, (size_t)block * sizeof(float));
	if (stage->input == NULL)
		return ENOMEM;

	/* The spectra of the latest blocks, one for each part. */
	stage->history = calloc(parts, (size_t)bins * 4U * sizeof(float));
	if (stage->history == NULL)
		return ENOMEM;

	/* The mark of each of them. */
	stage->marks = calloc(parts, sizeof(*stage->marks));
	if (stage->marks == NULL)
		return ENOMEM;

	/* The sum of the products of the parts. */
	stage->sum = calloc((size_t)bins * 4U, sizeof(*stage->sum));
	if (stage->sum == NULL)
		return ENOMEM;

	/* The block being given and the one being made. */
	stage->play = calloc(2U, (size_t)block * sizeof(float));
	if (stage->play == NULL)
		return ENOMEM;
	stage->next = calloc(2U, (size_t)block * sizeof(float));
	if (stage->next == NULL)
		return ENOMEM;

	/* Succeeded: the stage holds nothing. */
	return 0;
}

/* Frees what a stage allocated; a stage never made holds only null pointers. */
static void
convolve_stage_destroy(
	struct convolve_stage *stage)
{
	free(stage->input);
	free(stage->history);
	free(stage->marks);
	free(stage->sum);
	free(stage->play);
	free(stage->next);
}

/* Makes a stage hold nothing; the cleared marks leave the history's spectra unread. */
static void
convolve_stage_clear(
	struct convolve_stage *stage)
{
	memset(stage->input, 0, 4U * (size_t)stage->block * sizeof(float));
	memset(stage->marks, 0, stage->parts * sizeof(*stage->marks));
	stage->newest = 0;
	stage->play_channels = 0;
	stage->next_channels = 0;
	stage->sound[0] = 0;
	stage->sound[1] = 0;
	stage->stereo[0] = 0;
	stage->stereo[1] = 0;
	stage->live = 0;
}

/*
 * Does a stage's part of a quantum.  A stage of one quantum does a block's
 * work at once.  A longer one transforms the last complete block at the first
 * quantum of the next, sums the parts over the quanta between, and makes its
 * output at the last, to be given from the block after.
 */
static void
convolve_stage_run(
	struct webaudio_convolve *convolve,
	struct convolve_stage *stage,
	const float *left,
	const float *right,
	int apart)
{
	uint32_t blocks;
	uint32_t step;
	uint32_t from;
	uint32_t to;
	uint32_t between;
	float *swapped;

	blocks = stage->block / WEBAUDIO_QUANTUM;
	step = (uint32_t)(convolve->quantum % blocks);

	/* A stage of one quantum gives this quantum's input its whole work now. */
	if (blocks == 1U) {
		convolve_stage_take(stage, 0U, left, right, apart);
		convolve_stage_open(convolve, stage);
		convolve_stage_multiply(convolve, stage, 0U, stage->parts);
		stage->play_channels = convolve_stage_close(convolve, stage, stage->play);
		return;
	}

	/* At a new block, what was made is given and the block that is complete is transformed. */
	if (step == 0U) {
		swapped = stage->play;
		stage->play = stage->next;
		stage->next = swapped;
		stage->play_channels = stage->next_channels;
		stage->next_channels = 0;
		convolve_stage_open(convolve, stage);
	}

	/* The quantum's input goes into the coming block. */
	convolve_stage_take(stage, step * WEBAUDIO_QUANTUM, left, right, apart);

	/* The parts are summed evenly over the quanta between the first and the last. */
	between = blocks - 2U;
	if (step >= 1U && step <= between) {
		from = (uint32_t)((uint64_t)(step - 1U) * stage->parts / between);
		to = (uint32_t)((uint64_t)step * stage->parts / between);
		convolve_stage_multiply(convolve, stage, from, to);
	}

	/* The last quantum makes the output of the sum. */
	if (step == blocks - 1U)
		stage->next_channels = convolve_stage_close(convolve, stage, stage->next);
}

/* Puts a quantum of input at a place of the coming block. */
static void
convolve_stage_take(
	struct convolve_stage *stage,
	uint32_t offset,
	const float *left,
	const float *right,
	int apart)
{
	float *first;
	float *second;
	uint32_t block;

	block = stage->block;
	first = stage->input + block + offset;
	second = stage->input + 2U * block + block + offset;

	/* Silence leaves both sides zero. */
	if (left == NULL) {
		memset(first, 0, WEBAUDIO_QUANTUM * sizeof(float));
		memset(second, 0, WEBAUDIO_QUANTUM * sizeof(float));
		return;
	}
	memcpy(first, left, WEBAUDIO_QUANTUM * sizeof(float));
	stage->sound[1] = 1;

	/* A right of its own differs from the left; a mono input repeats in the right unless it is to be silent there. */
	if (right != NULL) {
		memcpy(second, right, WEBAUDIO_QUANTUM * sizeof(float));
		stage->stereo[1] = 1;
	} else if (apart) {
		memset(second, 0, WEBAUDIO_QUANTUM * sizeof(float));
		stage->stereo[1] = 1;
	} else {
		memcpy(second, left, WEBAUDIO_QUANTUM * sizeof(float));
	}
}

/*
 * Transforms the previous and the coming block into the history, begins the
 * next coming block, and clears the sum the parts are added to.
 */
static void
convolve_stage_open(
	struct webaudio_convolve *convolve,
	struct convolve_stage *stage)
{
	float *spectrum;
	uint32_t block;
	uint32_t bins;
	uint32_t size;
	uint32_t frame;
	uint32_t entry;
	unsigned char mark;

	block = stage->block;
	bins = block + 1U;
	size = 2U * block;
	stage->newest = (stage->newest + 1U) % stage->parts;

	/* A pair of blocks holds sound if either does, and differs by side if either does. */
	mark = 0;
	if (stage->sound[0] || stage->sound[1])
		mark = CONVOLVE_SOUND;
	if (stage->stereo[0] || stage->stereo[1])
		mark |= CONVOLVE_STEREO;
	stage->marks[stage->newest] = mark;

	/* Transforms both sides at once; a silent pair is left out. */
	if ((mark & CONVOLVE_SOUND) != 0) {
		for (frame = 0; frame < size; frame++) {
			convolve->real[frame] = (double)stage->input[frame];
			convolve->imaginary[frame] = (double)stage->input[size + frame];
		}
		webaudio_fourier(convolve->real, convolve->imaginary, size, 0);
		spectrum = stage->history + (size_t)stage->newest * bins * 4U;
		convolve_split(convolve->real, convolve->imaginary, size, spectrum, spectrum + (size_t)bins * 2U);
	}

	/* The coming block becomes the previous one. */
	memcpy(stage->input, stage->input + block, (size_t)block * sizeof(float));
	memcpy(stage->input + size, stage->input + size + block, (size_t)block * sizeof(float));
	stage->sound[0] = stage->sound[1];
	stage->stereo[0] = stage->stereo[1];
	stage->sound[1] = 0;
	stage->stereo[1] = 0;

	/* What the history now holds decides how much the sum needs. */
	stage->live = 0;
	stage->mono = 1;
	for (entry = 0; entry < stage->parts; entry++) {
		if ((stage->marks[entry] & CONVOLVE_SOUND) != 0)
			stage->live = 1;
		if ((stage->marks[entry] & CONVOLVE_STEREO) != 0)
			stage->mono = 0;
	}

	/* The sum begins at zero. */
	memset(stage->sum, 0, (size_t)bins * 4U * sizeof(*stage->sum));
}

/* Adds the products of the parts [from, to) and their blocks of input to the sum. */
static void
convolve_stage_multiply(
	const struct webaudio_convolve *convolve,
	struct convolve_stage *stage,
	uint32_t from,
	uint32_t to)
{
	const struct convolve_path *paths;
	const float *input;
	const float *response;
	double *sum;
	uint32_t channels;
	uint32_t count;
	uint32_t path;
	uint32_t part;
	uint32_t entry;
	uint32_t bin;
	uint32_t bins;
	double real;
	double imaginary;

	/* A history of silence adds nothing. */
	if (!stage->live)
		return;

	/* The paths of the response's channels; one channel with sides alike needs one. */
	channels = convolve->response->channels;
	paths = convolve_paths_four;
	count = 4U;
	if (channels == 1U) {
		paths = convolve_paths_one;
		count = 2U;
		if (stage->mono)
			count = 1U;
	} else if (channels == 2U) {
		paths = convolve_paths_two;
		count = 2U;
	}

	/* Each part times the block of input as many blocks old as the part is along. */
	bins = stage->block + 1U;
	for (part = from; part < to; part++) {
		entry = (stage->newest + stage->parts - part) % stage->parts;
		if ((stage->marks[entry] & CONVOLVE_SOUND) == 0)
			continue;
		for (path = 0; path < count; path++) {
			input = stage->history + ((size_t)entry * 2U + paths[path].input) * bins * 2U;
			response = stage->spectra + ((size_t)part * channels + paths[path].response) * bins * 2U;
			sum = stage->sum + (size_t)paths[path].output * bins * 2U;
			for (bin = 0; bin < bins; bin++) {
				real = (double)input[2U * bin] * (double)response[2U * bin] - (double)input[2U * bin + 1U] * (double)response[2U * bin + 1U];
				imaginary = (double)input[2U * bin] * (double)response[2U * bin + 1U] + (double)input[2U * bin + 1U] * (double)response[2U * bin];
				sum[2U * bin] += real;
				sum[2U * bin + 1U] += imaginary;
			}
		}
	}
}

/*
 * Transforms the sum back and keeps the later half, the part that no earlier
 * frame wraps into.  Returns the channels of the block: 0 when the history is
 * silent, 1 when the left alone is all there is.
 */
static uint32_t
convolve_stage_close(
	struct webaudio_convolve *convolve,
	const struct convolve_stage *stage,
	float *block)
{
	const double *left;
	const double *right;
	uint32_t size;
	uint32_t bins;
	uint32_t half;
	uint32_t bin;
	uint32_t frame;
	uint32_t mirror;

	/* Nothing inside gives nothing. */
	if (!stage->live)
		return 0;

	half = stage->block;
	size = 2U * half;
	bins = half + 1U;
	left = stage->sum;
	right = stage->sum + (size_t)bins * 2U;

	/* The two outputs go back in one transform: the left as the real part, the right as the imaginary. */
	for (bin = 0; bin < bins; bin++) {
		convolve->real[bin] = left[2U * bin] - right[2U * bin + 1U];
		convolve->imaginary[bin] = left[2U * bin + 1U] + right[2U * bin];
	}
	for (bin = 1U; bin < half; bin++) {
		mirror = size - bin;
		convolve->real[mirror] = left[2U * bin] + right[2U * bin + 1U];
		convolve->imaginary[mirror] = right[2U * bin] - left[2U * bin + 1U];
	}
	webaudio_fourier(convolve->real, convolve->imaginary, size, 1);

	/* Keeps the later half. */
	for (frame = 0; frame < half; frame++) {
		block[frame] = (float)convolve->real[half + frame];
		block[half + frame] = (float)convolve->imaginary[half + frame];
	}

	/* A response of one channel with sides alike gives one. */
	if (convolve->response->channels == 1U && stage->mono)
		return 1;

	/* Succeeded: both sides were made. */
	return 2;
}

/* Adds the quantum at a place of a stage's block being given into the output. */
static void
convolve_stage_add(
	const struct convolve_stage *stage,
	uint32_t offset,
	float *output)
{
	const float *left;
	const float *right;
	uint32_t frame;

	/* A silent block adds nothing. */
	if (stage->play_channels == 0U)
		return;

	/* One channel is heard on both sides of the sum. */
	left = stage->play + offset;
	right = left;
	if (stage->play_channels == 2U)
		right = stage->play + stage->block + offset;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		output[frame] += left[frame];
		output[WEBAUDIO_QUANTUM + frame] += right[frame];
	}
}

/*
 * Parts the transform of two real signals, one as the real part and one as
 * the imaginary, into the bins 0 to half the size of each; right may be NULL.
 */
static void
convolve_split(
	const double *real,
	const double *imaginary,
	uint32_t size,
	float *left,
	float *right)
{
	uint32_t bin;
	uint32_t mirror;

	/* A real signal's spectrum mirrors itself conjugated, which tells the two apart. */
	for (bin = 0; bin <= size / 2U; bin++) {
		mirror = (size - bin) & (size - 1U);
		left[2U * bin] = (float)((real[bin] + real[mirror]) * 0.5);
		left[2U * bin + 1U] = (float)((imaginary[bin] - imaginary[mirror]) * 0.5);
		if (right == NULL)
			continue;
		right[2U * bin] = (float)((imaginary[bin] + imaginary[mirror]) * 0.5);
		right[2U * bin + 1U] = (float)((real[mirror] - real[bin]) * 0.5);
	}
}
