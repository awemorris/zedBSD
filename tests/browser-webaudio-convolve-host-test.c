/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the convolution of Web Audio, linked alone.  The expected sound is
 * the direct sum of the input and the response, worked out here in double,
 * with the channels placed by the rules of the Web Audio specification.
 *   browser-webaudio-convolve-host-test        the checks
 *   browser-webaudio-convolve-host-test time   the time of a 10 second response
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/convolve.h"
#include "webaudio/graph.h"
#include "base/thread.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The frames of the input the sums are made over, and the longest response checked. */
#define INPUT_FRAMES	71296
#define RESPONSE_MOST	100001

/*
 * A sound for the checks: left and right (right NULL for mono), and whether a
 * mono sound's right is silence.
 */
struct sound {
	float *left;
	float *right;
	uint32_t frames;
	int apart;
};

/* The allocations left to succeed before the next fails; -1 lets every one succeed. */
static int allocations_left = -1;

/* The allocations made so far. */
static long allocations_made;

/* The checks that failed. */
static int failures;

/* The state of the random numbers. */
static uint32_t random_state = 1;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);

static void check(int ok, const char *what);
static int allocation_allowed(void);
static float random_sample(void);
static float *zeros(uint32_t count);
static struct sound sound_new(uint32_t frames, int stereo, const uint32_t (*spans)[2], uint32_t span_count);
static void sound_free(struct sound *sound);
static struct webaudio_response *response_new(float *const *samples, uint32_t channels, uint32_t length, double scale);
static struct webaudio_convolve *convolve_new(const struct webaudio_response *response);
static uint32_t run_quantum(struct webaudio_convolve *convolve, const struct sound *sound, uint32_t quantum, float *output);
static void run_sound(struct webaudio_convolve *convolve, const struct sound *sound, uint32_t total, float *left, float *right);
static void direct(const struct sound *sound, float *const *samples, uint32_t channels, uint32_t length, double scale, uint32_t total, double *left, double *right);
static void add_path(const float *input, uint32_t frames, const float *response, uint32_t length, double scale, uint32_t total, double *output);
static double largest_difference(const float *got, const double *wanted, uint32_t count, double *ratio);
static double unit_scale(float *const *samples, uint32_t channels, uint32_t length);
static void compare(const char *what, uint32_t length, uint32_t channels, int stereo, int apart, double limit);
static void check_impulse(void);
static void check_boundaries(void);
static void check_lengths(void);
static void check_precision(void);
static void check_channels(void);
static void check_returned(void);
static void check_silence(void);
static void check_clear(void);
static void check_memory(void);
static void check_refusals(void);
static int measure(void);

/*
 * Runs every check, or the measure.
 */
int
main(
	int argc,
	char **argv)
{
	int error;
	int result;
	int compared;

	/* The engine takes the program's threads before it makes a once. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	/* The measure alone. */
	compared = 1;
	if (argc > 1)
		compared = strcmp(argv[1], "time");
	if (compared == 0) {
		result = measure();
		return result;
	}

	check_impulse();
	check_boundaries();
	check_lengths();
	check_precision();
	check_channels();
	check_returned();
	check_silence();
	check_clear();
	check_memory();
	check_refusals();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for the convolution unless the check asked for a failure. */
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

/* Allocates zeroed memory for the convolution unless a failure was asked. */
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

/* Counts an allocation, and down to the failing one. */
static int
allocation_allowed(
	void)
{
	allocations_made++;

	/* No failure was asked. */
	if (allocations_left < 0)
		return 1;

	/* The one that fails, and every one after it. */
	if (allocations_left == 0)
		return 0;

	allocations_left--;
	return 1;
}

/* A sample from -1 to 1, the same every run. */
static float
random_sample(
	void)
{
	random_state = random_state * 1103515245U + 12345U;
	return (float)((double)(random_state >> 8) / 8388608.0 - 1.0);
}

/* Zeroed samples, ending the test where there are none. */
static float *
zeros(
	uint32_t count)
{
	float *samples;

	samples = calloc(count, sizeof(float));
	if (samples == NULL) {
		printf("FAIL out of memory\n");
		exit(1);
	}
	return samples;
}

/* A sound of noise in the spans [from, to), silence elsewhere. */
static struct sound
sound_new(
	uint32_t frames,
	int stereo,
	const uint32_t (*spans)[2],
	uint32_t span_count)
{
	struct sound sound;
	uint32_t span;
	uint32_t frame;

	sound.frames = frames;
	sound.apart = 0;
	sound.left = zeros(frames);
	sound.right = NULL;
	if (stereo)
		sound.right = zeros(frames);
	for (span = 0; span < span_count; span++) {
		for (frame = spans[span][0]; frame < spans[span][1]; frame++) {
			sound.left[frame] = random_sample();
			if (stereo)
				sound.right[frame] = random_sample();
		}
	}
	return sound;
}

/* Frees a sound. */
static void
sound_free(
	struct sound *sound)
{
	free(sound->left);
	free(sound->right);
}

/* A response ready, ending the test where that fails. */
static struct webaudio_response *
response_new(
	float *const *samples,
	uint32_t channels,
	uint32_t length,
	double scale)
{
	struct webaudio_response *response;
	int error;

	error = webaudio_response_create((const float *const *)samples, channels, length, scale, &response);
	if (error != 0) {
		printf("FAIL response create %d\n", error);
		exit(1);
	}
	return response;
}

/* A convolution, ending the test where that fails. */
static struct webaudio_convolve *
convolve_new(
	const struct webaudio_response *response)
{
	struct webaudio_convolve *convolve;
	int error;

	error = webaudio_convolve_create(response, &convolve);
	if (error != 0) {
		printf("FAIL convolve create %d\n", error);
		exit(1);
	}
	return convolve;
}

/* Runs one quantum of a sound, silent quanta and quanta past its end given as silence. */
static uint32_t
run_quantum(
	struct webaudio_convolve *convolve,
	const struct sound *sound,
	uint32_t quantum,
	float *output)
{
	float left[WEBAUDIO_QUANTUM];
	float right[WEBAUDIO_QUANTUM];
	uint32_t frame;
	uint32_t at;
	uint32_t channels;
	int loud;

	loud = 0;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		at = quantum * WEBAUDIO_QUANTUM + frame;
		left[frame] = 0.0f;
		right[frame] = 0.0f;
		if (at >= sound->frames)
			continue;
		left[frame] = sound->left[at];
		if (sound->right != NULL)
			right[frame] = sound->right[at];
		if (left[frame] != 0.0f || right[frame] != 0.0f)
			loud = 1;
	}
	/* Gives the quantum as silence, as mono or as stereo. */
	if (!loud) {
		channels = webaudio_convolve_run(convolve, NULL, NULL, sound->apart, output);
	} else if (sound->right == NULL) {
		channels = webaudio_convolve_run(convolve, left, NULL, sound->apart, output);
	} else {
		channels = webaudio_convolve_run(convolve, left, right, sound->apart, output);
	}

	/* Succeeded: reports the channels given. */
	return channels;
}

/* Runs a sound and its silence to total frames, one channel given copied to both. */
static void
run_sound(
	struct webaudio_convolve *convolve,
	const struct sound *sound,
	uint32_t total,
	float *left,
	float *right)
{
	float output[2 * WEBAUDIO_QUANTUM];
	uint32_t quantum;
	uint32_t frame;
	uint32_t at;
	uint32_t channels;

	for (quantum = 0; quantum * WEBAUDIO_QUANTUM < total; quantum++) {
		channels = run_quantum(convolve, sound, quantum, output);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			at = quantum * WEBAUDIO_QUANTUM + frame;
			if (at >= total)
				break;
			left[at] = output[frame];
			right[at] = output[frame];
			if (channels == 2)
				right[at] = output[WEBAUDIO_QUANTUM + frame];
		}
	}
}

/* The direct sum of a sound and a response, by the channel rules. */
static void
direct(
	const struct sound *sound,
	float *const *samples,
	uint32_t channels,
	uint32_t length,
	double scale,
	uint32_t total,
	double *left,
	double *right)
{
	const float *second;
	float *silence;
	uint32_t frames;

	frames = sound->frames;
	silence = zeros(frames);

	/* A mono sound is in both, or only the left when its right is silence. */
	second = sound->right;
	if (second == NULL) {
		second = sound->left;
		if (sound->apart)
			second = silence;
	}

	memset(left, 0, (size_t)total * sizeof(double));
	memset(right, 0, (size_t)total * sizeof(double));
	if (channels == 1) {
		add_path(sound->left, frames, samples[0], length, scale, total, left);
		add_path(second, frames, samples[0], length, scale, total, right);
	} else if (channels == 2) {
		add_path(sound->left, frames, samples[0], length, scale, total, left);
		add_path(second, frames, samples[1], length, scale, total, right);
	} else {
		add_path(sound->left, frames, samples[0], length, scale, total, left);
		add_path(second, frames, samples[2], length, scale, total, left);
		add_path(sound->left, frames, samples[1], length, scale, total, right);
		add_path(second, frames, samples[3], length, scale, total, right);
	}
	free(silence);
}

/* Adds one input through one response to an output. */
static void
add_path(
	const float *input,
	uint32_t frames,
	const float *response,
	uint32_t length,
	double scale,
	uint32_t total,
	double *output)
{
	uint32_t at;
	uint32_t step;
	double sample;

	for (at = 0; at < frames && at < total; at++) {
		sample = (double)input[at] * scale;
		if (sample == 0.0)
			continue;
		for (step = 0; step < length && at + step < total; step++)
			output[at + step] += sample * (double)response[step];
	}
}

/* The largest difference, and the energy of the differences over that of the sound in decibels. */
static double
largest_difference(
	const float *got,
	const double *wanted,
	uint32_t count,
	double *ratio)
{
	uint32_t at;
	double difference;
	double largest;
	double error;
	double energy;

	largest = 0.0;
	error = 0.0;
	energy = 0.0;
	for (at = 0; at < count; at++) {
		difference = fabs((double)got[at] - wanted[at]);
		if (difference > largest || isnan(difference))
			largest = difference;
		error += difference * difference;
		energy += wanted[at] * wanted[at];
	}
	*ratio = -400.0;
	if (energy > 0.0 && error > 0.0)
		*ratio = 10.0 * log10(error / energy);
	return largest;
}

/* The scale that gives each channel of a response an energy of 1 on the whole. */
static double
unit_scale(
	float *const *samples,
	uint32_t channels,
	uint32_t length)
{
	uint32_t channel;
	uint32_t at;
	double energy;

	energy = 0.0;
	for (channel = 0; channel < channels; channel++) {
		for (at = 0; at < length; at++)
			energy += (double)samples[channel][at] * (double)samples[channel][at];
	}
	return 1.0 / sqrt(energy / (double)channels);
}

/* Compares a noise response of a length with the direct sum, over noise in three spans. */
static void
compare(
	const char *what,
	uint32_t length,
	uint32_t channels,
	int stereo,
	int apart,
	double limit)
{
	static const uint32_t spans[3][2] = { { 0, 1000 }, { 20000, 21000 }, { 70000, 71234 } };
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound sound;
	float *samples[4];
	float *left;
	float *right;
	double *wanted_left;
	double *wanted_right;
	double scale;
	double largest_left;
	double largest_right;
	double ratio_left;
	double ratio_right;
	uint32_t channel;
	uint32_t at;
	uint32_t total;
	char line[200];
	int ok;

	sound = sound_new(INPUT_FRAMES, stereo, spans, 3);
	sound.apart = apart;
	for (channel = 0; channel < channels; channel++) {
		samples[channel] = zeros(length);
		for (at = 0; at < length; at++)
			samples[channel][at] = random_sample();
	}
	scale = unit_scale(samples, channels, length);
	total = INPUT_FRAMES + length + WEBAUDIO_QUANTUM;
	left = zeros(total);
	right = zeros(total);
	wanted_left = calloc(total, sizeof(double));
	wanted_right = calloc(total, sizeof(double));
	if (wanted_left == NULL || wanted_right == NULL)
		exit(1);

	response = response_new(samples, channels, length, scale);
	convolve = convolve_new(response);
	run_sound(convolve, &sound, total, left, right);
	direct(&sound, samples, channels, length, scale, total, wanted_left, wanted_right);

	largest_left = largest_difference(left, wanted_left, total, &ratio_left);
	largest_right = largest_difference(right, wanted_right, total, &ratio_right);
	/* Both sides must be close in their largest difference and in energy. */
	ok = 1;
	if (!(largest_left < 1.0e-5) || !(largest_right < 1.0e-5))
		ok = 0;
	if (ratio_left > limit || ratio_right > limit)
		ok = 0;
	snprintf(line, sizeof(line), "%s: length %u, response %u channels, input %s (largest %.2g %.2g, %.1f %.1f dB)",
	    what, (unsigned)length, (unsigned)channels, stereo ? "stereo" : "mono", largest_left, largest_right, ratio_left, ratio_right);
	check(ok, line);

	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);
	for (channel = 0; channel < channels; channel++)
		free(samples[channel]);
	free(left);
	free(right);
	free(wanted_left);
	free(wanted_right);
	sound_free(&sound);
}

/* An impulse through 1 at frame 0 and 0.5 at frame 100000 comes out there, with no delay. */
static void
check_impulse(
	void)
{
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound sound;
	static const uint32_t none[1][2] = { { 0, 0 } };
	float *samples[1];
	float *left;
	float *right;
	uint32_t total;
	uint32_t at;
	int others;

	samples[0] = zeros(RESPONSE_MOST);
	samples[0][0] = 1.0f;
	samples[0][100000] = 0.5f;
	sound = sound_new(WEBAUDIO_QUANTUM, 0, none, 0);
	sound.left[0] = 1.0f;
	total = 100000 + 4096;
	left = zeros(total);
	right = zeros(total);

	response = response_new(samples, 1, RESPONSE_MOST, 1.0);
	check(webaudio_response_length(response) == RESPONSE_MOST, "1: the response's length");
	convolve = convolve_new(response);
	run_sound(convolve, &sound, total, left, right);
	check(fabsf(left[0] - 1.0f) < 1.0e-5f, "1: the first frame of the response is in the first quantum");
	check(fabsf(left[100000] - 0.5f) < 1.0e-5f, "1: and its echo at frame 100000");
	others = 0;
	for (at = 0; at < total; at++) {
		if (at != 0 && at != 100000 && fabsf(left[at]) >= 1.0e-6f)
			others++;
	}
	check(others == 0, "1: every other frame is below 1e-6");

	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);
	free(samples[0]);
	free(left);
	free(right);
	sound_free(&sound);
}

/* A response of one 1 near the edges of the stages gives the input that many frames later. */
static void
check_boundaries(
	void)
{
	static const uint32_t places[] = { 127, 128, 2047, 2048, 2049, 16383, 16384, 16385, 24575, 24576 };
	static const uint32_t none[1][2] = { { 0, 0 } };
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound sound;
	float *samples[1];
	float *left;
	float *right;
	uint32_t index;
	uint32_t at;
	uint32_t place;
	uint32_t total;
	int wrong;
	char line[80];

	for (index = 0; index < sizeof(places) / sizeof(places[0]); index++) {
		place = places[index];
		samples[0] = zeros(place + 1U);
		samples[0][place] = 1.0f;
		sound = sound_new(WEBAUDIO_QUANTUM, 0, none, 0);
		sound.left[5] = 1.0f;
		total = place + 4096U;
		left = zeros(total);
		right = zeros(total);
		response = response_new(samples, 1, place + 1U, 1.0);
		convolve = convolve_new(response);
		run_sound(convolve, &sound, total, left, right);
		wrong = 0;
		for (at = 0; at < total; at++) {
			if (at == place + 5U) {
				if (fabsf(left[at] - 1.0f) >= 1.0e-5f)
					wrong++;
			} else if (fabsf(left[at]) >= 1.0e-6f) {
				wrong++;
			}
		}
		snprintf(line, sizeof(line), "8: a response of one frame at %u", (unsigned)place);
		check(wrong == 0, line);
		webaudio_convolve_destroy(convolve);
		webaudio_response_destroy(response);
		free(samples[0]);
		free(left);
		free(right);
		sound_free(&sound);
	}
}

/* Every length on both sides of the stages' edges. */
static void
check_lengths(
	void)
{
	static const uint32_t lengths[] = { 1, 127, 128, 129, 2048, 2049, 16384, 16385 };
	uint32_t index;

	for (index = 0; index < sizeof(lengths) / sizeof(lengths[0]); index++)
		compare("8", lengths[index], 1, 0, 0, -110.0);
}

/* The precision asked at three lengths, stereo through two channels. */
static void
check_precision(
	void)
{
	compare("8", 2048, 2, 1, 0, -110.0);
	compare("8", 20000, 2, 1, 0, -110.0);
	compare("8", 100000, 2, 1, 0, -110.0);
}

/* The places of the channels for every number of the response's, and for a mono input. */
static void
check_channels(
	void)
{
	compare("2", 20000, 1, 1, 0, -110.0);
	compare("3", 20000, 2, 1, 0, -110.0);
	compare("4", 20000, 4, 1, 0, -110.0);
	compare("6", 20000, 2, 0, 0, -110.0);
	compare("6", 20000, 4, 0, 0, -110.0);
	compare("6, apart", 3000, 1, 0, 1, -110.0);
	compare("6, apart", 3000, 4, 0, 1, -110.0);
}

/* How many channels come back. */
static void
check_returned(
	void)
{
	static const uint32_t all[1][2] = { { 0, 2 * WEBAUDIO_QUANTUM } };
	static const uint32_t lengths[] = { 100, 3000, 20000 };
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound mono;
	struct sound stereo;
	float *samples[4];
	float output[2 * WEBAUDIO_QUANTUM];
	uint32_t channel;
	uint32_t at;
	uint32_t index;
	uint32_t length;
	uint32_t quantum;
	uint32_t channels;
	uint32_t wrong;
	uint32_t blocks;
	char line[120];

	mono = sound_new(2 * WEBAUDIO_QUANTUM, 0, all, 1);
	stereo = sound_new(2 * WEBAUDIO_QUANTUM, 1, all, 1);
	for (index = 0; index < sizeof(lengths) / sizeof(lengths[0]); index++) {
		length = lengths[index];
		for (channel = 0; channel < 4; channel++) {
			samples[channel] = zeros(length);
			for (at = 0; at < length; at++)
				samples[channel][at] = random_sample();
		}

		/* A mono input through one channel: one channel, until the sound is gone. */
		response = response_new(samples, 1, length, 0.01);
		convolve = convolve_new(response);
		channels = run_quantum(convolve, &mono, 0, output);
		snprintf(line, sizeof(line), "5: one channel for mono in and mono response of %u", (unsigned)length);
		check(channels == 1, line);

		/* A stereo input after it gives two while any stereo is inside, and then one again. */
		webaudio_convolve_clear(convolve);
		channels = run_quantum(convolve, &stereo, 0, output);
		check(channels == 2, "5: two channels for a stereo input");
		for (quantum = 1; quantum < 4; quantum++)
			(void)run_quantum(convolve, &stereo, quantum, output);
		blocks = (length + 2U * 8192U) / WEBAUDIO_QUANTUM + 8U;
		wrong = 0;
		for (quantum = 0; quantum < blocks; quantum++) {
			channels = webaudio_convolve_run(convolve, mono.left, NULL, 0, output);
			if (channels == 0)
				wrong++;
		}
		check(wrong == 0, "5: sound goes on with mono after stereo");
		check(channels == 1, "5: and one channel once the stereo has left");
		webaudio_convolve_destroy(convolve);
		webaudio_response_destroy(response);

		/* Two and four channels of response give two for a mono input. */
		response = response_new(samples, 2, length, 0.01);
		convolve = convolve_new(response);
		channels = run_quantum(convolve, &mono, 0, output);
		check(channels == 2, "6: two channels for mono through two");
		webaudio_convolve_destroy(convolve);
		webaudio_response_destroy(response);
		response = response_new(samples, 4, length, 0.01);
		convolve = convolve_new(response);
		channels = run_quantum(convolve, &mono, 0, output);
		check(channels == 2, "6: two channels for mono through four");
		webaudio_convolve_destroy(convolve);
		webaudio_response_destroy(response);

		for (channel = 0; channel < 4; channel++)
			free(samples[channel]);
	}
	sound_free(&mono);
	sound_free(&stereo);
}

/* Silence is computed only while something is inside, then not at all. */
static void
check_silence(
	void)
{
	static const uint32_t all[1][2] = { { 0, WEBAUDIO_QUANTUM } };
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound sound;
	float *samples[1];
	float output[2 * WEBAUDIO_QUANTUM];
	float *left;
	float *right;
	double *wanted_left;
	double *wanted_right;
	uint32_t length;
	uint32_t at;
	uint32_t quantum;
	uint32_t channels;
	uint32_t total;
	uint32_t silent;
	double ratio;
	double largest;

	length = 100;
	samples[0] = zeros(20000);
	for (at = 0; at < 20000; at++)
		samples[0][at] = random_sample();
	sound = sound_new(WEBAUDIO_QUANTUM, 0, all, 1);

	/* Nothing in gives nothing, and no channel. */
	response = response_new(samples, 1, length, 0.1);
	convolve = convolve_new(response);
	output[0] = 1.0f;
	channels = webaudio_convolve_run(convolve, NULL, NULL, 0, output);
	check(channels == 0 && output[0] == 0.0f, "7: silence before any sound is no channel");

	/* The tail of a short response ends within two quanta. */
	channels = run_quantum(convolve, &sound, 0, output);
	check(channels == 1, "7: a sound");
	channels = webaudio_convolve_run(convolve, NULL, NULL, 0, output);
	check(channels == 1, "7: its tail is computed");
	channels = webaudio_convolve_run(convolve, NULL, NULL, 0, output);
	check(channels == 0, "7: and then nothing");
	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);

	/* A long tail ends, stays ended, and a sound after it is as a fresh one. */
	response = response_new(samples, 1, 20000, 0.1);
	convolve = convolve_new(response);
	(void)run_quantum(convolve, &sound, 0, output);
	for (quantum = 0; quantum < (20000U + 2U * 8192U) / WEBAUDIO_QUANTUM + 80U; quantum++)
		channels = webaudio_convolve_run(convolve, NULL, NULL, 0, output);
	check(channels == 0, "7: a long tail ends");
	silent = 0;
	for (quantum = 0; quantum < 100; quantum++) {
		channels = webaudio_convolve_run(convolve, NULL, NULL, 0, output);
		if (channels != 0)
			silent++;
	}
	check(silent == 0, "7: and stays ended");
	total = WEBAUDIO_QUANTUM + 20000U + WEBAUDIO_QUANTUM;
	left = zeros(total);
	right = zeros(total);
	wanted_left = calloc(total, sizeof(double));
	wanted_right = calloc(total, sizeof(double));
	if (wanted_left == NULL || wanted_right == NULL)
		exit(1);
	run_sound(convolve, &sound, total, left, right);
	direct(&sound, samples, 1, 20000, 0.1, total, wanted_left, wanted_right);
	largest = largest_difference(left, wanted_left, total, &ratio);
	check(largest < 1.0e-4, "7: a sound after the end is as a fresh one");
	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);

	free(samples[0]);
	free(left);
	free(right);
	free(wanted_left);
	free(wanted_right);
	sound_free(&sound);
}

/* Clear forgets what came in, at any point of the stages' work. */
static void
check_clear(
	void)
{
	static const uint32_t spans[1][2] = { { 0, 3000 } };
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound sound;
	float *samples[1];
	float output[2 * WEBAUDIO_QUANTUM];
	float *left;
	float *right;
	double *wanted_left;
	double *wanted_right;
	uint32_t at;
	uint32_t quantum;
	uint32_t channels;
	uint32_t total;
	uint32_t silent;
	uint32_t stop;
	double ratio;
	double largest;

	samples[0] = zeros(30000);
	for (at = 0; at < 30000; at++)
		samples[0][at] = random_sample();
	sound = sound_new(4096, 0, spans, 1);
	total = 4096U + 30000U + WEBAUDIO_QUANTUM;
	left = zeros(total);
	right = zeros(total);
	wanted_left = calloc(total, sizeof(double));
	wanted_right = calloc(total, sizeof(double));
	if (wanted_left == NULL || wanted_right == NULL)
		exit(1);
	direct(&sound, samples, 1, 30000, 0.01, total, wanted_left, wanted_right);

	response = response_new(samples, 1, 30000, 0.01);
	convolve = convolve_new(response);
	for (stop = 3; stop < 140; stop += 61) {
		for (quantum = 0; quantum < stop; quantum++)
			(void)run_quantum(convolve, &sound, quantum, output);
		webaudio_convolve_clear(convolve);
		silent = 0;
		for (quantum = 0; quantum < 80; quantum++) {
			channels = webaudio_convolve_run(convolve, NULL, NULL, 0, output);
			if (channels != 0)
				silent++;
		}
		check(silent == 0, "clear: nothing is left");
		run_sound(convolve, &sound, total, left, right);
		largest = largest_difference(left, wanted_left, total, &ratio);
		check(largest < 1.0e-5, "clear: and the next sound is as a fresh one");
		webaudio_convolve_clear(convolve);
	}
	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);

	free(samples[0]);
	free(left);
	free(right);
	free(wanted_left);
	free(wanted_right);
	sound_free(&sound);
}

/* Each allocation that fails is ENOMEM and leaves nothing; a run allocates nothing. */
static void
check_memory(
	void)
{
	static const uint32_t spans[1][2] = { { 0, 40000 } };
	struct webaudio_response *response;
	struct webaudio_response *made;
	struct webaudio_convolve *convolve;
	struct sound sound;
	float *samples[4];
	float output[2 * WEBAUDIO_QUANTUM];
	uint32_t channel;
	uint32_t at;
	uint32_t quantum;
	long before;
	int step;
	int error;
	int refused;
	int created;

	for (channel = 0; channel < 4; channel++) {
		samples[channel] = zeros(40000);
		for (at = 0; at < 40000; at++)
			samples[channel][at] = random_sample();
	}

	refused = 0;
	created = 0;
	for (step = 0; step < 40; step++) {
		allocations_left = step;
		error = webaudio_response_create((const float *const *)samples, 4, 40000, 0.01, &made);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
			webaudio_response_destroy(made);
		}
	}
	check(refused > 0 && created > 0 && refused + created == 40, "9: a response is made whole or ENOMEM");

	response = response_new(samples, 4, 40000, 0.01);
	refused = 0;
	created = 0;
	for (step = 0; step < 60; step++) {
		allocations_left = step;
		error = webaudio_convolve_create(response, &convolve);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
			webaudio_convolve_destroy(convolve);
		}
	}
	check(refused > 0 && created > 0 && refused + created == 60, "9: a convolution is made whole or ENOMEM");

	sound = sound_new(40000, 1, spans, 1);
	convolve = convolve_new(response);
	before = allocations_made;
	for (quantum = 0; quantum < 700; quantum++)
		(void)run_quantum(convolve, &sound, quantum, output);
	check(allocations_made == before, "9: a run allocates nothing");

	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);
	for (channel = 0; channel < 4; channel++)
		free(samples[channel]);
	sound_free(&sound);
}

/* A response of no frames or of three channels is refused. */
static void
check_refusals(
	void)
{
	struct webaudio_response *response;
	float *samples[4];
	uint32_t channel;
	int error;

	for (channel = 0; channel < 4; channel++)
		samples[channel] = zeros(8);
	error = webaudio_response_create((const float *const *)samples, 3, 8, 1.0, &response);
	check(error == EINVAL, "refused: three channels");
	error = webaudio_response_create((const float *const *)samples, 1, 0, 1.0, &response);
	check(error == EINVAL, "refused: no frames");
	for (channel = 0; channel < 4; channel++)
		free(samples[channel]);
}

/* Prints the time of 10 seconds of stereo through a 10 second response of two channels, and the longest quantum. */
static int
measure(
	void)
{
	static const uint32_t spans[1][2] = { { 0, 480000 } };
	struct webaudio_response *response;
	struct webaudio_convolve *convolve;
	struct sound sound;
	struct timespec start;
	struct timespec end;
	float *samples[2];
	float output[2 * WEBAUDIO_QUANTUM];
	uint32_t channel;
	uint32_t at;
	uint32_t quantum;
	double one;
	double longest;
	double total;

	for (channel = 0; channel < 2; channel++) {
		samples[channel] = zeros(480000);
		for (at = 0; at < 480000; at++)
			samples[channel][at] = random_sample();
	}
	sound = sound_new(480000, 1, spans, 1);
	response = response_new(samples, 2, 480000, 0.002);
	convolve = convolve_new(response);
	longest = 0.0;
	total = 0.0;
	for (quantum = 0; quantum < 480000 / WEBAUDIO_QUANTUM; quantum++) {
		(void)clock_gettime(CLOCK_MONOTONIC, &start);
		(void)run_quantum(convolve, &sound, quantum, output);
		(void)clock_gettime(CLOCK_MONOTONIC, &end);
		one = (double)(end.tv_sec - start.tv_sec) * 1000.0 + (double)(end.tv_nsec - start.tv_nsec) / 1.0e6;
		total += one;
		if (one > longest)
			longest = one;
	}
	printf("10 s stereo through 10 s stereo in %.0f ms, longest quantum %.3f ms\n", total, longest);

	webaudio_convolve_destroy(convolve);
	webaudio_response_destroy(response);
	free(samples[0]);
	free(samples[1]);
	sound_free(&sound);
	return 0;
}
