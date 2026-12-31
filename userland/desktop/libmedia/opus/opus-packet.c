/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of an Opus packet (RFC 6716 3): the table-of-contents byte and
 * the four ways of packing frames, checked against the rules of section 3.4,
 * in the usual form and in the self-delimited one.
 * The bytes come from outside, so every length is compared with what is left
 * before it is used.
 */

#include "opus-packet.h"
#include <errno.h>
#include <string.h>

/* The most bytes of one frame. */
#define OPUS_FRAME_BYTES	1275U

/* The most samples of one packet at 48 kHz: 120 ms. */
#define OPUS_PACKET_SAMPLES	5760U

/*
 * The samples at 48 kHz of a SILK frame by the configuration's low two bits.
 *
 * Values referenced: RFC 6716 section 3.1, Table 2
 */
static const unsigned opus_silk_samples[4] = {
	480, 960, 1920, 2880
};

/*
 * The samples at 48 kHz of a CELT frame by the configuration's low two bits.
 *
 * Values referenced: RFC 6716 section 3.1, Table 2
 */
static const unsigned opus_celt_samples[4] = {
	120, 240, 480, 960
};

/*
 * The bandwidth of the CELT-only configurations, four at a time from 16.
 *
 * Values referenced: RFC 6716 section 3.1, Table 2
 */
static const unsigned opus_celt_bandwidths[4] = {
	MEDIA_OPUS_NARROW, MEDIA_OPUS_WIDE, MEDIA_OPUS_SUPERWIDE, MEDIA_OPUS_FULL
};

static void opus_packet_configuration(unsigned toc, struct media_opus_packet *packet);
static int opus_packet_length(const unsigned char *data, size_t end, size_t *position, size_t *length);
static int opus_packet_one(size_t size, struct media_opus_packet *packet);
static int opus_packet_equal(size_t size, struct media_opus_packet *packet);
static int opus_packet_different(const unsigned char *data, size_t size, struct media_opus_packet *packet);
static int opus_packet_signaled(const unsigned char *data, size_t size, struct media_opus_packet *packet);
static int opus_packet_count(const unsigned char *data, size_t size, struct media_opus_packet *packet, unsigned *count, size_t *position, size_t *padding);
static int opus_packet_written(const unsigned char *data, size_t size, struct media_opus_packet *packet, size_t *used);
static int opus_packet_padding(const unsigned char *data, size_t size, size_t *position, size_t *padding);
static int opus_packet_lengths(const unsigned char *data, size_t position, size_t end, unsigned count, struct media_opus_packet *packet);
static int opus_packet_place(struct media_opus_packet *packet, size_t position, unsigned count);

/*
 * Splits a packet into its frames.
 *
 * Procedure referenced: RFC 6716 section 3.2
 */
int
media_opus_packet_read(
	const unsigned char *data,
	size_t size,
	struct media_opus_packet *packet)
{
	unsigned code;
	int error;

	/* An unread packet has no frames. */
	memset(packet, 0, sizeof(*packet));

	/* A packet has at least its first byte. */
	if (size == 0U)
		return EINVAL;

	/* The first byte says how the frames are coded and how many there are. */
	opus_packet_configuration(data[0], packet);
	code = data[0] & 3U;

	/* Each packing is read by itself. */
	switch (code) {
	case 0:
		error = opus_packet_one(size, packet);
		break;
	case 1:
		error = opus_packet_equal(size, packet);
		break;
	case 2:
		error = opus_packet_different(data, size, packet);
		break;
	default:
		error = opus_packet_signaled(data, size, packet);
		break;
	}

	/* A broken packet has no frames. */
	if (error != 0) {
		packet->count = 0;
		return error;
	}

	/* Succeeded: the packet's frames are described. */
	return 0;
}

/*
 * Splits a self-delimited packet from the start of data into its frames.
 *
 * Procedure referenced: RFC 6716 Appendix B
 */
int
media_opus_packet_delimited(
	const unsigned char *data,
	size_t size,
	struct media_opus_packet *packet,
	size_t *used)
{
	int error;

	/* An unread packet has no frames and takes no byte. */
	memset(packet, 0, sizeof(*packet));
	*used = 0;

	/* A packet has at least its first byte. */
	if (size == 0U)
		return EINVAL;

	/* The first byte says how the frames are coded and how many there are. */
	opus_packet_configuration(data[0], packet);

	/* The lengths and the places of the frames. */
	error = opus_packet_written(data, size, packet, used);
	if (error != 0) {
		/* A broken packet has no frames and takes no byte. */
		packet->count = 0;
		*used = 0;
		return error;
	}

	/* Succeeded: the packet's frames and its end are described. */
	return 0;
}

/*
 * Reads the mode, bandwidth, channels and frame length from the
 * table-of-contents byte.
 *
 * Procedure referenced: RFC 6716 section 3.1
 */
static void
opus_packet_configuration(
	unsigned toc,
	struct media_opus_packet *packet)
{
	unsigned configuration;

	/* The stereo bit. */
	packet->channels = 1U + ((toc >> 2) & 1U);

	/* The configuration: SILK below 12, hybrid below 16, CELT from 16. */
	configuration = toc >> 3;
	if (configuration < 12U) {
		packet->mode = MEDIA_OPUS_SILK;
		packet->bandwidth = configuration / 4U;
		packet->samples = opus_silk_samples[configuration % 4U];
	} else if (configuration < 16U) {
		packet->mode = MEDIA_OPUS_HYBRID;
		packet->bandwidth = MEDIA_OPUS_SUPERWIDE + (configuration - 12U) / 2U;
		packet->samples = opus_silk_samples[configuration % 2U];
	} else {
		packet->mode = MEDIA_OPUS_CELT;
		packet->bandwidth = opus_celt_bandwidths[(configuration - 16U) / 4U];
		packet->samples = opus_celt_samples[configuration % 4U];
	}
}

/*
 * Reads a frame length of one or two bytes from before end.  Returns 0, or
 * EINVAL when the bytes end first.
 */
static int
opus_packet_length(
	const unsigned char *data,
	size_t end,
	size_t *position,
	size_t *length)
{
	unsigned first;
	unsigned second;

	/* The first byte, which alone gives lengths up to 251. */
	if (*position >= end)
		return EINVAL;

	/* Takes the first byte. */
	first = data[*position];
	(*position)++;
	if (first < 252U) {
		*length = first;
		return 0;
	}

	/* A second byte counts fours. */
	if (*position >= end)
		return EINVAL;

	/* Takes the second byte. */
	second = data[*position];
	(*position)++;
	*length = (size_t)second * 4U + first;

	/* Succeeded: the length took two bytes. */
	return 0;
}

/* Code 0: the rest of the packet is one frame. */
static int
opus_packet_one(
	size_t size,
	struct media_opus_packet *packet)
{
	int error;

	/* The packet's length is known whether or not the frame is. */
	packet->samples_total = packet->samples;
	packet->length[0] = size - 1U;

	/* The frame starts after the first byte. */
	error = opus_packet_place(packet, 1, 1);
	if (error != 0)
		return error;

	/* Succeeded: the one frame is placed. */
	return 0;
}

/* Code 1: two frames of the same length. */
static int
opus_packet_equal(
	size_t size,
	struct media_opus_packet *packet)
{
	int error;

	/* The packet's length is known whether or not the frames are. */
	packet->samples_total = 2U * packet->samples;

	/* The bytes must halve. */
	if (((size - 1U) % 2U) != 0U)
		return EINVAL;

	/* Each frame has half of the bytes after the first one. */
	packet->length[0] = (size - 1U) / 2U;
	packet->length[1] = packet->length[0];

	/* The frames start after the first byte. */
	error = opus_packet_place(packet, 1, 2);
	if (error != 0)
		return error;

	/* Succeeded: both frames are placed. */
	return 0;
}

/* Code 2: two frames, the first one's length written. */
static int
opus_packet_different(
	const unsigned char *data,
	size_t size,
	struct media_opus_packet *packet)
{
	size_t position;
	size_t first;
	int error;

	/* The packet's length is known whether or not the frames are. */
	packet->samples_total = 2U * packet->samples;

	/* The first frame's length, which must fit in what follows it. */
	position = 1;
	error = opus_packet_length(data, size, &position, &first);
	if (error != 0)
		return error;

	/* The first frame must end inside the packet. */
	if (first > size - position)
		return EINVAL;

	/* The second frame is what is left. */
	packet->length[0] = first;
	packet->length[1] = size - position - first;
	/* The frames follow the written length. */
	error = opus_packet_place(packet, position, 2);
	if (error != 0)
		return error;

	/* Succeeded: both frames are placed. */
	return 0;
}

/*
 * Code 3: a byte that says how many frames, whether there is padding and
 * whether their lengths differ.
 *
 * Procedure referenced: RFC 6716 section 3.2.5
 */
static int
opus_packet_signaled(
	const unsigned char *data,
	size_t size,
	struct media_opus_packet *packet)
{
	size_t position;
	size_t padding;
	size_t end;
	size_t each;
	unsigned frames;
	unsigned count;
	unsigned index;
	int error;

	/* The frame count and the padding. */
	error = opus_packet_count(data, size, packet, &count, &position, &padding);
	if (error != 0)
		return error;

	/* The byte that said the count is there, since the count was read. */
	frames = data[1];

	/* The frames end where the padding starts. */
	end = size - padding;

	/* Frames of different lengths: all the lengths but the last are written. */
	if ((frames & 0x80U) != 0U) {
		error = opus_packet_lengths(data, position, end, count, packet);
		return error;
	}

	/* Frames of one length divide what is left. */
	if (((end - position) % count) != 0U)
		return EINVAL;

	/* Each frame has the same share of what is left. */
	each = (end - position) / count;
	for (index = 0; index < count; index++)
		packet->length[index] = each;

	/* The frames follow the frame count byte and the padding's length. */
	error = opus_packet_place(packet, position, count);
	if (error != 0)
		return error;

	/* Succeeded: every frame is placed. */
	return 0;
}

/*
 * Reads the frame count byte of a code 3 packet and its padding's length:
 * at least one frame and at most 120 ms of them.  *position receives the
 * place of what follows.
 */
static int
opus_packet_count(
	const unsigned char *data,
	size_t size,
	struct media_opus_packet *packet,
	unsigned *count,
	size_t *position,
	size_t *padding)
{
	unsigned frames;
	int error;

	/* The frame count byte. */
	if (size < 2U)
		return EINVAL;

	/* Takes the count. */
	frames = data[1];
	*count = frames & 0x3fU;
	if (*count == 0U || *count * packet->samples > OPUS_PACKET_SAMPLES)
		return EINVAL;

	/* The frames' count gives the packet's length in time. */
	packet->samples_total = *count * packet->samples;

	/* The padding, at the end of the packet. */
	*position = 2;
	*padding = 0;
	if ((frames & 0x40U) != 0U) {
		error = opus_packet_padding(data, size, position, padding);
		if (error != 0)
			return error;
	}

	/* Succeeded: the count and the padding are known. */
	return 0;
}

/*
 * Reads a self-delimited packet after its first byte: the lengths, one more
 * than in the usual form, before the frames, and where the packet ends.
 *
 * Procedure referenced: RFC 6716 Appendix B
 */
static int
opus_packet_written(
	const unsigned char *data,
	size_t size,
	struct media_opus_packet *packet,
	size_t *used)
{
	size_t position;
	size_t padding;
	size_t end;
	size_t sum;
	unsigned count;
	unsigned index;
	unsigned code;
	int separate;
	int error;

	/* How many frames, where their lengths start and whether each has its own. */
	code = data[0] & 3U;
	position = 1;
	padding = 0;
	separate = 0;
	if (code == 3U) {
		error = opus_packet_count(data, size, packet, &count, &position, &padding);
		if (error != 0)
			return error;

		/* The frames of different lengths write each of them. */
		if ((data[1] & 0x80U) != 0U)
			separate = 1;
	} else {
		count = 2U;
		if (code == 0U)
			count = 1U;

		/* Two frames of different lengths write both. */
		if (code == 2U)
			separate = 1;

		/* The packet's length in time is known whether or not the frames are. */
		packet->samples_total = count * packet->samples;
	}

	/* The frames end where the padding starts. */
	end = size - padding;

	/* The written lengths: one for each frame, or one for all. */
	sum = 0;
	for (index = 0; index < count; index++) {
		if (index == 0U || separate != 0) {
			error = opus_packet_length(data, end, &position, &packet->length[index]);
			if (error != 0)
				return error;
		} else {
			packet->length[index] = packet->length[0];
		}

		/* Adds the length to the bytes the frames take. */
		sum += packet->length[index];
	}

	/* The frames must fit in what is left. */
	if (sum > end - position)
		return EINVAL;

	/* The frames follow the lengths. */
	error = opus_packet_place(packet, position, count);
	if (error != 0)
		return error;

	/* The packet ends after its padding. */
	*used = position + sum + padding;

	/* Succeeded: every frame is placed. */
	return 0;
}

/*
 * Reads the padding's length: a byte of 255 adds 254 and another byte
 * follows.  The padding and its length bytes must fit in the packet.
 */
static int
opus_packet_padding(
	const unsigned char *data,
	size_t size,
	size_t *position,
	size_t *padding)
{
	unsigned byte;

	/* Each byte is checked against what is left, so the sum cannot grow past the packet. */
	do {
		if (*position >= size)
			return EINVAL;

		/* Takes one byte of the length. */
		byte = data[*position];
		(*position)++;
		if (byte == 255U) {
			*padding += 254U;
		} else {
			*padding += byte;
		}

		/* The padding so far must be in the bytes not read yet. */
		if (*padding > size - *position)
			return EINVAL;
	} while (byte == 255U);

	/* Succeeded: the padding's length is known and fits. */
	return 0;
}

/* Reads the lengths of a code 3 packet of different frames; the last frame is what is left. */
static int
opus_packet_lengths(
	const unsigned char *data,
	size_t position,
	size_t end,
	unsigned count,
	struct media_opus_packet *packet)
{
	size_t sum;
	unsigned index;
	int error;

	/* The written lengths, all before the frames. */
	sum = 0;
	for (index = 0; index + 1U < count; index++) {
		error = opus_packet_length(data, end, &position, &packet->length[index]);
		if (error != 0)
			return error;

		/* Adds the length to the bytes the written frames take. */
		sum += packet->length[index];
	}

	/* They must leave the last frame. */
	if (sum > end - position)
		return EINVAL;

	/* The last frame has what the others leave. */
	packet->length[count - 1U] = end - position - sum;

	/* The frames follow the written lengths. */
	error = opus_packet_place(packet, position, count);
	if (error != 0)
		return error;

	/* Succeeded: every frame is placed. */
	return 0;
}

/*
 * Places count frames one after another from position, once their lengths
 * are known.  Returns EINVAL for a frame longer than a frame may be.
 */
static int
opus_packet_place(
	struct media_opus_packet *packet,
	size_t position,
	unsigned count)
{
	unsigned index;

	/* Places each frame after the one before it. */
	for (index = 0; index < count; index++) {
		if (packet->length[index] > OPUS_FRAME_BYTES)
			return EINVAL;

		/* The frame starts where the one before it ended. */
		packet->offset[index] = position;
		position += packet->length[index];
	}

	/* The frames are now part of the packet. */
	packet->count = count;

	/* Succeeded: the count frames are placed. */
	return 0;
}
