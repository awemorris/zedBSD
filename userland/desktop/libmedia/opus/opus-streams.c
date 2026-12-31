/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Opus streams of one track, mixed to two channels (RFC 7845 3 and 5.1).
 * A container's packet holds one packet of each stream: all but the last in
 * the self-delimited form, the last one as usual.  All of them last the same
 * time.  A stream that cannot be read is filled in from the sound before, and
 * the channel mapping of the header says where each stream's sides are heard.
 * The bytes come from outside, so the header is checked whole before its
 * values are used and every packet is read within what is left.
 */

#include "opus-streams.h"

#include "opus-frame.h"
#include "opus-packet.h"
#include "userland/desktop/libmedia/audio/downmix.h"
#include "userland/desktop/libmedia/media-decoder.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most streams a header can name. */
#define OPUS_STREAMS_MOST	255U

/* The most output channels of the mappings served. */
#define OPUS_STREAMS_CHANNELS	8U

/* The bytes of an OpusHead without its channel mapping, and before the values of the mapping. */
#define OPUS_STREAMS_HEAD	19U
#define OPUS_STREAMS_TABLE	21U

/* The value of an output channel that is silent. */
#define OPUS_STREAMS_SILENT	255U

/*
 * Where each output channel of mapping family 1 is heard from, by the number
 * of channels, from 1 to 8.
 *
 * Values referenced: RFC 7845 section 5.1.1.2
 */
static const uint8_t opus_streams_places[OPUS_STREAMS_CHANNELS][OPUS_STREAMS_CHANNELS] = {
	{MEDIA_PLACE_CENTRE},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_RIGHT, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_RIGHT, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_RIGHT, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT, MEDIA_PLACE_LOW},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_RIGHT, MEDIA_PLACE_SIDE_LEFT, MEDIA_PLACE_SIDE_RIGHT, MEDIA_PLACE_BACK_CENTRE, MEDIA_PLACE_LOW},
	{MEDIA_PLACE_LEFT, MEDIA_PLACE_CENTRE, MEDIA_PLACE_RIGHT, MEDIA_PLACE_SIDE_LEFT, MEDIA_PLACE_SIDE_RIGHT, MEDIA_PLACE_BACK_LEFT, MEDIA_PLACE_BACK_RIGHT, MEDIA_PLACE_LOW}
};

/* The channel mapping of a header: its channels, streams, stereo streams and each channel's value. */
struct opus_mapping {
	unsigned channels;
	unsigned streams;
	unsigned coupled;
	unsigned char values[OPUS_STREAMS_CHANNELS];
};

/*
 * One stream: its decoder (NULL when no output channel takes it) and how loud
 * its two decoded sides are in each side of the output (the first index is
 * the decoded side).
 */
struct opus_stream {
	struct media_opus *opus;
	float gains[2][2];
};

/*
 * The streams of a track, with the description of the packet being read and
 * one stream's sound before it is mixed.
 */
struct media_opus_streams {
	unsigned count;
	struct opus_stream streams[OPUS_STREAMS_MOST];
	struct media_opus_packet packet;
	float piece[MEDIA_OPUS_SAMPLES * 2U];
};

static int opus_streams_mapping(const unsigned char *head, size_t size, struct opus_mapping *mapping);
static void opus_streams_gains(struct media_opus_streams *streams, const struct opus_mapping *mapping, unsigned char *taken);
static void opus_streams_add(const struct media_opus_streams *streams, const struct opus_stream *stream, float *stereo, size_t samples);

/*
 * Makes the decoders of a stream's channel mapping.
 *
 * Procedure referenced: RFC 7845 section 5.1.1
 */
int
media_opus_streams_create(
	struct media_opus_streams **streams,
	const unsigned char *head,
	size_t size)
{
	struct media_opus_streams *made;
	struct opus_mapping mapping;
	unsigned char taken[OPUS_STREAMS_MOST];
	unsigned index;
	int error;

	/* No decoders until all of them are made. */
	*streams = NULL;

	/* The header's mapping, checked whole. */
	error = opus_streams_mapping(head, size, &mapping);
	if (error != 0)
		return error;

	/* The streams, none with a decoder yet. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* How loud each stream's sides are, and which streams a channel takes. */
	made->count = mapping.streams;
	memset(taken, 0, sizeof(taken));
	opus_streams_gains(made, &mapping, taken);

	/* A decoder for each stream that a channel takes. */
	for (index = 0; index < made->count; index++) {
		if (taken[index] == 0U)
			continue;

		/* A decoder that could not be made lets everything go. */
		error = media_opus_create(&made->streams[index].opus);
		if (error != 0) {
			media_opus_streams_free(made);
			return error;
		}
	}

	/* Succeeded: the streams are ready. */
	*streams = made;
	return 0;
}

/*
 * Gives back the streams and their decoders.
 */
void
media_opus_streams_free(
	struct media_opus_streams *streams)
{
	unsigned index;

	/* NULL is allowed. */
	if (streams == NULL)
		return;

	/* Each decoder, then the streams. */
	for (index = 0; index < streams->count; index++)
		media_opus_free(streams->streams[index].opus);
	free(streams);
}

/*
 * Puts every decoder at the start of its stream.
 */
void
media_opus_streams_reset(
	struct media_opus_streams *streams)
{
	unsigned index;

	/* Each stream that is decoded. */
	for (index = 0; index < streams->count; index++) {
		if (streams->streams[index].opus != NULL)
			media_opus_reset(streams->streams[index].opus);
	}
}

/*
 * Decodes the packets of all streams in a container's packet, and mixes them.
 *
 * Procedure referenced: RFC 7845 section 3
 */
int
media_opus_streams_decode(
	struct media_opus_streams *streams,
	const unsigned char *data,
	size_t size,
	float *stereo,
	size_t *samples)
{
	struct opus_stream *stream;
	size_t at;
	size_t used;
	unsigned duration;
	unsigned index;
	int framed;
	int error;

	/* Nothing is decoded yet. */
	*samples = 0;
	at = 0;
	used = 0;
	duration = 0;
	framed = 1;
	error = 0;

	/* The streams' packets one after another, the last one in the usual form. */
	for (index = 0; index < streams->count; index++) {
		stream = &streams->streams[index];

		/* Reads the stream's packet, while the packets before it say where it starts. */
		if (framed != 0) {
			if (index + 1U < streams->count) {
				error = media_opus_packet_delimited(data + at, size - at, &streams->packet, &used);
			} else {
				used = size - at;
				error = media_opus_packet_read(data + at, size - at, &streams->packet);
			}
		}

		/* The first one gives the packet's length, which every stream has. */
		if (index == 0U) {
			duration = streams->packet.samples_total;
			if (duration == 0U)
				return EINVAL;

			/* The output starts as silence, to which the streams are added. */
			memset(stereo, 0, 2U * (size_t)duration * sizeof(stereo[0]));
		}

		/* A stream that cannot be read, or lasts another time, is filled in; after an unread one none is read. */
		if (framed == 0 || error != 0) {
			framed = 0;
			if (stream->opus != NULL)
				media_opus_fill(stream->opus, streams->piece, duration);
		} else if (streams->packet.samples_total != duration) {
			if (stream->opus != NULL)
				media_opus_fill(stream->opus, streams->piece, duration);
		} else if (stream->opus != NULL) {
			media_opus_decode_split(stream->opus, data + at, &streams->packet, streams->piece, NULL);
		}

		/* Mixes the stream's sound into the two sides. */
		if (stream->opus != NULL)
			opus_streams_add(streams, stream, stereo, duration);

		/* The next stream starts where this one ended. */
		if (framed != 0)
			at += used;
	}

	/* Reports the packet's samples. */
	*samples = duration;

	/* Succeeded: the streams' sound. */
	return 0;
}

/*
 * Reads and checks the channel mapping of an OpusHead; no header is one stereo
 * stream.  Returns 0, or MEDIA_PROBLEM_FORMAT for a mapping that is broken or
 * of a family that is not served.
 */
static int
opus_streams_mapping(
	const unsigned char *head,
	size_t size,
	struct opus_mapping *mapping)
{
	unsigned family;
	unsigned channel;
	unsigned value;

	/* No header: the two channels of one stereo stream. */
	memset(mapping, 0, sizeof(*mapping));
	if (head == NULL) {
		mapping->channels = 2U;
		mapping->streams = 1U;
		mapping->coupled = 1U;
		mapping->values[0] = 0U;
		mapping->values[1] = 1U;
		return 0;
	}

	/* The header's channel count and mapping family. */
	if (size < OPUS_STREAMS_HEAD)
		return MEDIA_PROBLEM_FORMAT;

	/* Reads them. */
	mapping->channels = head[9];
	family = head[18];

	/* Family 0: one stream, mono or stereo, without a table. */
	if (family == 0U) {
		if (mapping->channels == 0U || mapping->channels > 2U)
			return MEDIA_PROBLEM_FORMAT;

		/* The channels are the stream's sides in order. */
		mapping->streams = 1U;
		mapping->coupled = mapping->channels - 1U;
		mapping->values[0] = 0U;
		mapping->values[1] = 1U;
		return 0;
	}

	/* Family 1: up to 8 channels, with a table. */
	if (family != 1U)
		return MEDIA_PROBLEM_FORMAT;

	/* The table must be whole. */
	if (mapping->channels == 0U ||
	    mapping->channels > OPUS_STREAMS_CHANNELS ||
	    size < OPUS_STREAMS_TABLE + mapping->channels)
		return MEDIA_PROBLEM_FORMAT;

	/* The streams and how many of them are stereo. */
	mapping->streams = head[19];
	mapping->coupled = head[20];
	if (mapping->streams == 0U ||
	    mapping->coupled > mapping->streams ||
	    mapping->streams + mapping->coupled > OPUS_STREAMS_MOST)
		return MEDIA_PROBLEM_FORMAT;

	/* Each channel's value names a side of a stream, or silence. */
	for (channel = 0; channel < mapping->channels; channel++) {
		value = head[OPUS_STREAMS_TABLE + channel];
		if (value != OPUS_STREAMS_SILENT && value >= mapping->streams + mapping->coupled)
			return MEDIA_PROBLEM_FORMAT;

		/* Keeps the value. */
		mapping->values[channel] = (unsigned char)value;
	}

	/* Succeeded: the mapping is whole and in range. */
	return 0;
}

/*
 * Adds each output channel's gains to the stream side its value names, and
 * marks the streams taken.  A mono stream decodes two equal sides, of which
 * each gives half of the sound.
 */
static void
opus_streams_gains(
	struct media_opus_streams *streams,
	const struct opus_mapping *mapping,
	unsigned char *taken)
{
	struct opus_stream *stream;
	float gains[8][2];
	unsigned channel;
	unsigned value;
	unsigned side;
	unsigned index;
	unsigned out;

	/* How loud each output channel is in the two sides, by its place. */
	media_downmix_gains(opus_streams_places[mapping->channels - 1U], mapping->channels, gains);

	/* Each channel adds its gains to what it takes. */
	for (channel = 0; channel < mapping->channels; channel++) {
		value = mapping->values[channel];
		if (value == OPUS_STREAMS_SILENT)
			continue;

		/* A side of a stereo stream. */
		if (value < 2U * mapping->coupled) {
			index = value / 2U;
			side = value % 2U;
			stream = &streams->streams[index];
			for (out = 0; out < 2U; out++)
				stream->gains[side][out] += gains[channel][out];
		} else {
			/* The one channel of a mono stream, in both of its decoded sides. */
			index = value - mapping->coupled;
			stream = &streams->streams[index];
			for (out = 0; out < 2U; out++) {
				stream->gains[0][out] += 0.5f * gains[channel][out];
				stream->gains[1][out] += 0.5f * gains[channel][out];
			}
		}

		/* A channel takes the stream, so that it is decoded. */
		taken[index] = 1U;
	}
}

/* Adds one stream's sound, by its gains, to the output. */
static void
opus_streams_add(
	const struct media_opus_streams *streams,
	const struct opus_stream *stream,
	float *stereo,
	size_t samples)
{
	size_t index;
	unsigned out;

	/* Each sample of each side of the output. */
	for (index = 0; index < samples; index++) {
		for (out = 0; out < 2U; out++)
			stereo[2U * index + out] += streams->piece[2U * index] * stream->gains[0][out] + streams->piece[2U * index + 1U] * stream->gains[1][out];
	}
}
