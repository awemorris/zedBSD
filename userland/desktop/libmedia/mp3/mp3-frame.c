/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of MPEG audio Layer III frames: the side information (ISO/IEC
 * 11172-3 2.4.1.7, ISO/IEC 13818-3 2.4.1.7), the main data, which may begin up
 * to 511 bytes back in the frames before (the reservoir), and each channel's
 * scalefactors (ISO/IEC 11172-3 2.4.2.7, ISO/IEC 13818-3 2.4.3.2).  The lines
 * are mp3-lines.c's.
 */

#include "mp3-frame.h"
#include "mp3-lines.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The room for the reservoir and the largest frame's main data. */
#define MP3_DATA_MAX		(MP3_RESERVOIR_MAX + 1U + MP3_FRAME_MAX)

/*
 * One stream's reading: the decoding trees and powers, the main data of the
 * frames before (data[0..kept), at most 511 bytes between frames), and the
 * channels' integer values of the granule being read.
 */
struct mp3_reader {
	struct mp3_math math;
	size_t kept;
	unsigned char data[MP3_DATA_MAX];
	int32_t values[2][MP3_LINES];
};

/* The side information of a frame as it is read. */
struct mp3_side_frame {
	unsigned begin;
	unsigned scfsi[2];
};

static int mp3_side_read(const struct mp3_header *header, const unsigned char *data, struct mp3_side_frame *frame_side, struct mp3_frame *frame);
static int mp3_side_channel(const struct mp3_header *header, struct media_bits *bits, struct mp3_side *side);
static int mp3_decode(struct mp3_reader *reader, const struct mp3_side_frame *frame_side, struct media_bits *bits, struct mp3_frame *frame);
static void mp3_scalefactors(struct media_bits *bits, unsigned scfsi, const struct mp3_channel *previous, struct mp3_channel *out);
static void mp3_scalefactors_low(struct media_bits *bits, const struct mp3_header *header, unsigned channel, struct mp3_channel *out);

/*
 * Makes a reader for one stream, its trees and powers made and its reservoir
 * empty.  Returns 0 or ENOMEM.
 */
int
mp3_reader_create(
	struct mp3_reader **reader)
{
	struct mp3_reader *created;

	/* The reader. */
	*reader = NULL;
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Its trees and powers. */
	mp3_lines_prepare(&created->math);

	/* Succeeded: the reader is ready. */
	*reader = created;
	return 0;
}

/*
 * Frees a reader (NULL is allowed).
 */
void
mp3_reader_free(
	struct mp3_reader *reader)
{
	/* The one allocation. */
	free(reader);
}

/*
 * Forgets the frames read, as after a seek.
 */
void
mp3_reader_reset(
	struct mp3_reader *reader)
{
	/* The reservoir is empty again. */
	reader->kept = 0U;
}

/*
 * Reads one whole frame into the channels' lines.  Returns 0; EAGAIN when its
 * main data reaches back into frames not seen (its own is kept for the next);
 * EBADMSG for a damaged frame or bytes that are no header; or ENOTSUP for
 * another layer or a free-format frame.
 */
int
mp3_reader_frame(
	struct mp3_reader *reader,
	const unsigned char *data,
	size_t size,
	struct mp3_frame *frame)
{
	struct mp3_side_frame frame_side;
	struct media_bits bits;
	struct mp3_header header;
	size_t offset;
	size_t body;
	size_t used;
	size_t start;
	size_t keep;
	int have;
	int side_error;
	int error;

	/* The header. */
	if (size < MP3_HEADER_SIZE)
		return EBADMSG;

	/* Reads the frame's header. */
	error = mp3_header_read(data, &header);
	if (error == ENOTSUP)
		return ENOTSUP;

	/* Anything else that is no header is damage. */
	if (error != 0)
		return EBADMSG;

	/* The whole frame, with room for its side information. */
	offset = MP3_HEADER_SIZE;
	if (header.crc)
		offset += 2U;

	/* The header's size and side information must fit in the bytes given. */
	if (size < header.size || header.size < offset + header.side_size)
		return EBADMSG;

	/* The side information, which also sets up the frame. */
	memset(frame, 0, sizeof(*frame));
	frame->header = header;
	frame->granules = 2U;
	if (header.low_rate)
		frame->granules = 1U;

	/* Reads the side information, which says where the main data starts. */
	side_error = mp3_side_read(&header, data + offset, &frame_side, frame);

	/* The frame's main data joins the reservoir, even when the frame cannot be decoded. */
	offset += header.side_size;
	body = header.size - offset;
	have = 0;
	if (side_error == 0 && frame_side.begin <= reader->kept)
		have = 1;

	/* The main data starts that far back in the reservoir. */
	start = 0U;
	if (have)
		start = reader->kept - frame_side.begin;

	/* The frame's body is put after the bytes kept. */
	used = reader->kept + body;
	memcpy(reader->data + reader->kept, data + offset, body);

	/* The lines of each granule and channel. */
	error = side_error;
	if (have) {
		media_bits_init(&bits, reader->data + start, used - start);
		error = mp3_decode(reader, &frame_side, &bits, frame);
	}

	/* The last 511 bytes are kept for the frames after. */
	keep = used;
	if (keep > MP3_RESERVOIR_MAX)
		keep = MP3_RESERVOIR_MAX;

	/* Moves those bytes to the front of the reservoir. */
	memmove(reader->data, reader->data + used - keep, keep);
	reader->kept = keep;

	/* A damaged frame, or one whose start is in frames not seen. */
	if (error != 0)
		return error;

	/* The main data began before what was kept. */
	if (!have)
		return EAGAIN;

	/* Succeeded: the frame's lines are read. */
	return 0;
}

/* Reads a frame's side information.  Returns 0 or EBADMSG. */
static int
mp3_side_read(
	const struct mp3_header *header,
	const unsigned char *data,
	struct mp3_side_frame *frame_side,
	struct mp3_frame *frame)
{
	struct media_bits bits;
	unsigned granule;
	unsigned channel;
	unsigned private_bits;
	int error;

	/* How far back the main data begins, and the private bits. */
	memset(frame_side, 0, sizeof(*frame_side));
	media_bits_init(&bits, data, header->side_size);
	if (header->low_rate) {
		frame_side->begin = media_bits_read(&bits, 8U);
		private_bits = header->channels;
	} else {
		frame_side->begin = media_bits_read(&bits, 9U);
		private_bits = 3U;
		if (header->channels == 1U)
			private_bits = 5U;
	}

	/* Passes over the private bits. */
	media_bits_skip(&bits, private_bits);

	/* MPEG-1 says which scalefactor groups the second granule shares with the first. */
	for (channel = 0U; !header->low_rate && channel < header->channels; channel++)
		frame_side->scfsi[channel] = media_bits_read(&bits, 4U);

	/* Each granule's channels. */
	for (granule = 0U; granule < frame->granules; granule++) {
		for (channel = 0U; channel < header->channels; channel++) {
			error = mp3_side_channel(header, &bits, &frame->channel[granule][channel].side);
			if (error != 0)
				return error;
		}
	}

	/* The fields all fitted. */
	if (bits.error != 0)
		return EBADMSG;

	/* Succeeded: the side information is read. */
	return 0;
}

/* Reads one channel's side information of a granule.  Returns 0 or EBADMSG. */
static int
mp3_side_channel(
	const struct mp3_header *header,
	struct media_bits *bits,
	struct mp3_side *side)
{
	const uint16_t *long_ends;
	unsigned first;
	unsigned second;
	unsigned region0;
	unsigned region1;
	unsigned i;
	unsigned code_bits;

	/* The sizes, the gain and the scalefactor code. */
	side->part_bits = media_bits_read(bits, 12U);
	side->big_values = media_bits_read(bits, 9U);
	side->gain = media_bits_read(bits, 8U);
	code_bits = 4U;
	if (header->low_rate)
		code_bits = 9U;

	/* The scalefactor code, and whether the window is switched. */
	side->scalefactor_code = media_bits_read(bits, code_bits);
	side->window_switching = (int)media_bits_read1(bits);

	/* The two kinds of channel: with a window switched, or with three tables. */
	long_ends = mp3_band_long[header->row];
	if (side->window_switching) {
		side->block_type = media_bits_read(bits, 2U);
		side->mixed = (int)media_bits_read1(bits);
		side->table[0] = media_bits_read(bits, 5U);
		side->table[1] = media_bits_read(bits, 5U);
		for (i = 0U; i < 3U; i++)
			side->subblock_gain[i] = media_bits_read(bits, 3U);

		/* A switched window must be of another type than the normal one. */
		if (side->block_type == 0U)
			return EBADMSG;

		/* The first region ends at band 8, or for short blocks at short band 3 of each window. */
		first = long_ends[8];
		if (side->block_type == 2U)
			first = 3U * mp3_band_short[header->row][3];

		/* The second region runs to the last line; there is no third. */
		second = MP3_LINES;
	} else {
		for (i = 0U; i < 3U; i++)
			side->table[i] = media_bits_read(bits, 5U);

		/* The bands of the first two regions, each held within the table. */
		region0 = media_bits_read(bits, 4U);
		region1 = media_bits_read(bits, 3U);
		first = region0 + 1U;
		if (first > 22U)
			first = 22U;

		/* The second region ends the given number of bands later. */
		second = region0 + region1 + 2U;
		if (second > 22U)
			second = 22U;

		/* The lines where those bands end. */
		first = long_ends[first];
		second = long_ends[second];
	}

	/* The line where each of the first two regions ends. */
	side->region_end[0] = first;
	side->region_end[1] = second;

	/* The preemphasis (the low rates say it through the scalefactor code), the step and the count1 table. */
	if (!header->low_rate)
		side->preflag = (int)media_bits_read1(bits);

	/* The scalefactor step and the count1 table. */
	side->coarse = (int)media_bits_read1(bits);
	side->count1_table = media_bits_read1(bits);

	/* A granule holds at most 288 pairs. */
	if (side->big_values > MP3_LINES / 2U)
		return EBADMSG;

	/* Succeeded: the channel's side information. */
	return 0;
}

/* Reads every granule's scalefactors and lines from the main data.  Returns 0 or EBADMSG. */
static int
mp3_decode(
	struct mp3_reader *reader,
	const struct mp3_side_frame *frame_side,
	struct media_bits *bits,
	struct mp3_frame *frame)
{
	const struct mp3_header *header;
	const struct mp3_channel *previous;
	struct mp3_channel *channel_data;
	size_t end;
	unsigned granule;
	unsigned channel;
	unsigned scfsi;
	int error;

	/* Each granule, each channel. */
	header = &frame->header;
	for (granule = 0U; granule < frame->granules; granule++) {
		for (channel = 0U; channel < header->channels; channel++) {
			channel_data = &frame->channel[granule][channel];

			/* The channel's part of the main data must be there. */
			end = bits->position + channel_data->side.part_bits;
			if (end > bits->count)
				return EBADMSG;

			/* The scalefactors; the second granule may share some with the first. */
			previous = &frame->channel[0][channel];
			scfsi = 0U;
			if (granule != 0U)
				scfsi = frame_side->scfsi[channel];

			/* MPEG-1 and the low rates code the scalefactors in different ways. */
			if (header->low_rate)
				mp3_scalefactors_low(bits, header, channel, channel_data);
			else
				mp3_scalefactors(bits, scfsi, previous, channel_data);

			/* The lines. */
			error = mp3_lines_huffman(&reader->math, bits, end, &channel_data->side, reader->values[channel], &channel_data->filled);
			if (error != 0)
				return error;

			/* The Huffman data must not have run past the reservoir. */
			if (bits->error != 0)
				return EBADMSG;

			/* Turns the coded values into the channel's lines. */
			mp3_lines_requantize(&reader->math, header, channel_data, reader->values[channel]);
		}

		/* The stereo tools work on both channels at once. */
		if (header->channels == 2U)
			mp3_lines_stereo(header, &frame->channel[granule][0], &frame->channel[granule][1], reader->values[1]);
	}

	/* Succeeded: every granule is read. */
	return 0;
}

/* Reads an MPEG-1 channel's scalefactors: by the two lengths of scalefac_compress, long bands in four groups. */
static void
mp3_scalefactors(
	struct media_bits *bits,
	unsigned scfsi,
	const struct mp3_channel *previous,
	struct mp3_channel *out)
{
	static const unsigned group_sizes[4] = { 6U, 5U, 5U, 5U };
	unsigned first_bits;
	unsigned second_bits;
	unsigned length;
	unsigned at;
	unsigned group;
	unsigned first_count;
	unsigned i;
	int shared;

	/* The lengths; the intensity position MPEG-1 does not allow is 7. */
	first_bits = mp3_slen[0][out->side.scalefactor_code & 15U];
	second_bits = mp3_slen[1][out->side.scalefactor_code & 15U];
	memset(out->refused, 7, sizeof(out->refused));

	/* Short and mixed blocks: the lower bands with the first length, the next 18 with the second. */
	if (out->side.block_type == 2U) {
		first_count = 18U;
		if (out->side.mixed)
			first_count = 17U;

		/* Short blocks have no groups to share: the values are read in order. */
		at = 0U;
		memset(out->scalefactor, 0, sizeof(out->scalefactor));
		for (i = 0U; i < first_count + 18U; i++) {
			length = second_bits;
			if (i < first_count)
				length = first_bits;

			/* A length of zero leaves the scalefactor zero. */
			if (length != 0U)
				out->scalefactor[at] = (uint8_t)media_bits_read(bits, length);

			/* The next scalefactor. */
			at++;
		}

		/* Succeeded: the short or mixed block's scalefactors are read. */
		return;
	}

	/* Long blocks: four groups, each read or (by scfsi) taken from the first granule. */
	memset(out->scalefactor, 0, sizeof(out->scalefactor));
	at = 0U;
	for (group = 0U; group < 4U; group++) {
		length = second_bits;
		if (group < 2U)
			length = first_bits;

		/* Whether the first granule's group is used again. */
		shared = (int)((scfsi >> (3U - group)) & 1U);
		for (i = 0U; i < group_sizes[group]; i++) {
			if (shared)
				out->scalefactor[at] = previous->scalefactor[at];
			else if (length != 0U)
				out->scalefactor[at] = (uint8_t)media_bits_read(bits, length);

			/* The next scalefactor. */
			at++;
		}
	}
}

/* Reads an MPEG-2 or 2.5 channel's scalefactors: four parts whose sizes and lengths the 9-bit code gives. */
static void
mp3_scalefactors_low(
	struct media_bits *bits,
	const struct mp3_header *header,
	unsigned channel,
	struct mp3_channel *out)
{
	unsigned lengths[4];
	unsigned code;
	unsigned kind;
	unsigned shape;
	unsigned part;
	unsigned i;
	unsigned at;
	unsigned count;

	/* The code, halved for the right channel of an intensity frame. */
	code = out->side.scalefactor_code;
	out->side.preflag = 0;
	if (channel == 0U || !header->intensity) {
		if (code < 400U) {
			lengths[0] = (code >> 4) / 5U;
			lengths[1] = (code >> 4) % 5U;
			lengths[2] = (code & 15U) >> 2;
			lengths[3] = code & 3U;
			kind = 0U;
		} else if (code < 500U) {
			code -= 400U;
			lengths[0] = (code >> 2) / 5U;
			lengths[1] = (code >> 2) % 5U;
			lengths[2] = code & 3U;
			lengths[3] = 0U;
			kind = 1U;
		} else {
			code -= 500U;
			lengths[0] = code / 3U;
			lengths[1] = code % 3U;
			lengths[2] = 0U;
			lengths[3] = 0U;
			kind = 2U;
			out->side.preflag = 1;
		}
	} else {
		code >>= 1;
		if (code < 180U) {
			lengths[0] = code / 36U;
			lengths[1] = code % 36U / 6U;
			lengths[2] = code % 6U;
			lengths[3] = 0U;
			kind = 3U;
		} else if (code < 244U) {
			code -= 180U;
			lengths[0] = (code & 63U) >> 4;
			lengths[1] = (code & 15U) >> 2;
			lengths[2] = code & 3U;
			lengths[3] = 0U;
			kind = 4U;
		} else {
			code -= 244U;
			lengths[0] = code / 3U;
			lengths[1] = code % 3U;
			lengths[2] = 0U;
			lengths[3] = 0U;
			kind = 5U;
		}
	}

	/* Long, short or mixed blocks. */
	shape = 0U;
	if (out->side.block_type == 2U) {
		shape = 1U;
		if (out->side.mixed)
			shape = 2U;
	}

	/* Each part's scalefactors, with the value its length makes not allowed. */
	memset(out->scalefactor, 0, sizeof(out->scalefactor));
	memset(out->refused, 0, sizeof(out->refused));
	at = 0U;
	for (part = 0U; part < 4U; part++) {
		count = mp3_low_bands[kind][shape][part];
		for (i = 0U; i < count && at < MP3_SCALEFACTORS; i++) {
			if (lengths[part] != 0U)
				out->scalefactor[at] = (uint8_t)media_bits_read(bits, lengths[part]);

			/* The largest value of that length is the one not allowed. */
			out->refused[at] = (uint8_t)((1U << lengths[part]) - 1U);
			at++;
		}
	}
}
