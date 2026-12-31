/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push parser of WebM (webm-stream.h).
 *
 * The stream is a sequence of EBML elements.  A small state machine reads
 * them over the bytes as they come: a header (an ID and a size), then an
 * element that is passed over (skip) or one kept whole until its last byte
 * comes (keep).  The master elements the parser goes into (the Segment and
 * a Cluster) are not kept: their children are read one after another.
 * Bytes already whole in the caller's buffer are read in place; only the
 * part of a kept element that has not come yet is copied.  The reading of
 * the elements' contents is matroska.c's.
 */

#include "webm-stream.h"
#include "matroska.h"
#include "mediafile-private.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* What the state machine is waiting for next. */
#define WEBM_HEADER		0U	/* the header of the next element */
#define WEBM_SKIP		1U	/* the rest of an element that is passed over */
#define WEBM_KEEP		2U	/* the rest of an element that is kept whole */

/* Where in the stream the next element is. */
#define WEBM_TOP		0U	/* an EBML header has to come */
#define WEBM_OPENED		1U	/* a Segment has to come */
#define WEBM_SEGMENT		2U	/* a child of the Segment */
#define WEBM_CLUSTER		3U	/* a child of a Cluster */

/* The longest element header: an ID of four bytes and a size of eight. */
#define WEBM_HEAD_MAX		12U

/* The largest EBML header, and the longest Timecode. */
#define WEBM_EBML_MAX		4096U
#define WEBM_TIMECODE_MAX	8U

/* The kept bytes' buffer first makes room for this many. */
#define WEBM_BUFFER_FIRST	4096U

/* A tick's length in nanoseconds when the Info says none. */
#define WEBM_SCALE_DEFAULT	1000000U

/* The longest BlockDuration taken (microseconds); a longer one is taken for none. */
#define WEBM_DURATION_MAX_US	10000000

/*
 * One parser, which serves one byte stream: the state machine's place, the
 * bytes kept of an element, the latest initialization segment, the one
 * being read and the cluster.
 *
 * entries are the latest initialization segment's tracks as matroska.c
 * reads them, and tracks the same as the callbacks give them; their private
 * data is the same copy, freed once.  has_tick and tick are the time of each
 * track's latest block in the cluster.  tracks_copy is the Tracks element's
 * data, to compare the next with.  While reading_init is set, an
 * initialization segment is being read into new_scale and
 * new_duration_us.  failed is set by any error and cleared by a reset.
 */
struct media_webm_stream {
	unsigned mode;
	unsigned level;
	int failed;

	unsigned char head[WEBM_HEAD_MAX];
	size_t head_length;

	uint64_t skip;

	uint32_t keep_id;
	size_t keep_size;
	unsigned char *buffer;
	size_t buffer_size;
	size_t buffer_length;

	int has_init;
	uint64_t generation;
	struct mf_mkv_track entries[MEDIA_FRAGMENTS_TRACK_MAX];
	struct media_fragments_track tracks[MEDIA_FRAGMENTS_TRACK_MAX];
	unsigned track_count;
	uint64_t scale;
	int64_t duration_us;
	unsigned char *tracks_copy;
	size_t tracks_size;

	int reading_init;
	int have_info;
	uint64_t new_scale;
	int64_t new_duration_us;
	int segment_known;
	uint64_t segment_left;

	uint64_t cluster_count;	/* the clusters entered, kept across resets */
	int cluster_known;
	uint64_t cluster_left;
	int has_time;
	int64_t cluster_time;
	int has_tick[MEDIA_FRAGMENTS_TRACK_MAX];
	int64_t tick[MEDIA_FRAGMENTS_TRACK_MAX];

	struct mf_mkv_block block;
};

static int webm_run(struct media_webm_stream *parser, const unsigned char *bytes, size_t length, const struct media_fragments_callbacks *callbacks);
static int webm_header(struct media_webm_stream *parser, const unsigned char **cursor, size_t *left, const struct media_fragments_callbacks *callbacks);
static int webm_header_length(const unsigned char *head, size_t length, size_t *want);
static int webm_dispatch(struct media_webm_stream *parser, uint32_t id, uint64_t size, size_t header_length, const struct media_fragments_callbacks *callbacks);
static int webm_open_segment(struct media_webm_stream *parser, uint64_t size);
static int webm_segment_child(struct media_webm_stream *parser, uint32_t id, uint64_t size, size_t header_length, const struct media_fragments_callbacks *callbacks);
static int webm_cluster_child(struct media_webm_stream *parser, uint32_t id, uint64_t size, size_t header_length, const struct media_fragments_callbacks *callbacks);
static int webm_ends_cluster(uint32_t id);
static int webm_open_cluster(struct media_webm_stream *parser, uint64_t size);
static int webm_start_keep(struct media_webm_stream *parser, uint32_t id, uint64_t size, const struct media_fragments_callbacks *callbacks);
static int webm_start_skip(struct media_webm_stream *parser, uint64_t size);
static void webm_done(struct media_webm_stream *parser);
static int webm_skip(struct media_webm_stream *parser, const unsigned char **cursor, size_t *left);
static int webm_keep(struct media_webm_stream *parser, const unsigned char **cursor, size_t *left, const struct media_fragments_callbacks *callbacks);
static int webm_reserve(struct media_webm_stream *parser, size_t size);
static int webm_kept(struct media_webm_stream *parser, const unsigned char *data, size_t size, const struct media_fragments_callbacks *callbacks);
static int webm_init(struct media_webm_stream *parser, const unsigned char *data, size_t size, const struct media_fragments_callbacks *callbacks);
static int webm_read_tracks(const unsigned char *data, size_t size, struct mf_mkv_track *entries, unsigned *count);
static void webm_free_entries(struct mf_mkv_track *entries, unsigned count);
static int webm_announce(struct media_webm_stream *parser, const struct media_fragments_callbacks *callbacks);
static int webm_block(struct media_webm_stream *parser, const unsigned char *data, size_t size, const struct mf_mkv_group *group, const struct media_fragments_callbacks *callbacks);
static int webm_frames(struct media_webm_stream *parser, const unsigned char *data, unsigned slot, int key, int64_t time_us, int64_t block_us, const struct media_fragments_callbacks *callbacks);

/* A byte to point at for an element that has no bytes (a pointer that is valid to read nothing from). */
static const unsigned char webm_nothing[1] = { 0 };

/*
 * Makes a parser that waits for an EBML header.
 */
int
media_webm_stream_create(
	struct media_webm_stream **parser)
{
	struct media_webm_stream *made;

	/* Refuses a place to put the parser that is not there. */
	if (parser == NULL)
		return EINVAL;

	/* The parser, empty. */
	*parser = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* It waits for an EBML header. */
	made->mode = WEBM_HEADER;
	made->level = WEBM_TOP;

	/* Succeeded: the caller owns the parser. */
	*parser = made;
	return 0;
}

/*
 * Appends bytes of the stream and parses the elements they complete.
 *
 * Every error leaves the parser in the error state until it is reset.
 */
int
media_webm_stream_append(
	struct media_webm_stream *parser,
	const unsigned char *bytes,
	size_t length,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* Refuses a missing parser or callbacks (the caller's mistake, not the stream's). */
	if (parser == NULL || callbacks == NULL)
		return EINVAL;

	/* Both callbacks have to be there. */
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

	/* The bytes, element by element. */
	error = webm_run(parser, bytes, length, callbacks);
	if (error != 0) {
		/* The stream or a callback failed: the parser stays in the error state. */
		parser->failed = 1;
		return error;
	}

	/* Succeeded: every complete element is parsed. */
	return 0;
}

/*
 * Tells whether the parser is within a Cluster.
 */
int
media_webm_stream_in_segment(
	const struct media_webm_stream *parser)
{
	/* No parser, no segment. */
	if (parser == NULL)
		return 0;

	/* In a cluster. */
	if (parser->level == WEBM_CLUSTER)
		return 1;

	/* Not within a segment. */
	return 0;
}

/*
 * Tells how many clusters the parser has entered.
 */
uint64_t
media_webm_stream_cluster(
	const struct media_webm_stream *parser)
{
	/* No parser, no cluster. */
	if (parser == NULL)
		return 0U;

	/* The count. */
	return parser->cluster_count;
}

/*
 * Drops the bytes kept, an initialization segment being read and the
 * cluster.  The latest initialization segment stays.
 */
void
media_webm_stream_reset(
	struct media_webm_stream *parser)
{
	/* Nothing to reset. */
	if (parser == NULL)
		return;

	/* The place in the stream and the bytes kept are dropped. */
	parser->mode = WEBM_HEADER;
	parser->failed = 0;
	parser->head_length = 0;
	parser->skip = 0;
	parser->buffer_length = 0;

	/* The initialization segment being read and the cluster. */
	parser->reading_init = 0;
	parser->have_info = 0;
	parser->segment_known = 0;
	parser->cluster_known = 0;
	parser->has_time = 0;
	memset(parser->has_tick, 0, sizeof(parser->has_tick));

	/* A cluster may follow when there are tracks; else an EBML header. */
	parser->level = WEBM_TOP;
	if (parser->has_init)
		parser->level = WEBM_SEGMENT;
}

/*
 * Frees a parser and everything it keeps.
 */
void
media_webm_stream_destroy(
	struct media_webm_stream *parser)
{
	/* Nothing to free. */
	if (parser == NULL)
		return;

	/* The tracks' configuration and the kept bytes. */
	webm_free_entries(parser->entries, parser->track_count);
	free(parser->tracks_copy);
	free(parser->buffer);
	free(parser);
}

/*
 * Reads the appended bytes: each step takes what the state machine wants
 * next, until the bytes are used up.
 */
static int
webm_run(
	struct media_webm_stream *parser,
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
	while (left != 0) {
		/* The rest of an element passed over, the rest of one kept, or the next header. */
		if (parser->mode == WEBM_SKIP)
			error = webm_skip(parser, &cursor, &left);
		else if (parser->mode == WEBM_KEEP)
			error = webm_keep(parser, &cursor, &left, callbacks);
		else
			error = webm_header(parser, &cursor, &left, callbacks);

		/* A step that failed ends the walk. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes are all taken. */
	return 0;
}

/*
 * Takes the bytes of an element's header and, when it is whole, decides
 * what to do with the element.
 */
static int
webm_header(
	struct media_webm_stream *parser,
	const unsigned char **cursor,
	size_t *left,
	const struct media_fragments_callbacks *callbacks)
{
	size_t want;
	size_t take;
	size_t offset;
	uint64_t id;
	uint64_t size;
	int error;

	/* The header's bytes, whose first ones tell how many there are. */
	for (;;) {
		error = webm_header_length(parser->head, parser->head_length, &want);
		if (error != 0)
			return error;

		/* The header is whole. */
		if (parser->head_length == want)
			break;

		/* The rest of it has not come. */
		if (*left == 0)
			return 0;

		/* As many of its bytes as have come. */
		take = want - parser->head_length;
		if (take > *left)
			take = *left;

		/* They join the header. */
		memcpy(parser->head + parser->head_length, *cursor, take);
		parser->head_length += take;
		*cursor += take;
		*left -= take;
	}

	/* The ID, with its marker, and the size (all ones for unknown). */
	offset = 0;
	error = mf_mkv_vint(parser->head, parser->head_length, &offset, &id, 1);
	if (error != 0)
		return EINVAL;

	/* The size, without its marker. */
	error = mf_mkv_vint(parser->head, parser->head_length, &offset, &size, 0);
	if (error != 0)
		return EINVAL;

	/* The header is used up: the next one starts afresh. */
	parser->head_length = 0;

	/* What to do with the element where it is. */
	error = webm_dispatch(parser, (uint32_t)id, size, offset, callbacks);
	if (error != 0)
		return error;

	/* Succeeded: the header is read and acted on. */
	return 0;
}

/*
 * Tells how long the header is that begins with length bytes: the ID's
 * length is told by its first byte, the size's by the byte after the ID.
 * Refuses an ID of more than four bytes and a number with no marker.
 */
static int
webm_header_length(
	const unsigned char *head,
	size_t length,
	size_t *want)
{
	unsigned id_length;
	unsigned size_length;
	unsigned first;

	/* The first byte tells the ID's length. */
	*want = 1U;
	if (length == 0)
		return 0;

	/* An ID has at most four bytes. */
	first = head[0];
	if (first < 0x10U)
		return EINVAL;

	/* Counts the ID's length from its marker. */
	id_length = 1;
	while ((first & (0x80U >> (id_length - 1U))) == 0U)
		id_length++;

	/* The byte after the ID tells the size's length. */
	*want = id_length + 1U;
	if (length <= id_length)
		return 0;

	/* A size has at most eight bytes. */
	first = head[id_length];
	if (first == 0U)
		return EINVAL;

	/* Counts the size's length from its marker. */
	size_length = 1;
	while ((first & (0x80U >> (size_length - 1U))) == 0U)
		size_length++;

	/* Succeeded: the whole header's length. */
	*want = id_length + size_length;
	return 0;
}

/*
 * Decides what an element is for, from where the parser is.
 */
static int
webm_dispatch(
	struct media_webm_stream *parser,
	uint32_t id,
	uint64_t size,
	size_t header_length,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* At the start, only an EBML header. */
	if (parser->level == WEBM_TOP) {
		if (id != MKV_EBML || size > WEBM_EBML_MAX)
			return EINVAL;

		/* Kept whole, to be read. */
		error = webm_start_keep(parser, id, size, callbacks);
		return error;
	}

	/* After an EBML header, only a Segment. */
	if (parser->level == WEBM_OPENED) {
		if (id != MKV_SEGMENT)
			return EINVAL;

		/* Its children are read next. */
		error = webm_open_segment(parser, size);
		return error;
	}

	/* A child of the Segment or of a Cluster. */
	if (parser->level == WEBM_SEGMENT)
		error = webm_segment_child(parser, id, size, header_length, callbacks);
	else
		error = webm_cluster_child(parser, id, size, header_length, callbacks);

	/* A child that could not be taken ends the append. */
	if (error != 0)
		return error;

	/* Succeeded: the child is under way. */
	return 0;
}

/*
 * Goes into a Segment, whose initialization segment is then read.
 */
static int
webm_open_segment(
	struct media_webm_stream *parser,
	uint64_t size)
{
	/* A new initialization segment starts, with a millisecond a tick. */
	parser->reading_init = 1;
	parser->have_info = 0;
	parser->new_scale = WEBM_SCALE_DEFAULT;
	parser->new_duration_us = 0;

	/* How much of the Segment is left, when its size is known. */
	parser->segment_known = 0;
	parser->segment_left = 0;
	if (size != MKV_UNKNOWN_SIZE) {
		parser->segment_known = 1;
		parser->segment_left = size;
	}

	/* Succeeded: its children follow. */
	parser->level = WEBM_SEGMENT;
	return 0;
}

/*
 * Decides what a child of the Segment is for.
 */
static int
webm_segment_child(
	struct media_webm_stream *parser,
	uint32_t id,
	uint64_t size,
	size_t header_length,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* A new initialization segment (not a child of this Segment). */
	if (id == MKV_EBML) {
		if (size > WEBM_EBML_MAX)
			return EINVAL;

		/* Kept whole, to be read. */
		error = webm_start_keep(parser, id, size, callbacks);
		return error;
	}

	/* A Segment never comes without an EBML header. */
	if (id == MKV_SEGMENT)
		return EINVAL;

	/* Only a Cluster's size may be unknown here. */
	if (size == MKV_UNKNOWN_SIZE && id != MKV_CLUSTER)
		return EINVAL;

	/* While the initialization segment is read, the child fits a Segment of known size. */
	if (parser->reading_init &&
	    parser->segment_known &&
	    size != MKV_UNKNOWN_SIZE) {
		if (header_length > parser->segment_left || size > parser->segment_left - header_length)
			return EINVAL;

		/* What is left of the Segment after this child. */
		parser->segment_left -= header_length + size;
	}

	/* A media segment. */
	if (id == MKV_CLUSTER) {
		error = webm_open_cluster(parser, size);
		return error;
	}

	/* The Info and the Tracks of the initialization segment being read, the Info first. */
	if (parser->reading_init &&
	    (id == MKV_INFO || id == MKV_TRACKS)) {
		if (id == MKV_TRACKS && !parser->have_info)
			return EINVAL;

		/* Kept whole, to be read. */
		error = webm_start_keep(parser, id, size, callbacks);
		return error;
	}

	/* Every other element is passed over. */
	error = webm_start_skip(parser, size);
	if (error != 0)
		return error;

	/* Succeeded: the child is passed over. */
	return 0;
}

/*
 * Decides what a child of a Cluster is for.
 */
static int
webm_cluster_child(
	struct media_webm_stream *parser,
	uint32_t id,
	uint64_t size,
	size_t header_length,
	const struct media_fragments_callbacks *callbacks)
{
	int ends;
	int error;

	/* An element of the Segment's level ends a cluster of unknown size. */
	ends = webm_ends_cluster(id);
	if (ends) {
		if (parser->cluster_known)
			return EINVAL;

		/* The cluster is over: the element is a child of the Segment. */
		parser->level = WEBM_SEGMENT;
		error = webm_segment_child(parser, id, size, header_length, callbacks);
		return error;
	}

	/* Only a Segment and a Cluster may be of unknown size. */
	if (size == MKV_UNKNOWN_SIZE)
		return EINVAL;

	/* The child fits a cluster of known size. */
	if (parser->cluster_known) {
		if (header_length > parser->cluster_left || size > parser->cluster_left - header_length)
			return EINVAL;

		/* What is left of the cluster after this child. */
		parser->cluster_left -= header_length + size;
	}

	/* The cluster's time. */
	if (id == MKV_TIMECODE) {
		if (size > WEBM_TIMECODE_MAX)
			return EINVAL;

		/* Kept whole, to be read. */
		error = webm_start_keep(parser, id, size, callbacks);
		return error;
	}

	/* A block, which the cluster's time must precede. */
	if (id == MKV_SIMPLEBLOCK || id == MKV_BLOCKGROUP) {
		if (!parser->has_time)
			return EINVAL;

		/* Kept whole, to be read. */
		error = webm_start_keep(parser, id, size, callbacks);
		return error;
	}

	/* Every other element is passed over. */
	error = webm_start_skip(parser, size);
	if (error != 0)
		return error;

	/* Succeeded: the child is passed over. */
	return 0;
}

/* Tells whether an element is of the Segment's level or above, which ends a cluster of unknown size. */
static int
webm_ends_cluster(
	uint32_t id)
{
	/* The elements of the Segment and above it. */
	if (id == MKV_EBML ||
	    id == MKV_SEGMENT ||
	    id == MKV_CLUSTER)
		return 1;

	/* And the elements of the initialization segment and of the index. */
	if (id == MKV_INFO ||
	    id == MKV_TRACKS ||
	    id == MKV_SEEKHEAD ||
	    id == MKV_CUES)
		return 1;

	/* And the other elements of the Segment's level. */
	if (id == MKV_CHAPTERS ||
	    id == MKV_TAGS ||
	    id == MKV_ATTACHMENTS)
		return 1;

	/* A child of a cluster, or an element not known. */
	return 0;
}

/*
 * Goes into a Cluster.  An initialization segment has to be complete.
 */
static int
webm_open_cluster(
	struct media_webm_stream *parser,
	uint64_t size)
{
	/* Refuses a cluster without tracks. */
	if (parser->reading_init || !parser->has_init)
		return EINVAL;

	/* The cluster's size, when it is known. */
	parser->cluster_known = 0;
	parser->cluster_left = 0;
	if (size != MKV_UNKNOWN_SIZE) {
		parser->cluster_known = 1;
		parser->cluster_left = size;
	}

	/* One more cluster, which the frames that follow belong to. */
	parser->cluster_count++;

	/* No time and no block yet. */
	parser->has_time = 0;
	memset(parser->has_tick, 0, sizeof(parser->has_tick));
	parser->level = WEBM_CLUSTER;

	/* An empty cluster ends at once. */
	webm_done(parser);

	/* Succeeded: its children follow. */
	return 0;
}

/*
 * Starts keeping an element of size bytes; one without bytes is read at
 * once.
 */
static int
webm_start_keep(
	struct media_webm_stream *parser,
	uint32_t id,
	uint64_t size,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* An element too large to keep. */
	if (size > MEDIA_FRAGMENTS_BOX_MAX)
		return EFBIG;

	/* Waits for its bytes. */
	parser->mode = WEBM_KEEP;
	parser->keep_id = id;
	parser->keep_size = (size_t)size;
	parser->buffer_length = 0;

	/* An element without bytes is whole already. */
	if (size == 0U) {
		error = webm_kept(parser, webm_nothing, 0, callbacks);
		if (error != 0)
			return error;

		/* The element is over. */
		webm_done(parser);
	}

	/* Succeeded: the element is under way. */
	return 0;
}

/*
 * Starts passing over an element of size bytes.
 */
static int
webm_start_skip(
	struct media_webm_stream *parser,
	uint64_t size)
{
	/* An element without bytes is over already. */
	parser->mode = WEBM_SKIP;
	parser->skip = size;
	if (size == 0U)
		webm_done(parser);

	/* Succeeded: the element is under way. */
	return 0;
}

/*
 * Ends an element: the next header follows, and a cluster of known size
 * with nothing left is over.
 */
static void
webm_done(
	struct media_webm_stream *parser)
{
	/* The next header. */
	parser->mode = WEBM_HEADER;

	/* The cluster ends with its last child. */
	if (parser->level == WEBM_CLUSTER &&
	    parser->cluster_known &&
	    parser->cluster_left == 0U)
		parser->level = WEBM_SEGMENT;
}

/*
 * Passes over the bytes of an element that is not read.
 */
static int
webm_skip(
	struct media_webm_stream *parser,
	const unsigned char **cursor,
	size_t *left)
{
	size_t take;

	/* As many bytes of the element as have come. */
	take = *left;
	if ((uint64_t)take > parser->skip)
		take = (size_t)parser->skip;

	/* They are taken from the element and from the input. */
	parser->skip -= take;
	*cursor += take;
	*left -= take;

	/* The element ends. */
	if (parser->skip == 0U)
		webm_done(parser);

	/* Succeeded: the bytes are passed over. */
	return 0;
}

/*
 * Takes the bytes of a kept element; when the last of them comes the
 * element is read.  One that is whole in the appended bytes is read where
 * it lies.
 */
static int
webm_keep(
	struct media_webm_stream *parser,
	const unsigned char **cursor,
	size_t *left,
	const struct media_fragments_callbacks *callbacks)
{
	const unsigned char *data;
	size_t take;
	int error;

	/* Nothing kept yet and the element all here: read it in place. */
	if (parser->buffer_length == 0 && *left >= parser->keep_size) {
		data = *cursor;
		*cursor += parser->keep_size;
		*left -= parser->keep_size;
		error = webm_kept(parser, data, parser->keep_size, callbacks);
		if (error != 0)
			return error;

		/* The element is over. */
		webm_done(parser);

		/* Succeeded: the element is read where it lies. */
		return 0;
	}

	/* The bytes of the element that have come, copied to the buffer (made larger by doubling). */
	take = parser->keep_size - parser->buffer_length;
	if (take > *left)
		take = *left;

	/* Makes room for them. */
	error = webm_reserve(parser, parser->buffer_length + take);
	if (error != 0)
		return error;

	/* They join the bytes kept. */
	memcpy(parser->buffer + parser->buffer_length, *cursor, take);
	parser->buffer_length += take;
	*cursor += take;
	*left -= take;

	/* The rest of the element has not come. */
	if (parser->buffer_length < parser->keep_size)
		return 0;

	/* The element is whole in the buffer. */
	parser->buffer_length = 0;
	error = webm_kept(parser, parser->buffer, parser->keep_size, callbacks);
	if (error != 0)
		return error;

	/* The element is over. */
	webm_done(parser);

	/* Succeeded: the element is read. */
	return 0;
}

/*
 * Makes the buffer able to hold size bytes, which have come: its room is
 * doubled until it is enough, so that bytes appended in small pieces are
 * not copied again and again, and never made larger than
 * MEDIA_FRAGMENTS_BOX_MAX.
 */
static int
webm_reserve(
	struct media_webm_stream *parser,
	size_t size)
{
	unsigned char *larger;
	size_t room;

	/* The room is already enough. */
	if (size <= parser->buffer_size)
		return 0;

	/* The next size by doubling, but no more than the largest element. */
	room = parser->buffer_size;
	if (room < WEBM_BUFFER_FIRST)
		room = WEBM_BUFFER_FIRST;

	/* Doubles until the bytes fit. */
	while (room < size)
		room *= 2U;

	/* Holds it at the largest element. */
	if (room > MEDIA_FRAGMENTS_BOX_MAX)
		room = MEDIA_FRAGMENTS_BOX_MAX;

	/* More than the largest element cannot be kept. */
	if (room < size)
		return EFBIG;

	/* The larger buffer, with what was kept. */
	larger = realloc(parser->buffer, room);
	if (larger == NULL)
		return ENOMEM;

	/* The buffer is the larger one from here on. */
	parser->buffer = larger;
	parser->buffer_size = room;

	/* Succeeded: the buffer holds size bytes. */
	return 0;
}

/*
 * Reads an element that is whole.
 */
static int
webm_kept(
	struct media_webm_stream *parser,
	const unsigned char *data,
	size_t size,
	const struct media_fragments_callbacks *callbacks)
{
	struct mf_mkv_group group;
	uint64_t ticks;
	unsigned doctype;
	int error;

	/* The EBML header: only WebM, and a Segment follows. */
	if (parser->keep_id == MKV_EBML) {
		doctype = mf_mkv_doctype(data, size);
		if (doctype != MKV_DOCTYPE_WEBM)
			return EINVAL;

		/* A Segment has to follow. */
		parser->reading_init = 0;
		parser->level = WEBM_OPENED;

		/* Succeeded: the header is a WebM one. */
		return 0;
	}

	/* The Info of the initialization segment. */
	if (parser->keep_id == MKV_INFO) {
		error = mf_mkv_info(data, size, &parser->new_scale, &parser->new_duration_us);
		if (error != 0)
			return EINVAL;

		/* The Tracks may follow. */
		parser->have_info = 1;

		/* Succeeded: the Info is read. */
		return 0;
	}

	/* Its Tracks, which complete it. */
	if (parser->keep_id == MKV_TRACKS) {
		error = webm_init(parser, data, size, callbacks);
		return error;
	}

	/* The cluster's time, held at the largest a signed time holds. */
	if (parser->keep_id == MKV_TIMECODE) {
		ticks = mf_mkv_uint(data, size);
		if (ticks > (uint64_t)INT64_MAX)
			ticks = (uint64_t)INT64_MAX;

		/* The cluster's blocks are timed from it. */
		parser->cluster_time = (int64_t)ticks;
		parser->has_time = 1;

		/* Succeeded: the time is taken. */
		return 0;
	}

	/* A SimpleBlock. */
	if (parser->keep_id == MKV_SIMPLEBLOCK) {
		error = webm_block(parser, data, size, NULL, callbacks);
		return error;
	}

	/* A BlockGroup, which gives nothing without a Block. */
	mf_mkv_group(data, size, &group);
	if (group.size == 0)
		return 0;

	/* Its block, with what the group says of it. */
	error = webm_block(parser, data + group.start, group.size, &group, callbacks);
	if (error != 0)
		return error;

	/* Succeeded: the element is read. */
	return 0;
}

/*
 * Completes an initialization segment with its Tracks: one the same as the
 * latest changes nothing but is called back again, a different one replaces
 * the tracks and makes a new generation.
 */
static int
webm_init(
	struct media_webm_stream *parser,
	const unsigned char *data,
	size_t size,
	const struct media_fragments_callbacks *callbacks)
{
	struct mf_mkv_track entries[MEDIA_FRAGMENTS_TRACK_MAX];
	unsigned char *copy;
	unsigned count;
	unsigned slot;
	int same;
	int compared;
	int error;

	/* Whether it is the same as the latest: the tick, the duration and the Tracks' bytes. */
	parser->reading_init = 0;
	same = 0;
	if (parser->has_init &&
	    parser->new_scale == parser->scale &&
	    parser->new_duration_us == parser->duration_us &&
	    parser->tracks_size == size) {
		compared = 0;
		if (size != 0)
			compared = memcmp(parser->tracks_copy, data, size);

		/* Equal bytes make it the same. */
		if (compared == 0)
			same = 1;
	}

	/* The same: the tracks stay and the generation is the same. */
	if (same) {
		error = webm_announce(parser, callbacks);
		return error;
	}

	/* The tracks, read into a scratch table so that a refusal leaves the latest segment alone. */
	error = webm_read_tracks(data, size, entries, &count);
	if (error != 0)
		return error;

	/* A copy of the Tracks to compare the next with. */
	copy = malloc(size == 0 ? 1U : size);
	if (copy == NULL) {
		webm_free_entries(entries, count);
		return ENOMEM;
	}

	/* The bytes of the Tracks. */
	if (size != 0)
		memcpy(copy, data, size);

	/* The new segment replaces the latest. */
	webm_free_entries(parser->entries, parser->track_count);
	free(parser->tracks_copy);
	memset(parser->tracks, 0, sizeof(parser->tracks));
	for (slot = 0; slot < count; slot++) {
		parser->entries[slot] = entries[slot];
		parser->tracks[slot].info = entries[slot].info;
		parser->tracks[slot].id = (uint32_t)entries[slot].number;
		parser->tracks[slot].delay_us = entries[slot].delay_us;
	}

	/* The rest of the new segment. */
	parser->track_count = count;
	parser->scale = parser->new_scale;
	parser->duration_us = parser->new_duration_us;
	parser->tracks_copy = copy;
	parser->tracks_size = size;
	parser->has_init = 1;
	parser->generation++;

	/* The caller learns of the tracks. */
	error = webm_announce(parser, callbacks);
	if (error != 0)
		return error;

	/* Succeeded: the segment is the latest and the caller knows it. */
	return 0;
}

/*
 * Reads the video and sound tracks of a Tracks element into entries (room
 * for MEDIA_FRAGMENTS_TRACK_MAX).  On an error nothing is left to free.
 */
static int
webm_read_tracks(
	const unsigned char *data,
	size_t size,
	struct mf_mkv_track *entries,
	unsigned *count)
{
	struct mf_mkv_track entry;
	const unsigned char *value;
	size_t offset;
	size_t length;
	uint32_t id;
	int error;

	/* Each entry. */
	*count = 0;
	offset = 0;
	for (;;) {
		/* The next child. */
		error = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (error == ENODATA)
			break;

		/* A damaged one is the stream's fault. */
		if (error != 0) {
			webm_free_entries(entries, *count);
			return EINVAL;
		}

		/* Only the track entries matter. */
		if (id != MKV_TRACKENTRY)
			continue;

		/* The entry. */
		error = mf_mkv_track_entry(value, length, &entry);
		if (error != 0) {
			webm_free_entries(entries, *count);
			return error;
		}

		/* One without a number keeps nothing and is left out. */
		if (entry.number == 0)
			continue;

		/* Only pictures and sound are served. */
		if (entry.info.kind != MEDIA_TRACK_VIDEO && entry.info.kind != MEDIA_TRACK_AUDIO) {
			free((void *)entry.info.private_data);
			continue;
		}

		/* More tracks than the parser serves. */
		if (*count == MEDIA_FRAGMENTS_TRACK_MAX) {
			free((void *)entry.info.private_data);
			webm_free_entries(entries, *count);
			return ENOTSUP;
		}

		/* The track is taken. */
		entries[*count] = entry;
		(*count)++;
	}

	/* A segment without a track has nothing to play. */
	if (*count == 0)
		return ENOTSUP;

	/* Succeeded: the tracks are read. */
	return 0;
}

/* Frees the private data of count tracks. */
static void
webm_free_entries(
	struct mf_mkv_track *entries,
	unsigned count)
{
	unsigned slot;

	/* Each track's copy. */
	for (slot = 0; slot < count; slot++) {
		free((void *)entries[slot].info.private_data);
		entries[slot].info.private_data = NULL;
	}
}

/*
 * Calls back with the latest initialization segment.
 */
static int
webm_announce(
	struct media_webm_stream *parser,
	const struct media_fragments_callbacks *callbacks)
{
	struct media_fragments_init init;
	int error;

	/* The tracks, the length and the generation. */
	init.tracks = parser->tracks;
	init.count = parser->track_count;
	init.duration_us = parser->duration_us;
	init.generation = parser->generation;
	error = callbacks->init(callbacks->context, &init);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the tracks. */
	return 0;
}

/*
 * Reads a block (the data of a SimpleBlock or of the Block of a
 * BlockGroup, which group then is) and calls back with its frames.
 */
static int
webm_block(
	struct media_webm_stream *parser,
	const unsigned char *data,
	size_t size,
	const struct mf_mkv_group *group,
	const struct media_fragments_callbacks *callbacks)
{
	struct mf_mkv_block *block;
	int64_t time_us;
	int64_t block_us;
	int64_t duration_us;
	int64_t tick;
	unsigned slot;
	int key;
	int error;

	/* The block's head and frames. */
	block = &parser->block;
	error = mf_mkv_block(data, size, block);
	if (error != 0)
		return EINVAL;

	/* The track it names. */
	for (slot = 0; slot < parser->track_count; slot++) {
		if (parser->entries[slot].number == block->number)
			break;
	}

	/* A block of another track is passed over. */
	if (slot == parser->track_count)
		return 0;

	/*
	 * A track's blocks come in the order of their times.  The order between
	 * tracks is not looked at: muxers may put a block of one track a
	 * millisecond or so before an earlier one of another.
	 */
	tick = mf_mkv_add(parser->cluster_time, block->relative);
	if (parser->has_tick[slot] && tick < parser->tick[slot])
		return EINVAL;

	/* It is the track's latest block. */
	parser->has_tick[slot] = 1;
	parser->tick[slot] = tick;

	/* The block's presentation time. */
	error = mf_mkv_block_time(parser->scale, parser->cluster_time, block->relative, &time_us);
	if (error != 0)
		return EINVAL;

	/* A keyframe, and the BlockDuration of a block of one frame (-1 for none). */
	key = 0;
	block_us = -1;
	if (group == NULL) {
		if ((block->flags & MKV_FLAG_KEYFRAME) != 0U)
			key = 1;
	} else {
		key = group->key;
		if (group->has_duration &&
		    block->count == 1U &&
		    group->duration <= (uint64_t)INT64_MAX) {
			duration_us = mf_mkv_ticks_us(parser->scale, (int64_t)group->duration);
			if (duration_us <= WEBM_DURATION_MAX_US)
				block_us = duration_us;
		}
	}

	/* Each frame. */
	error = webm_frames(parser, data, slot, key, time_us, block_us, callbacks);
	if (error != 0)
		return error;

	/* Succeeded: every frame is handed out. */
	return 0;
}

/*
 * Calls back with each frame of the block read, which lies at data, of the
 * track in slot.
 */
static int
webm_frames(
	struct media_webm_stream *parser,
	const unsigned char *data,
	unsigned slot,
	int key,
	int64_t time_us,
	int64_t block_us,
	const struct media_fragments_callbacks *callbacks)
{
	struct media_coded_frame frame;
	const unsigned char *bytes;
	uint64_t elapsed_ns;
	uint64_t frame_ns;
	size_t size;
	unsigned i;
	int error;

	/* Each frame starts after the lengths of the ones before it. */
	bytes = data + parser->block.offset;
	elapsed_ns = 0;
	for (i = 0; i < parser->block.count; i++) {
		size = parser->block.sizes[i];
		frame_ns = mf_mkv_frame_ns(&parser->entries[slot], bytes, size);

		/* A frame of no bytes only takes its time. */
		if (size != 0) {
			frame.track = slot;
			frame.generation = parser->generation;
			frame.pts_us = mf_mkv_add(time_us, (int64_t)(elapsed_ns / 1000U));
			frame.dts_us = frame.pts_us;
			frame.duration_us = (int64_t)(frame_ns / 1000U);
			if (block_us >= 0)
				frame.duration_us = block_us;

			/* The rest of the frame. */
			frame.keyframe = key;
			frame.data = bytes;
			frame.size = size;
			error = callbacks->frame(callbacks->context, &frame);
			if (error != 0)
				return error;
		}

		/* The next frame follows. */
		elapsed_ns += frame_ns;
		bytes += size;
	}

	/* Succeeded: the block's frames are handed out. */
	return 0;
}
