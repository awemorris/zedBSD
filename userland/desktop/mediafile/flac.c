/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The FLAC reader (RFC 9639): the metadata blocks, then the frames, one to a
 * packet, each timed by the number its header carries.  A frame does not say
 * how long it is, so it is cut where the next header starts: one whose CRC-8
 * matches, whose number follows the frame's samples, and before which the
 * frame's CRC-16 matches (the last frame runs to the end of the file).  A
 * sync pattern inside a frame is thus not taken for a frame, and a damaged
 * frame is passed over to the next good one.  A seek starts from the seek
 * table, narrows by halving the bytes and walks frames from there; FLAC
 * frames stand alone, so nothing before the target is needed.  ID3v2 tags at
 * the start are passed over by mediafile.c (file->begin).
 */

#include "mediafile-private.h"
#include "userland/desktop/libmedia/flac/flac-header.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the stream read at once. */
#define FLAC_CHUNK		(64U * 1024U)

/* The most metadata blocks before the frames, and the most seek points kept. */
#define FLAC_BLOCKS_MAX		4096U
#define FLAC_POINTS_MAX		4096U

/* The bytes of a metadata block's header and of one seek point (RFC 9639 8.1 and 8.5). */
#define FLAC_BLOCK_HEADER	4U
#define FLAC_POINT_SIZE		18U

/* The kinds of metadata block this reader reads or refuses (RFC 9639 8.1). */
#define FLAC_BLOCK_STREAMINFO	0U
#define FLAC_BLOCK_SEEKTABLE	3U
#define FLAC_BLOCK_INVALID	127U

/* The most times a seek halves the bytes. */
#define FLAC_BISECT_MAX		64U

/* The bytes that may be tried as frames without one being found, on top of four times the file's: a file built of false sync patterns cannot then keep the reader for ever. */
#define FLAC_WASTE_BASE		(16U * 1024U * 1024U)

/* The first sample a seek beyond any stream means (a stream's total has 36 bits). */
#define FLAC_SAMPLES_END	(1ULL << 36)

/* A place the seek table names: a frame's first sample and its offset from the first frame. */
struct flac_point {
	uint64_t sample;
	uint64_t offset;
};

/* The reader's state: the stream, where its frames are, the seek points and the bytes read ahead. */
struct flac_state {
	struct flac_stream stream;
	uint64_t first;
	uint64_t position;
	struct flac_point *points;
	size_t point_count;
	unsigned char *window;
	size_t window_room;
	uint64_t window_offset;
	size_t window_length;
};

static int flac_open(struct media_file *file);
static int flac_read(struct media_file *file, struct media_packet *packet);
static int flac_seek(struct media_file *file, int64_t time_us);
static void flac_close(struct media_file *file);
static int flac_metadata(struct media_file *file, struct flac_state *state);
static int flac_points(struct media_file *file, struct flac_state *state, uint64_t offset, uint32_t length);
static int flac_last(struct media_file *file, struct flac_state *state, uint64_t *samples);
static int flac_point_at(struct media_file *file, struct flac_state *state, const struct flac_point *point, uint64_t *offset, int *good);
static int flac_window(struct media_file *file, struct flac_state *state, uint64_t offset, size_t size, const unsigned char **bytes);
static size_t flac_frame_limit(const struct flac_state *state, unsigned samples);
static int flac_find(struct media_file *file, struct flac_state *state, uint64_t from, uint64_t limit, uint64_t *found, struct flac_header *header);
static int flac_frame_at(struct media_file *file, struct flac_state *state, uint64_t offset, const struct flac_header *header, size_t *size);
static int flac_next(struct media_file *file, struct flac_state *state, uint64_t from, uint64_t limit, uint64_t *found, struct flac_header *header, size_t *size);
static uint64_t flac_sample_at(int64_t time_us, uint32_t rate);

/* The reader as mediafile.c calls it. */
const struct mf_format mf_flac_format = {
	"flac",
	flac_open,
	flac_read,
	flac_seek,
	flac_close,
};

/*
 * Tells whether a file's first bytes are FLAC's "fLaC" marker.
 */
int
mf_flac_detect(
	const unsigned char *head,
	size_t length)
{
	int compared;

	/* The four bytes of the marker. */
	if (length < 4U)
		return 0;

	/* The marker is "fLaC". */
	compared = memcmp(head, "fLaC", 4);
	if (compared != 0)
		return 0;

	/* A FLAC stream. */
	return 1;
}

/*
 * Reads the metadata blocks and makes the one track, whose private data is
 * STREAMINFO.  When the stream does not say its length, a local file is read
 * from near its end for the last frame.  Returns 0, EINVAL for metadata no
 * stream has, ENOMEM or a read's error.
 */
static int
flac_open(
	struct media_file *file)
{
	struct flac_state *state;
	struct media_track *track;
	uint64_t total;
	int error;

	/* The state, kept in the file so that media_file_close frees it on any failure. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Kept from here, so that closing the file frees it. */
	file->state = state;

	/* STREAMINFO, the seek table and where the frames begin. */
	error = flac_metadata(file, state);
	if (error != 0)
		return error;

	/* The reading starts at the first frame. */
	state->position = state->first;

	/* The one track of sound. */
	track = &file->tracks[0];
	track->kind = MEDIA_TRACK_AUDIO;
	track->codec = MEDIA_CODEC_FLAC;
	mf_set_codec_name(track, "flac", 4U);
	track->sample_rate = state->stream.rate;
	track->channels = state->stream.channels;
	file->track_count = 1U;

	/* The length STREAMINFO gives, or else the end of the last frame of a local file. */
	total = state->stream.total;
	if (total == 0U && file->file != NULL) {
		error = flac_last(file, state, &total);
		if (error != 0)
			return error;
	}

	/* A source whose length is unknown keeps it at 0. */
	if (total != 0U) {
		track->duration_us = mf_scale_us((int64_t)total, state->stream.rate);
		track->end_us = track->duration_us;
		file->duration_us = track->duration_us;
	}

	/* Succeeded: the file is open. */
	return 0;
}

/*
 * Hands out the frame at the reading place, or the next good one after a
 * damaged stretch.  Returns 0, ENODATA at the end, ENOMEM or a read's error.
 */
static int
flac_read(
	struct media_file *file,
	struct media_packet *packet)
{
	struct flac_state *state;
	struct flac_header header;
	const unsigned char *bytes;
	uint64_t found;
	size_t size;
	int error;

	/* The next whole frame; bytes left over with none in them are damage too. */
	state = file->state;
	error = flac_next(file, state, state->position, file->size, &found, &header, &size);
	if (error == ENODATA && state->position < file->size) {
		file->tracks[0].dropped_count++;
		state->position = file->size;
	}

	/* A read's error or the end. */
	if (error != 0)
		return error;

	/* A stretch that was passed over counts as dropped. */
	if (found != state->position)
		file->tracks[0].dropped_count++;

	/* The reading is at the frame found. */
	state->position = found;

	/* Its bytes, copied into the packet buffer. */
	error = mf_packet_room(file, size);
	if (error != 0)
		return error;

	/* Reads the frame's bytes. */
	error = flac_window(file, state, found, size, &bytes);
	if (error != 0)
		return error;

	/* Copies them out of the window. */
	memcpy(file->buffer, bytes, size);

	/* The packet, timed by the number in the header. */
	packet->track = 0;
	packet->pts_us = mf_scale_us((int64_t)header.number, state->stream.rate);
	packet->dts_us = packet->pts_us;
	packet->keyframe = 1;
	packet->data = file->buffer;
	packet->size = size;

	/* Succeeded: one packet, and the reading moves past it. */
	state->position = found + size;
	return 0;
}

/*
 * Moves the reading place to the frame that holds time_us (the last one whose
 * time is not after it); past the end, to the end.  Returns 0, ENOMEM or a
 * read's error.
 */
static int
flac_seek(
	struct media_file *file,
	int64_t time_us)
{
	struct flac_state *state;
	struct flac_header header;
	uint64_t target;
	uint64_t low;
	uint64_t high;
	uint64_t middle;
	uint64_t offset;
	uint64_t found;
	size_t size;
	size_t index;
	unsigned round;
	int good;
	int error;

	/* The sample the time falls in; past the stream's length there is no frame. */
	state = file->state;
	target = flac_sample_at(time_us, state->stream.rate);
	if (state->stream.total != 0U && target >= state->stream.total) {
		state->position = file->size;
		return 0;
	}

	/* The first seek point past the target; the one before it starts the search. */
	index = 0U;
	while (index < state->point_count && state->points[index].sample <= target)
		index++;

	/* Without a seek point the whole file is searched. */
	low = state->first;
	high = file->size;
	if (index > 0U) {
		error = flac_point_at(file, state, &state->points[index - 1U], &offset, &good);
		if (error != 0)
			return error;

		/* A point that names a frame bounds the search from below. */
		if (good)
			low = offset;
	}

	/* The next point bounds the search from above. */
	if (index < state->point_count) {
		error = flac_point_at(file, state, &state->points[index], &offset, &good);
		if (error != 0)
			return error;

		/* A point that names a frame bounds the search from above. */
		if (good && offset > low)
			high = offset;
	}

	/* Halves the bytes: a frame found after the middle that is not past the target is nearer to it. */
	for (round = 0U; round < FLAC_BISECT_MAX; round++) {
		if (high <= low || high - low <= FLAC_CHUNK)
			break;

		/* Looks from the middle. */
		middle = low + (high - low) / 2U;
		error = flac_next(file, state, middle, high, &found, &header, &size);
		if (error != 0 && error != ENODATA)
			return error;

		/* A frame not past the target narrows from below, else from above. */
		if (error == 0 && header.number <= target)
			low = found;
		else
			high = middle;
	}

	/* Walks the frames to the one that holds the target. */
	for (;;) {
		error = flac_next(file, state, low, file->size, &found, &header, &size);
		if (error == ENODATA) {
			state->position = file->size;
			return 0;
		}

		/* A read's error stops the walk. */
		if (error != 0)
			return error;

		/* The frame that holds the target ends the walk. */
		if (header.number + header.samples > target)
			break;

		/* On to the next frame. */
		low = found + size;
	}

	/* Succeeded: the next read gives that frame. */
	state->position = found;
	return 0;
}

/* Lets the seek points, the window and the state go. */
static void
flac_close(
	struct media_file *file)
{
	struct flac_state *state;

	/* What the state holds, then the state. */
	state = file->state;
	free(state->points);
	free(state->window);
	free(state);
	file->state = NULL;
}

/*
 * Reads the "fLaC" marker and the metadata blocks: STREAMINFO, which comes
 * first, and the first seek table; the rest are passed over.  Returns 0,
 * EINVAL for blocks no stream has, ENOMEM or a read's error.
 */
static int
flac_metadata(
	struct media_file *file,
	struct flac_state *state)
{
	unsigned char block[FLAC_BLOCK_HEADER];
	unsigned char info[FLAC_STREAMINFO_SIZE];
	uint64_t offset;
	uint32_t length;
	unsigned count;
	unsigned type;
	int detected;
	int last;
	int error;

	/* The marker. */
	offset = file->begin;
	error = mf_read_at(file, offset, block, sizeof(block));
	if (error != 0)
		return error;

	/* The bytes must be the marker. */
	detected = mf_flac_detect(block, sizeof(block));
	if (!detected)
		return EINVAL;

	/* The metadata blocks follow it. */
	offset += sizeof(block);

	/* Each block, until the one marked as the last. */
	for (count = 0U; count < FLAC_BLOCKS_MAX; count++) {
		error = mf_read_at(file, offset, block, sizeof(block));
		if (error != 0)
			return error;

		/* The block's header: whether it is the last, its kind and length. */
		last = block[0] >> 7;
		type = block[0] & 0x7fU;
		length = ((uint32_t)block[1] << 16) | ((uint32_t)block[2] << 8) | block[3];
		offset += sizeof(block);

		/* The kind that no stream has, or a block past the file's end. */
		if (type == FLAC_BLOCK_INVALID || length > file->size - offset)
			return EINVAL;

		/* STREAMINFO comes first and is the track's private data. */
		if (count == 0U) {
			if (type != FLAC_BLOCK_STREAMINFO || length != FLAC_STREAMINFO_SIZE)
				return EINVAL;

			/* Reads STREAMINFO. */
			error = mf_read_at(file, offset, info, sizeof(info));
			if (error != 0)
				return error;

			/* Takes the stream's description from it. */
			error = flac_stream_read(info, &state->stream);
			if (error != 0)
				return error;

			/* Keeps it for the decoder. */
			error = mf_keep_private(&file->tracks[0], info, sizeof(info));
			if (error != 0)
				return error;
		}

		/* The first seek table helps a seek. */
		if (type == FLAC_BLOCK_SEEKTABLE && state->points == NULL) {
			error = flac_points(file, state, offset, length);
			if (error != 0)
				return error;
		}

		/* The frames follow the last block. */
		offset += length;
		if (last)
			break;
	}

	/* Refuses more blocks than any real file has. */
	if (count == FLAC_BLOCKS_MAX)
		return EINVAL;

	/* Succeeded: the frames begin there. */
	state->first = offset;
	return 0;
}

/*
 * Keeps the seek table's points that are in order; a placeholder (all ones)
 * or a point that goes back is left out.  Returns 0, ENOMEM or a read's error.
 */
static int
flac_points(
	struct media_file *file,
	struct flac_state *state,
	uint64_t offset,
	uint32_t length)
{
	unsigned char *table;
	struct flac_point *points;
	uint64_t sample;
	uint64_t place;
	size_t count;
	size_t kept;
	size_t index;
	int error;

	/* The whole points of the block, as many as are kept. */
	count = length / FLAC_POINT_SIZE;
	if (count > FLAC_POINTS_MAX)
		count = FLAC_POINTS_MAX;

	/* A block too short for one point has none. */
	if (count == 0U)
		return 0;

	/* Room for their bytes. */
	table = malloc(count * FLAC_POINT_SIZE);
	if (table == NULL)
		return ENOMEM;

	/* Room for the points kept from them. */
	points = malloc(count * sizeof(*points));
	if (points == NULL) {
		free(table);
		return ENOMEM;
	}

	/* Their bytes. */
	error = mf_read_at(file, offset, table, count * FLAC_POINT_SIZE);
	if (error != 0) {
		free(table);
		free(points);
		return error;
	}

	/* The points in order: the sample rising, the offset not falling. */
	kept = 0U;
	for (index = 0U; index < count; index++) {
		sample = mf_be64(table + index * FLAC_POINT_SIZE);
		place = mf_be64(table + index * FLAC_POINT_SIZE + 8U);
		if (sample == UINT64_MAX || place > file->size)
			continue;

		/* A point out of order is left out. */
		if (kept != 0U &&
		    (sample <= points[kept - 1U].sample || place < points[kept - 1U].offset))
			continue;

		/* Keeps the point. */
		points[kept].sample = sample;
		points[kept].offset = place;
		kept++;
	}

	/* The table is no longer needed. */
	free(table);

	/* Succeeded: the points are kept. */
	state->points = points;
	state->point_count = kept;
	return 0;
}

/*
 * Finds the end of the last frame from near the end of the file, for a stream
 * that does not say its length; samples stays 0 when no frame is found there.
 * Returns 0, ENOMEM or a read's error.
 */
static int
flac_last(
	struct media_file *file,
	struct flac_state *state,
	uint64_t *samples)
{
	struct flac_header header;
	uint64_t span;
	uint64_t from;
	uint64_t found;
	size_t size;
	size_t limit;
	int error;

	/* Room for two frames of the largest size before the end. */
	limit = flac_frame_limit(state, state->stream.block_max);
	span = 2U * (uint64_t)limit + FLAC_CHUNK;
	from = state->first;
	if (file->size > from && file->size - from > span)
		from = file->size - span;

	/* The frames from there on; the last one tells the length. */
	for (;;) {
		error = flac_next(file, state, from, file->size, &found, &header, &size);
		if (error == ENODATA)
			break;

		/* A read's error. */
		if (error != 0)
			return error;

		/* The frame's end is the length so far. */
		*samples = header.number + header.samples;
		from = found + size;
	}

	/* Succeeded: the length, or 0 for none. */
	return 0;
}

/*
 * Tells whether a seek point names a frame: a header at its offset whose
 * number is its sample.  Returns 0 or a read's error.
 */
static int
flac_point_at(
	struct media_file *file,
	struct flac_state *state,
	const struct flac_point *point,
	uint64_t *offset,
	int *good)
{
	struct flac_header header;
	uint64_t found;
	uint64_t place;
	int error;

	/* A point outside the frames names nothing. */
	*good = 0;
	if (point->offset >= file->size - state->first)
		return 0;

	/* The place the point names. */
	place = state->first + point->offset;

	/* The header there. */
	error = flac_find(file, state, place, place + 1U, &found, &header);
	if (error == ENODATA)
		return 0;

	/* A read's error. */
	if (error != 0)
		return error;

	/* A header of another sample is not the point's frame. */
	if (header.number != point->sample)
		return 0;

	/* Succeeded: the point names a frame. */
	*offset = place;
	*good = 1;
	return 0;
}

/*
 * Gives size bytes of the file at offset from the window, reading ahead a
 * chunk at least; the bytes hold until the next call.  Returns 0, EINVAL for
 * a range past the end, ENOMEM or a read's error.
 */
static int
flac_window(
	struct media_file *file,
	struct flac_state *state,
	uint64_t offset,
	size_t size,
	const unsigned char **bytes)
{
	unsigned char *window;
	uint64_t length;
	size_t keep;
	size_t skip;
	int error;

	/* The window holds them already. */
	if (offset >= state->window_offset && offset - state->window_offset <= state->window_length &&
	    size <= state->window_length - (offset - state->window_offset)) {
		*bytes = state->window + (offset - state->window_offset);
		return 0;
	}

	/* A range past the end. */
	if (offset > file->size || size > file->size - offset)
		return EINVAL;

	/* The bytes from offset that the window has are moved to its start. */
	keep = 0U;
	if (offset >= state->window_offset && offset - state->window_offset < state->window_length) {
		skip = (size_t)(offset - state->window_offset);
		keep = state->window_length - skip;
		memmove(state->window, state->window + skip, keep);
	}

	/* The window now starts at offset. */
	state->window_offset = offset;
	state->window_length = keep;

	/* A chunk at least, or what is left of the file. */
	length = size;
	if (length < FLAC_CHUNK)
		length = FLAC_CHUNK;

	/* No more than what is left of the file. */
	if (length > file->size - offset)
		length = file->size - offset;

	/* Grows the window to hold the chunk. */
	if (length > state->window_room) {
		window = realloc(state->window, (size_t)length);
		if (window == NULL)
			return ENOMEM;

		/* The larger window is kept. */
		state->window = window;
		state->window_room = (size_t)length;
	}

	/* The rest of it. */
	if (length > keep) {
		error = mf_read_at(file, offset + keep, state->window + keep, (size_t)length - keep);
		if (error != 0)
			return error;

		/* The window holds the whole chunk now. */
		state->window_length = (size_t)length;
	}

	/* Succeeded: the bytes. */
	*bytes = state->window;
	return 0;
}

/*
 * Gives the most bytes a frame of the stream takes: what STREAMINFO says, or
 * what its samples could take uncompressed (with a side channel's extra bit).
 */
static size_t
flac_frame_limit(
	const struct flac_state *state,
	unsigned samples)
{
	uint64_t limit;

	/* The stream's own figure, when it gives one. */
	limit = state->stream.frame_max;
	if (limit == 0U) {
		limit = state->stream.channels;
		limit *= (uint64_t)(state->stream.bits + 1U) * samples / 8U + 8U;
		limit += 64U;
	}

	/* No packet is larger than the reader's largest. */
	if (limit > MF_PACKET_MAX)
		limit = MF_PACKET_MAX;

	/* The bytes. */
	return (size_t)limit;
}

/*
 * Finds the first header at or after from and before limit.  Returns 0 with
 * its offset and header, ENODATA when there is none, or a read's error.
 */
static int
flac_find(
	struct media_file *file,
	struct flac_state *state,
	uint64_t from,
	uint64_t limit,
	uint64_t *found,
	struct flac_header *header)
{
	const unsigned char *bytes;
	uint64_t offset;
	size_t size;
	int error;

	/* Each byte that could start a header. */
	for (offset = from; offset < limit && offset < file->size; offset++) {
		size = FLAC_HEADER_MAX;
		if (file->size - offset < size)
			size = (size_t)(file->size - offset);

		/* Reads the bytes a header there would take. */
		error = flac_window(file, state, offset, size, &bytes);
		if (error != 0)
			return error;

		/* A header starts with all ones. */
		if (bytes[0] != 0xffU)
			continue;

		/* Reads it and checks it against the stream. */
		error = flac_header_read(bytes, size, &state->stream, header);
		if (error != 0)
			continue;

		/* Found one. */
		*found = offset;
		return 0;
	}

	/* None before the limit. */
	return ENODATA;
}

/*
 * Tells whether a whole frame starts at offset, whose header is header: it
 * ends before the next header whose number follows it, or at the end of the
 * file, where its CRC-16 matches.  Returns 0 with its size, EINVAL when it
 * ends nowhere within the largest frame, or a read's error.
 */
static int
flac_frame_at(
	struct media_file *file,
	struct flac_state *state,
	uint64_t offset,
	const struct flac_header *header,
	size_t *size)
{
	struct flac_header next;
	const unsigned char *bytes;
	uint64_t available;
	size_t limit;
	size_t loaded;
	size_t want;
	size_t done;
	size_t end;
	unsigned stored;
	uint16_t crc;
	int error;

	/* The frame is no longer than the largest one, nor than the file. */
	available = file->size - offset;
	limit = flac_frame_limit(state, header->samples);
	if (limit > available)
		limit = (size_t)available;

	/* Each place the frame could end: the file's end, or a header that follows. */
	bytes = NULL;
	loaded = 0U;
	done = 0U;
	crc = 0U;
	for (end = header->size + 3U; end <= limit; end++) {
		/* The bytes up to a header at that place, a chunk more at a time. */
		if (end + FLAC_HEADER_MAX > loaded && loaded < available) {
			want = loaded + FLAC_CHUNK;
			if (want < end + FLAC_HEADER_MAX)
				want = end + FLAC_HEADER_MAX;

			/* No more than what is left of the file. */
			if (want > available)
				want = (size_t)available;

			/* Reads that much of the frame. */
			error = flac_window(file, state, offset, want, &bytes);
			if (error != 0)
				return error;

			/* That much is loaded. */
			loaded = want;
		}

		/* A header there whose number is the next sample. */
		if (end < available) {
			if (bytes[end] != 0xffU)
				continue;

			/* Reads the header there. */
			error = flac_header_read(bytes + end, loaded - end, &state->stream, &next);
			if (error != 0 || next.number != header->number + header->samples)
				continue;
		}

		/* The CRC-16 over the frame before it. */
		crc = flac_crc16(crc, bytes + done, end - 2U - done);
		done = end - 2U;
		stored = ((unsigned)bytes[end - 2U] << 8) | bytes[end - 1U];
		if (crc != stored)
			continue;

		/* Succeeded: the frame ends there. */
		*size = end;
		return 0;
	}

	/* No end: a damaged frame or a false header. */
	return EINVAL;
}

/*
 * Finds the first whole frame at or after from and before limit.  Returns 0
 * with its offset, header and size, ENODATA when there is none (also when too
 * many false frames are tried), ENOMEM or a read's error.
 */
static int
flac_next(
	struct media_file *file,
	struct flac_state *state,
	uint64_t from,
	uint64_t limit,
	uint64_t *found,
	struct flac_header *header,
	size_t *size)
{
	uint64_t offset;
	uint64_t wasted;
	uint64_t allowed;
	int error;

	/* Each header in turn, until one has a whole frame. */
	allowed = 4U * file->size + FLAC_WASTE_BASE;
	wasted = 0U;
	offset = from;
	while (wasted < allowed) {
		error = flac_find(file, state, offset, limit, &offset, header);
		if (error != 0)
			return error;

		/* Looks for the frame's end. */
		error = flac_frame_at(file, state, offset, header, size);
		if (error == 0) {
			*found = offset;
			return 0;
		}

		/* A read's error. */
		if (error != EINVAL)
			return error;

		/* A false or damaged frame: on from the next byte. */
		wasted += flac_frame_limit(state, header->samples);
		offset++;
	}

	/* The file is made of false frames. */
	return ENODATA;
}

/*
 * Gives the last sample whose time, in microseconds cut down, is not after
 * time_us.
 */
static uint64_t
flac_sample_at(
	int64_t time_us,
	uint32_t rate)
{
	uint64_t seconds;
	uint64_t fraction;

	/* A time before the start is the start. */
	if (time_us < 0)
		return 0U;

	/* A time past any stream is past its end. */
	seconds = (uint64_t)time_us / 1000000U;
	if (seconds > FLAC_SAMPLES_END / rate)
		return FLAC_SAMPLES_END;

	/* Whole seconds, and the samples of the fraction. */
	fraction = (uint64_t)time_us % 1000000U;
	return seconds * rate + ((fraction + 1U) * rate - 1U) / 1000000U;
}
