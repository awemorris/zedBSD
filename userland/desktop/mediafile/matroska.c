/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of Matroska and WebM elements in memory (matroska.h).  A
 * laced block (Xiph, fixed or EBML lacing) holds several frames, whose
 * sizes its head tells.  Matroska stores presentation times only.  A time
 * past what 64 bits of microseconds hold is held at the ends of int64_t.
 */

#include "matroska.h"
#include "mediafile-private.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* A Matroska CodecID (or its prefix) and the codec it names. */
struct mkv_id_codec {
	const char *name;
	unsigned prefix;
	unsigned codec;
};

/* The CodecIDs the readers know. */
static const struct mkv_id_codec id_codecs[] = {
	{ "V_MPEG4/ISO/AVC", 0U, MEDIA_CODEC_H264 },
	{ "V_MPEGH/ISO/HEVC", 0U, MEDIA_CODEC_HEVC },
	{ "V_AV1", 0U, MEDIA_CODEC_AV1 },
	{ "V_VP9", 0U, MEDIA_CODEC_VP9 },
	{ "V_VP8", 0U, MEDIA_CODEC_VP8 },
	{ "V_MPEG4/ISO/", 1U, MEDIA_CODEC_MPEG4 },
	{ "A_AAC", 1U, MEDIA_CODEC_AAC },
	{ "A_OPUS", 0U, MEDIA_CODEC_OPUS },
	{ "A_MPEG/L3", 0U, MEDIA_CODEC_MP3 },
	{ "A_VORBIS", 0U, MEDIA_CODEC_VORBIS },
	{ "V_THEORA", 0U, MEDIA_CODEC_THEORA },
};

static void forget_track(struct mf_mkv_track *track);
static void read_track_detail(struct media_track *track, uint32_t id, const unsigned char *data, size_t size);
static void read_colour(struct media_track *track, const unsigned char *data, size_t size);
static void codec_of(struct media_track *track);
static int read_laces(struct mf_mkv_block *block, const unsigned char *data, size_t size, size_t *offset, unsigned flags);
static uint64_t bounded_ns(uint64_t ns);

/*
 * Reads an EBML variable-length integer at *offset of a buffer: its length
 * is told by the first set bit of the first byte.  With marker, the length
 * marker is kept (as IDs are written); otherwise it is removed, and a value
 * of all ones is MKV_UNKNOWN_SIZE.  Returns 0, or EINVAL.
 */
int
mf_mkv_vint(
	const unsigned char *data,
	size_t size,
	size_t *offset,
	uint64_t *value,
	int marker)
{
	unsigned first;
	unsigned length;
	unsigned i;
	uint64_t result;
	uint64_t all_ones;

	/* Refuses a number that starts past the end. */
	if (*offset >= size)
		return EINVAL;

	/* The first byte, which tells the length. */
	first = data[*offset];
	if (first == 0)
		return EINVAL;

	/* The length: the position of the first set bit. */
	length = 1;
	while ((first & (0x80U >> (length - 1U))) == 0U)
		length++;

	/* Refuses a number past the end of the buffer. */
	if (length > size - *offset)
		return EINVAL;

	/* The value, with or without the marker. */
	result = first;
	if (!marker)
		result = first & (0xffU >> length);

	/* The rest of the bytes, high first. */
	for (i = 1; i < length; i++)
		result = (result << 8) | data[*offset + i];

	/* Past the number. */
	*offset += length;

	/* A size of all ones is unknown. */
	all_ones = (((uint64_t)1U) << (7U * length)) - 1U;
	if (!marker && result == all_ones)
		result = MKV_UNKNOWN_SIZE;

	/* Succeeded: the value. */
	*value = result;
	return 0;
}

/*
 * Reads the next child element of a buffer (a master element read whole):
 * its ID and its data.  Returns 0, ENODATA at the end, or EINVAL for a
 * child that does not fit.
 */
int
mf_mkv_child(
	const unsigned char *data,
	size_t size,
	size_t *offset,
	uint32_t *id,
	const unsigned char **value,
	size_t *length)
{
	uint64_t raw_id;
	uint64_t raw_size;
	int error;

	/* The end of the buffer. */
	if (*offset >= size)
		return ENODATA;

	/* The ID. */
	error = mf_mkv_vint(data, size, offset, &raw_id, 1);
	if (error != 0)
		return EINVAL;

	/* The size, which must fit in what is left. */
	error = mf_mkv_vint(data, size, offset, &raw_size, 0);
	if (error != 0 || raw_size > size - *offset)
		return EINVAL;

	/* Succeeded: the child, and *offset is past it. */
	*id = (uint32_t)raw_id;
	*value = data + *offset;
	*length = (size_t)raw_size;
	*offset += (size_t)raw_size;
	return 0;
}

/*
 * Reads an unsigned integer element's value (big-endian, up to eight bytes).
 */
uint64_t
mf_mkv_uint(
	const unsigned char *data,
	size_t length)
{
	uint64_t value;
	size_t i;

	/* Each byte, high first; longer values keep their low eight bytes. */
	value = 0;
	for (i = 0; i < length; i++)
		value = (value << 8) | data[i];

	/* The value. */
	return value;
}

/*
 * Reads a float element's value (four or eight bytes; 0 for another length).
 */
double
mf_mkv_float(
	const unsigned char *data,
	size_t length)
{
	uint32_t bits32;
	uint64_t bits64;
	float single;
	double value;

	/* A single-precision value. */
	if (length == 4U) {
		bits32 = mf_be32(data);
		memcpy(&single, &bits32, sizeof(single));
		return (double)single;
	}

	/* A double-precision value. */
	if (length == 8U) {
		bits64 = mf_be64(data);
		memcpy(&value, &bits64, sizeof(value));
		return value;
	}

	/* No other length is a float. */
	return 0.0;
}

/*
 * Tells the document type an EBML header's data names.  A damaged child
 * ends the walk, and a type other than matroska or webm is not counted.
 */
unsigned
mf_mkv_doctype(
	const unsigned char *data,
	size_t size)
{
	const unsigned char *value;
	size_t offset;
	size_t length;
	uint32_t id;
	unsigned known;
	int step;
	int compared;

	/* Each child. */
	known = MKV_DOCTYPE_NONE;
	offset = 0;
	for (;;) {
		/* The next child; the end or a damaged one ends the walk. */
		step = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (step != 0)
			break;

		/* Only the document type matters here. */
		if (id != MKV_DOCTYPE)
			continue;

		/* Only matroska and webm are read. */
		if (length == 8U) {
			compared = memcmp(value, "matroska", 8);
			if (compared == 0)
				known = MKV_DOCTYPE_MATROSKA;
		} else if (length == 4U) {
			compared = memcmp(value, "webm", 4);
			if (compared == 0)
				known = MKV_DOCTYPE_WEBM;
		}
	}

	/* The type, or none. */
	return known;
}

/*
 * Reads the segment's Info: the length of a tick and the presentation's
 * length.
 */
int
mf_mkv_info(
	const unsigned char *data,
	size_t size,
	uint64_t *scale,
	int64_t *duration_us)
{
	const unsigned char *value;
	double duration;
	double microseconds;
	size_t offset;
	size_t length;
	uint32_t id;
	int error;
	uint64_t tick;

	/* Each child. */
	duration = 0.0;
	offset = 0;
	for (;;) {
		/* The next child. */
		error = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (error == ENODATA)
			break;

		/* Refuses a damaged Info. */
		if (error != 0)
			return error;

		/* The tick's length in nanoseconds (0 would be meaningless). */
		if (id == MKV_TIMECODESCALE) {
			tick = mf_mkv_uint(value, length);
			if (tick != 0U)
				*scale = tick;
		}

		/* The length in ticks. */
		if (id == MKV_DURATION)
			duration = mf_mkv_float(value, length);
	}

	/* The length in microseconds, when it is a sane number that a 64-bit time holds. */
	if (duration > 0.0 && duration < 1.0e15) {
		microseconds = duration * (double)*scale / 1000.0;
		if (microseconds < 9.0e18)
			*duration_us = (int64_t)microseconds;
	}

	/* Succeeded: the Info is read. */
	return 0;
}

/*
 * Reads one TrackEntry: its number, kind, codec and private data, and the
 * picture's size or the sound's format.
 */
int
mf_mkv_track_entry(
	const unsigned char *data,
	size_t size,
	struct mf_mkv_track *track)
{
	const unsigned char *value;
	const unsigned char *inner;
	size_t offset;
	size_t inner_offset;
	size_t length;
	size_t inner_length;
	uint64_t number;
	uint64_t type;
	uint64_t delay_ns;
	uint64_t preroll_ns;
	uint64_t frame_ns;
	uint32_t id;
	uint32_t inner_id;
	int encoded;
	int error;
	int step;

	/* An empty track to fill. */
	memset(track, 0, sizeof(*track));
	number = 0;
	delay_ns = 0;
	preroll_ns = 0;
	frame_ns = 0;
	encoded = 0;
	offset = 0;
	for (;;) {
		/* The next child. */
		error = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (error == ENODATA)
			break;

		/* Refuses a damaged entry. */
		if (error != 0) {
			forget_track(track);
			return error;
		}

		/* The number blocks name the track by. */
		if (id == MKV_TRACKNUMBER)
			number = mf_mkv_uint(value, length);

		/* Its kind: 1 video, 2 sound. */
		if (id == MKV_TRACKTYPE) {
			type = mf_mkv_uint(value, length);
			if (type == 1U)
				track->info.kind = MEDIA_TRACK_VIDEO;
			else if (type == 2U)
				track->info.kind = MEDIA_TRACK_AUDIO;
		}

		/* Its codec's name and private data. */
		if (id == MKV_CODECID)
			mf_set_codec_name(&track->info, (const char *)value, length);

		/* How long the decoder's output lags, how much it needs after a jump, and a frame's length. */
		if (id == MKV_CODECDELAY)
			delay_ns = mf_mkv_uint(value, length);

		/* What a jump needs. */
		if (id == MKV_SEEKPREROLL)
			preroll_ns = mf_mkv_uint(value, length);

		/* The length of a frame. */
		if (id == MKV_DEFAULTDURATION)
			frame_ns = mf_mkv_uint(value, length);

		/* The blocks' bytes are compressed or encrypted. */
		if (id == MKV_CONTENTENCODINGS)
			encoded = 1;

		/* The private data, kept. */
		if (id == MKV_CODECPRIVATE) {
			error = mf_keep_private(&track->info, value, length);
			if (error != 0) {
				forget_track(track);
				return error;
			}
		}

		/* The video and audio settings, one level down. */
		if (id != MKV_VIDEO && id != MKV_AUDIO)
			continue;

		/* Its settings. */
		inner_offset = 0;
		for (;;) {
			/* The next setting; the end or a damaged one ends the walk. */
			step = mf_mkv_child(value, length, &inner_offset, &inner_id, &inner, &inner_length);
			if (step != 0)
				break;

			/* One setting. */
			read_track_detail(&track->info, inner_id, inner, inner_length);
		}
	}

	/* A track without a number cannot be told apart in the blocks: left out. */
	if (number == 0) {
		forget_track(track);
		return 0;
	}

	/* The codec from its name; bytes the readers cannot restore are no codec's. */
	codec_of(&track->info);
	if (encoded)
		track->info.codec = MEDIA_CODEC_UNKNOWN;

	/* Its times, in the units the blocks are read in. */
	track->delay_us = (int64_t)(bounded_ns(delay_ns) / 1000U);
	track->preroll_us = (int64_t)(bounded_ns(preroll_ns) / 1000U);
	track->frame_ns = bounded_ns(frame_ns);
	track->number = number;

	/* Succeeded: the track is read. */
	return 0;
}

/*
 * Reads a BlockGroup: where its Block is, whether it references no other
 * block (a keyframe) and its BlockDuration.
 */
void
mf_mkv_group(
	const unsigned char *data,
	size_t size,
	struct mf_mkv_group *group)
{
	const unsigned char *value;
	size_t offset;
	size_t length;
	uint32_t id;
	int step;

	/* A group without a block, a keyframe unless it references another. */
	group->start = 0;
	group->size = 0;
	group->key = 1;
	group->has_duration = 0;
	group->duration = 0;
	offset = 0;
	for (;;) {
		/* The next child; the end or a damaged one ends the walk. */
		step = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (step != 0)
			break;

		/* The block itself. */
		if (id == MKV_BLOCK) {
			group->start = (size_t)(value - data);
			group->size = length;
		}

		/* A reference: not a keyframe. */
		if (id == MKV_REFERENCEBLOCK)
			group->key = 0;

		/* How long the block lasts, in ticks. */
		if (id == MKV_BLOCKDURATION) {
			group->has_duration = 1;
			group->duration = mf_mkv_uint(value, length);
		}
	}
}

/*
 * Reads a block's head (its track number, its time and its flags) and its
 * lacing.
 */
int
mf_mkv_block(
	const unsigned char *data,
	size_t size,
	struct mf_mkv_block *block)
{
	size_t offset;
	int error;

	/* The track's number. */
	block->count = 0;
	offset = 0;
	error = mf_mkv_vint(data, size, &offset, &block->number, 0);
	if (error != 0 || size - offset < 3U)
		return EINVAL;

	/* The time relative to the cluster, and the flags. */
	block->relative = (int16_t)mf_be16(data + offset);
	block->flags = data[offset + 2];
	offset += 3U;

	/* The frames, one, or several when laced. */
	error = read_laces(block, data, size, &offset, block->flags);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the frames start here. */
	block->offset = offset;
	return 0;
}

/*
 * Tells how long a frame of a track is: the track's DefaultDuration, else
 * an Opus packet's own length, else 0.
 */
uint64_t
mf_mkv_frame_ns(
	const struct mf_mkv_track *track,
	const unsigned char *data,
	size_t size)
{
	int64_t samples;

	/* The track says how long a frame is. */
	if (track->frame_ns != 0U)
		return track->frame_ns;

	/* An Opus packet says its own samples at 48 kHz, a whole number of nanoseconds. */
	if (track->info.codec == MEDIA_CODEC_OPUS) {
		samples = mf_opus_samples(data, size);
		return (uint64_t)samples * 1000000000U / 48000U;
	}

	/* Another codec's frames keep the block's time. */
	return 0;
}

/*
 * Tells a block's time in microseconds: the cluster's time and the block's
 * offset from it.  Returns 0, or ENODATA for a time past what 64 bits hold.
 */
int
mf_mkv_block_time(
	uint64_t scale,
	int64_t cluster_time,
	int relative,
	int64_t *time_us)
{
	int64_t ticks;
	int64_t microseconds;

	/* A cluster's time held at the end is past it. */
	if (cluster_time == INT64_MAX)
		return ENODATA;

	/* The block's time in ticks and in microseconds. */
	ticks = mf_mkv_add(cluster_time, relative);
	microseconds = mf_mkv_ticks_us(scale, ticks);
	if (microseconds == INT64_MAX || microseconds == INT64_MIN)
		return ENODATA;

	/* Succeeded: the time. */
	*time_us = microseconds;
	return 0;
}

/*
 * Turns a count of ticks into microseconds, held at the ends of int64_t.
 */
int64_t
mf_mkv_ticks_us(
	uint64_t scale,
	int64_t ticks)
{
	int64_t product;

	/* Ticks of scale nanoseconds each (a whole number of microseconds as files write it). */
	if (scale % 1000U == 0U) {
		product = mf_mkv_multiply(ticks, scale / 1000U);
		return product;
	}

	/* Another tick, through nanoseconds; a product at an end stays there. */
	product = mf_mkv_multiply(ticks, scale);
	if (product == INT64_MAX || product == INT64_MIN)
		return product;

	/* The microseconds. */
	return product / 1000;
}

/* Adds two times, held at the ends of int64_t instead of overflowing. */
int64_t
mf_mkv_add(
	int64_t a,
	int64_t b)
{
	/* Past the largest. */
	if (b > 0 && a > INT64_MAX - b)
		return INT64_MAX;

	/* Past the smallest. */
	if (b < 0 && a < INT64_MIN - b)
		return INT64_MIN;

	/* The sum. */
	return a + b;
}

/* Multiplies a count by a factor, held at the ends of int64_t instead of overflowing. */
int64_t
mf_mkv_multiply(
	int64_t value,
	uint64_t factor)
{
	int64_t limit;

	/* Nothing times anything. */
	if (value == 0 || factor == 0U)
		return 0;

	/* A factor past the largest puts the product past the end on its side. */
	if (factor > (uint64_t)INT64_MAX) {
		if (value > 0)
			return INT64_MAX;

		/* Or past the smallest. */
		return INT64_MIN;
	}

	/* The largest count whose product fits. */
	limit = INT64_MAX / (int64_t)factor;
	if (value > limit)
		return INT64_MAX;

	/* Or past the smallest on the other side. */
	if (value < -limit)
		return INT64_MIN;

	/* The product. */
	return value * (int64_t)factor;
}

/* Lets go of what a track entry kept and empties it. */
static void
forget_track(
	struct mf_mkv_track *track)
{
	/* The private data, and nothing else is left. */
	free((void *)track->info.private_data);
	memset(track, 0, sizeof(*track));
}

/*
 * Reads one setting of a track's Video or Audio element.
 */
static void
read_track_detail(
	struct media_track *track,
	uint32_t id,
	const unsigned char *data,
	size_t size)
{
	double rate;

	/* The picture's width. */
	if (id == MKV_PIXELWIDTH)
		track->width = (uint32_t)mf_mkv_uint(data, size);

	/* Its height. */
	if (id == MKV_PIXELHEIGHT)
		track->height = (uint32_t)mf_mkv_uint(data, size);

	/* The channels. */
	if (id == MKV_CHANNELS)
		track->channels = (uint32_t)mf_mkv_uint(data, size);

	/* The sampling rate, a float. */
	if (id == MKV_SAMPLINGFREQUENCY) {
		rate = mf_mkv_float(data, size);
		if (rate > 0.0 && rate < 1000000.0)
			track->sample_rate = (uint32_t)rate;
	}

	/* The colour numbers, one level further down. */
	if (id == MKV_COLOUR)
		read_colour(track, data, size);
}

/*
 * Reads a video track's Colour element: the matrix coefficients (ITU-T
 * H.273) and the range.  What the element leaves unsaid stays unsaid.
 */
static void
read_colour(
	struct media_track *track,
	const unsigned char *data,
	size_t size)
{
	const unsigned char *value;
	size_t offset;
	size_t length;
	uint64_t number;
	uint32_t id;
	int step;

	/* Each child; the end or a damaged one ends the walk. */
	offset = 0;
	for (;;) {
		/* The next child. */
		step = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (step != 0)
			break;

		/* The matrix, unless it says unspecified. */
		if (id == MKV_MATRIXCOEFFICIENTS) {
			number = mf_mkv_uint(value, length);
			if (number != MKV_MATRIX_UNSPECIFIED) {
				track->colour_present = 1;
				track->colour_matrix = (unsigned)number;
			}
		}

		/* The range: broadcast or full; the other values say neither. */
		if (id == MKV_RANGE) {
			number = mf_mkv_uint(value, length);
			if (number == MKV_RANGE_FULL)
				track->full_range = 1;

			/* Or the broadcast range. */
			if (number == MKV_RANGE_BROADCAST)
				track->full_range = 0;
		}
	}
}

/*
 * Tells the codec from a track's CodecID.
 */
static void
codec_of(
	struct media_track *track)
{
	size_t length;
	size_t i;
	int compared;

	/* The codecs by their Matroska names (AAC and MPEG-4 Part 2 by their prefixes). */
	for (i = 0; i < sizeof(id_codecs) / sizeof(id_codecs[0]); i++) {
		/* The whole name, or its prefix. */
		length = strlen(id_codecs[i].name);
		if (id_codecs[i].prefix)
			compared = strncmp(track->codec_name, id_codecs[i].name, length);
		else
			compared = strcmp(track->codec_name, id_codecs[i].name);

		/* The name's codec. */
		if (compared == 0) {
			track->codec = id_codecs[i].codec;
			return;
		}
	}
}

/*
 * Reads a block's lacing: the frames' count and sizes (Xiph, fixed or EBML
 * lacing), or one frame of the rest of the block.  Returns 0, or EINVAL for
 * sizes that do not fit: a frame or a sum of frames longer than the block
 * (so the sum never wraps), or a size difference without a value.
 */
static int
read_laces(
	struct mf_mkv_block *block,
	const unsigned char *data,
	size_t size,
	size_t *offset,
	unsigned flags)
{
	uint64_t value;
	int64_t difference;
	int64_t next;
	size_t total;
	size_t before;
	unsigned lacing;
	unsigned count;
	unsigned i;
	unsigned byte;
	int error;

	/* No lacing: one frame. */
	lacing = (flags >> 1) & 3U;
	if (lacing == 0U) {
		block->count = 1;
		block->sizes[0] = size - *offset;
		return 0;
	}

	/* The count of frames. */
	if (*offset >= size)
		return EINVAL;

	/* It is stored less one. */
	count = data[*offset] + 1U;
	(*offset)++;
	total = 0;

	/* Xiph lacing: each size but the last as bytes summed until one below 255. */
	if (lacing == 1U) {
		for (i = 0; i + 1U < count; i++) {
			block->sizes[i] = 0;
			do {
				/* One more byte of the size. */
				if (*offset >= size)
					return EINVAL;

				/* The byte is added. */
				byte = data[*offset];
				(*offset)++;
				block->sizes[i] += byte;

				/* A frame longer than the block, which also keeps the sum from wrapping. */
				if (block->sizes[i] > size - total)
					return EINVAL;
			} while (byte == 255U);

			/* The size so far is counted. */
			total += block->sizes[i];
		}
	}

	/* EBML lacing: the first size, then signed differences; the size of a frame that is the last is not told. */
	if (lacing == 3U && count > 1U) {
		error = mf_mkv_vint(data, size, offset, &value, 0);
		if (error != 0 || value > size)
			return EINVAL;

		/* The first size. */
		block->sizes[0] = (size_t)value;
		total = (size_t)value;
		for (i = 1; i + 1U < count; i++) {
			/* The difference, stored biased by half of its range. */
			before = *offset;
			error = mf_mkv_vint(data, size, offset, &value, 0);
			if (error != 0 || value == MKV_UNKNOWN_SIZE)
				return EINVAL;

			/* The difference, biased by half the range of a number of that length. */
			difference = (int64_t)value - (((int64_t)1 << (7U * (unsigned)(*offset - before) - 1U)) - 1);
			next = (int64_t)block->sizes[i - 1U] + difference;
			if (next < 0 || (uint64_t)next > size - total)
				return EINVAL;

			/* The size: the previous one and the difference. */
			block->sizes[i] = (size_t)next;
			total += block->sizes[i];
		}
	}

	/* Fixed lacing: equal sizes. */
	if (lacing == 2U) {
		if ((size - *offset) % count != 0U)
			return EINVAL;

		/* Each frame but the last gets the same size. */
		for (i = 0; i + 1U < count; i++) {
			block->sizes[i] = (size - *offset) / count;
			total += block->sizes[i];
		}
	}

	/* The last frame takes the rest; refuses sizes larger than the block. */
	if (total > size - *offset)
		return EINVAL;

	/* Succeeded: the sizes are known. */
	block->sizes[count - 1U] = size - *offset - total;
	block->count = count;
	return 0;
}

/* A track's time setting, or 0 (none) for one no real track has. */
static uint64_t
bounded_ns(
	uint64_t ns)
{
	/* Refuses a setting of more than ten seconds. */
	if (ns > MKV_TRACK_TIME_MAX)
		return 0;

	/* The setting. */
	return ns;
}
