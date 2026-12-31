/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The built-in decoder of Opus (RFC 6716), for what Ogg, Matroska, WebM and
 * MP4 carry (RFC 7845): one stream of one or two channels, or several streams
 * of up to 8 channels, which are mixed to two (opus-streams.c).  A packet is
 * decoded at once, to 48 kHz stereo, and handed to the common converter
 * (audio/sound.c) in pieces.  The stream's header gain is applied; its
 * pre-skip is not: the reader already takes it off the times, and the
 * converter drops the samples before the start.  The sound's time is the
 * first packet's and the count after it, so where a packet's time is later
 * than the count (packets lost), silence fills the gap.
 */

#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/audio/sound.h"
#include "opus-frame.h"
#include "opus-streams.h"
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The samples given to the converter at once: 20 ms. */
#define OPUS_DECODER_PIECE	960U

/* The rate every Opus stream is decoded at. */
#define OPUS_DECODER_RATE	48000U

/* The bytes of an OpusHead without its channel mapping. */
#define OPUS_HEAD_BYTES		19U

/* How far before a seek's target the decoding starts (RFC 7845 4.6). */
#define OPUS_DECODER_PREROLL_US	80000

/*
 * How much later than the count a packet's time may be before silence fills the
 * gap: WebM rounds times to milliseconds, and a shorter gap is not heard.  The
 * longest gap filled is an hour.
 */
#define OPUS_DECODER_GAP_US		10000U
#define OPUS_DECODER_GAP_MAX_US		3600000000ULL

/* The silence a gap is filled with, one piece of it. */
static const float opus_silence[OPUS_DECODER_PIECE * 2U];

/* A parameter a back end's signature takes and does not read. */
#define UNUSED_PARAMETER(name)	((void)(name))

/*
 * The decoder: the Opus streams' decoders, the last packet's sound and how much of it
 * the converter has (stereo[given..pending)), the header's gain, the time of
 * the first packet since the start or a seek and the samples given since,
 * the samples of a gap still to be given as silence before the packet's sound,
 * the converter, and the state of the stream.
 */
struct opus_decoder {
	struct media_opus_streams *streams;
	float stereo[MEDIA_OPUS_SAMPLES * 2U];
	size_t pending;
	size_t given;
	float gain;
	int64_t time_us;
	int timed;
	uint64_t emitted;
	uint64_t silence;
	struct media_pcm sound;
	int draining;
	int failed;
};

static int opus_load(void);
static const char *opus_reason(void);
static int opus_open(const struct media_track *track, void **state);
static int opus_head_gain(const struct media_track *track, float *gain);
static const char *opus_name(const void *state);
static int opus_send(void *state, const struct media_packet *packet);
static int opus_receive(void *state, int64_t *time_us);
static void *opus_picture(void *state);
static size_t opus_sound(void *state, int16_t *samples, size_t capacity, uint32_t rate);
static void opus_flush(void *state);
static void opus_close(void *state);
static int opus_trim(void *state, int64_t before_us);
static int64_t opus_frame_us(const void *state);
static int opus_give(struct opus_decoder *decoder);

/* The back end as decoder.c calls it; it has no pictures. */
const struct media_decoder_ops media_opus_ops = {
	"libmedia",
	opus_load,
	opus_reason,
	opus_open,
	opus_name,
	opus_send,
	opus_receive,
	opus_picture,
	opus_sound,
	opus_flush,
	opus_close,
	NULL,
	NULL,
	NULL,
	NULL,
	opus_trim,
	opus_frame_us,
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
opus_load(
	void)
{
	/* Succeeded: there is nothing to load. */
	return 0;
}

/* Nothing makes it unavailable. */
static const char *
opus_reason(
	void)
{
	/* Reports no reason. */
	return "";
}

/*
 * Opens a decoder for an Opus track.  Returns 0, MEDIA_PROBLEM_FORMAT for
 * another codec or a header it does not take, or ENOMEM.
 */
static int
opus_open(
	const struct media_track *track,
	void **result)
{
	struct opus_decoder *decoder;
	float gain;
	int error;

	/* Another codec is another back end's. */
	*result = NULL;
	if (track->codec != MEDIA_CODEC_OPUS)
		return MEDIA_PROBLEM_FORMAT;

	/* The header's version and the gain to apply. */
	error = opus_head_gain(track, &gain);
	if (error != 0)
		return error;

	/* The decoder and the converter. */
	decoder = calloc(1U, sizeof(*decoder));
	if (decoder == NULL)
		return ENOMEM;

	/* Keeps the gain and makes the converter, then the streams' decoders. */
	decoder->gain = gain;
	error = media_pcm_init(&decoder->sound, OPUS_DECODER_RATE, track->end_us);
	if (error == 0)
		error = media_opus_streams_create(&decoder->streams, track->private_data, track->private_size);

	/* A decoder that could not be made whole is let go. */
	if (error != 0) {
		opus_close(decoder);
		return error;
	}

	/* Succeeded: the decoder is open. */
	*result = decoder;
	return 0;
}

/*
 * Reads the track's OpusHead, when it has one: version 0 to 15 and the output
 * gain in Q7.8 dB.  The channel mapping is the streams' decoders' to read.
 *
 * Procedure referenced: RFC 7845 section 5.1
 */
static int
opus_head_gain(
	const struct media_track *track,
	float *gain)
{
	const unsigned char *head;
	unsigned value;
	int decibels;
	int compared;

	/* A container that gives no header: the stream's own packets are enough. */
	*gain = 1.0f;
	head = track->private_data;
	if (head == NULL)
		return 0;

	/* A whole header of a version whose layout is known. */
	if (track->private_size < OPUS_HEAD_BYTES)
		return MEDIA_PROBLEM_FORMAT;

	/* The header starts with its magic, and the version's high part is 0. */
	compared = memcmp(head, "OpusHead", 8U);
	if (compared != 0 || (head[8] >> 4) != 0U)
		return MEDIA_PROBLEM_FORMAT;

	/* The signed gain, in 1/256 dB. */
	value = (unsigned)head[16] | ((unsigned)head[17] << 8);
	decibels = (int)value;
	if (value >= 0x8000U)
		decibels = (int)value - 0x10000;

	/* The gain as a factor. */
	*gain = (float)pow(10.0, (double)decibels / 5120.0);

	/* Succeeded: the gain to apply. */
	return 0;
}

/* The codec's name. */
static const char *
opus_name(
	const void *state)
{
	UNUSED_PARAMETER(state);

	/* Reports the name. */
	return "opus";
}

/*
 * Decodes a packet; NULL ends the stream.  Returns 0, EAGAIN while a packet's
 * sound still waits, or the error that stopped the decoder.  A packet that
 * nothing can be made of gives no sound.
 */
static int
opus_send(
	void *state,
	const struct media_packet *packet)
{
	struct opus_decoder *decoder;
	size_t samples;
	size_t index;
	uint64_t gap_us;
	int64_t expected_us;
	int error;

	/* A failure stays until a flush. */
	decoder = state;
	if (decoder->failed != 0)
		return decoder->failed;

	/* The end of the stream. */
	if (packet == NULL) {
		decoder->draining = 1;
		return 0;
	}

	/* A packet after the end, or while the last one's sound waits. */
	if (decoder->draining != 0)
		return EINVAL;

	/* The last packet's sound goes first. */
	if (decoder->given < decoder->pending)
		return EAGAIN;

	/* The packet's sound, with the header's gain. */
	error = media_opus_streams_decode(decoder->streams, packet->data, packet->size, decoder->stereo, &samples);
	if (error != 0)
		return 0;

	/* Applies the header's gain. */
	for (index = 0; index < 2U * samples; index++)
		decoder->stereo[index] *= decoder->gain;

	/* The first packet since the start (or a seek) gives the sound its time; the converter counts on from it. */
	if (!decoder->timed) {
		decoder->time_us = packet->pts_us;
		decoder->timed = 1;
	}

	/* A packet later than the count (some lost before it) comes after silence, at its time. */
	expected_us = decoder->time_us + (int64_t)(decoder->emitted * 1000000U / OPUS_DECODER_RATE);
	gap_us = 0;
	if (packet->pts_us > expected_us)
		gap_us = (uint64_t)packet->pts_us - (uint64_t)expected_us;

	/* No longer than the longest gap filled. */
	if (gap_us > OPUS_DECODER_GAP_MAX_US)
		gap_us = OPUS_DECODER_GAP_MAX_US;

	/* A gap long enough to hear, before a packet with sound. */
	if (gap_us > OPUS_DECODER_GAP_US && samples > 0U)
		decoder->silence = gap_us * OPUS_DECODER_RATE / 1000000U;

	/* The packet's sound waits for the converter. */
	decoder->pending = samples;
	decoder->given = 0;

	/* Succeeded: the sound waits. */
	return 0;
}

/*
 * Gives the converter pieces until it has a block ready.  Returns 1 with the
 * block's time, 0 when it needs more, or a negative errno value.
 */
static int
opus_receive(
	void *state,
	int64_t *time_us)
{
	struct opus_decoder *decoder;
	int ready;
	int error;

	/* A failure stays until a flush. */
	decoder = state;
	if (decoder->failed != 0)
		return -decoder->failed;

	/* Pieces until a block is ready. */
	for (;;) {
		/* A block ready already. */
		ready = media_pcm_receive(&decoder->sound, time_us);
		if (ready != 0)
			return ready;

		/* The samples decoded and not yet given. */
		if (decoder->given >= decoder->pending)
			break;

		/* Gives the converter the next piece. */
		error = opus_give(decoder);
		if (error == EAGAIN)
			return 0;

		/* A converter that fails stops the decoder. */
		if (error != 0) {
			decoder->failed = error;
			return -error;
		}
	}

	/* At the end of the stream the last samples need no more after them. */
	if (decoder->draining != 0) {
		decoder->sound.drained = 1;
		ready = media_pcm_receive(&decoder->sound, time_us);
		if (ready != 0)
			return ready;
	}

	/* Succeeded: nothing is ready yet. */
	return 0;
}

/* There are no pictures. */
static void *
opus_picture(
	void *state)
{
	UNUSED_PARAMETER(state);

	/* There is no picture. */
	return NULL;
}

/* The block received, at the caller's rate. */
static size_t
opus_sound(
	void *state,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	struct opus_decoder *decoder;
	size_t frames;

	/* The converter's, its failure kept for the next receive. */
	decoder = state;
	frames = media_pcm_read(&decoder->sound, samples, capacity, rate);
	if (decoder->sound.error != 0)
		decoder->failed = decoder->sound.error;

	/* Reports the frames read. */
	return frames;
}

/* Lets the waiting sound, the decoder's memory of the stream and the converter's samples go (a seek). */
static void
opus_flush(
	void *state)
{
	struct opus_decoder *decoder;

	/* Nothing waits, nothing is remembered, and the stream may go on. */
	decoder = state;
	decoder->pending = 0;
	decoder->given = 0;
	decoder->emitted = 0;
	decoder->silence = 0;
	decoder->timed = 0;
	media_opus_streams_reset(decoder->streams);
	media_pcm_reset(&decoder->sound);
	decoder->draining = 0;
	decoder->failed = 0;
}

/* Lets the decoder go. */
static void
opus_close(
	void *state)
{
	struct opus_decoder *decoder;

	/* The converter, the streams' decoders and the state. */
	decoder = state;
	media_pcm_close(&decoder->sound);
	media_opus_streams_free(decoder->streams);
	free(decoder);
}

/* Drops the samples before a time (a seek inside a packet). */
static int
opus_trim(
	void *state,
	int64_t before_us)
{
	struct opus_decoder *decoder;

	/* Lets the converter drop what comes before the time. */
	decoder = state;
	media_pcm_trim(&decoder->sound, before_us);

	/* Succeeded: what comes out starts there. */
	return 0;
}

/* How far before a seek's target the packets are to be given, for the layers to settle. */
static int64_t
opus_frame_us(
	const void *state)
{
	UNUSED_PARAMETER(state);

	/* Reports the lead a seek needs. */
	return OPUS_DECODER_PREROLL_US;
}

/*
 * Gives the converter the next piece of a gap's silence, else of the packet's
 * sound, at the time the count so far makes.  Returns 0, EAGAIN when it has no
 * room, or another errno value.
 */
static int
opus_give(
	struct opus_decoder *decoder)
{
	size_t count;
	int64_t time_us;
	int error;

	/* At the run's time and the samples given before (the converter reads the first and counts after). */
	time_us = decoder->time_us + (int64_t)(decoder->emitted * 1000000U / OPUS_DECODER_RATE);

	/* A gap's silence comes before the sound of the packet after it. */
	if (decoder->silence > 0U) {
		count = OPUS_DECODER_PIECE;
		if (decoder->silence < OPUS_DECODER_PIECE)
			count = (size_t)decoder->silence;

		/* The silence, at the run's time. */
		error = media_pcm_push(&decoder->sound, opus_silence, count, time_us);
		if (error != 0)
			return error;

		/* Counts the silence given, which moves the next piece's time. */
		decoder->emitted += count;
		decoder->silence -= count;

		/* Succeeded: the converter has the silence. */
		return 0;
	}

	/* The next piece of the packet's sound, at most one piece of what is left. */
	count = decoder->pending - decoder->given;
	if (count > OPUS_DECODER_PIECE)
		count = OPUS_DECODER_PIECE;

	/* The piece, at the run's time. */
	error = media_pcm_push(&decoder->sound, decoder->stereo + decoder->given * 2U, count, time_us);
	if (error != 0)
		return error;

	/* Counts the samples given, which moves the next piece's time. */
	decoder->emitted += count;
	decoder->given += count;

	/* Succeeded: the converter has the piece. */
	return 0;
}
