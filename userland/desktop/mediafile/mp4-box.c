/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of ISO base media file format boxes shared by the MP4
 * reader and the fragmented MP4 push parser (mp4-box.h).
 */

#include "mp4-box.h"
#include "mediafile-private.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* An esds's descriptor tags (ISO/IEC 14496-1, 7.2.2.1). */
#define MF_TAG_ES		3U
#define MF_TAG_CONFIG		4U
#define MF_TAG_SPECIFIC		5U

/* An OpusHead's length without its channel mapping, and with the longest one (two counts and 255 channels). */
#define MF_OPUS_HEAD		19U
#define MF_OPUS_HEAD_MAX	(MF_OPUS_HEAD + 2U + 255U)

/*
 * Where a track header's matrix starts in its payload, by the header's
 * version, and its length: nine words, a b u c d v x y w (ISO/IEC
 * 14496-12:2015, 8.3.2 and 6.2.2).
 */
#define MF_TKHD_MATRIX_0	40U
#define MF_TKHD_MATRIX_1	52U
#define MF_TKHD_MATRIX_SIZE	36U

/* One and minus one in the matrix's 16.16 fixed point. */
#define MF_MATRIX_ONE		0x00010000U
#define MF_MATRIX_MINUS_ONE	0xffff0000U

/* A sample entry's type and the codec it carries. */
struct mf_entry_codec {
	const char *type;
	unsigned codec;
};

/*
 * The sample entry types this reader knows, by codec.  It is read only and
 * lives as long as the program.
 */
static const struct mf_entry_codec entry_codecs[] = {
	{ "avc1", MEDIA_CODEC_H264 },
	{ "avc3", MEDIA_CODEC_H264 },
	{ "hvc1", MEDIA_CODEC_HEVC },
	{ "hev1", MEDIA_CODEC_HEVC },
	{ "av01", MEDIA_CODEC_AV1 },
	{ "vp09", MEDIA_CODEC_VP9 },
	{ "vp08", MEDIA_CODEC_VP8 },
	{ "mp4v", MEDIA_CODEC_MPEG4 },
	{ "mp4a", MEDIA_CODEC_AAC },
	{ "Opus", MEDIA_CODEC_OPUS },
	{ ".mp3", MEDIA_CODEC_MP3 },
};

static int read_visual_entry(const struct mf_box *entry, struct media_track *info);
static int read_audio_entry(const struct mf_box *entry, struct media_track *info);
static int keep_opus_head(const struct mf_box *dops, struct media_track *info);
static int read_esds(const struct mf_box *esds, struct media_track *info);
static int descriptor_next(const unsigned char *data, size_t size, size_t *offset, unsigned *tag, size_t *length);
static void codec_of(struct media_track *info, const char *type);
static int is_configuration(const char *type);

/*
 * Reads the box header at the start of some bytes.
 *
 * Only the header is read: the type, how long the header is and how long
 * the whole box is (0 for a box that runs to the end of the stream).
 */
int
mf_box_header(
	const unsigned char *data,
	size_t length,
	char type[4],
	uint64_t *header_size,
	uint64_t *box_size)
{
	uint64_t size;
	uint64_t header;

	/* The shortest header is 8 bytes: a 32-bit size and the type. */
	if (length < 8U)
		return ENODATA;

	/* The 32-bit size: a length, 1 (a 64-bit size follows the type) or 0 (to the end). */
	header = 8U;
	size = mf_be32(data);
	if (size == 1U) {
		/* A 64-bit size needs its 8 bytes after the type. */
		if (length < 16U)
			return ENODATA;

		/* The 64-bit size. */
		header = 16U;
		size = mf_be64(data + 8);
	}

	/* A 32-bit size of 0 is left for the caller; a 64-bit size of 0 means nothing. */
	if (size == 0U && header == 16U)
		return EINVAL;

	/* Refuses a box smaller than its own header (a size of 0 is left for the caller). */
	if (size != 0U && size < header)
		return EINVAL;

	/* Succeeded: the header's fields. */
	memcpy(type, data + 4, 4);
	*header_size = header;
	*box_size = size;
	return 0;
}

/*
 * Reads the box at an offset of a buffer and moves the offset past it.
 *
 * A box whose size is 0 runs to the end of the buffer.  Nothing is changed
 * when the box is damaged.
 */
int
mf_box_next(
	const unsigned char *data,
	size_t size,
	size_t *offset,
	struct mf_box *box)
{
	char type[4];
	uint64_t header_size;
	uint64_t box_size;
	size_t left;
	int error;

	/* The end of the buffer (trailing bytes too few for a header are ignored). */
	if (*offset > size)
		return ENODATA;
	left = size - *offset;
	if (left < 8U)
		return ENODATA;

	/* The header: the size is 32-bit, 64-bit (1) or to the end of the buffer (0). */
	error = mf_box_header(data + *offset, left, type, &header_size, &box_size);
	if (error == ENODATA) {
		/* Eight bytes are here, so a 64-bit size that does not fit is a damaged box. */
		return EINVAL;
	}
	if (error != 0)
		return error;

	/* A size of 0 runs to the end of the buffer. */
	if (box_size == 0U)
		box_size = left;

	/* Refuses a box larger than what is left. */
	if (box_size > left)
		return EINVAL;

	/* The box. */
	memcpy(box->type, type, 4);
	box->payload = data + *offset + header_size;
	box->size = (size_t)(box_size - header_size);
	*offset += (size_t)box_size;

	/* Succeeded: one box. */
	return 0;
}

/*
 * Finds the first child box of a type in a payload.
 *
 * Returns ENODATA when there is none, or EINVAL for a damaged payload.
 */
int
mf_box_find(
	const unsigned char *data,
	size_t size,
	const char *type,
	struct mf_box *box)
{
	size_t offset;
	int compared;
	int error;

	/* Each child in turn. */
	offset = 0;
	for (;;) {
		/* The next child. */
		error = mf_box_next(data, size, &offset, box);
		if (error != 0)
			return error;

		/* The type wanted. */
		compared = memcmp(box->type, type, 4);
		if (compared == 0)
			return 0;
	}
}

/*
 * Reads a media box's header (timescale, length) and handler (the kind of
 * track).
 */
int
mf_mp4_media_header(
	const struct mf_box *mdia,
	uint32_t *timescale,
	struct media_track *info)
{
	struct mf_box mdhd;
	struct mf_box hdlr;
	uint64_t duration;
	uint32_t scale;
	int compared;
	int error;

	/* The media header. */
	error = mf_box_find(mdia->payload, mdia->size, "mdhd", &mdhd);
	if (error != 0)
		return EINVAL;

	/* Version 1 has 64-bit times; version 0 32-bit ones. */
	if (mdhd.size >= 32U && mdhd.payload[0] == 1U) {
		scale = mf_be32(mdhd.payload + 20);
		duration = mf_be64(mdhd.payload + 24);
	} else if (mdhd.size >= 20U) {
		scale = mf_be32(mdhd.payload + 12);
		duration = mf_be32(mdhd.payload + 16);
	} else {
		return EINVAL;
	}

	/* Refuses a track without a timescale. */
	if (scale == 0)
		return EINVAL;
	*timescale = scale;

	/* The length, when it is known (an unknown length is all ones). */
	if (duration != UINT64_MAX && duration != UINT32_MAX && duration <= (uint64_t)INT64_MAX)
		info->duration_us = mf_scale_us((int64_t)duration, scale);

	/* The handler: video, sound or something else. */
	error = mf_box_find(mdia->payload, mdia->size, "hdlr", &hdlr);
	if (error != 0 || hdlr.size < 12U)
		return 0;

	/* A video track. */
	compared = memcmp(hdlr.payload + 8, "vide", 4);
	if (compared == 0)
		info->kind = MEDIA_TRACK_VIDEO;

	/* A sound track. */
	compared = memcmp(hdlr.payload + 8, "soun", 4);
	if (compared == 0)
		info->kind = MEDIA_TRACK_AUDIO;

	/* Succeeded: the header is read. */
	return 0;
}

/*
 * Reads the first entry of the sample description: the codec, the
 * picture's size or the sound's format, and the codec's private data.
 */
int
mf_mp4_sample_entry(
	const struct mf_box *stbl,
	struct media_track *info)
{
	struct mf_box stsd;
	struct mf_box entry;
	size_t offset;
	int error;

	/* The sample description, version and count first. */
	error = mf_box_find(stbl->payload, stbl->size, "stsd", &stsd);
	if (error != 0 || stsd.size < 8U)
		return 0;

	/* Its first entry. */
	offset = 8U;
	error = mf_box_next(stsd.payload, stsd.size, &offset, &entry);
	if (error != 0)
		return 0;

	/* The codec from the entry's type. */
	mf_set_codec_name(info, entry.type, 4);
	codec_of(info, entry.type);

	/* A video entry's size and configuration. */
	if (info->kind == MEDIA_TRACK_VIDEO) {
		error = read_visual_entry(&entry, info);
		if (error != 0)
			return error;

		/* Succeeded: the video entry is read. */
		return 0;
	}

	/* A sound entry's format and configuration. */
	if (info->kind == MEDIA_TRACK_AUDIO) {
		error = read_audio_entry(&entry, info);
		if (error != 0)
			return error;

		/* Succeeded: the sound entry is read. */
		return 0;
	}

	/* Succeeded: another kind of track keeps only its codec's name. */
	return 0;
}

/*
 * Reads a track box's ID from its header.
 *
 * A track without a usable header has the ID 0, which no fragment names.
 */
int
mf_mp4_track_id(
	const struct mf_box *trak,
	uint32_t *id)
{
	struct mf_box tkhd;
	int error;

	/* The track header; without one the ID is 0. */
	*id = 0;
	error = mf_box_find(trak->payload, trak->size, "tkhd", &tkhd);
	if (error != 0)
		return ENOENT;

	/* Version 1 has 64-bit creation and modification times before the ID; version 0 32-bit ones. */
	if (tkhd.size >= 24U && tkhd.payload[0] == 1U) {
		*id = mf_be32(tkhd.payload + 20);

		/* Succeeded: the ID of a version 1 header. */
		return 0;
	}
	if (tkhd.size >= 16U) {
		*id = mf_be32(tkhd.payload + 12);

		/* Succeeded: the ID of a version 0 header. */
		return 0;
	}

	/* A header too short to hold an ID. */
	return ENOENT;
}

/*
 * Reads how a track's picture is turned from its header's matrix.
 *
 * The matrix (a, b, c, d) takes a stored point to a shown one; the four
 * turns are the only ones read, the translation (x, y) being what keeps the
 * turned picture in view.
 */
unsigned
mf_mp4_track_turn(
	const struct mf_box *trak)
{
	struct mf_box tkhd;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	size_t start;
	int error;

	/* The track header; without one the picture is not turned. */
	error = mf_box_find(trak->payload, trak->size, "tkhd", &tkhd);
	if (error != 0)
		return 0U;

	/* Where the matrix is, by the header's version, which its first byte says. */
	if (tkhd.size < 1U)
		return 0U;
	if (tkhd.payload[0] == 0U) {
		start = MF_TKHD_MATRIX_0;
	} else if (tkhd.payload[0] == 1U) {
		start = MF_TKHD_MATRIX_1;
	} else {
		return 0U;
	}

	/* A header too short to hold the matrix. */
	if (tkhd.size < start + MF_TKHD_MATRIX_SIZE)
		return 0U;

	/* Reads a, b, c and d: the words 0, 1, 3 and 4. */
	a = mf_be32(tkhd.payload + start);
	b = mf_be32(tkhd.payload + start + 4U);
	c = mf_be32(tkhd.payload + start + 12U);
	d = mf_be32(tkhd.payload + start + 16U);

	/* A quarter turn clockwise: the width goes down, the height goes left. */
	if (a == 0U && b == MF_MATRIX_ONE && c == MF_MATRIX_MINUS_ONE && d == 0U)
		return 1U;

	/* A half turn: both are reversed. */
	if (a == MF_MATRIX_MINUS_ONE && b == 0U && c == 0U && d == MF_MATRIX_MINUS_ONE)
		return 2U;

	/* Three quarter turns: the width goes up, the height goes right. */
	if (a == 0U && b == MF_MATRIX_MINUS_ONE && c == MF_MATRIX_ONE && d == 0U)
		return 3U;

	/* The identity, and every other matrix, which is not turned. */
	return 0U;
}

/*
 * Reads a track's edit list: its shift and the end of its presentation.
 *
 * An empty edit delays what follows it (its length is in the movie's
 * timescale), and the media time of the first edit that is not empty is
 * where the presentation starts (a B-frame stream's delay).  A list with
 * only empty edits, a damaged one and a missing one write nothing.
 */
int
mf_mp4_edit_shift(
	const struct mf_box *trak,
	uint32_t movie_timescale,
	uint32_t track_timescale,
	int64_t *shift,
	int64_t *end_us)
{
	struct mf_box edts;
	struct mf_box elst;
	const unsigned char *entry;
	uint32_t count;
	uint32_t i;
	uint64_t segment;
	int64_t media_time;
	size_t entry_size;
	int64_t delay_us;
	int error;

	/* The edit box and its list. */
	error = mf_box_find(trak->payload, trak->size, "edts", &edts);
	if (error == 0)
		error = mf_box_find(edts.payload, edts.size, "elst", &elst);

	/* No list (or a damaged one): no shift. */
	if (error != 0 || elst.size < 8U)
		return 0;

	/* Its entries, 12 bytes each in version 0 and 20 in version 1. */
	entry_size = 12U;
	if (elst.payload[0] == 1U)
		entry_size = 20U;

	/* The count of entries. */
	count = mf_be32(elst.payload + 4);

	/* Walks the entries that the box really holds, keeping the delay of the empty ones. */
	delay_us = 0;
	for (i = 0; i < count && 8U + ((size_t)i + 1U) * entry_size <= elst.size; i++) {
		/* The segment's length (movie timescale) and the media time it starts at. */
		entry = elst.payload + 8U + (size_t)i * entry_size;
		if (entry_size == 20U) {
			segment = mf_be64(entry);
			media_time = (int64_t)mf_be64(entry + 8);
		} else {
			segment = mf_be32(entry);
			media_time = (int32_t)mf_be32(entry + 4);
		}

		/* An empty edit delays what follows. */
		if (media_time == -1) {
			delay_us += mf_scale_us((int64_t)(segment & 0x7fffffffffffffffULL), movie_timescale);
			continue;
		}

		/* The first real edit: the presentation starts at its media time, after the delay. */
		*shift = media_time - (delay_us * (int64_t)track_timescale) / 1000000;
		*end_us = delay_us + mf_scale_us((int64_t)(segment & 0x7fffffffffffffffULL), movie_timescale);

		/* Succeeded: the list says where the presentation starts. */
		return 1;
	}

	/* Only empty edits (or none the box holds): nothing written. */
	return 0;
}

/*
 * Reads a track extends box: the track it is for and the defaults its
 * fragments' samples use.
 */
int
mf_mp4_trex(
	const struct mf_box *trex,
	uint32_t *track_id,
	uint32_t *duration,
	uint32_t *size,
	uint32_t *flags)
{
	/* Version and flags, then five numbers of four bytes. */
	if (trex->size < 24U)
		return EINVAL;

	/* The track, and the defaults (the sample description index after the track is not kept). */
	*track_id = mf_be32(trex->payload + 4);
	*duration = mf_be32(trex->payload + 12);
	*size = mf_be32(trex->payload + 16);
	*flags = mf_be32(trex->payload + 20);

	/* Succeeded: the defaults are read. */
	return 0;
}

/*
 * Reads a track fragment header: the track it is for and each optional
 * field its flags announce.
 */
int
mf_mp4_tfhd(
	const struct mf_box *tfhd,
	struct mf_tfhd *result)
{
	const unsigned char *field;
	const unsigned char *end;

	/* The version and flags, then the track's ID. */
	if (tfhd->size < 8U)
		return EINVAL;

	/* The flags say which fields follow the ID. */
	memset(result, 0, sizeof(*result));
	result->flags = mf_be32(tfhd->payload) & 0x00ffffffU;
	result->track_id = mf_be32(tfhd->payload + 4);
	field = tfhd->payload + 8;
	end = tfhd->payload + tfhd->size;

	/* The base data offset, 64 bits. */
	if ((result->flags & MF_TFHD_BASE_OFFSET) != 0U) {
		if (end - field < 8)
			return EINVAL;
		result->base_offset = mf_be64(field);
		field += 8;
	}

	/* The sample description index (not kept: the first entry is used). */
	if ((result->flags & MF_TFHD_DESCRIPTION) != 0U) {
		if (end - field < 4)
			return EINVAL;
		result->description = mf_be32(field);
		field += 4;
	}

	/* The default duration. */
	if ((result->flags & MF_TFHD_DURATION) != 0U) {
		if (end - field < 4)
			return EINVAL;
		result->duration = mf_be32(field);
		field += 4;
	}

	/* The default size. */
	if ((result->flags & MF_TFHD_SIZE) != 0U) {
		if (end - field < 4)
			return EINVAL;
		result->size = mf_be32(field);
		field += 4;
	}

	/* The default flags. */
	if ((result->flags & MF_TFHD_FLAGS) != 0U) {
		if (end - field < 4)
			return EINVAL;
		result->sample_flags = mf_be32(field);
	}

	/* Succeeded: the header is read. */
	return 0;
}

/*
 * Reads a track fragment's decode time: the decode time of its first
 * sample, 64 bits in version 1 and 32 in version 0.
 */
int
mf_mp4_tfdt(
	const struct mf_box *tfdt,
	uint64_t *time)
{
	/* Version 1: 64 bits, kept within what a signed time holds. */
	if (tfdt->size >= 12U && tfdt->payload[0] == 1U) {
		*time = mf_be64(tfdt->payload + 4) & 0x7fffffffffffffffULL;

		/* Succeeded: a version 1 time. */
		return 0;
	}

	/* Version 0: 32 bits. */
	if (tfdt->size >= 8U && tfdt->payload[0] == 0U) {
		*time = mf_be32(tfdt->payload + 4);

		/* Succeeded: a version 0 time. */
		return 0;
	}

	/* A box of another version or too short for its own. */
	return EINVAL;
}

/*
 * Reads a track run's own fields and finds where its per-sample records
 * start.
 */
int
mf_mp4_trun(
	const struct mf_box *trun,
	struct mf_trun *result)
{
	const unsigned char *field;
	size_t needed;
	size_t record_size;

	/* The version and flags, and the count of samples. */
	if (trun->size < 8U)
		return EINVAL;

	/* The flags say which fields the run and each sample hold. */
	memset(result, 0, sizeof(*result));
	result->version = trun->payload[0];
	result->flags = mf_be32(trun->payload) & 0x00ffffffU;
	result->count = mf_be32(trun->payload + 4);
	field = trun->payload + 8;
	needed = 8U;

	/* The fields of each sample, 4 bytes each. */
	record_size = 0;
	if ((result->flags & MF_TRUN_DURATION) != 0U)
		record_size += 4U;
	if ((result->flags & MF_TRUN_SIZE) != 0U)
		record_size += 4U;
	if ((result->flags & MF_TRUN_FLAGS) != 0U)
		record_size += 4U;
	if ((result->flags & MF_TRUN_CTS) != 0U)
		record_size += 4U;

	/* The run's own fields. */
	if ((result->flags & MF_TRUN_DATA_OFFSET) != 0U)
		needed += 4U;
	if ((result->flags & MF_TRUN_FIRST_FLAGS) != 0U)
		needed += 4U;

	/* Refuses a run of more samples than any track may hold. */
	if (result->count > MF_TRUN_SAMPLES_MAX)
		return EINVAL;

	/* Refuses a run longer than its box (the product is 64-bit, so a huge count cannot wrap). */
	if (needed > trun->size)
		return EINVAL;
	if ((uint64_t)result->count * record_size > trun->size - needed)
		return EINVAL;

	/* The data offset, signed, from the fragment's base. */
	if ((result->flags & MF_TRUN_DATA_OFFSET) != 0U) {
		result->data_offset = (int32_t)mf_be32(field);
		field += 4;
	}

	/* The first sample's own flags (a key frame among frames that are not). */
	if ((result->flags & MF_TRUN_FIRST_FLAGS) != 0U) {
		result->first_flags = mf_be32(field);
		field += 4;
	}

	/* Where the samples' records start, and how long each is. */
	result->records = field;
	result->record_size = record_size;

	/* Succeeded: every record lies within the box. */
	return 0;
}

/*
 * Reads one sample of a run, with the fragment's defaults for what the run
 * does not hold.
 */
void
mf_mp4_trun_sample(
	const struct mf_trun *run,
	uint32_t index,
	uint32_t default_duration,
	uint32_t default_size,
	uint32_t default_flags,
	struct mf_trun_sample *sample)
{
	const unsigned char *field;

	/* The defaults, which the sample's own fields replace. */
	sample->duration = default_duration;
	sample->size = default_size;
	sample->flags = default_flags;
	sample->composition = 0;

	/* The first sample's flags, when the run gives them (its own flags replace them). */
	if (index == 0 && (run->flags & MF_TRUN_FIRST_FLAGS) != 0U)
		sample->flags = run->first_flags;

	/* The sample's record, which mf_mp4_trun kept inside the box. */
	field = run->records + (size_t)index * run->record_size;

	/* Its duration. */
	if ((run->flags & MF_TRUN_DURATION) != 0U) {
		sample->duration = mf_be32(field);
		field += 4;
	}

	/* Its size. */
	if ((run->flags & MF_TRUN_SIZE) != 0U) {
		sample->size = mf_be32(field);
		field += 4;
	}

	/* Its flags. */
	if ((run->flags & MF_TRUN_FLAGS) != 0U) {
		sample->flags = mf_be32(field);
		field += 4;
	}

	/* Its composition offset (read as signed, as writers use both versions so). */
	if ((run->flags & MF_TRUN_CTS) != 0U)
		sample->composition = (int32_t)mf_be32(field);
}

/*
 * Reads a visual sample entry: the picture's size, then its child boxes
 * (avcC, hvcC, av1C, vpcC or esds) for the codec's private data.  A colr
 * box's colour numbers win over a vpcC box's, in either order.
 */
static int
read_visual_entry(
	const struct mf_box *entry,
	struct media_track *info)
{
	struct mf_box child;
	size_t offset;
	unsigned vpcc_matrix;
	int vpcc_full_range;
	int vpcc_read;
	int colr_read;
	int configuration;
	int compared;
	int error;

	/* The fixed part: 8 bytes of the sample entry and 70 of the visual one. */
	if (entry->size < 78U)
		return 0;

	/* The picture's size, in the fixed part. */
	info->width = mf_be16(entry->payload + 24);
	info->height = mf_be16(entry->payload + 26);

	/* The child boxes after the fixed part. */
	offset = 78U;
	vpcc_matrix = 0U;
	vpcc_full_range = 0;
	vpcc_read = 0;
	colr_read = 0;
	for (;;) {
		/* The next child; the end or a damaged one ends the search. */
		error = mf_box_next(entry->payload, entry->size, &offset, &child);
		if (error != 0)
			break;

		/* An MPEG-4 Part 2 stream keeps its configuration in an esds. */
		compared = memcmp(child.type, "esds", 4);
		if (compared == 0) {
			error = read_esds(&child, info);
			if (error != 0)
				return error;
			continue;
		}

		/* Optional sample geometry and numeric colour metadata may follow the codec configuration box. */
		compared = memcmp(child.type, "pasp", 4U);
		if (compared == 0 && child.size >= 8U) {
			info->aspect_num = mf_be32(child.payload);
			info->aspect_den = mf_be32(child.payload + 4U);
			if (info->aspect_num == 0U || info->aspect_den == 0U) {
				info->aspect_num = 0U;
				info->aspect_den = 0U;
			}

			continue;
		}

		/* Read standard colour metadata independently of sample aspect ratio. */
		compared = memcmp(child.type, "colr", 4U);
		if (compared == 0 && child.size >= 10U) {
			compared = memcmp(child.payload, "nclx", 4U);
			if (compared == 0 && child.size >= 11U) {
				info->colour_present = 1;
				info->colour_matrix = mf_be16(child.payload + 8U);
				info->full_range = (child.payload[10] >> 7U) & 1U;
				colr_read = 1;
			} else {
				compared = memcmp(child.payload, "nclc", 4U);
				if (compared == 0) {
					info->colour_present = 1;
					info->colour_matrix = mf_be16(child.payload + 8U);
					colr_read = 1;
				}
			}

			continue;
		}

		/* The configuration boxes of H.264, H.265, AV1 and VP9 are kept whole. */
		configuration = is_configuration(child.type);
		if (configuration) {
			error = mf_keep_private(info, child.payload, child.size);
			if (error != 0)
				return error;

			/* A VP9 configuration of version 1 also says the range and the matrix. */
			compared = memcmp(child.type, "vpcC", 4U);
			if (compared == 0 &&
			    child.size >= 10U &&
			    child.payload[0] == 1U) {
				vpcc_full_range = child.payload[6] & 1U;
				vpcc_matrix = child.payload[9];
				vpcc_read = 1;
			}

			continue;
		}
	}

	/* The vpcC's numbers, when no colr said its own. */
	if (vpcc_read && !colr_read) {
		info->full_range = vpcc_full_range;

		/* A matrix of 2 is unspecified. */
		if (vpcc_matrix != 2U) {
			info->colour_present = 1;
			info->colour_matrix = vpcc_matrix;
		}
	}

	/* Succeeded: the entry is read. */
	return 0;
}

/*
 * Reads a sound sample entry (versions 0, 1 and 2 of QuickTime's layout):
 * the channels and rate, then its child boxes (esds, dOps) for the codec's
 * private data.  A dOps is kept as the OpusHead the other containers hold.
 */
static int
read_audio_entry(
	const struct mf_box *entry,
	struct media_track *info)
{
	struct mf_box child;
	uint64_t bits;
	double rate;
	size_t offset;
	unsigned version;
	int compared;
	int error;

	/* The fixed part of version 0: 8 bytes of the sample entry and 20 of the sound one. */
	if (entry->size < 28U)
		return 0;

	/* The channels and the rate (16.16), and where the child boxes start. */
	version = mf_be16(entry->payload + 8);
	info->channels = mf_be16(entry->payload + 16);
	info->sample_rate = mf_be32(entry->payload + 24) >> 16;
	offset = 28U;
	if (version == 1U)
		offset = 44U;

	/* Version 2 holds the rate as a double and the channels after it. */
	if (version == 2U && entry->size >= 64U) {
		bits = mf_be64(entry->payload + 32);
		memcpy(&rate, &bits, sizeof(rate));
		info->sample_rate = 0;
		if (rate > 0.0 && rate < 1000000.0)
			info->sample_rate = (uint32_t)rate;

		/* The channels, after the rate. */
		info->channels = mf_be32(entry->payload + 40);
		offset = 64U;
	}

	/* The child boxes. */
	for (;;) {
		/* The next child; the end or a damaged one ends the search. */
		error = mf_box_next(entry->payload, entry->size, &offset, &child);
		if (error != 0)
			return 0;

		/* AAC and MP3 keep their configuration in an esds. */
		compared = memcmp(child.type, "esds", 4);
		if (compared == 0) {
			error = read_esds(&child, info);
			if (error != 0)
				return error;

			/* Succeeded: the esds is the last box read. */
			return 0;
		}

		/* Opus keeps its header in dOps. */
		compared = memcmp(child.type, "dOps", 4);
		if (compared == 0) {
			error = keep_opus_head(&child, info);
			if (error == ENOMEM)
				return error;

			/* A damaged header leaves the sound without a codec; the file's other tracks still play. */
			if (error != 0)
				info->codec = MEDIA_CODEC_UNKNOWN;

			/* Succeeded: the dOps is the last box read. */
			return 0;
		}
	}
}

/*
 * Keeps an Opus track's header as OpusHead (RFC 7845, section 5.1), made
 * from a dOps box, whose numbers are big-endian and whose version is 0.
 * Returns 0, EINVAL for a box of another version, one too short, or a count
 * of channels its mapping family does not allow, or ENOMEM.
 */
static int
keep_opus_head(
	const struct mf_box *dops,
	struct media_track *info)
{
	unsigned char head[MF_OPUS_HEAD_MAX];
	const unsigned char *data;
	unsigned channels;
	unsigned family;
	size_t length;
	int error;

	/* The version, channels, pre-skip, rate, gain and family. */
	data = dops->payload;
	if (dops->size < 11U || data[0] != 0U)
		return EINVAL;

	/* Family 0 is mono or stereo; every family has a channel. */
	channels = data[1];
	family = data[10];
	if (channels == 0U ||
	    (family == 0U && channels > 2U))
		return EINVAL;

	/* Another family's mapping: the stream and coupled counts and a byte a channel. */
	if (family != 0U && dops->size < 13U + channels)
		return EINVAL;

	/* The magic, version 1 and the channels. */
	memcpy(head, "OpusHead", 8U);
	head[8] = 1U;
	head[9] = (unsigned char)channels;

	/* The pre-skip, little-endian. */
	head[10] = data[3];
	head[11] = data[2];

	/* The input's sampling rate, little-endian. */
	head[12] = data[7];
	head[13] = data[6];
	head[14] = data[5];
	head[15] = data[4];

	/* The output gain, little-endian, and the family. */
	head[16] = data[9];
	head[17] = data[8];
	head[18] = (unsigned char)family;
	length = MF_OPUS_HEAD;

	/* The channel mapping, as it is. */
	if (family != 0U) {
		memcpy(head + length, data + 11, 2U + channels);
		length += 2U + channels;
	}

	/* Kept as the track's private data. */
	error = mf_keep_private(info, head, length);
	if (error != 0)
		return error;

	/* Succeeded: the header is kept. */
	return 0;
}

/*
 * Reads an esds box: the object type in the decoder configuration (which
 * tells AAC, MP3 and MPEG-4 video apart) and the decoder-specific
 * information, kept as the private data.
 */
static int
read_esds(
	const struct mf_box *esds,
	struct media_track *info)
{
	const unsigned char *data;
	size_t size;
	size_t offset;
	size_t length;
	unsigned tag;
	unsigned flags;
	unsigned object;
	int error;

	/* After the version and flags, the ES descriptor. */
	if (esds->size < 4U)
		return 0;

	/* The descriptors after the version and flags. */
	data = esds->payload + 4;
	size = esds->size - 4U;
	offset = 0;
	error = descriptor_next(data, size, &offset, &tag, &length);
	if (error != 0 || tag != MF_TAG_ES || length < 3U)
		return 0;

	/* Its fixed part (ES_ID and flags) and the optional fields the flags announce. */
	flags = data[offset + 2];
	offset += 3U;
	if ((flags & 0x80U) != 0U)
		offset += 2U;

	/* A URL, its length first. */
	if ((flags & 0x40U) != 0U && offset < size)
		offset += 1U + data[offset];

	/* An OCR stream's ID. */
	if ((flags & 0x20U) != 0U)
		offset += 2U;

	/* The decoder configuration descriptor must start inside the box. */
	if (offset > size)
		return 0;

	/* The decoder configuration descriptor. */
	error = descriptor_next(data, size, &offset, &tag, &length);
	if (error != 0 || tag != MF_TAG_CONFIG || length < 13U)
		return 0;

	/* The object type: AAC, MP3 or MPEG-4 video. */
	object = data[offset];
	if (object == 0x40U || object == 0x66U || object == 0x67U || object == 0x68U)
		info->codec = MEDIA_CODEC_AAC;
	else if (object == 0x69U || object == 0x6bU)
		info->codec = MEDIA_CODEC_MP3;
	else if (object == 0x20U)
		info->codec = MEDIA_CODEC_MPEG4;

	/* The decoder-specific information after the configuration's 13 bytes. */
	offset += 13U;
	error = descriptor_next(data, size, &offset, &tag, &length);
	if (error != 0 || tag != MF_TAG_SPECIFIC)
		return 0;

	/* Kept as the track's private data. */
	error = mf_keep_private(info, data + offset, length);
	if (error != 0)
		return error;

	/* Succeeded: the configuration is kept. */
	return 0;
}

/*
 * Reads a descriptor's tag and length (up to four 7-bit groups) at
 * *offset, and moves *offset to its contents.  Returns 0, or EINVAL when
 * it does not fit.
 */
static int
descriptor_next(
	const unsigned char *data,
	size_t size,
	size_t *offset,
	unsigned *tag,
	size_t *length)
{
	unsigned i;
	unsigned byte;

	/* The tag. */
	if (*offset >= size)
		return EINVAL;

	/* The tag, and the length follows it. */
	*tag = data[*offset];
	(*offset)++;

	/* The length, seven bits a byte while the top bit is set. */
	*length = 0;
	for (i = 0; i < 4U; i++) {
		/* One more byte of the length. */
		if (*offset >= size)
			return EINVAL;

		/* The byte, and the length grows by its seven bits. */
		byte = data[*offset];
		(*offset)++;
		*length = (*length << 7) | (byte & 0x7fU);
		if ((byte & 0x80U) == 0U)
			break;
	}

	/* Refuses contents past the end. */
	if (*length > size - *offset)
		return EINVAL;

	/* Succeeded: *offset is at the contents. */
	return 0;
}

/*
 * Tells the codec from a sample entry's type (an esds can refine it).
 */
static void
codec_of(
	struct media_track *info,
	const char *type)
{
	size_t i;
	int compared;

	/* The sample entry types of each codec. */
	for (i = 0; i < sizeof(entry_codecs) / sizeof(entry_codecs[0]); i++) {
		/* The type's codec. */
		compared = memcmp(type, entry_codecs[i].type, 4);
		if (compared == 0) {
			info->codec = entry_codecs[i].codec;
			return;
		}
	}
}

/*
 * Says whether a child box of a visual sample entry is a codec's
 * configuration kept whole (avcC, hvcC, av1C, vpcC).
 */
static int
is_configuration(
	const char *type)
{
	static const char *const boxes[] = { "avcC", "hvcC", "av1C", "vpcC" };
	size_t i;
	int compared;

	/* Each configuration box's type. */
	for (i = 0; i < sizeof(boxes) / sizeof(boxes[0]); i++) {
		/* The type is one of them. */
		compared = memcmp(type, boxes[i], 4);
		if (compared == 0)
			return 1;
	}

	/* Another box. */
	return 0;
}
