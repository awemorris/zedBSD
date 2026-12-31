/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The built-in FLAC decoder.  A packet is one frame; it is decoded
 * (flac-frame.c) when the converter is ready for it, made stereo by where
 * each channel is heard from and given to the common converter (sound.c) in
 * blocks of FLAC_BLOCK frames.  A damaged frame is silence of its length,
 * so that the sound keeps its time.
 */

#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/audio/downmix.h"
#include "userland/desktop/libmedia/audio/sound.h"
#include "userland/desktop/libmedia/flac/flac-frame.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The frames given to the converter at once. */
#define FLAC_BLOCK		1024U

/* The highest rate the converter takes. */
#define FLAC_RATE_MAX		192000U

/* Where each channel is heard from, by the number of channels (RFC 9639 9.1.3). */
static const uint8_t flac_places[FLAC_CHANNELS_MAX][FLAC_CHANNELS_MAX] = {
	{MEDIA_PLACE_CENTRE},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_CENTRE},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_LOW, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_LOW, MEDIA_PLACE_BACK_CENTRE, MEDIA_PLACE_SIDE_LEFT,
	 MEDIA_PLACE_SIDE_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_LOW, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT,
	 MEDIA_PLACE_SIDE_LEFT, MEDIA_PLACE_SIDE_RIGHT}};

/*
 * The decoder: the stream, the gains of its channels into the two sides; the
 * packet waiting to be decoded (its bytes and time); the frame decoded (its
 * samples by channel, their number and the number given); whether the stream
 * ended, the error that stops it, the converter and one block made stereo.
 */
struct flac_decoder {
	struct flac_stream stream;
	float gains[FLAC_CHANNELS_MAX][2];
	unsigned char *bytes;
	size_t room;
	size_t size;
	int waiting;
	int64_t time_us;
	int32_t *samples;
	size_t frames;
	size_t given;
	int draining;
	int failed;
	struct media_pcm sound;
	float stereo[FLAC_BLOCK * 2U];
};

static int flac_load(void);
static const char *flac_reason(void);
static int flac_decoder_open(const struct media_track *track, void **state);
static const char *flac_name(const void *state);
static int flac_send(void *state, const struct media_packet *packet);
static int flac_receive(void *state, int64_t *time_us);
static void *flac_picture(void *state);
static size_t flac_sound(void *state, int16_t *samples, size_t capacity, uint32_t rate);
static void flac_flush(void *state);
static void flac_decoder_close(void *state);
static int flac_trim(void *state, int64_t before_us);
static int64_t flac_frame_us(const void *state);
static int flac_decode(struct flac_decoder *decoder);
static int flac_give(struct flac_decoder *decoder);

/* The back end as decoder.c calls it; it has no pictures. */
const struct media_decoder_ops media_flac_ops = {
	"libmedia",
	flac_load,
	flac_reason,
	flac_decoder_open,
	flac_name,
	flac_send,
	flac_receive,
	flac_picture,
	flac_sound,
	flac_flush,
	flac_decoder_close,
	NULL,
	NULL,
	NULL,
	NULL,
	flac_trim,
	flac_frame_us,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL
};

/* Nothing is loaded. */
static int
flac_load(
	void)
{
	/* Succeeded: there is nothing to load. */
	return 0;
}

/* Nothing makes it unavailable. */
static const char *
flac_reason(
	void)
{
	/* No reason: the back end is always there. */
	return "";
}

/*
 * Opens a decoder for a FLAC track, whose private data is STREAMINFO.
 * Returns 0, MEDIA_PROBLEM_FORMAT for another codec or no description,
 * MEDIA_PROBLEM_PROFILE for a rate not taken, or ENOMEM.
 */
static int
flac_decoder_open(
	const struct media_track *track,
	void **result)
{
	struct flac_decoder *decoder;
	struct flac_stream stream;
	int error;

	/* Another codec is another back end's. */
	*result = NULL;
	if (track->codec != MEDIA_CODEC_FLAC)
		return MEDIA_PROBLEM_FORMAT;

	/* The stream's description. */
	if (track->private_size != FLAC_STREAMINFO_SIZE)
		return MEDIA_PROBLEM_FORMAT;

	/* Reads the description. */
	error = flac_stream_read(track->private_data, &stream);
	if (error != 0)
		return MEDIA_PROBLEM_FORMAT;

	/* The converter takes rates up to its limit only. */
	if (stream.rate > FLAC_RATE_MAX)
		return MEDIA_PROBLEM_PROFILE;

	/* The decoder, with room for the largest frame's samples. */
	decoder = calloc(1U, sizeof(*decoder));
	if (decoder == NULL)
		return ENOMEM;

	/* Keeps the stream and makes room for the largest frame. */
	decoder->stream = stream;
	decoder->samples = malloc((size_t)stream.channels * stream.block_max * sizeof(*decoder->samples));
	if (decoder->samples == NULL) {
		free(decoder);
		return ENOMEM;
	}

	/* The gains of the channels into the two sides. */
	media_downmix_gains(flac_places[stream.channels - 1U], stream.channels, decoder->gains);

	/* Its converter, which takes the stream's rate. */
	error = media_pcm_init(&decoder->sound, stream.rate, track->end_us);
	if (error != 0) {
		free(decoder->samples);
		free(decoder);
		return MEDIA_PROBLEM_PROFILE;
	}

	/* Succeeded: the decoder is open. */
	*result = decoder;
	return 0;
}

/* The codec's name. */
static const char *
flac_name(
	const void *state)
{
	(void)state;

	/* The name shown for the codec. */
	return "flac";
}

/*
 * Takes a packet's frame; NULL ends the stream.  Returns 0, EAGAIN while one
 * still waits, ENOMEM, or the error that stopped the decoder.
 */
static int
flac_send(
	void *state,
	const struct media_packet *packet)
{
	struct flac_decoder *decoder;
	unsigned char *bytes;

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

	/* A frame still waits, or its samples are not all taken. */
	if (decoder->waiting != 0 || decoder->given < decoder->frames)
		return EAGAIN;

	/* The frame's bytes, copied to wait. */
	if (packet->size > decoder->room) {
		bytes = realloc(decoder->bytes, packet->size);
		if (bytes == NULL)
			return ENOMEM;

		/* The larger room is kept. */
		decoder->bytes = bytes;
		decoder->room = packet->size;
	}

	/* Copies the frame. */
	if (packet->size != 0U)
		memcpy(decoder->bytes, packet->data, packet->size);

	/* The frame waits with its time. */
	decoder->size = packet->size;
	decoder->time_us = packet->pts_us;
	decoder->waiting = 1;

	/* Succeeded: the frame waits. */
	return 0;
}

/*
 * Decodes the waiting frame and gives the converter its samples until it has
 * a block ready.  Returns 1 with the block's time, 0 when it needs more, or
 * a negative errno value.
 */
static int
flac_receive(
	void *state,
	int64_t *time_us)
{
	struct flac_decoder *decoder;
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

	/* The waiting frame, decoded once. */
	if (decoder->waiting != 0) {
		error = flac_decode(decoder);
		if (error != 0) {
			decoder->failed = error;
			return -error;
		}
	}

	/* Its samples, a block at a time. */
	while (decoder->given < decoder->frames) {
		error = flac_give(decoder);
		if (error == EAGAIN)
			return 0;

		/* Another failure stops the decoder until a flush. */
		if (error != 0) {
			decoder->failed = error;
			return -error;
		}

		/* A block may be ready now. */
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
flac_picture(
	void *state)
{
	(void)state;

	/* No picture: the codec is sound only. */
	return NULL;
}

/* The block received, at the caller's rate. */
static size_t
flac_sound(
	void *state,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	struct flac_decoder *decoder;
	size_t frames;

	/* The converter's, its failure kept for the next receive. */
	decoder = state;
	frames = media_pcm_read(&decoder->sound, samples, capacity, rate);
	if (decoder->sound.error != 0)
		decoder->failed = decoder->sound.error;

	/* Reports how many frames were written. */
	return frames;
}

/* Lets the waiting frame and the converter's samples go (a seek). */
static void
flac_flush(
	void *state)
{
	struct flac_decoder *decoder;

	/* Nothing waits, and the stream may go on. */
	decoder = state;
	decoder->waiting = 0;
	decoder->frames = 0U;
	decoder->given = 0U;
	media_pcm_reset(&decoder->sound);
	decoder->draining = 0;
	decoder->failed = 0;
}

/* Lets the decoder go. */
static void
flac_decoder_close(
	void *state)
{
	struct flac_decoder *decoder;

	/* The converter, the samples, the bytes and the decoder. */
	decoder = state;
	media_pcm_close(&decoder->sound);
	free(decoder->samples);
	free(decoder->bytes);
	free(decoder);
}

/* Drops the samples before a time (a seek inside a frame). */
static int
flac_trim(
	void *state,
	int64_t before_us)
{
	struct flac_decoder *decoder;

	/* The converter's. */
	decoder = state;
	media_pcm_trim(&decoder->sound, before_us);

	/* Succeeded: the trim is set. */
	return 0;
}

/* Every frame decodes alone: no pre-roll is needed. */
static int64_t
flac_frame_us(
	const void *state)
{
	(void)state;

	/* A frame's decoding needs no time before it. */
	return 0;
}

/*
 * Decodes the waiting frame into samples.  A damaged one is silence of the
 * length its header says, or of the stream's one block size when the header
 * does not read; with neither it is dropped.  Returns 0 or ENOMEM.
 */
static int
flac_decode(
	struct flac_decoder *decoder)
{
	struct flac_header header;
	size_t silent;
	int error;

	/* The frame. */
	decoder->waiting = 0;
	decoder->given = 0U;
	error = flac_frame_decode(&decoder->stream, decoder->bytes, decoder->size, &header, decoder->samples);
	if (error == ENOMEM)
		return ENOMEM;

	/* A frame that decoded: its samples wait. */
	if (error == 0) {
		decoder->frames = header.samples;
		return 0;
	}

	/* Damaged: how long it was. */
	silent = 0U;
	error = flac_header_read(decoder->bytes, decoder->size, &decoder->stream, &header);
	if (error == 0)
		silent = header.samples;
	else if (decoder->stream.block_min == decoder->stream.block_max)
		silent = decoder->stream.block_max;

	/* Succeeded: that much silence (channel by channel, so all of the first ones are zero). */
	memset(decoder->samples, 0, silent * decoder->stream.channels * sizeof(*decoder->samples));
	decoder->frames = silent;

	/* Succeeded: the silence waits. */
	return 0;
}

/*
 * Makes up to FLAC_BLOCK decoded frames stereo and gives them to the
 * converter.  Returns 0, EAGAIN when it has no room for them yet, or
 * another errno value.
 */
static int
flac_give(
	struct flac_decoder *decoder)
{
	size_t frames;
	size_t index;
	unsigned channel;
	double scale;
	float left;
	float right;
	float value;
	int64_t time_us;
	int error;

	/* The next frames. */
	frames = decoder->frames - decoder->given;
	if (frames > FLAC_BLOCK)
		frames = FLAC_BLOCK;

	/* Each frame: its channels, scaled to -1 to 1, mixed into the two sides. */
	scale = (double)((uint64_t)1 << (decoder->stream.bits - 1U));
	for (index = 0; index < frames; index++) {
		left = 0.0f;
		right = 0.0f;
		for (channel = 0U; channel < decoder->stream.channels; channel++) {
			value = (float)((double)decoder->samples[(size_t)channel * decoder->frames + decoder->given + index] / scale);
			left += value * decoder->gains[channel][0];
			right += value * decoder->gains[channel][1];
		}

		/* The frame's two sides. */
		decoder->stereo[index * 2U] = left;
		decoder->stereo[index * 2U + 1U] = right;
	}

	/* Given at the packet's time and the frames before them in it. */
	time_us = decoder->time_us + (int64_t)((uint64_t)decoder->given * 1000000U / decoder->stream.rate);
	error = media_pcm_push(&decoder->sound, decoder->stereo, frames, time_us);
	if (error != 0)
		return error;

	/* Succeeded: the converter has the block. */
	decoder->given += frames;
	return 0;
}
