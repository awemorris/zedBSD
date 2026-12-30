/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The built-in decoder of uncompressed sound (a WAVE file's or an AVI
 * file's PCM): unsigned 8-bit, signed 16-, 24- and 32-bit and 32-bit float
 * samples, little-endian, of one to eight channels.  A packet's frames are
 * made stereo (one channel is both sides; of more, mixed by the order WAVE
 * files use for them) and given to the common converter (sound.c) in
 * blocks of PCM_BLOCK frames as it takes them.
 */

#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/audio/sound.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The frames given to the converter at once. */
#define PCM_BLOCK		1024U

/* The most channels a frame has. */
#define PCM_CHANNELS_MAX	8U

/* The samples' forms. */
#define PCM_U8			1U
#define PCM_S16			2U
#define PCM_S24			3U
#define PCM_S32			4U
#define PCM_F32			5U

/*
 * Each channel's gain into the left and the right side, by the order a
 * WAVE file gives them: front left, front right, front centre, low
 * frequency, back left, back right, side left, side right.
 */
static const float pcm_gains[PCM_CHANNELS_MAX][2] = {
    {1.0f, 0.0f},
    {0.0f, 1.0f},
    {0.70710678f, 0.70710678f},
    {0.0f, 0.0f},
    {0.70710678f, 0.0f},
    {0.0f, 0.70710678f},
    {0.70710678f, 0.0f},
    {0.0f, 0.70710678f}};

/*
 * The decoder: the samples' form, the channels, the gains of the channels
 * into the two sides, the rate and the bytes of
 * a frame; the packet waiting (its bytes, its frames, the frames given
 * and its time); whether the stream ended, the error that stops it, the
 * converter and one block made stereo.
 */
struct pcm_decoder {
	unsigned form;
	unsigned channels;
	float gains[PCM_CHANNELS_MAX][2];
	uint32_t rate;
	size_t block;
	unsigned char *bytes;
	size_t room;
	size_t frames;
	size_t given;
	int64_t time_us;
	int draining;
	int failed;
	struct media_pcm sound;
	float stereo[PCM_BLOCK * 2U];
};

static int pcm_load(void);
static const char *pcm_reason(void);
static int pcm_open(const struct media_track *track, void **state);
static const char *pcm_name(const void *state);
static int pcm_send(void *state, const struct media_packet *packet);
static int pcm_receive(void *state, int64_t *time_us);
static void *pcm_picture(void *state);
static size_t pcm_sound(void *state, int16_t *samples, size_t capacity, uint32_t rate);
static void pcm_flush(void *state);
static void pcm_close(void *state);
static int pcm_trim(void *state, int64_t before_us);
static int64_t pcm_frame_us(const void *state);
static float pcm_sample(const struct pcm_decoder *decoder, const unsigned char *frame, unsigned channel);
static void pcm_mix(struct pcm_decoder *decoder);
static int pcm_give(struct pcm_decoder *decoder);

/* The back end as decoder.c calls it; it has no pictures. */
const struct media_decoder_ops media_pcm_ops = {
    "libmedia",
    pcm_load,
    pcm_reason,
    pcm_open,
    pcm_name,
    pcm_send,
    pcm_receive,
    pcm_picture,
    pcm_sound,
    pcm_flush,
    pcm_close,
    NULL,
    NULL,
    NULL,
    NULL,
    pcm_trim,
    pcm_frame_us, NULL, NULL, NULL, NULL, NULL, NULL, NULL};

/* Nothing is loaded. */
static int
pcm_load(
	void)
{
	return 0;
}

/* Nothing makes it unavailable. */
static const char *
pcm_reason(
	void)
{
	return "";
}

/*
 * Opens a decoder for a PCM track, its samples' form by the container's
 * name for them.  Returns 0, MEDIA_PROBLEM_FORMAT for another codec,
 * MEDIA_PROBLEM_PROFILE for samples or a rate not decoded, or ENOMEM.
 */
static int
pcm_open(
	const struct media_track *track,
	void **result)
{
	struct pcm_decoder *decoder;
	unsigned form;
	size_t size;
	int same;
	int error;

	/* Another codec is another back end's. */
	*result = NULL;
	if (track->codec != MEDIA_CODEC_PCM)
		return MEDIA_PROBLEM_FORMAT;

	/* The samples' form and size. */
	form = 0U;
	size = 0U;
	same = strcmp(track->codec_name, "pcm_u8");
	if (same == 0) {
		form = PCM_U8;
		size = 1U;
	}
	same = strcmp(track->codec_name, "pcm_s16le");
	if (same == 0) {
		form = PCM_S16;
		size = 2U;
	}
	same = strcmp(track->codec_name, "pcm_s24le");
	if (same == 0) {
		form = PCM_S24;
		size = 3U;
	}
	same = strcmp(track->codec_name, "pcm_s32le");
	if (same == 0) {
		form = PCM_S32;
		size = 4U;
	}
	same = strcmp(track->codec_name, "pcm_f32le");
	if (same == 0) {
		form = PCM_F32;
		size = 4U;
	}
	if (form == 0U || track->channels == 0U || track->channels > PCM_CHANNELS_MAX)
		return MEDIA_PROBLEM_PROFILE;

	/* The decoder and its converter, which takes the track's rate. */
	decoder = calloc(1U, sizeof(*decoder));
	if (decoder == NULL)
		return ENOMEM;
	decoder->form = form;
	decoder->channels = track->channels;
	decoder->rate = track->sample_rate;
	decoder->block = size * track->channels;
	pcm_mix(decoder);
	error = media_pcm_init(&decoder->sound, track->sample_rate, track->end_us);
	if (error != 0) {
		free(decoder);
		return MEDIA_PROBLEM_PROFILE;
	}

	/* Succeeded: the decoder is open. */
	*result = decoder;
	return 0;
}

/* The codec's name. */
static const char *
pcm_name(
	const void *state)
{
	(void)state;
	return "pcm";
}

/*
 * Takes a packet's frames (a part of a frame at its end is dropped); NULL
 * ends the stream.  Returns 0, EAGAIN while a packet still waits, or
 * the error that stopped the decoder.
 */
static int
pcm_send(
	void *state,
	const struct media_packet *packet)
{
	struct pcm_decoder *decoder;
	unsigned char *bytes;
	size_t size;

	/* A failure stays until a flush. */
	decoder = state;
	if (decoder->failed != 0)
		return decoder->failed;

	/* The end of the stream. */
	if (packet == NULL) {
		decoder->draining = 1;
		return 0;
	}

	/* A packet after the end, or while one still waits. */
	if (decoder->draining != 0)
		return EINVAL;
	if (decoder->given < decoder->frames)
		return EAGAIN;

	/* Its whole frames, copied to wait for the converter. */
	size = packet->size - packet->size % decoder->block;
	if (size > decoder->room) {
		bytes = realloc(decoder->bytes, size);
		if (bytes == NULL)
			return ENOMEM;
		decoder->bytes = bytes;
		decoder->room = size;
	}
	if (size != 0U)
		memcpy(decoder->bytes, packet->data, size);
	decoder->frames = size / decoder->block;
	decoder->given = 0U;
	decoder->time_us = packet->pts_us;

	/* Succeeded: the frames wait. */
	return 0;
}

/*
 * Gives the converter the waiting frames until it has a block ready.
 * Returns 1 with the block's time, 0 when it needs more, or a negative
 * errno value.
 */
static int
pcm_receive(
	void *state,
	int64_t *time_us)
{
	struct pcm_decoder *decoder;
	int ready;
	int error;

	/* A failure stays until a flush. */
	decoder = state;
	if (decoder->failed != 0)
		return -decoder->failed;

	/* A block ready already. */
	ready = media_pcm_receive(&decoder->sound, time_us);
	if (ready != 0)
		return ready;

	/* The waiting frames, a block at a time. */
	while (decoder->given < decoder->frames) {
		error = pcm_give(decoder);
		if (error == EAGAIN)
			return 0;
		if (error != 0) {
			decoder->failed = error;
			return -error;
		}
		ready = media_pcm_receive(&decoder->sound, time_us);
		if (ready != 0)
			return ready;
	}

	/* At the end of the stream the last samples need no more after them. */
	if (decoder->draining != 0) {
		decoder->sound.drained = 1;
		ready = media_pcm_receive(&decoder->sound, time_us);
		if (ready != 0)
			return ready;
	}

	/* Nothing ready. */
	return 0;
}

/* There are no pictures. */
static void *
pcm_picture(
	void *state)
{
	(void)state;
	return NULL;
}

/* The block received, at the caller's rate. */
static size_t
pcm_sound(
	void *state,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	struct pcm_decoder *decoder;
	size_t frames;

	/* The converter's, its failure kept for the next receive. */
	decoder = state;
	frames = media_pcm_read(&decoder->sound, samples, capacity, rate);
	if (decoder->sound.error != 0)
		decoder->failed = decoder->sound.error;
	return frames;
}

/* Lets the waiting frames and the converter's samples go (a seek). */
static void
pcm_flush(
	void *state)
{
	struct pcm_decoder *decoder;

	/* Nothing waits, and the stream may go on. */
	decoder = state;
	decoder->frames = 0U;
	decoder->given = 0U;
	media_pcm_reset(&decoder->sound);
	decoder->draining = 0;
	decoder->failed = 0;
}

/* Lets the decoder go. */
static void
pcm_close(
	void *state)
{
	struct pcm_decoder *decoder;

	/* The converter, the bytes and the decoder. */
	decoder = state;
	media_pcm_close(&decoder->sound);
	free(decoder->bytes);
	free(decoder);
}

/* Drops the samples before a time (a seek inside a packet). */
static int
pcm_trim(
	void *state,
	int64_t before_us)
{
	struct pcm_decoder *decoder;

	/* The converter's. */
	decoder = state;
	media_pcm_trim(&decoder->sound, before_us);
	return 0;
}

/* Every sample decodes alone: no pre-roll is needed. */
static int64_t
pcm_frame_us(
	const void *state)
{
	(void)state;
	return 0;
}

/* One channel's sample of a frame, between -1 and 1. */
static float
pcm_sample(
	const struct pcm_decoder *decoder,
	const unsigned char *frame,
	unsigned channel)
{
	const unsigned char *at;
	uint32_t bits;
	int32_t value;
	float real;

	/* The sample's bytes, low byte first. */
	switch (decoder->form) {
	case PCM_U8:
		at = frame + channel;
		return ((float)at[0] - 128.0f) / 128.0f;
	case PCM_S16:
		at = frame + channel * 2U;
		value = (int16_t)((unsigned)at[0] | ((unsigned)at[1] << 8));
		return (float)value / 32768.0f;
	case PCM_S24:
		at = frame + channel * 3U;
		bits = (uint32_t)at[0] << 8 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 24;
		value = (int32_t)bits;
		return (float)(value / 256) / 8388608.0f;
	case PCM_S32:
		at = frame + channel * 4U;
		bits = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
		value = (int32_t)bits;
		return (float)((double)value / 2147483648.0);
	default:
		at = frame + channel * 4U;
		bits = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
		memcpy(&real, &bits, sizeof(real));
		if (!(real >= -1.0f))
			return -1.0f;
		if (!(real <= 1.0f))
			return 1.0f;
		return real;
	}
}

/*
 * Chooses the channels' gains into the two sides: one channel is both
 * sides; of two or more they follow pcm_gains, scaled so that the sum of
 * the gains into either side does not pass 1.
 */
static void
pcm_mix(
	struct pcm_decoder *decoder)
{
	float sums[2];
	float normal;
	unsigned channel;
	unsigned side;

	/* A single channel is heard on both sides at its own level. */
	if (decoder->channels == 1U) {
		decoder->gains[0][0] = 1.0f;
		decoder->gains[0][1] = 1.0f;
		return;
	}

	/* The table's gains and their sums into each side. */
	sums[0] = 0.0f;
	sums[1] = 0.0f;
	for (channel = 0U; channel < decoder->channels; channel++) {
		for (side = 0U; side < 2U; side++) {
			decoder->gains[channel][side] = pcm_gains[channel][side];
			sums[side] += pcm_gains[channel][side];
		}
	}

	/* The larger sum bounds the sum of the samples, as the AAC mix does. */
	normal = sums[0];
	if (sums[1] > normal)
		normal = sums[1];
	if (normal < 1.0f)
		normal = 1.0f;
	for (channel = 0U; channel < decoder->channels; channel++) {
		for (side = 0U; side < 2U; side++)
			decoder->gains[channel][side] /= normal;
	}
}

/*
 * Makes up to PCM_BLOCK waiting frames stereo and gives them to the
 * converter.  Returns 0, EAGAIN when it has no room for them yet, or
 * another errno value.
 */
static int
pcm_give(
	struct pcm_decoder *decoder)
{
	const unsigned char *frame;
	size_t frames;
	size_t i;
	unsigned channel;
	float left;
	float right;
	float value;
	int64_t time_us;
	int error;

	/* The next frames. */
	frames = decoder->frames - decoder->given;
	if (frames > PCM_BLOCK)
		frames = PCM_BLOCK;

	/* Each frame: its channels mixed into the two sides. */
	for (i = 0; i < frames; i++) {
		frame = decoder->bytes + (decoder->given + i) * decoder->block;
		left = 0.0f;
		right = 0.0f;
		for (channel = 0U; channel < decoder->channels; channel++) {
			value = pcm_sample(decoder, frame, channel);
			left += value * decoder->gains[channel][0];
			right += value * decoder->gains[channel][1];
		}
		decoder->stereo[i * 2U] = left;
		decoder->stereo[i * 2U + 1U] = right;
	}

	/* Given at the packet's time and the frames before them in it. */
	time_us = decoder->time_us + (int64_t)((uint64_t)decoder->given * 1000000U / decoder->rate);
	error = media_pcm_push(&decoder->sound, decoder->stereo, frames, time_us);
	if (error != 0)
		return error;
	decoder->given += frames;
	return 0;
}
