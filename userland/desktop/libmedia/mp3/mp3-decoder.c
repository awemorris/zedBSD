/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The built-in decoder of MP3 (MPEG audio Layer III, ISO/IEC 11172-3 and
 * 13818-3).  Packets are joined into one run of bytes, so that a packet may
 * hold several frames or part of one (as in a transport stream or an AVI
 * file).  Every frame gives the common converter (audio/sound.c) its whole
 * length of samples, silence where it cannot be decoded, so that the sound
 * stays at its time; the converter trims what is before the start and after
 * the end.
 */

#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/audio/sound.h"
#include "mp3-frame.h"
#include "mp3-synth.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most samples of one frame, and of the silence given at once. */
#define MP3_FRAME_SAMPLES	1152U

/* The most bytes kept of packets before their frames are taken, besides the packet. */
#define MP3_KEPT_MAX		4096U

/* A parameter a back end's signature takes and does not read. */
#define UNUSED_PARAMETER(name)	((void)(name))

/*
 * The decoder: the frames' reader and the synthesis, the frame read; the
 * bytes waiting (bytes[start..used)) and the time of the first packet since
 * the start or a seek, the frame's samples made and not yet taken by the converter
 * (stereo[given..pending), silent ones counted in silence), the converter and
 * its rate (0 before the first frame), the trim and the end asked for, and
 * the state of the stream.
 */
struct mp3_decoder {
	struct mp3_reader *reader;
	struct mp3_synth *synth;
	struct mp3_frame frame;
	unsigned char *bytes;
	size_t room;
	size_t start;
	size_t used;
	int64_t time_us;
	uint64_t emitted;
	float stereo[MP3_FRAME_SAMPLES * 2U];
	size_t pending;
	size_t given;
	size_t silence;
	uint32_t rate;
	uint32_t track_rate;
	int64_t end_us;
	int64_t before_us;
	int draining;
	int failed;
	int read_any;
	struct media_pcm sound;
};

static int mp3_load(void);
static const char *mp3_reason(void);
static int mp3_open(const struct media_track *track, void **state);
static const char *mp3_name(const void *state);
static int mp3_send(void *state, const struct media_packet *packet);
static int mp3_receive(void *state, int64_t *time_us);
static void *mp3_picture(void *state);
static size_t mp3_sound(void *state, int16_t *samples, size_t capacity, uint32_t rate);
static void mp3_flush(void *state);
static void mp3_close(void *state);
static int mp3_trim(void *state, int64_t before_us);
static int64_t mp3_frame_us(const void *state);
static int mp3_waiting(struct mp3_decoder *decoder, struct mp3_header *header);
static int mp3_next(struct mp3_decoder *decoder);
static int mp3_give(struct mp3_decoder *decoder);

/* The back end as decoder.c calls it; it has no pictures. */
const struct media_decoder_ops media_mp3_ops = {
	"libmedia",
	mp3_load,
	mp3_reason,
	mp3_open,
	mp3_name,
	mp3_send,
	mp3_receive,
	mp3_picture,
	mp3_sound,
	mp3_flush,
	mp3_close,
	NULL,
	NULL,
	NULL,
	NULL,
	mp3_trim,
	mp3_frame_us,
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
mp3_load(
	void)
{
	/* Succeeded: there is nothing to load. */
	return 0;
}

/* Nothing makes it unavailable. */
static const char *
mp3_reason(
	void)
{
	/* No reason: the back end is always there. */
	return "";
}

/*
 * Opens a decoder for an MP3 track.  Returns 0, MEDIA_PROBLEM_FORMAT for
 * another codec, or ENOMEM.
 */
static int
mp3_open(
	const struct media_track *track,
	void **result)
{
	struct mp3_decoder *decoder;
	int error;

	/* Another codec is another back end's. */
	*result = NULL;
	if (track->codec != MEDIA_CODEC_MP3)
		return MEDIA_PROBLEM_FORMAT;

	/* The decoder, its reader and its synthesis. */
	decoder = calloc(1U, sizeof(*decoder));
	if (decoder == NULL)
		return ENOMEM;

	/* The reader, then the synthesis if the reader was made. */
	error = mp3_reader_create(&decoder->reader);
	if (error == 0)
		error = mp3_synth_create(&decoder->synth);

	/* Lets a half-made decoder go. */
	if (error != 0) {
		mp3_close(decoder);
		return error;
	}

	/* The converter takes its rate from the first frame's header; the container's may be missing or wrong. */
	decoder->track_rate = track->sample_rate;
	decoder->end_us = track->end_us;

	/* Succeeded: the decoder is open. */
	*result = decoder;
	return 0;
}

/* The codec's name. */
static const char *
mp3_name(
	const void *state)
{
	UNUSED_PARAMETER(state);

	/* The name shown for the codec. */
	return "mp3";
}

/*
 * Takes a packet's bytes; NULL ends the stream.  Returns 0, EAGAIN while a
 * frame still waits, ENOTSUP for a stream of Layer I, II or the free format
 * (before anything was read), or the error that stopped the decoder.
 */
static int
mp3_send(
	void *state,
	const struct media_packet *packet)
{
	struct mp3_decoder *decoder;
	struct mp3_header header;
	unsigned char *bytes;
	size_t kept;
	size_t size;
	int waiting;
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

	/* A packet after the end, or while a frame still waits. */
	if (decoder->draining != 0)
		return EINVAL;

	/* Samples of the last frame still wait to be taken. */
	if (decoder->given < decoder->pending || decoder->silence != 0U)
		return EAGAIN;

	/* A whole frame still waits in the bytes. */
	waiting = mp3_waiting(decoder, &header);
	if (waiting)
		return EAGAIN;

	/* A stream this decoder does not take, told by its first bytes. */
	if (!decoder->read_any &&
	    decoder->used == decoder->start &&
	    packet->size >= MP3_HEADER_SIZE) {
		error = mp3_header_read(packet->data, &header);
		if (error == ENOTSUP)
			return ENOTSUP;
	}

	/* The bytes left over move to the front (too many are not of any frame). */
	kept = decoder->used - decoder->start;
	if (kept > MP3_KEPT_MAX)
		kept = 0U;

	/* Moves them there. */
	if (kept != 0U && decoder->start != 0U)
		memmove(decoder->bytes, decoder->bytes + decoder->start, kept);

	/* What is left now starts the run. */
	decoder->start = 0U;
	decoder->used = kept;

	/* The first packet since the start (or a seek) gives the sound its time; the converter counts on from it. */
	if (kept == 0U && decoder->emitted == 0U)
		decoder->time_us = packet->pts_us;

	/* The packet joins them. */
	size = kept + packet->size;
	if (size < kept || size > MEDIA_BITSTREAM_MAX)
		return EINVAL;

	/* Grows the run when the packet does not fit. */
	if (size > decoder->room) {
		bytes = realloc(decoder->bytes, size);
		if (bytes == NULL)
			return ENOMEM;

		/* The larger run is kept. */
		decoder->bytes = bytes;
		decoder->room = size;
	}

	/* Copies the packet after the bytes left over. */
	if (packet->size != 0U)
		memcpy(decoder->bytes + kept, packet->data, packet->size);

	/* The run now ends after the packet. */
	decoder->used = size;

	/* Succeeded: the bytes wait. */
	return 0;
}

/*
 * Gives the converter frames until it has a block ready.  Returns 1 with the
 * block's time, 0 when it needs more, or a negative errno value.
 */
static int
mp3_receive(
	void *state,
	int64_t *time_us)
{
	struct mp3_decoder *decoder;
	int ready;
	int error;
	int frames;

	/* A failure stays until a flush. */
	decoder = state;
	if (decoder->failed != 0)
		return -decoder->failed;

	/* Frames until a block is ready. */
	for (;;) {
		/* A block ready already. */
		if (decoder->rate != 0U) {
			ready = media_pcm_receive(&decoder->sound, time_us);
			if (ready != 0)
				return ready;
		}

		/* The samples made and not yet taken, then the next frame's. */
		if (decoder->given >= decoder->pending && decoder->silence == 0U) {
			frames = mp3_next(decoder);
			if (frames < 0) {
				decoder->failed = -frames;
				return frames;
			}

			/* No whole frame waits: leaves the loop. */
			if (frames == 0)
				break;
		}

		/* Gives the converter the samples that wait. */
		error = mp3_give(decoder);
		if (error == EAGAIN)
			return 0;

		/* Another failure stops the decoder until a flush. */
		if (error != 0) {
			decoder->failed = error;
			return -error;
		}
	}

	/* At the end of the stream the last samples need no more after them. */
	if (decoder->draining != 0 && decoder->rate != 0U) {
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
mp3_picture(
	void *state)
{
	UNUSED_PARAMETER(state);

	/* No picture: the codec is sound only. */
	return NULL;
}

/* The block received, at the caller's rate. */
static size_t
mp3_sound(
	void *state,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	struct mp3_decoder *decoder;
	size_t frames;

	/* Nothing was received before the first frame. */
	decoder = state;
	if (decoder->rate == 0U)
		return 0U;

	/* The converter's, its failure kept for the next receive. */
	frames = media_pcm_read(&decoder->sound, samples, capacity, rate);
	if (decoder->sound.error != 0)
		decoder->failed = decoder->sound.error;

	/* Reports how many frames were written. */
	return frames;
}

/* Lets the waiting bytes, the frames' memory and the converter's samples go (a seek). */
static void
mp3_flush(
	void *state)
{
	struct mp3_decoder *decoder;

	/* Nothing waits, nothing is remembered, and the stream may go on. */
	decoder = state;
	decoder->start = 0U;
	decoder->used = 0U;
	decoder->pending = 0U;
	decoder->given = 0U;
	decoder->silence = 0U;
	decoder->emitted = 0U;
	mp3_reader_reset(decoder->reader);
	mp3_synth_reset(decoder->synth);
	if (decoder->rate != 0U)
		media_pcm_reset(&decoder->sound);

	/* The trim, the end of the stream and a failure are forgotten. */
	decoder->before_us = 0;
	decoder->draining = 0;
	decoder->failed = 0;
}

/* Lets the decoder go. */
static void
mp3_close(
	void *state)
{
	struct mp3_decoder *decoder;

	/* The converter, the synthesis, the reader, the bytes and the decoder. */
	decoder = state;
	media_pcm_close(&decoder->sound);
	mp3_synth_free(decoder->synth);
	mp3_reader_free(decoder->reader);
	free(decoder->bytes);
	free(decoder);
}

/* Drops the samples before a time (a seek inside a frame). */
static int
mp3_trim(
	void *state,
	int64_t before_us)
{
	struct mp3_decoder *decoder;

	/* Kept for the converter that the first frame makes, and given to the one already made. */
	decoder = state;
	decoder->before_us = before_us;
	if (decoder->rate != 0U)
		media_pcm_trim(&decoder->sound, before_us);

	/* Succeeded: the trim is set. */
	return 0;
}

/* A frame's length: its transform overlaps the next (the reader starts early enough for the reservoir). */
static int64_t
mp3_frame_us(
	const void *state)
{
	const struct mp3_decoder *decoder;
	uint32_t rate;
	uint64_t samples;

	/* The rate of the stream, or the container's before the first frame. */
	decoder = state;
	rate = decoder->rate;
	if (rate == 0U)
		rate = decoder->track_rate;

	/* No rate known yet: no length is known. */
	if (rate == 0U)
		return 0;

	/* 1152 samples at the MPEG-1 rates, 576 at the low ones. */
	samples = 576U;
	if (rate >= 32000U)
		samples = 1152U;

	/* The length in microseconds, rounded up. */
	return (int64_t)((samples * 1000000U + rate - 1U) / rate);
}

/*
 * Tells whether a whole frame waits.  Bytes that are no header are passed
 * over; the header of the frame at the start is returned.
 */
static int
mp3_waiting(
	struct mp3_decoder *decoder,
	struct mp3_header *header)
{
	int error;

	/* Each byte until a frame's header. */
	while (decoder->used - decoder->start >= MP3_HEADER_SIZE) {
		error = mp3_header_read(decoder->bytes + decoder->start, header);
		if (error != 0) {
			decoder->start++;
			continue;
		}

		/* The whole frame must be there. */
		if (header->size > decoder->used - decoder->start)
			return 0;

		/* Succeeded: a whole frame waits. */
		return 1;
	}

	/* No frame. */
	return 0;
}

/*
 * Decodes the next waiting frame into samples (or counts its silence).
 * Returns 1 with one, 0 when no whole frame waits, or a negative errno value.
 */
static int
mp3_next(
	struct mp3_decoder *decoder)
{
	struct mp3_header header;
	uint32_t rate;
	unsigned granule;
	unsigned channel;
	unsigned i;
	size_t samples;
	int waiting;
	int status;
	int error;

	/* A whole frame. */
	waiting = mp3_waiting(decoder, &header);
	if (!waiting)
		return 0;

	/* Its lines, taken from the run. */
	error = mp3_reader_frame(decoder->reader, decoder->bytes + decoder->start, header.size, &decoder->frame);
	decoder->start += header.size;
	decoder->read_any = 1;

	/* The first frame's rate makes the converter. */
	if (decoder->rate == 0U) {
		rate = header.rate;
		status = media_pcm_init(&decoder->sound, rate, decoder->end_us);
		if (status != 0)
			return -status;

		/* Drops the samples a seek asked to skip. */
		media_pcm_trim(&decoder->sound, decoder->before_us);
		decoder->rate = rate;
	}

	/* A frame that cannot be decoded, or of another rate, is silence of its length, and the synthesis starts afresh. */
	if (error != 0 || header.rate != decoder->rate) {
		mp3_synth_reset(decoder->synth);
		decoder->silence = (size_t)((uint64_t)header.samples * decoder->rate / header.rate);
		return 1;
	}

	/* Each granule's channels through the synthesis, interleaved. */
	samples = (size_t)decoder->frame.granules * 576U;
	for (granule = 0U; granule < decoder->frame.granules; granule++) {
		for (channel = 0U; channel < header.channels; channel++) {
			mp3_synth_granule(decoder->synth, channel, &decoder->frame.channel[granule][channel], header.row, header.low_rate,
					  decoder->stereo + (size_t)granule * 576U * 2U + channel, 2U);
		}
	}

	/* One channel is heard on both sides. */
	if (header.channels == 1U) {
		for (i = 0U; i < samples; i++)
			decoder->stereo[i * 2U + 1U] = decoder->stereo[i * 2U];
	}

	/* The frame's samples wait, none taken yet. */
	decoder->pending = samples;
	decoder->given = 0U;

	/* Succeeded: a frame's samples wait. */
	return 1;
}

/*
 * Gives the converter the waiting samples (or silence) at the time the count
 * so far makes.  Returns 0, EAGAIN when it has no room, or another errno value.
 */
static int
mp3_give(
	struct mp3_decoder *decoder)
{
	static const float quiet[MP3_FRAME_SAMPLES * 2U];
	const float *samples;
	size_t count;
	int64_t time_us;
	int error;

	/* Silence a frame's worth at a time, or the frame's samples. */
	if (decoder->silence != 0U) {
		count = decoder->silence;
		if (count > MP3_FRAME_SAMPLES)
			count = MP3_FRAME_SAMPLES;

		/* The silence comes from the zero samples. */
		samples = quiet;
	} else {
		count = decoder->pending - decoder->given;
		samples = decoder->stereo + decoder->given * 2U;
	}

	/* Nothing waits to be given. */
	if (count == 0U)
		return 0;

	/* At the run's time and the samples given before (the converter reads the first and counts after). */
	time_us = decoder->time_us + (int64_t)(decoder->emitted * 1000000U / decoder->rate);
	error = media_pcm_push(&decoder->sound, samples, count, time_us);
	if (error != 0)
		return error;

	/* Counts what the converter was given, against the silence or the frame's samples. */
	decoder->emitted += count;
	if (decoder->silence != 0U)
		decoder->silence -= count;
	else
		decoder->given += count;

	/* Succeeded: the converter has the samples. */
	return 0;
}
