/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push parser of fragmented MP4 (fragments.h).
 *
 * The stream is a sequence of top-level boxes.  Each is read by a small
 * state machine over the bytes as they come: a header, then either a box
 * that is passed over (skip), a box that is kept whole until its last byte
 * comes (moov and moof), or the payload of an mdat, whose frames are handed
 * out as soon as their own bytes are in.  Bytes that are already whole in
 * the caller's buffer are read in place; only the part of a moov, a moof or
 * a frame that has not come yet is copied.
 */

#include "fragments.h"
#include "mp4-box.h"
#include "mediafile-private.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most frames one moof may describe; a moof that names more is refused (EFBIG). */
#define FRAGMENTS_FRAMES_MAX		(256U * 1024U)

/* The frames' table first makes room for this many. */
#define FRAGMENTS_FRAMES_FIRST		256U

/* The kept bytes' buffer first makes room for this many. */
#define FRAGMENTS_BUFFER_FIRST		(64U * 1024U)

/*
 * The latest decode time a sample may have, in seconds (about 272 years):
 * its time in microseconds, and the sums made of it, then fit in 64 bits
 * whatever the track's timescale.
 */
#define FRAGMENTS_SECONDS_MAX		((int64_t)1 << 33)

/* A decode time kept below this, so that adding a duration or a composition offset never overflows. */
#define FRAGMENTS_TIME_MAX		((int64_t)1 << 62)

/* What the state machine is waiting for next. */
#define FRAGMENTS_HEADER	0U	/* the header of the next top-level box */
#define FRAGMENTS_SKIP		1U	/* the rest of a box that is passed over */
#define FRAGMENTS_KEEP		2U	/* the rest of a moov or moof that is kept whole */
#define FRAGMENTS_MDAT		3U	/* the payload of an mdat, whose frames are handed out */

/* Which box a kept box is. */
#define FRAGMENTS_KEEP_MOOV	0U
#define FRAGMENTS_KEEP_MOOF	1U

/*
 * One frame a moof describes, waiting for its bytes: where in the stream its
 * bytes start (an absolute position, counted from the first byte appended
 * since the parser was made or reset), how many they are, its track, its
 * times and whether a decoder can start at it.  The table of them lives from
 * the moof's end to the end of the mdat after it.
 */
struct fragments_frame {
	uint64_t position;
	uint32_t size;
	unsigned track;
	int keyframe;
	int64_t dts_us;
	int64_t pts_us;
	int64_t duration_us;
};

/*
 * What the latest initialization segment's moov says for each track and the
 * parser keeps for it between segments: the defaults of its trex (the
 * fragments' duration, size and flags when neither the fragment nor the run
 * says), and the decode time after its last sample (where a track fragment
 * without a tfdt goes on).
 */
struct fragments_defaults {
	uint32_t duration;
	uint32_t size;
	uint32_t flags;
	int64_t next_time;
};

/*
 * What one track fragment says while its runs are read: the track's slot,
 * where its data starts and where it has got to (positions counted from the
 * start of the moof, signed so that a damaged offset is seen), the decode
 * time of the next sample, the defaults of its tfhd (or the track's trex),
 * and where the moof starts in the stream.
 */
struct fragments_fragment {
	unsigned slot;
	int64_t base;
	int64_t cursor;
	int64_t time;
	uint32_t duration;
	uint32_t size;
	uint32_t flags;
	uint64_t moof_start;
};

/*
 * One parser, which serves one byte stream: the state machine's place, the
 * bytes kept of a box or a frame, the latest initialization segment and the
 * media segment being read.
 *
 * buffer holds the payload of a moov or a moof until it is whole, or the
 * bytes of the frame whose rest has not come (never both: a frame is only
 * read inside an mdat, after the moof was read).  failed is set by any error
 * and cleared by a reset.
 */
struct media_fragments {
	unsigned mode;
	int failed;
	uint64_t position;

	unsigned char head[16];
	size_t head_length;

	uint64_t skip;

	unsigned keep;
	size_t keep_size;
	uint64_t keep_start;
	unsigned char *buffer;
	size_t buffer_size;
	size_t buffer_length;

	int has_init;
	uint64_t generation;
	struct media_fragments_track tracks[MEDIA_FRAGMENTS_TRACK_MAX];
	struct fragments_defaults defaults[MEDIA_FRAGMENTS_TRACK_MAX];
	unsigned track_count;
	int64_t duration_us;
	unsigned char *moov;
	size_t moov_size;

	int in_segment;
	struct fragments_frame *frames;
	size_t frame_count;
	size_t frame_capacity;
	size_t frame_next;
	uint64_t mdat_end;
};

static int fragments_run(struct media_fragments *parser, const unsigned char *bytes, size_t length, const struct media_fragments_callbacks *callbacks);
static int fragments_header(struct media_fragments *parser, const unsigned char **cursor, size_t *left, const struct media_fragments_callbacks *callbacks);
static int fragments_dispatch(struct media_fragments *parser, const char *type, uint64_t header_size, uint64_t box_size, const struct media_fragments_callbacks *callbacks);
static int fragments_skip(struct media_fragments *parser, const unsigned char **cursor, size_t *left);
static int fragments_keep(struct media_fragments *parser, const unsigned char **cursor, size_t *left, const struct media_fragments_callbacks *callbacks);
static int fragments_kept(struct media_fragments *parser, const unsigned char *payload, size_t size, const struct media_fragments_callbacks *callbacks);
static int fragments_reserve(struct media_fragments *parser, size_t size);
static int fragments_init(struct media_fragments *parser, const unsigned char *payload, size_t size, const struct media_fragments_callbacks *callbacks);
static int fragments_movie_length(const struct mf_box *moov, int64_t *duration_us, uint32_t *movie_timescale);
static int fragments_track(const struct mf_box *trak, uint32_t movie_timescale, struct media_fragments_track *track);
static int fragments_no_samples(const struct mf_box *stbl);
static void fragments_free_tracks(struct media_fragments_track *tracks, unsigned count);
static int fragments_moof(struct media_fragments *parser, const unsigned char *payload, size_t size, uint64_t moof_start);
static int fragments_traf(struct media_fragments *parser, const struct mf_box *traf, uint64_t moof_start, int64_t *implicit);
static int fragments_trun(struct media_fragments *parser, struct fragments_fragment *fragment, const struct mf_box *trun);
static int fragments_add_frame(struct media_fragments *parser, const struct fragments_fragment *fragment, const struct mf_trun_sample *sample);
static int fragments_open_mdat(struct media_fragments *parser, uint64_t payload_size);
static int fragments_mdat(struct media_fragments *parser, const unsigned char **cursor, size_t *left, const struct media_fragments_callbacks *callbacks);
static int fragments_deliver(struct media_fragments *parser, const struct fragments_frame *frame, const unsigned char *data, const struct media_fragments_callbacks *callbacks);
static int fragments_slot(const struct media_fragments *parser, uint32_t id, unsigned *slot);
static void fragments_forget_segment(struct media_fragments *parser);

/*
 * A byte to point at for a frame or box that has no bytes (a pointer that
 * is valid to read nothing from).
 */
static const unsigned char fragments_nothing[1] = { 0 };

/*
 * Makes a parser that waits for an initialization segment.
 *
 * The parser starts at a box's header with nothing kept.
 */
int
media_fragments_create(
	struct media_fragments **parser)
{
	struct media_fragments *made;

	/* Refuses a place to put the parser that is not there. */
	if (parser == NULL)
		return EINVAL;

	/* The parser, empty. */
	*parser = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->mode = FRAGMENTS_HEADER;

	/* Succeeded: the caller owns the parser. */
	*parser = made;
	return 0;
}

/*
 * Appends bytes of the stream and parses the boxes they complete.
 *
 * Every error leaves the parser in the error state until it is reset.
 */
int
media_fragments_append(
	struct media_fragments *parser,
	const unsigned char *bytes,
	size_t length,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* Refuses a missing parser or callbacks (the caller's mistake, not the stream's). */
	if (parser == NULL || callbacks == NULL)
		return EINVAL;
	if (callbacks->init == NULL || callbacks->frame == NULL)
		return EINVAL;

	/* A parser that met an error refuses the rest until it is reset. */
	if (parser->failed)
		return EINVAL;

	/* Refuses bytes that are not there. */
	if (bytes == NULL && length != 0)
		return EINVAL;

	/* An empty append does nothing. */
	if (length == 0)
		return 0;

	/* The bytes, box by box. */
	error = fragments_run(parser, bytes, length, callbacks);
	if (error != 0) {
		/* The stream or a callback failed: the parser stays in the error state. */
		parser->failed = 1;
		return error;
	}

	/* Succeeded: every complete box is parsed. */
	return 0;
}

/*
 * Tells whether the parser is within a media segment.
 */
int
media_fragments_in_segment(
	const struct media_fragments *parser)
{
	/* No parser, no segment. */
	if (parser == NULL)
		return 0;

	/* A moof was parsed and its mdat is not finished. */
	if (parser->in_segment)
		return 1;

	/* Not within a segment. */
	return 0;
}

/*
 * Tells whether the parser has had an initialization segment.
 */
int
media_fragments_has_init(
	const struct media_fragments *parser)
{
	/* No parser, no initialization. */
	if (parser == NULL)
		return 0;

	/* An initialization segment came. */
	if (parser->has_init)
		return 1;

	/* None came. */
	return 0;
}

/*
 * Drops the bytes kept and the media segment parsed so far.
 *
 * The latest initialization segment (its tracks, defaults and generation)
 * stays; the parser waits for a box's header and is out of the error state.
 */
void
media_fragments_reset(
	struct media_fragments *parser)
{
	/* Nothing to reset. */
	if (parser == NULL)
		return;

	/* The place in the stream, the bytes kept and the segment read so far are dropped. */
	parser->mode = FRAGMENTS_HEADER;
	parser->failed = 0;
	parser->position = 0;
	parser->head_length = 0;
	parser->skip = 0;
	parser->buffer_length = 0;
	fragments_forget_segment(parser);
}

/*
 * Frees a parser and everything it keeps.
 */
void
media_fragments_destroy(
	struct media_fragments *parser)
{
	/* Nothing to free. */
	if (parser == NULL)
		return;

	/* The tracks' configuration, the kept bytes and the tables. */
	fragments_free_tracks(parser->tracks, parser->track_count);
	free(parser->buffer);
	free(parser->moov);
	free(parser->frames);
	free(parser);
}

/*
 * Reads the appended bytes: each step takes what the state machine wants
 * next, and the loop ends when the bytes are used up and the machine needs
 * more.
 */
static int
fragments_run(
	struct media_fragments *parser,
	const unsigned char *bytes,
	size_t length,
	const struct media_fragments_callbacks *callbacks)
{
	const unsigned char *cursor;
	size_t left;
	int error;

	/* The bytes not yet taken. */
	cursor = bytes;
	left = length;

	/* Each step until the bytes are used up. */
	for (;;) {
		/* An mdat's payload: its frames come as their bytes do, and it may finish without more bytes. */
		if (parser->mode == FRAGMENTS_MDAT) {
			error = fragments_mdat(parser, &cursor, &left, callbacks);
			if (error != 0)
				return error;

			/* Still inside the mdat: the machine needs more bytes. */
			if (parser->mode == FRAGMENTS_MDAT)
				break;
			continue;
		}

		/* Every other step needs a byte. */
		if (left == 0)
			break;

		/* The rest of a box that is passed over. */
		if (parser->mode == FRAGMENTS_SKIP) {
			error = fragments_skip(parser, &cursor, &left);
			if (error != 0)
				return error;
			continue;
		}

		/* The rest of a moov or a moof that is kept. */
		if (parser->mode == FRAGMENTS_KEEP) {
			error = fragments_keep(parser, &cursor, &left, callbacks);
			if (error != 0)
				return error;
			continue;
		}

		/* The header of the next box. */
		error = fragments_header(parser, &cursor, &left, callbacks);
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes are all taken. */
	return 0;
}

/*
 * Takes the bytes of a box header (8, or 16 with a 64-bit size) and, when it
 * is whole, decides what to do with the box.
 */
static int
fragments_header(
	struct media_fragments *parser,
	const unsigned char **cursor,
	size_t *left,
	const struct media_fragments_callbacks *callbacks)
{
	char type[4];
	uint64_t header_size;
	uint64_t box_size;
	size_t want;
	size_t take;
	uint32_t size32;
	int error;

	/* A header is 8 bytes, or 16 when its 32-bit size is 1. */
	want = 8U;
	if (parser->head_length >= 4U) {
		size32 = mf_be32(parser->head);
		if (size32 == 1U)
			want = 16U;
	}

	/* The bytes of the header that have not come. */
	take = want - parser->head_length;
	if (take > *left)
		take = *left;
	if (take != 0) {
		memcpy(parser->head + parser->head_length, *cursor, take);
		parser->head_length += take;
		parser->position += take;
		*cursor += take;
		*left -= take;
	}

	/* The rest of the header has not come. */
	if (parser->head_length < want)
		return 0;

	/* The first eight bytes say the size is 64-bit: the other eight are still to come. */
	size32 = mf_be32(parser->head);
	if (parser->head_length == 8U && size32 == 1U)
		return 0;

	/* The whole header. */
	error = mf_box_header(parser->head, parser->head_length, type, &header_size, &box_size);
	if (error != 0)
		return EINVAL;

	/* The box starts where its header started. */
	parser->head_length = 0;
	parser->keep_start = parser->position - header_size;

	/* What to do with a box of this type. */
	error = fragments_dispatch(parser, type, header_size, box_size, callbacks);
	if (error != 0)
		return error;

	/* Succeeded: the box is under way. */
	return 0;
}

/*
 * Decides what a box is for from its type and size: a moov or a moof is
 * kept until whole, an mdat's frames are handed out, anything else is passed
 * over.
 */
static int
fragments_dispatch(
	struct media_fragments *parser,
	const char *type,
	uint64_t header_size,
	uint64_t box_size,
	const struct media_fragments_callbacks *callbacks)
{
	uint64_t payload_size;
	int is_moov;
	int is_moof;
	int is_mdat;
	int compared;
	int error;

	/* A size of 0 ("to the end of the file") has no end in a byte stream. */
	if (box_size == 0U)
		return EINVAL;
	payload_size = box_size - header_size;

	/* Which of the three the box is. */
	is_moov = 0;
	is_moof = 0;
	is_mdat = 0;
	compared = memcmp(type, "moov", 4);
	if (compared == 0)
		is_moov = 1;
	compared = memcmp(type, "moof", 4);
	if (compared == 0)
		is_moof = 1;
	compared = memcmp(type, "mdat", 4);
	if (compared == 0)
		is_mdat = 1;

	/* A moov or a moof inside a media segment that is not finished is out of place. */
	if ((is_moov || is_moof) && parser->in_segment)
		return EINVAL;

	/* A moof needs the tracks of an initialization segment. */
	if (is_moof && !parser->has_init)
		return EINVAL;

	/* A moov or a moof is kept whole, so it must be of a size the parser accepts. */
	if (is_moov || is_moof) {
		if (box_size > MEDIA_FRAGMENTS_BOX_MAX)
			return EFBIG;

		/* Waits for its payload. */
		parser->mode = FRAGMENTS_KEEP;
		parser->keep = is_moov ? FRAGMENTS_KEEP_MOOV : FRAGMENTS_KEEP_MOOF;
		parser->keep_size = (size_t)payload_size;
		parser->buffer_length = 0;

		/* A box without a payload is whole already. */
		if (payload_size == 0U) {
			error = fragments_kept(parser, fragments_nothing, 0, callbacks);
			if (error != 0)
				return error;
			parser->mode = FRAGMENTS_HEADER;
		}
		return 0;
	}

	/* An mdat's payload carries the frames the moof before it describes. */
	if (is_mdat) {
		/* An mdat without a moof before it. */
		if (!parser->in_segment)
			return EINVAL;

		/* Its frames are placed in it. */
		error = fragments_open_mdat(parser, payload_size);
		if (error != 0)
			return error;
		return 0;
	}

	/* Every other box is passed over, whatever its size (nothing of it is kept). */
	if (payload_size != 0U) {
		parser->mode = FRAGMENTS_SKIP;
		parser->skip = payload_size;
	}

	/* Succeeded: the box is passed over. */
	return 0;
}

/*
 * Passes over the bytes of a box that is not read.
 */
static int
fragments_skip(
	struct media_fragments *parser,
	const unsigned char **cursor,
	size_t *left)
{
	size_t take;

	/* As many bytes of the box as have come. */
	take = *left;
	if ((uint64_t)take > parser->skip)
		take = (size_t)parser->skip;
	parser->skip -= take;
	parser->position += take;
	*cursor += take;
	*left -= take;

	/* The box ends: the next header follows. */
	if (parser->skip == 0U)
		parser->mode = FRAGMENTS_HEADER;

	/* Succeeded: the bytes are passed over. */
	return 0;
}

/*
 * Takes the bytes of a moov or moof; when the last of them comes the box is
 * read.  A box that is whole in the appended bytes is read where it lies.
 */
static int
fragments_keep(
	struct media_fragments *parser,
	const unsigned char **cursor,
	size_t *left,
	const struct media_fragments_callbacks *callbacks)
{
	size_t take;
	int error;

	/* Nothing kept yet and the box all here: read it in place. */
	if (parser->buffer_length == 0 && *left >= parser->keep_size) {
		error = fragments_kept(parser, *cursor, parser->keep_size, callbacks);
		if (error != 0)
			return error;
		parser->position += parser->keep_size;
		*cursor += parser->keep_size;
		*left -= parser->keep_size;
		parser->mode = FRAGMENTS_HEADER;
		return 0;
	}

	/* The bytes of the box that have come, copied to the buffer (made larger by doubling). */
	take = parser->keep_size - parser->buffer_length;
	if (take > *left)
		take = *left;
	error = fragments_reserve(parser, parser->buffer_length + take);
	if (error != 0)
		return error;
	memcpy(parser->buffer + parser->buffer_length, *cursor, take);
	parser->buffer_length += take;
	parser->position += take;
	*cursor += take;
	*left -= take;

	/* The rest of the box has not come. */
	if (parser->buffer_length < parser->keep_size)
		return 0;

	/* The box is whole in the buffer. */
	error = fragments_kept(parser, parser->buffer, parser->keep_size, callbacks);
	parser->buffer_length = 0;
	if (error != 0)
		return error;
	parser->mode = FRAGMENTS_HEADER;

	/* Succeeded: the box is read. */
	return 0;
}

/*
 * Reads a moov or a moof that is whole.
 */
static int
fragments_kept(
	struct media_fragments *parser,
	const unsigned char *payload,
	size_t size,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* An initialization segment. */
	if (parser->keep == FRAGMENTS_KEEP_MOOV) {
		error = fragments_init(parser, payload, size, callbacks);
		if (error != 0)
			return error;
		return 0;
	}

	/* A movie fragment. */
	error = fragments_moof(parser, payload, size, parser->keep_start);
	if (error != 0)
		return error;

	/* Succeeded: the fragment's frames are in the table. */
	return 0;
}

/*
 * Makes the buffer able to hold size bytes: its room is doubled (from 64 KiB)
 * until it is enough, so that bytes appended in small pieces are not copied
 * again and again, and never made larger than MEDIA_FRAGMENTS_BOX_MAX.
 */
static int
fragments_reserve(
	struct media_fragments *parser,
	size_t size)
{
	unsigned char *larger;
	size_t room;

	/* The room is already enough. */
	if (size <= parser->buffer_size)
		return 0;

	/* The next size by doubling, but no more than the largest box. */
	room = parser->buffer_size;
	if (room < FRAGMENTS_BUFFER_FIRST)
		room = FRAGMENTS_BUFFER_FIRST;
	while (room < size)
		room *= 2U;
	if (room > MEDIA_FRAGMENTS_BOX_MAX)
		room = MEDIA_FRAGMENTS_BOX_MAX;
	if (room < size)
		return EFBIG;

	/* The larger buffer, with what was kept. */
	larger = realloc(parser->buffer, room);
	if (larger == NULL)
		return ENOMEM;
	parser->buffer = larger;
	parser->buffer_size = room;

	/* Succeeded: the buffer holds size bytes. */
	return 0;
}

/*
 * Reads an initialization segment's moov: its tracks (the media header, the
 * sample description, the track ID), its trex defaults and its length.  One
 * the same as the latest, byte for byte, changes nothing but is called back
 * again.  A different one replaces the tracks and makes a new generation.
 */
static int
fragments_init(
	struct media_fragments *parser,
	const unsigned char *payload,
	size_t size,
	const struct media_fragments_callbacks *callbacks)
{
	struct media_fragments_track tracks[MEDIA_FRAGMENTS_TRACK_MAX];
	struct fragments_defaults defaults[MEDIA_FRAGMENTS_TRACK_MAX];
	struct media_fragments_init init;
	struct mf_box moov;
	struct mf_box trak;
	struct mf_box mvex;
	struct mf_box trex;
	unsigned char *copy;
	int64_t duration_us;
	int same;
	uint32_t id;
	uint32_t trex_duration;
	uint32_t trex_size;
	uint32_t trex_flags;
	uint32_t movie_timescale;
	unsigned count;
	unsigned i;
	unsigned slot;
	size_t offset;
	int compared;
	int error;

	/* Whether the moov is the same, byte for byte, as the latest. */
	same = 0;
	if (parser->has_init && parser->moov_size == size) {
		compared = memcmp(parser->moov, payload, size);
		if (compared == 0)
			same = 1;
	}

	/* The same moov as the latest: the tracks stay and the generation is the same. */
	if (same) {
		init.tracks = parser->tracks;
		init.count = parser->track_count;
		init.duration_us = parser->duration_us;
		init.generation = parser->generation;
		error = callbacks->init(callbacks->context, &init);
		if (error != 0)
			return error;
		return 0;
	}

	/* The moov as a box, to look into. */
	moov.payload = payload;
	moov.size = size;

	/* The tracks the moov has: no more than the parser serves. */
	count = 0;
	offset = 0;
	for (;;) {
		/* The next box of the moov; a damaged one is the stream's fault. */
		error = mf_box_next(payload, size, &offset, &trak);
		if (error == ENODATA)
			break;
		if (error != 0)
			return EINVAL;

		/* Only the tracks are counted. */
		compared = memcmp(trak.type, "trak", 4);
		if (compared != 0)
			continue;
		count++;
		if (count > MEDIA_FRAGMENTS_TRACK_MAX)
			return ENOTSUP;
	}

	/* The movie extends box says the samples are in fragments; a moov without one is a whole file. */
	error = mf_box_find(payload, size, "mvex", &mvex);
	if (error != 0)
		return EINVAL;

	/* A moov without a track has nothing to play. */
	if (count == 0)
		return ENOTSUP;

	/* The movie's length, from its extends header or its movie header. */
	error = fragments_movie_length(&moov, &duration_us, &movie_timescale);
	if (error != 0)
		return error;

	/* Each track, read into a scratch table so that a refusal leaves the latest segment alone. */
	memset(tracks, 0, sizeof(tracks));
	memset(defaults, 0, sizeof(defaults));
	count = 0;
	offset = 0;
	for (;;) {
		/* The next box of the moov. */
		error = mf_box_next(payload, size, &offset, &trak);
		if (error == ENODATA)
			break;
		if (error != 0) {
			fragments_free_tracks(tracks, count);
			return EINVAL;
		}

		/* Only the tracks. */
		compared = memcmp(trak.type, "trak", 4);
		if (compared != 0)
			continue;

		/* The track's media and sample description. */
		count++;
		error = fragments_track(&trak, movie_timescale, &tracks[count - 1U]);
		if (error != 0) {
			fragments_free_tracks(tracks, count);
			return error;
		}
	}

	/* The track extends boxes give each track's defaults. */
	offset = 0;
	for (;;) {
		/* The next box of the extends box; the end or a damaged one ends the defaults. */
		error = mf_box_next(mvex.payload, mvex.size, &offset, &trex);
		if (error != 0)
			break;

		/* Only a whole track extends box counts. */
		compared = memcmp(trex.type, "trex", 4);
		if (compared != 0)
			continue;
		error = mf_mp4_trex(&trex, &id, &trex_duration, &trex_size, &trex_flags);
		if (error != 0)
			continue;

		/* The track it is for, if the moov has it. */
		for (i = 0; i < count; i++) {
			if (tracks[i].id == id && id != 0U) {
				defaults[i].duration = trex_duration;
				defaults[i].size = trex_size;
				defaults[i].flags = trex_flags;
				break;
			}
		}
	}

	/* A copy of the moov to compare the next one with. */
	copy = malloc(size == 0 ? 1U : size);
	if (copy == NULL) {
		fragments_free_tracks(tracks, count);
		return ENOMEM;
	}
	memcpy(copy, payload, size);

	/* The new segment replaces the latest: its tracks, defaults, copy and generation. */
	fragments_free_tracks(parser->tracks, parser->track_count);
	free(parser->moov);
	memset(parser->tracks, 0, sizeof(parser->tracks));
	for (slot = 0; slot < count; slot++)
		parser->tracks[slot] = tracks[slot];
	memcpy(parser->defaults, defaults, sizeof(defaults));
	parser->track_count = count;
	parser->duration_us = duration_us;
	parser->moov = copy;
	parser->moov_size = size;
	parser->has_init = 1;
	parser->generation++;

	/* The caller learns of the tracks. */
	init.tracks = parser->tracks;
	init.count = parser->track_count;
	init.duration_us = parser->duration_us;
	init.generation = parser->generation;
	error = callbacks->init(callbacks->context, &init);
	if (error != 0)
		return error;

	/* Succeeded: the initialization segment is read. */
	return 0;
}

/*
 * Reads the movie's length: the extends header's fragment_duration (mehd)
 * when it says one, else the movie header's duration (mvhd), in
 * microseconds; 0 when neither says.  A moov without a movie header is
 * damaged (EINVAL).  The movie header's timescale (the unit of an edit
 * list's segment lengths) is written too.
 */
static int
fragments_movie_length(
	const struct mf_box *moov,
	int64_t *duration_us,
	uint32_t *movie_timescale)
{
	struct mf_box mvhd;
	struct mf_box mvex;
	struct mf_box mehd;
	uint64_t duration;
	uint64_t fragment_duration;
	uint32_t timescale;
	int error;

	/* The movie header: version 1 has 64-bit times, version 0 32-bit ones. */
	error = mf_box_find(moov->payload, moov->size, "mvhd", &mvhd);
	if (error != 0)
		return EINVAL;
	if (mvhd.size >= 32U && mvhd.payload[0] == 1U) {
		timescale = mf_be32(mvhd.payload + 20);
		duration = mf_be64(mvhd.payload + 24);
	} else if (mvhd.size >= 20U) {
		timescale = mf_be32(mvhd.payload + 12);
		duration = mf_be32(mvhd.payload + 16);
	} else {
		return EINVAL;
	}

	/* The extends header, when it is there, says the length of the whole fragmented movie. */
	error = mf_box_find(moov->payload, moov->size, "mvex", &mvex);
	if (error == 0)
		error = mf_box_find(mvex.payload, mvex.size, "mehd", &mehd);
	if (error == 0) {
		/* Version 1 has a 64-bit duration at byte 4; version 0 a 32-bit one. */
		fragment_duration = 0;
		if (mehd.size >= 12U && mehd.payload[0] == 1U)
			fragment_duration = mf_be64(mehd.payload + 4);
		else if (mehd.size >= 8U && mehd.payload[0] == 0U)
			fragment_duration = mf_be32(mehd.payload + 4);

		/* A length of 0 says nothing. */
		if (fragment_duration != 0U)
			duration = fragment_duration;
	}

	/* The movie's timescale, which the tracks' edit lists are in. */
	*movie_timescale = timescale;

	/* The length in microseconds (an unknown length is all ones, a length of 0 is unknown). */
	*duration_us = 0;
	if (duration != 0U && duration != UINT64_MAX && duration != UINT32_MAX && duration <= (uint64_t)INT64_MAX)
		*duration_us = mf_scale_us((int64_t)duration, timescale);

	/* Succeeded: the length is known or 0. */
	return 0;
}

/*
 * Reads one trak of an initialization segment into a track: the media
 * header (timescale, length, kind), the sample description, and the track
 * ID, and the edit list's shift.  A track that is neither picture nor sound,
 * one with samples in its sample table, or an encrypted one is refused.
 */
static int
fragments_track(
	const struct mf_box *trak,
	uint32_t movie_timescale,
	struct media_fragments_track *track)
{
	struct mf_box mdia;
	struct mf_box minf;
	struct mf_box stbl;
	int64_t shift;
	int64_t end_us;
	int found;
	int compared;
	int error;

	/* The media box and its header. */
	error = mf_box_find(trak->payload, trak->size, "mdia", &mdia);
	if (error != 0)
		return EINVAL;
	error = mf_mp4_media_header(&mdia, &track->timescale, &track->info);
	if (error != 0)
		return EINVAL;

	/* Only pictures and sound are served. */
	if (track->info.kind != MEDIA_TRACK_VIDEO && track->info.kind != MEDIA_TRACK_AUDIO)
		return EINVAL;

	/* The sample table. */
	error = mf_box_find(mdia.payload, mdia.size, "minf", &minf);
	if (error == 0)
		error = mf_box_find(minf.payload, minf.size, "stbl", &stbl);
	if (error != 0)
		return EINVAL;

	/* A table with samples is a whole file's, not an initialization segment's. */
	error = fragments_no_samples(&stbl);
	if (error != 0)
		return error;

	/* The codec and its configuration. */
	error = mf_mp4_sample_entry(&stbl, &track->info);
	if (error != 0)
		return error;

	/* An encrypted entry ("encv" for a picture, "enca" for sound) is not played. */
	compared = memcmp(track->info.codec_name, "encv", 5);
	if (compared == 0)
		return ENOTSUP;
	compared = memcmp(track->info.codec_name, "enca", 5);
	if (compared == 0)
		return ENOTSUP;

	/* The track ID the fragments name the track by (a track without one is named by none). */
	mf_mp4_track_id(trak, &track->id);

	/* How a picture is turned to be shown. */
	if (track->info.kind == MEDIA_TRACK_VIDEO)
		track->info.turn = mf_mp4_track_turn(trak);

	/* The edit list's shift in microseconds (0 without a list); the caller subtracts it from the frames' times. */
	track->shift_us = 0;
	found = mf_mp4_edit_shift(trak, movie_timescale, track->timescale, &shift, &end_us);
	if (found != 0)
		track->shift_us = mf_scale_us(shift, track->timescale);

	/* Succeeded: the track is read. */
	return 0;
}

/*
 * Checks that the tables of a sample table (stts, stsc, stco, co64) have no
 * entries, as in an initialization segment.  Returns 0 or EINVAL.
 */
static int
fragments_no_samples(
	const struct mf_box *stbl)
{
	static const char *const tables[] = { "stts", "stsc", "stco", "co64" };
	struct mf_box table;
	uint32_t entries;
	size_t i;
	int error;

	/* Each table in turn. */
	for (i = 0; i < sizeof(tables) / sizeof(tables[0]); i++) {
		/* The table; none is fine, a damaged sample table is not. */
		error = mf_box_find(stbl->payload, stbl->size, tables[i], &table);
		if (error == ENODATA)
			continue;
		if (error != 0)
			return EINVAL;

		/* Its entry count follows the version and flags. */
		if (table.size < 8U)
			continue;
		entries = mf_be32(table.payload + 4);
		if (entries != 0U)
			return EINVAL;
	}

	/* Succeeded: the tables are empty. */
	return 0;
}

/*
 * Frees the codec configuration each of count tracks holds.
 */
static void
fragments_free_tracks(
	struct media_fragments_track *tracks,
	unsigned count)
{
	unsigned i;

	/* Each track's configuration. */
	for (i = 0; i < count; i++)
		free((void *)tracks[i].info.private_data);
}

/*
 * Reads a movie fragment: builds the table of the frames its track
 * fragments describe, with their places in the stream and their times.
 * The frames' bytes come with the mdat after it.
 */
static int
fragments_moof(
	struct media_fragments *parser,
	const unsigned char *payload,
	size_t size,
	uint64_t moof_start)
{
	struct mf_box child;
	int64_t implicit;
	size_t offset;
	int compared;
	int error;

	/* The table starts empty; the first track fragment's data starts at the moof. */
	parser->frame_count = 0;
	parser->frame_next = 0;
	implicit = 0;

	/* Each child of the moof. */
	offset = 0;
	for (;;) {
		/* The next child; the end ends the fragment. */
		error = mf_box_next(payload, size, &offset, &child);
		if (error == ENODATA)
			break;
		if (error != 0)
			return EINVAL;

		/* Only the track fragments. */
		compared = memcmp(child.type, "traf", 4);
		if (compared != 0)
			continue;

		/* The track fragment's frames. */
		error = fragments_traf(parser, &child, moof_start, &implicit);
		if (error != 0)
			return error;
	}

	/* The media segment is under way until its mdat is done. */
	parser->in_segment = 1;

	/* Succeeded: the frames are in the table. */
	return 0;
}

/*
 * Reads one track fragment: its header (the track and the defaults), its
 * decode time (its tfdt, else where the track's last fragment ended) and each
 * of its runs.  *implicit is where its data starts when the header does not
 * say, and becomes where its data ends.
 */
static int
fragments_traf(
	struct media_fragments *parser,
	const struct mf_box *traf,
	uint64_t moof_start,
	int64_t *implicit)
{
	struct fragments_fragment fragment;
	struct mf_tfhd tfhd;
	struct mf_box box;
	uint64_t time;
	size_t offset;
	int compared;
	int error;

	/* The header, which names the track; a fragment without one is damaged. */
	error = mf_box_find(traf->payload, traf->size, "tfhd", &box);
	if (error != 0)
		return EINVAL;
	error = mf_mp4_tfhd(&box, &tfhd);
	if (error != 0)
		return EINVAL;

	/* A base data offset names a position in a file, which a stream's boxes do not. */
	if ((tfhd.flags & MF_TFHD_BASE_OFFSET) != 0U)
		return EINVAL;

	/* The track must be one of the latest initialization segment's. */
	memset(&fragment, 0, sizeof(fragment));
	error = fragments_slot(parser, tfhd.track_id, &fragment.slot);
	if (error != 0)
		return EINVAL;

	/* The defaults: the track's trex, replaced by what the header says. */
	fragment.duration = parser->defaults[fragment.slot].duration;
	fragment.size = parser->defaults[fragment.slot].size;
	fragment.flags = parser->defaults[fragment.slot].flags;
	if ((tfhd.flags & MF_TFHD_DURATION) != 0U)
		fragment.duration = tfhd.duration;
	if ((tfhd.flags & MF_TFHD_SIZE) != 0U)
		fragment.size = tfhd.size;
	if ((tfhd.flags & MF_TFHD_FLAGS) != 0U)
		fragment.flags = tfhd.sample_flags;

	/* Where the data starts: the moof when the header says so, else after the fragment before. */
	fragment.moof_start = moof_start;
	fragment.base = *implicit;
	if ((tfhd.flags & MF_TFHD_BASE_IS_MOOF) != 0U)
		fragment.base = 0;
	fragment.cursor = fragment.base;

	/* The decode time of its first sample: its tfdt's, else after the track's last sample. */
	fragment.time = parser->defaults[fragment.slot].next_time;
	error = mf_box_find(traf->payload, traf->size, "tfdt", &box);
	if (error == 0) {
		error = mf_mp4_tfdt(&box, &time);
		if (error != 0)
			return EINVAL;
		if (time > (uint64_t)FRAGMENTS_TIME_MAX)
			return EINVAL;
		fragment.time = (int64_t)time;
	}

	/* Each run of the fragment. */
	offset = 0;
	for (;;) {
		/* The next child; the end ends the fragment. */
		error = mf_box_next(traf->payload, traf->size, &offset, &box);
		if (error == ENODATA)
			break;
		if (error != 0)
			return EINVAL;

		/* Only the runs. */
		compared = memcmp(box.type, "trun", 4);
		if (compared != 0)
			continue;

		/* The run's frames. */
		error = fragments_trun(parser, &fragment, &box);
		if (error != 0)
			return error;
	}

	/* The next track fragment's data follows this one's, and the track goes on from its time. */
	*implicit = fragment.cursor;
	parser->defaults[fragment.slot].next_time = fragment.time;

	/* Succeeded: the track fragment's frames are in the table. */
	return 0;
}

/*
 * Reads one run: adds each of its samples to the table of frames, its bytes
 * following the sample before, from the run's data offset (counted from the
 * fragment's base) when it has one.
 */
static int
fragments_trun(
	struct media_fragments *parser,
	struct fragments_fragment *fragment,
	const struct mf_box *trun_box)
{
	struct mf_trun run;
	struct mf_trun_sample sample;
	uint32_t index;
	int error;

	/* The run's own fields and the place of its samples' records. */
	error = mf_mp4_trun(trun_box, &run);
	if (error != 0)
		return EINVAL;

	/* The data offset, signed, from the fragment's base; one before the moof is damaged. */
	if ((run.flags & MF_TRUN_DATA_OFFSET) != 0U) {
		fragment->cursor = fragment->base + (int64_t)run.data_offset;
		if (fragment->cursor < 0)
			return EINVAL;
	}

	/* Each sample. */
	for (index = 0; index < run.count; index++) {
		/* Its duration, size, flags and composition offset, the defaults filled in. */
		mf_mp4_trun_sample(&run, index, fragment->duration, fragment->size, fragment->flags, &sample);

		/* It joins the table of frames. */
		error = fragments_add_frame(parser, fragment, &sample);
		if (error != 0)
			return error;

		/* The next sample follows its bytes and its duration. */
		fragment->cursor += (int64_t)sample.size;
		fragment->time += (int64_t)sample.duration;
	}

	/* Succeeded: the run's samples are in the table. */
	return 0;
}

/*
 * Adds one sample to the table of frames, with its place in the stream and
 * its times in microseconds.
 */
static int
fragments_add_frame(
	struct media_fragments *parser,
	const struct fragments_fragment *fragment,
	const struct mf_trun_sample *sample)
{
	struct fragments_frame *frame;
	struct fragments_frame *larger;
	uint32_t timescale;
	size_t capacity;

	/* A moof that names more frames than the parser keeps is refused. */
	if (parser->frame_count >= FRAGMENTS_FRAMES_MAX)
		return EFBIG;

	/* A frame larger than the parser keeps while its bytes come is refused. */
	if (sample->size > MEDIA_FRAGMENTS_BOX_MAX)
		return EFBIG;

	/* A time too late to be real (a damaged tfdt or durations). */
	timescale = parser->tracks[fragment->slot].timescale;
	if (fragment->time / (int64_t)timescale > FRAGMENTS_SECONDS_MAX)
		return EINVAL;
	if (fragment->time > FRAGMENTS_TIME_MAX)
		return EINVAL;

	/* Room for one more, by doubling. */
	if (parser->frame_count == parser->frame_capacity) {
		capacity = parser->frame_capacity * 2U;
		if (capacity < FRAGMENTS_FRAMES_FIRST)
			capacity = FRAGMENTS_FRAMES_FIRST;
		larger = realloc(parser->frames, capacity * sizeof(*larger));
		if (larger == NULL)
			return ENOMEM;
		parser->frames = larger;
		parser->frame_capacity = capacity;
	}

	/* The frame: its place in the stream, its track and its times. */
	frame = &parser->frames[parser->frame_count];
	frame->position = fragment->moof_start + (uint64_t)fragment->cursor;
	frame->size = sample->size;
	frame->track = fragment->slot;
	frame->keyframe = 1;
	if ((sample->flags & MF_SAMPLE_NON_SYNC) != 0U)
		frame->keyframe = 0;
	frame->dts_us = mf_scale_us(fragment->time, timescale);
	frame->pts_us = mf_scale_us(fragment->time + (int64_t)sample->composition, timescale);
	frame->duration_us = mf_scale_us((int64_t)sample->duration, timescale);
	parser->frame_count++;

	/* Succeeded: the table holds the frame. */
	return 0;
}

/*
 * Finds the slot of the track an ID names among the latest initialization
 * segment's.  Returns 0 or ENOENT.
 */
static int
fragments_slot(
	const struct media_fragments *parser,
	uint32_t id,
	unsigned *slot)
{
	unsigned i;

	/* ID 0 names no track. */
	if (id == 0U)
		return ENOENT;

	/* Each track of the latest segment. */
	for (i = 0; i < parser->track_count; i++) {
		/* The track with the ID. */
		if (parser->tracks[i].id == id) {
			*slot = i;
			return 0;
		}
	}

	/* No track has it. */
	return ENOENT;
}

/*
 * Starts the payload of an mdat: checks that every frame the moof described
 * lies in it, in the order its bytes come (the frames after one another, none
 * before the payload or past its end), and then hands out the frames as their
 * bytes arrive.
 */
static int
fragments_open_mdat(
	struct media_fragments *parser,
	uint64_t payload_size)
{
	const struct fragments_frame *frame;
	uint64_t start;
	uint64_t end;
	uint64_t previous_end;
	size_t i;

	/* Where the payload starts and ends in the stream (a size past the stream's reach never ends). */
	start = parser->position;
	end = UINT64_MAX;
	if (payload_size <= UINT64_MAX - start)
		end = start + payload_size;

	/* Each frame, in the order of the table. */
	previous_end = start;
	for (i = 0; i < parser->frame_count; i++) {
		/* It starts at or after the previous one's end, which is at or after the payload's start. */
		frame = &parser->frames[i];
		if (frame->position < previous_end)
			return EINVAL;

		/* It ends within the payload. */
		if (frame->position > end || (uint64_t)frame->size > end - frame->position)
			return EINVAL;
		previous_end = frame->position + frame->size;
	}

	/* The frames' bytes are read as they come. */
	parser->mdat_end = end;
	parser->frame_next = 0;
	parser->buffer_length = 0;
	parser->mode = FRAGMENTS_MDAT;

	/* Succeeded: the mdat is open. */
	return 0;
}

/*
 * Reads the payload of an mdat: skips the bytes between frames, hands out a
 * frame when all its bytes have come (in place when they lie whole in the
 * appended bytes, else from the buffer where the part that came is kept), and
 * ends the media segment where the mdat ends.
 */
static int
fragments_mdat(
	struct media_fragments *parser,
	const unsigned char **cursor,
	size_t *left,
	const struct media_fragments_callbacks *callbacks)
{
	const struct fragments_frame *frame;
	size_t take;
	uint64_t gap;
	int error;

	/* Until the bytes are used up or the mdat is done. */
	for (;;) {
		/* The mdat has more frames. */
		if (parser->frame_next < parser->frame_count) {
			frame = &parser->frames[parser->frame_next];

			/* The bytes before the frame are passed over. */
			if (parser->position < frame->position) {
				if (*left == 0)
					return 0;
				gap = frame->position - parser->position;
				take = *left;
				if ((uint64_t)take > gap)
					take = (size_t)gap;
				parser->position += take;
				*cursor += take;
				*left -= take;
				continue;
			}

			/* A frame without bytes is handed out at its place. */
			if (frame->size == 0U) {
				error = fragments_deliver(parser, frame, fragments_nothing, callbacks);
				if (error != 0)
					return error;
				continue;
			}

			/* The frame's bytes have not come. */
			if (*left == 0)
				return 0;

			/* None kept and all here: the frame is handed out where it lies. */
			if (parser->buffer_length == 0 && *left >= frame->size) {
				error = fragments_deliver(parser, frame, *cursor, callbacks);
				if (error != 0)
					return error;
				parser->position += frame->size;
				*cursor += frame->size;
				*left -= frame->size;
				continue;
			}

			/* The part that has come is kept until the rest does. */
			take = frame->size - parser->buffer_length;
			if (take > *left)
				take = *left;
			error = fragments_reserve(parser, parser->buffer_length + take);
			if (error != 0)
				return error;
			memcpy(parser->buffer + parser->buffer_length, *cursor, take);
			parser->buffer_length += take;
			parser->position += take;
			*cursor += take;
			*left -= take;

			/* The frame's bytes are all in: it is handed out from the buffer. */
			if (parser->buffer_length == frame->size) {
				error = fragments_deliver(parser, frame, parser->buffer, callbacks);
				parser->buffer_length = 0;
				if (error != 0)
					return error;
			}
			continue;
		}

		/* No more frames: the rest of the mdat is passed over. */
		if (parser->position < parser->mdat_end) {
			if (*left == 0)
				return 0;
			gap = parser->mdat_end - parser->position;
			take = *left;
			if ((uint64_t)take > gap)
				take = (size_t)gap;
			parser->position += take;
			*cursor += take;
			*left -= take;
			continue;
		}

		/* The mdat is done: so is the media segment. */
		fragments_forget_segment(parser);
		parser->mode = FRAGMENTS_HEADER;

		/* Succeeded: the segment ended. */
		return 0;
	}
}

/*
 * Hands one frame to the caller and moves on to the next.
 */
static int
fragments_deliver(
	struct media_fragments *parser,
	const struct fragments_frame *frame,
	const unsigned char *data,
	const struct media_fragments_callbacks *callbacks)
{
	struct media_coded_frame coded;
	int error;

	/* The frame as the caller sees it. */
	coded.track = frame->track;
	coded.generation = parser->generation;
	coded.dts_us = frame->dts_us;
	coded.pts_us = frame->pts_us;
	coded.duration_us = frame->duration_us;
	coded.keyframe = frame->keyframe;
	coded.data = data;
	coded.size = frame->size;

	/* The next frame is the one after it, whatever the caller says. */
	parser->frame_next++;

	/* The caller takes the frame; an error ends the append. */
	error = callbacks->frame(callbacks->context, &coded);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the frame. */
	return 0;
}

/*
 * Forgets the media segment: the table of frames is emptied and the parser
 * is no longer within a segment.
 */
static void
fragments_forget_segment(
	struct media_fragments *parser)
{
	/* The frames, the place among them and the mdat's end. */
	parser->frame_count = 0;
	parser->frame_next = 0;
	parser->mdat_end = 0;
	parser->in_segment = 0;
}
