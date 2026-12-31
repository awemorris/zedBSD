/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stores of Media Source Extensions (page/mse.h): a MediaSource's,
 * its SourceBuffers' track buffers, and the feed a media engine reads.
 *
 * An append gives its bytes to the push parser of the buffer's container,
 * fragmented MP4 or WebM (outside the source's lock), collects the coded
 * frames the parser calls back with and then, under the lock, runs the
 * coded frame processing of the segments mode over them.  A track buffer is an array of frames in decode order.
 * A WebM block of pictures need not say how long it lasts: its frame is
 * held until the next one of the same cluster gives it its length by its
 * time, or until the segment or the stream ends.
 * A frame is one allocation (its head and its bytes) that the feed hands
 * to the engine as a hold: a frame removed while it is held is freed at
 * its release.
 *
 * Two kinds of state live in a SourceBuffer.  What the engine's thread
 * reads (the track buffers, the table of generations, the latest
 * generation) is changed only under the source's lock.  What only the
 * appending thread uses (the counts of the first initialization segment,
 * the slots, the shift, the generation now being appended) needs no lock.
 */

#include "base/base.h"
#include "base/ranges.h"
#include "base/thread.h"
#include "page/mse.h"
#include "userland/desktop/mediafile/fragments.h"
#include "userland/desktop/mediafile/mediafile.h"
#include "userland/desktop/mediafile/webm-stream.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of track buffer of a SourceBuffer: the index in its tracks. */
#define MSE_KIND_VIDEO		0U
#define MSE_KIND_AUDIO		1U
#define MSE_KINDS		2U

/*
 * The deepest reorder of a stream (how far a frame's presentation time
 * may lie from its decode time), in microseconds.  The search for the
 * frames an incoming frame overlaps looks at this much around it in
 * decode order; a stream that reorders by more than this is not served.
 */
#define MSE_REORDER_US		((int64_t)10000000)

/* The smallest slack of a track buffer's buffered ranges, in microseconds. */
#define MSE_SLACK_MIN_US	((int64_t)1000)

/* The largest time kept in microseconds (an offset or a window beyond it is clamped), far below overflow. */
#define MSE_US_LIMIT		(INT64_MAX / 4)

/* How much an Opus decoder needs before the time it starts at to have converged (RFC 7845 4.6: 80 ms). */
#define MSE_OPUS_PREROLL_US	((int64_t)80000)

/* How long a frame of pictures lasts when nothing says and no frame before it did: a thirtieth of a second. */
#define MSE_HELD_DURATION_US	((int64_t)33333)

/* The frames' array of a track buffer first has room for this many. */
#define MSE_FRAMES_FIRST	256U

/*
 * One coded frame of a track buffer.
 *
 * The head and the frame's bytes are one allocation.  A frame lives in
 * its track buffer until it is removed; while the feed holds it (refs)
 * it outlives that, and the last release frees it.
 */
struct mse_frame {
	uint64_t serial;		/* order of insertion in its buffer, from 1 */
	uint64_t generation;		/* the feed's generation of its init (the table's entry) */
	unsigned kind;			/* MSE_KIND_*: taken when it was parsed */
	int32_t delay_us;		/* its init's codec delay (at most 10 s), taken off the times the feed hands over */
	int64_t shift_us;		/* its init's edit list shift, taken when it was parsed */
	int64_t dts;			/* microseconds, after the shift and the offset */
	int64_t pts;
	int64_t duration;
	int key;
	unsigned refs;			/* holds the feed gave out */
	int removed;			/* out of its track buffer; freed at the last release */
	int32_t preroll_us;		/* how much before a time the reading has to start (Opus), else 0 */
	size_t size;
	unsigned char bytes[];
};

/*
 * A track buffer: the frames of one kind of one SourceBuffer, the state
 * the coded frame processing keeps between frames, the buffered ranges
 * made from them, and where the feed has read to.
 */
struct mse_track {
	struct mse_frame **frames;	/* dts ascending */
	size_t count;
	size_t capacity;
	int present;			/* the buffer's init has a track of this kind */
	int last_dts_set;
	int64_t last_dts;
	int64_t last_duration;
	int highest_set;
	int64_t highest_end;
	int back_set;			/* the track has a frame, and back_end is the largest end of its frames */
	int64_t back_end;
	int need_rap;
	int64_t max_duration;		/* the largest duration seen (the slack) */
	int dirty;			/* the frames changed since ranges was made */
	struct wb_ranges ranges;	/* buffered, made again when dirty */
	int cursor_set;			/* the feed's reading: the last frame given */
	int64_t cursor_dts;
	int64_t cursor_duration;
	uint64_t cursor_serial;
};

/*
 * One initialization segment's tracks as the feed names them: a
 * generation, which an initialization segment the same in its tracks as an
 * entry's takes again.  The table keeps them all until the buffer ends
 * (the engine reads the tracks' private_data until it is closed).
 */
struct mse_generation {
	uint64_t generation;
	int has[2];
	struct media_track tracks[2];
	unsigned char *data[2];		/* the copies of the tracks' private_data */
	double duration;
};

/* The times an append applies to its frames, in microseconds. */
struct mse_limits {
	int64_t offset;
	int64_t window_start;
	int64_t window_end;
};

/*
 * One SourceBuffer's store.
 *
 * The fields in the last group are read and written by the appending
 * thread alone, with no lock; the others change only under the source's
 * lock.
 */
struct mse_buffer {
	struct mse_source *source;
	struct media_fragments *mp4;	/* the parser of its container: one of mp4 and webm is not NULL */
	struct media_webm_stream *webm;
	unsigned container;		/* MSE_CONTAINER_*: what the parser reads */
	size_t quota;
	size_t bytes;
	struct mse_track tracks[2];	/* [0] video, [1] audio */
	struct mse_generation *generations;
	size_t generation_count;
	size_t generation_capacity;
	uint64_t next_generation;
	uint64_t latest_generation;	/* under the lock: the entry of the latest init, for track(kind, 0) */
	struct mse_buffer *next;

	/* The parse side. */
	int has_init;
	int pending_init;		/* the next segment must be an initialization segment (before the first one, and after changeType) */
	unsigned first_video_count;
	unsigned first_audio_count;
	unsigned slot[2];		/* each kind's index among the init's tracks */
	int64_t shift_us[2];		/* of the latest init */
	int64_t delay_us[2];		/* of the latest init */
	int64_t preroll_us[2];		/* of the latest init's codecs */
	uint64_t current_generation;	/* the feed's generation of the latest init */
	uint64_t next_serial;

	/* A WebM frame of pictures waiting for its length (NULL none), and what gives it. */
	struct mse_frame *held;
	uint64_t held_cluster;		/* the cluster it is of */
	struct mse_limits held_limits;	/* the times of the append it is left after */
	int64_t held_duration;		/* the length the latest frame of pictures had (0: none yet) */
};

/*
 * One MediaSource's store.
 *
 * The lock guards the list of buffers, ended, the engine, the feed's
 * buffers and everything the engine's thread reads in the buffers.
 */
struct mse_source {
	struct wb_mutex lock;
	struct mse_buffer *buffers;	/* in the order added */
	unsigned count;
	int ended;
	struct media_engine *engine;	/* kicked; NULL none */
	struct mse_buffer *feed_buffers[2];	/* chosen by mse_source_feed */
};

/*
 * What one append needs of its caller while the parser calls back: the
 * buffer and the append's record, and the frames collected so far.
 */
struct mse_parse {
	struct mse_buffer *buffer;
	struct mse_append *append;
	struct mse_frame **frames;
	size_t count;
	size_t capacity;
};

/* A frame's span of presentation time, for making the buffered ranges. */
struct mse_span {
	int64_t start;
	int64_t end;
};

static int64_t mse_us(double seconds);
static int mse_parser_create(unsigned container, struct media_fragments **mp4, struct media_webm_stream **webm);
static int mse_parser_append(struct mse_buffer *buffer, const unsigned char *bytes, size_t length, const struct media_fragments_callbacks *callbacks);
static int mse_parser_in_segment(const struct mse_buffer *buffer);
static void mse_parser_reset(struct mse_buffer *buffer);
static void mse_parser_destroy(struct mse_buffer *buffer);
static unsigned mse_kind_of(unsigned media_kind);
static int mse_fits(const struct mse_buffer *buffer, size_t incoming);
static int64_t mse_track_slack(const struct mse_track *track);
static void mse_track_back_scan(struct mse_track *track);
static size_t mse_track_upper(const struct mse_track *track, int64_t dts);
static size_t mse_track_gop_end(const struct mse_track *track, size_t from);
static size_t mse_track_latest(const struct mse_track *track);
static void mse_track_take(struct mse_buffer *buffer, struct mse_track *track, size_t from, size_t to);
static void mse_track_free(struct mse_buffer *buffer, struct mse_track *track);
static int mse_track_rebuild(struct mse_track *track);
static int mse_track_insert(struct mse_buffer *buffer, struct mse_track *track, struct mse_frame *frame);
static void mse_track_remove_overlap(struct mse_buffer *buffer, struct mse_track *track, unsigned kind, int64_t pts, int64_t duration);
static void mse_buffer_discontinuity(struct mse_buffer *buffer);
static int mse_track_erase(struct mse_buffer *buffer, struct mse_track *track, int64_t start, int64_t end, int64_t duration, int *lost_last);
static int mse_process_frame(struct mse_buffer *buffer, struct mse_frame *frame, const struct mse_limits *limits, int *inserted);
static int mse_parse_init(void *context, const struct media_fragments_init *init);
static int mse_parse_frame(void *context, const struct media_coded_frame *frame);
static int mse_parse_video(struct mse_parse *parse, struct mse_frame *frame);
static int mse_parse_keep(struct mse_parse *parse, struct mse_frame *frame);
static int mse_parse_flush(struct mse_parse *parse);
static struct mse_frame *mse_held_take(struct mse_buffer *buffer, int64_t length);
static int mse_tracks_equal(const struct media_track *a, const struct media_track *b);
static int mse_generation_find(const struct mse_buffer *buffer, const int has[2], const struct media_track *tracks[2], uint64_t *generation);
static int mse_generation_add(struct mse_buffer *buffer, const int has[2], const struct media_track *tracks[2], double duration, uint64_t *generation);
static int mse_buffer_ranges_locked(struct mse_buffer *buffer, struct wb_ranges *out);
static int mse_highest_end(struct mse_source *source, int64_t *highest);
static void mse_evict_front(struct mse_buffer *buffer, struct mse_track *track, size_t incoming, double position);
static void mse_evict_back(struct mse_buffer *buffer, struct mse_track *track, size_t incoming, double position);
static int mse_feed_track(void *context, unsigned kind, uint64_t generation, uint64_t *actual, struct media_track *track);
static int mse_feed_read(void *context, unsigned kind, struct media_packet *packet, uint64_t *generation, void **hold);
static void mse_feed_release(void *context, void *hold);
static int mse_feed_seek(void *context, int64_t time_us, int64_t *start_us);
static size_t mse_find_frame(const struct mse_track *track, int64_t time, int after);
static size_t mse_preroll_start(const struct mse_track *track, size_t at, int64_t time);
static int mse_compare_span(const void *a, const void *b);

/*
 * Makes a MediaSource's store.
 *
 * The lock is made here, so a program without threads cannot make a store
 * (ENOTSUP from the lock is returned as it is).
 */
int
mse_source_create(
	struct mse_source **source)
{
	struct mse_source *made;
	int error;

	/* Refuses a missing place for the store. */
	if (source == NULL)
		return EINVAL;
	*source = NULL;

	/* Allocates the store. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Makes the lock the engine's thread and the caller's meet at. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Succeeded: the store is made with no buffer. */
	*source = made;
	return 0;
}

/*
 * Destroys a MediaSource's store with all its buffers.
 *
 * The engine must be closed (set_engine(NULL) done) first; this does not
 * look at it.
 */
void
mse_source_destroy(
	struct mse_source *source)
{
	struct mse_buffer *buffer;

	/* A missing store is nothing to destroy. */
	if (source == NULL)
		return;

	/* Takes the buffers away one by one. */
	for (;;) {
		buffer = source->buffers;
		if (buffer == NULL)
			break;
		mse_buffer_remove(source, buffer);
	}

	/* Frees the store itself. */
	wb_mutex_destroy(&source->lock);
	free(source);
}

/*
 * Adds a SourceBuffer's store to a MediaSource's.
 *
 * The buffer is made without a lock (nothing sees it yet) and put at the
 * end of the list under the lock.
 */
int
mse_buffer_add(
	struct mse_source *source,
	size_t quota,
	struct mse_buffer **buffer)
{
	struct mse_buffer *made;
	struct mse_buffer *last;
	unsigned kind;
	int error;

	/* Refuses missing arguments. */
	if (source == NULL || buffer == NULL)
		return EINVAL;
	*buffer = NULL;

	/* Refuses a buffer beyond the most a source has (the list is read under the lock). */
	wb_mutex_lock(&source->lock);

	if (source->count >= MSE_BUFFERS_MAX) {
		wb_mutex_unlock(&source->lock);
		return ENOSPC;
	}

	wb_mutex_unlock(&source->lock);

	/* Allocates the buffer. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Makes the parser of its byte stream: a buffer starts with fragmented MP4. */
	error = mse_parser_create(MSE_CONTAINER_MP4, &made->mp4, &made->webm);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Starts the buffer's state: its owner, its room, its numbering and its tracks' state before any frame. */
	made->source = source;
	made->quota = quota;
	made->next_generation = 1U;
	made->next_serial = 1U;
	made->pending_init = 1;
	for (kind = 0; kind < MSE_KINDS; kind++) {
		wb_ranges_init(&made->tracks[kind].ranges);
		made->tracks[kind].need_rap = 1;
	}

	/* Puts the buffer at the end of the source's list. */
	wb_mutex_lock(&source->lock);

	if (source->buffers == NULL) {
		source->buffers = made;
	} else {
		last = source->buffers;
		while (last->next != NULL)
			last = last->next;
		last->next = made;
	}
	source->count++;

	wb_mutex_unlock(&source->lock);

	/* Succeeded: the buffer is added. */
	*buffer = made;
	return 0;
}

/*
 * Removes a SourceBuffer's store from its MediaSource's and frees it.
 *
 * The source's engine is closed first, so no hold is out; a frame still
 * held is marked removed and freed at its release.
 */
void
mse_buffer_remove(
	struct mse_source *source,
	struct mse_buffer *buffer)
{
	struct mse_buffer **link;
	unsigned kind;
	size_t i;

	/* A missing buffer is nothing to remove. */
	if (source == NULL || buffer == NULL)
		return;

	/* Takes it out of the list and out of the feed's choice. */
	wb_mutex_lock(&source->lock);

	link = &source->buffers;
	while (*link != NULL && *link != buffer)
		link = &(*link)->next;
	if (*link == buffer) {
		*link = buffer->next;
		source->count--;
	}
	for (kind = 0; kind < MSE_KINDS; kind++) {
		if (source->feed_buffers[kind] == buffer)
			source->feed_buffers[kind] = NULL;
	}

	wb_mutex_unlock(&source->lock);

	/* Frees what it owns; nothing else reaches it now. */
	mse_parser_destroy(buffer);
	free(buffer->held);
	for (kind = 0; kind < MSE_KINDS; kind++) {
		mse_track_free(buffer, &buffer->tracks[kind]);
		wb_ranges_release(&buffer->tracks[kind].ranges);
	}
	for (i = 0; i < buffer->generation_count; i++) {
		free(buffer->generations[i].data[MSE_KIND_VIDEO]);
		free(buffer->generations[i].data[MSE_KIND_AUDIO]);
	}
	free(buffer->generations);
	free(buffer);
}

/*
 * Makes room for incoming bytes before an append (coded frame eviction).
 *
 * The groups of frames that end at or before the position and either lie
 * in a buffered range that does not hold the position or were read by the
 * feed already go first, from the front.  Then the groups after the
 * position go, from the far end back to the group appended to last, which
 * stays: the next append may go on with it.  Where nothing is buffered at
 * the position, what the element waits for is what comes, so the groups
 * after the position up to that one go too.  What was removed stays
 * removed when the room is not enough.
 */
int
mse_buffer_evict(
	struct mse_buffer *buffer,
	size_t incoming,
	double position)
{
	struct mse_source *source;
	unsigned kind;
	int fits;

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;
	source = buffer->source;

	/* A position that is not a time counts as the start. */
	if (!(position > 0.0))
		position = 0.0;

	wb_mutex_lock(&source->lock);

	/* Nothing to remove when the incoming bytes fit. */
	fits = mse_fits(buffer, incoming);
	if (fits) {
		wb_mutex_unlock(&source->lock);
		return 0;
	}

	/* From the front: the played and the left-behind groups of each kind. */
	for (kind = 0; kind < MSE_KINDS && !fits; kind++) {
		mse_evict_front(buffer, &buffer->tracks[kind], incoming, position);
		fits = mse_fits(buffer, incoming);
	}

	/* From the far end: the groups after the position. */
	for (kind = 0; kind < MSE_KINDS && !fits; kind++) {
		mse_evict_back(buffer, &buffer->tracks[kind], incoming, position);
		fits = mse_fits(buffer, incoming);
	}

	wb_mutex_unlock(&source->lock);

	/* Not enough room even now: the append cannot be made. */
	if (!fits)
		return ENOSPC;

	/* Succeeded: the incoming bytes fit. */
	return 0;
}

/*
 * Appends bytes to a SourceBuffer's store.
 *
 * The parse runs outside the lock and the frames it calls back with are
 * kept aside; then, under the lock, they go through the coded frame
 * processing.  A frame parsed before an error is processed before the
 * error is returned.
 */
int
mse_buffer_append(
	struct mse_buffer *buffer,
	const unsigned char *bytes,
	size_t length,
	struct mse_append *append)
{
	struct mse_source *source;
	struct mse_parse parse;
	struct media_fragments_callbacks callbacks;
	struct mse_limits limits;
	size_t i;
	int parse_error;
	int process_error;
	int inserted;
	int any;
	int in_segment;
	int offset_finite;
	int window_open;

	/* Refuses missing arguments and ones that are not times. */
	if (buffer == NULL || append == NULL)
		return EINVAL;
	if (bytes == NULL && length > 0U)
		return EINVAL;
	offset_finite = isfinite(append->timestamp_offset);
	if (!offset_finite)
		return EINVAL;
	if (!(append->window_start >= 0.0))
		return EINVAL;
	if (!(append->window_end > append->window_start))
		return EINVAL;
	source = buffer->source;

	/* The outputs start empty. */
	append->flags = 0;
	append->init_duration = 0.0;
	append->width = 0;
	append->height = 0;

	/* The times the frames get: the offset and the append window in microseconds. */
	limits.offset = mse_us(append->timestamp_offset);
	limits.window_start = mse_us(append->window_start);
	window_open = isinf(append->window_end);
	if (window_open)
		limits.window_end = INT64_MAX;
	else
		limits.window_end = mse_us(append->window_end);

	/* Parses the bytes, collecting the frames; the init callback fills the append's outputs. */
	memset(&parse, 0, sizeof(parse));
	parse.buffer = buffer;
	parse.append = append;
	callbacks.context = &parse;
	callbacks.init = mse_parse_init;
	callbacks.frame = mse_parse_frame;
	parse_error = mse_parser_append(buffer, bytes, length, &callbacks);

	/*
	 * A frame held after the append is processed with this append's times.
	 * Where the parser is out of a media segment nothing later can give it
	 * its length, so it goes with the frames parsed; after an error the
	 * reset drops it.
	 */
	in_segment = mse_parser_in_segment(buffer);
	if (buffer->held != NULL)
		buffer->held_limits = limits;
	if (parse_error == 0 && in_segment == 0)
		parse_error = mse_parse_flush(&parse);

	/* Runs the coded frame processing over the frames that were parsed, whatever the parse reported. */
	process_error = 0;
	any = 0;
	wb_mutex_lock(&source->lock);

	for (i = 0; i < parse.count; i++) {
		/* A frame that failed leaves the rest to be freed unprocessed. */
		if (process_error != 0) {
			free(parse.frames[i]);
			continue;
		}
		inserted = 0;
		process_error = mse_process_frame(buffer, parse.frames[i], &limits, &inserted);
		if (inserted)
			any = 1;
	}

	/* Tells the engine that frames came. */
	if (any && source->engine != NULL)
		media_engine_kick(source->engine);

	wb_mutex_unlock(&source->lock);
	free(parse.frames);

	/* Reports what the append did. */
	if (any)
		append->flags |= MSE_APPEND_FRAMES;

	/* And whether the parser is within a media segment after it. */
	if (in_segment != 0)
		append->flags |= MSE_APPEND_IN_SEGMENT;

	/* The parser's error comes first; the caller resets after either. */
	if (parse_error != 0)
		return parse_error;
	if (process_error != 0)
		return process_error;

	/* Succeeded: the bytes were taken. */
	return 0;
}

/*
 * Resets a SourceBuffer's parser (the reset parser state algorithm).
 *
 * The parser drops its unfinished box and leaves its error state; the
 * track buffers forget where the last frame ended and wait for a random
 * access point.
 */
void
mse_buffer_reset(
	struct mse_buffer *buffer)
{
	struct mse_source *source;

	/* A missing buffer is nothing to reset. */
	if (buffer == NULL)
		return;
	source = buffer->source;

	/* The track buffers' state between frames. */
	wb_mutex_lock(&source->lock);

	mse_buffer_discontinuity(buffer);

	wb_mutex_unlock(&source->lock);

	/* The frame waiting for its length is of the segment given up. */
	free(buffer->held);
	buffer->held = NULL;

	/* The parser. */
	mse_parser_reset(buffer);
}

/*
 * Removes coded frames from a SourceBuffer's store (the coded frame
 * removal algorithm).
 *
 * In each track buffer the frames that start in [start, remove end) go,
 * with the frames that depend on them.  The track buffers forget their
 * state between frames only when one lost the frame its last decode time
 * names: a removal that leaves those frames keeps the state, so an append
 * that was cut in the middle of a media segment goes on after it.  (The
 * specification forgets the state at any removal; a stream whose appends
 * end inside a box would then lose the rest of its group of pictures.)
 */
int
mse_buffer_erase(
	struct mse_buffer *buffer,
	double start,
	double end,
	double duration)
{
	struct mse_source *source;
	struct mse_track *track;
	int64_t start_us;
	int64_t end_us;
	int64_t duration_us;
	unsigned kind;
	int lost_last;
	int track_lost;
	int removed;
	int gone;

	/* Refuses a missing buffer and times that are not so. */
	if (buffer == NULL)
		return EINVAL;
	if (!(start >= 0.0))
		return EINVAL;
	if (!(end > start))
		return EINVAL;
	if (!isnan(duration)) {
		if (!(duration > 0.0))
			return EINVAL;
	}
	source = buffer->source;

	/* The times in microseconds; a duration that is not known reaches as far as any frame. */
	start_us = mse_us(start);
	end_us = mse_us(end);
	if (isnan(duration) || isinf(duration))
		duration_us = INT64_MAX;
	else
		duration_us = mse_us(duration);

	wb_mutex_lock(&source->lock);

	/* Each track buffer loses its frames; whether any went and whether the last decode time's frame did are kept. */
	lost_last = 0;
	removed = 0;
	for (kind = 0; kind < MSE_KINDS; kind++) {
		track = &buffer->tracks[kind];
		track_lost = 0;
		gone = mse_track_erase(buffer, track, start_us, end_us, duration_us, &track_lost);
		if (gone > 0)
			removed = 1;
		if (track_lost)
			lost_last = 1;
	}

	/* The state between frames goes when the last frame went. */
	if (lost_last)
		mse_buffer_discontinuity(buffer);

	/* Tells the engine that frames went. */
	if (removed && source->engine != NULL)
		media_engine_kick(source->engine);

	wb_mutex_unlock(&source->lock);

	/* Succeeded: the frames are removed. */
	return 0;
}

/*
 * Resets a SourceBuffer's parser for changeType.
 *
 * It is the reset of the parser, and the next segment has to be an
 * initialization segment.
 */
void
mse_buffer_change_type(
	struct mse_buffer *buffer)
{
	/* A missing buffer is nothing to reset. */
	if (buffer == NULL)
		return;

	/* The parser's reset. */
	mse_buffer_reset(buffer);

	/* A media segment before the next initialization segment is the append error. */
	buffer->pending_init = 1;
}

/*
 * Chooses the container of the bytes appended from now on.
 *
 * A change makes the new parser before the old one goes, so that a failure
 * leaves the buffer as it was; the frames stored stay, and the next segment
 * has to be an initialization segment of the new container.
 */
int
mse_buffer_set_container(
	struct mse_buffer *buffer,
	unsigned container)
{
	struct media_fragments *mp4;
	struct media_webm_stream *webm;
	unsigned parser;
	int error;

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* And a container there is none of. */
	if (container != MSE_CONTAINER_MP4 && container != MSE_CONTAINER_WEBM && container != MSE_CONTAINER_WEBM_VIDEO)
		return EINVAL;

	/* The same container changes nothing. */
	if (container == buffer->container)
		return 0;

	/* The two of WebM are read by one parser. */
	parser = container;
	if (container == MSE_CONTAINER_WEBM_VIDEO)
		parser = MSE_CONTAINER_WEBM;

	/* Makes the parser of the new container. */
	error = mse_parser_create(parser, &mp4, &webm);
	if (error != 0)
		return error;

	/* Takes it in place of the old one. */
	mse_parser_destroy(buffer);
	buffer->mp4 = mp4;
	buffer->webm = webm;
	buffer->container = container;

	/* The track buffers forget their state between frames, and an initialization segment comes first. */
	mse_buffer_change_type(buffer);

	/* Succeeded: the bytes are read as the new container. */
	return 0;
}

/*
 * Tells whether a SourceBuffer's store has had an initialization segment.
 */
int
mse_buffer_has_init(
	const struct mse_buffer *buffer)
{
	/* A missing buffer has none. */
	if (buffer == NULL)
		return 0;

	/* The appending thread's own flag: whether an init was received. */
	return buffer->has_init;
}

/*
 * Gives a SourceBuffer's buffered ranges: the ranges of its tracks, where
 * every kind it has is buffered.
 *
 * The caller's set is emptied first.  Returns 0 or what making the ranges
 * reported (ENOMEM; ENOBUFS when a track has more ranges than a set holds).
 */
int
mse_buffer_ranges(
	struct mse_buffer *buffer,
	struct wb_ranges *ranges)
{
	struct mse_source *source;
	int error;

	/* Refuses missing arguments. */
	if (buffer == NULL || ranges == NULL)
		return EINVAL;
	source = buffer->source;

	/* Makes the ranges under the lock, since they are made from the frames. */
	wb_mutex_lock(&source->lock);

	error = mse_buffer_ranges_locked(buffer, ranges);

	wb_mutex_unlock(&source->lock);

	/* Reports why the ranges could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the ranges are the buffer's. */
	return 0;
}

/*
 * Tells how many bytes a SourceBuffer's store holds (the frames' heads
 * and bytes).
 */
size_t
mse_buffer_bytes(
	struct mse_buffer *buffer)
{
	struct mse_source *source;
	size_t bytes;

	/* A missing buffer holds none. */
	if (buffer == NULL)
		return 0U;
	source = buffer->source;

	wb_mutex_lock(&source->lock);

	bytes = buffer->bytes;

	wb_mutex_unlock(&source->lock);

	/* The bytes the frames take. */
	return bytes;
}

/*
 * Tells whether every SourceBuffer of a MediaSource has an initialization
 * segment and there is at least one.
 */
int
mse_source_ready(
	struct mse_source *source)
{
	struct mse_buffer *buffer;
	int ready;

	/* A missing source is not ready. */
	if (source == NULL)
		return 0;

	wb_mutex_lock(&source->lock);

	/* Ready needs a buffer, and every buffer with its init. */
	ready = 0;
	if (source->buffers != NULL)
		ready = 1;
	for (buffer = source->buffers; buffer != NULL; buffer = buffer->next) {
		if (!buffer->has_init)
			ready = 0;
	}

	wb_mutex_unlock(&source->lock);

	/* Whether the engine may be opened. */
	return ready;
}

/*
 * Gives a MediaSource's buffered ranges (the element's): the ranges every
 * buffer has in common.  After the end of the stream the last range of
 * each buffer is taken as reaching the highest end.
 *
 * The caller's set is emptied first.  Returns 0 or what making the ranges
 * reported (ENOMEM; ENOBUFS).
 */
int
mse_source_ranges(
	struct mse_source *source,
	struct wb_ranges *ranges)
{
	struct mse_buffer *buffer;
	struct wb_ranges common;
	struct wb_ranges own;
	struct wb_ranges meet;
	int64_t highest;
	double highest_seconds;
	int found;
	int first;
	int error;

	/* Refuses missing arguments. */
	if (source == NULL || ranges == NULL)
		return EINVAL;

	/* The three sets the meeting works in. */
	wb_ranges_init(&common);
	wb_ranges_init(&own);
	wb_ranges_init(&meet);
	wb_ranges_clear(ranges);
	error = 0;
	first = 1;

	wb_mutex_lock(&source->lock);

	/* The highest end, which an ended stream's last ranges reach. */
	highest_seconds = 0.0;
	found = mse_highest_end(source, &highest);
	if (found)
		highest_seconds = (double)highest / 1000000.0;

	/* Meets each buffer's ranges with what the buffers before it have. */
	for (buffer = source->buffers; buffer != NULL && error == 0; buffer = buffer->next) {
		error = mse_buffer_ranges_locked(buffer, &own);
		if (error != 0)
			break;

		/* An ended stream's last range reaches the highest end. */
		if (source->ended && own.count > 0U && found && own.items[2U * own.count - 1U] < highest_seconds)
			own.items[2U * own.count - 1U] = highest_seconds;

		/* The first buffer's ranges start the meeting; each later one narrows it. */
		if (first) {
			error = wb_ranges_copy(&own, &common);
			first = 0;
			continue;
		}
		error = wb_ranges_intersect(&common, &own, &meet);
		if (error != 0)
			break;
		error = wb_ranges_copy(&meet, &common);
	}

	wb_mutex_unlock(&source->lock);

	/* Gives the result to the caller when every step worked. */
	if (error == 0)
		error = wb_ranges_copy(&common, ranges);

	wb_ranges_release(&common);
	wb_ranges_release(&own);
	wb_ranges_release(&meet);

	/* Reports why the ranges could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the ranges are the element's (empty without a buffer). */
	return 0;
}

/*
 * Gives the highest end of the frames of a MediaSource (seconds), NaN
 * when there are no frames.
 */
double
mse_source_highest(
	struct mse_source *source)
{
	int64_t highest;
	int found;

	/* A missing source has no frames. */
	if (source == NULL)
		return NAN;

	wb_mutex_lock(&source->lock);

	found = mse_highest_end(source, &highest);

	wb_mutex_unlock(&source->lock);

	/* No frame, no end. */
	if (!found)
		return NAN;

	/* The highest end in seconds. */
	return (double)highest / 1000000.0;
}

/*
 * Gives the highest start (presentation time) of the frames of a
 * MediaSource (seconds), NaN when there are no frames.
 */
double
mse_source_highest_start(
	struct mse_source *source)
{
	struct mse_buffer *buffer;
	struct mse_track *track;
	unsigned kind;
	size_t i;
	int64_t highest;
	int found;

	/* A missing source has no frames. */
	if (source == NULL)
		return NAN;

	wb_mutex_lock(&source->lock);

	/* The largest presentation time of any frame. */
	found = 0;
	highest = 0;
	for (buffer = source->buffers; buffer != NULL; buffer = buffer->next) {
		for (kind = 0; kind < MSE_KINDS; kind++) {
			track = &buffer->tracks[kind];
			for (i = 0; i < track->count; i++) {
				if (!found || track->frames[i]->pts > highest)
					highest = track->frames[i]->pts;
				found = 1;
			}
		}
	}

	wb_mutex_unlock(&source->lock);

	/* No frame, no start. */
	if (!found)
		return NAN;

	/* The highest start in seconds. */
	return (double)highest / 1000000.0;
}

/*
 * Tells a MediaSource's store that its stream ended or goes on, and
 * wakes the engine that waits for frames.
 */
void
mse_source_end(
	struct mse_source *source,
	int ended)
{
	struct mse_buffer *buffer;
	struct mse_frame *frame;
	int inserted;
	int error;

	/* A missing source has no stream. */
	if (source == NULL)
		return;

	wb_mutex_lock(&source->lock);

	/* An ended stream has no frame to give the held ones their lengths: they go in as they are. */
	for (buffer = source->buffers; buffer != NULL && ended != 0; buffer = buffer->next) {
		if (buffer->held == NULL)
			continue;
		frame = mse_held_take(buffer, 0);
		inserted = 0;
		error = mse_process_frame(buffer, frame, &buffer->held_limits, &inserted);
		if (error != 0) {
			/* The frame is freed; the stream ends without it. */
			continue;
		}
	}

	/* The feed answers end-of-data once it has read every frame. */
	source->ended = ended != 0;
	if (source->engine != NULL)
		media_engine_kick(source->engine);

	wb_mutex_unlock(&source->lock);
}

/*
 * Makes a MediaSource's store an engine's feed.
 *
 * The buffer that serves each kind is the first one, in the order added,
 * that has a track of the kind.  Returns ENOENT when no buffer has a track
 * or one has no initialization segment yet.
 */
int
mse_source_feed(
	struct mse_source *source,
	struct media_feed *feed)
{
	struct mse_buffer *buffer;
	struct mse_buffer *chosen[2];
	unsigned kind;

	/* Refuses missing arguments. */
	if (source == NULL || feed == NULL)
		return EINVAL;

	wb_mutex_lock(&source->lock);

	/* Chooses the buffer of each kind; a buffer without its init is not ready to be read. */
	chosen[MSE_KIND_VIDEO] = NULL;
	chosen[MSE_KIND_AUDIO] = NULL;
	for (buffer = source->buffers; buffer != NULL; buffer = buffer->next) {
		if (!buffer->has_init) {
			wb_mutex_unlock(&source->lock);
			return ENOENT;
		}
		for (kind = 0; kind < MSE_KINDS; kind++) {
			if (chosen[kind] == NULL && buffer->tracks[kind].present)
				chosen[kind] = buffer;
		}
	}

	/* A feed with neither kind has nothing to play. */
	if (chosen[MSE_KIND_VIDEO] == NULL && chosen[MSE_KIND_AUDIO] == NULL) {
		wb_mutex_unlock(&source->lock);
		return ENOENT;
	}

	/* Remembers the choice for the feed's calls. */
	source->feed_buffers[MSE_KIND_VIDEO] = chosen[MSE_KIND_VIDEO];
	source->feed_buffers[MSE_KIND_AUDIO] = chosen[MSE_KIND_AUDIO];

	wb_mutex_unlock(&source->lock);

	/* The feed's table: the source is its context. */
	feed->context = source;
	feed->track = mse_feed_track;
	feed->read = mse_feed_read;
	feed->release = mse_feed_release;
	feed->seek = mse_feed_seek;

	/* Succeeded: the feed is the source's. */
	return 0;
}

/*
 * Sets the engine a MediaSource's store kicks (NULL: none).  When this
 * returns with NULL, no kick is under way and none will come.
 */
void
mse_source_set_engine(
	struct mse_source *source,
	struct media_engine *engine)
{
	/* A missing source kicks nothing. */
	if (source == NULL)
		return;

	wb_mutex_lock(&source->lock);

	source->engine = engine;

	wb_mutex_unlock(&source->lock);
}

/*
 * Tells how many bytes the stores of a MediaSource hold.
 */
size_t
mse_source_bytes(
	struct mse_source *source)
{
	struct mse_buffer *buffer;
	size_t bytes;

	/* A missing source holds none. */
	if (source == NULL)
		return 0U;

	wb_mutex_lock(&source->lock);

	/* The sum of the buffers'. */
	bytes = 0U;
	for (buffer = source->buffers; buffer != NULL; buffer = buffer->next)
		bytes += buffer->bytes;

	wb_mutex_unlock(&source->lock);

	/* The bytes all the buffers take. */
	return bytes;
}

/*
 * Turns seconds into microseconds, clamped to a range far from overflow
 * (a time beyond it is a time no stream reaches).
 */
static int64_t
mse_us(
	double seconds)
{
	double limit;

	/* The limit in seconds. */
	limit = (double)MSE_US_LIMIT / 1000000.0;

	/* A time past the limit counts as the limit. */
	if (seconds >= limit)
		return MSE_US_LIMIT;
	if (seconds <= -limit)
		return -MSE_US_LIMIT;

	/* The nearest microsecond. */
	return (int64_t)llround(seconds * 1000000.0);
}

/*
 * Makes the parser of a container (MSE_CONTAINER_*): one of *mp4 and *webm
 * is it, the other NULL.  Returns 0, or ENOMEM (both NULL).
 */
static int
mse_parser_create(
	unsigned container,
	struct media_fragments **mp4,
	struct media_webm_stream **webm)
{
	int error;

	/* None before it is made. */
	*mp4 = NULL;
	*webm = NULL;

	/* The parser of the container asked. */
	if (container == MSE_CONTAINER_WEBM)
		error = media_webm_stream_create(webm);
	else
		error = media_fragments_create(mp4);

	/* Reports a parser that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the parser is made. */
	return 0;
}

/*
 * Appends bytes to a buffer's parser.
 */
static int
mse_parser_append(
	struct mse_buffer *buffer,
	const unsigned char *bytes,
	size_t length,
	const struct media_fragments_callbacks *callbacks)
{
	int error;

	/* The parser of the buffer's container. */
	if (buffer->webm != NULL)
		error = media_webm_stream_append(buffer->webm, bytes, length, callbacks);
	else
		error = media_fragments_append(buffer->mp4, bytes, length, callbacks);

	/* Reports what the parser refused. */
	if (error != 0)
		return error;

	/* Succeeded: the bytes are parsed. */
	return 0;
}

/*
 * Tells whether a buffer's parser is within a media segment.
 */
static int
mse_parser_in_segment(
	const struct mse_buffer *buffer)
{
	int within;

	/* The parser of the buffer's container. */
	if (buffer->webm != NULL)
		within = media_webm_stream_in_segment(buffer->webm);
	else
		within = media_fragments_in_segment(buffer->mp4);

	/* Whether it is. */
	return within;
}

/*
 * Resets a buffer's parser.
 */
static void
mse_parser_reset(
	struct mse_buffer *buffer)
{
	/* The parser of the buffer's container. */
	if (buffer->webm != NULL)
		media_webm_stream_reset(buffer->webm);
	else
		media_fragments_reset(buffer->mp4);
}

/*
 * Frees a buffer's parser.
 */
static void
mse_parser_destroy(
	struct mse_buffer *buffer)
{
	/* Either of the two, the one not made being nothing to destroy. */
	media_webm_stream_destroy(buffer->webm);
	media_fragments_destroy(buffer->mp4);
	buffer->webm = NULL;
	buffer->mp4 = NULL;
}

/*
 * Gives the index of the track buffer of a media track kind
 * (MEDIA_TRACK_VIDEO or MEDIA_TRACK_AUDIO), or MSE_KINDS for another.
 */
static unsigned
mse_kind_of(
	unsigned media_kind)
{
	/* The video's buffer. */
	if (media_kind == MEDIA_TRACK_VIDEO)
		return MSE_KIND_VIDEO;

	/* The audio's buffer. */
	if (media_kind == MEDIA_TRACK_AUDIO)
		return MSE_KIND_AUDIO;

	/* A kind the feed does not have. */
	return MSE_KINDS;
}

/*
 * Tells whether incoming more bytes fit in a buffer's quota.
 */
static int
mse_fits(
	const struct mse_buffer *buffer,
	size_t incoming)
{
	/* A buffer over its quota (frames were appended without room made) has no room. */
	if (buffer->bytes > buffer->quota)
		return 0;

	/* The room that is left against the incoming bytes, without overflow. */
	if (incoming > buffer->quota - buffer->bytes)
		return 0;

	/* The incoming bytes fit. */
	return 1;
}

/*
 * Gives the slack of a track buffer (microseconds): the gap between two
 * frames that still counts as no gap, twice the longest frame seen and at
 * least a millisecond.
 */
static int64_t
mse_track_slack(
	const struct mse_track *track)
{
	int64_t slack;

	/* Twice the longest frame, not less than the floor. */
	slack = 2 * track->max_duration;
	if (slack < MSE_SLACK_MIN_US)
		slack = MSE_SLACK_MIN_US;

	/* The slack. */
	return slack;
}

/*
 * Finds the index of the first frame of a track buffer whose decode time
 * is above dts (the track's count when there is none).
 */
static size_t
mse_track_upper(
	const struct mse_track *track,
	int64_t dts)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Binary search of the frames, which are in decode order. */
	low = 0;
	high = track->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (track->frames[middle]->dts <= dts)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The first frame above dts. */
	return low;
}

/*
 * Finds where the group of frames that starts at from ends: the first key
 * frame after it (the track's count when there is none).  A group is a
 * key frame and the frames that depend on it, in decode order.
 */
static size_t
mse_track_gop_end(
	const struct mse_track *track,
	size_t from)
{
	size_t i;

	/* Up to the next frame a decoder can start at. */
	i = from + 1U;
	while (i < track->count && !track->frames[i]->key)
		i++;

	/* The end of the group. */
	return i;
}

/*
 * Finds the index of the frame of a track buffer that was put in last (the
 * track's count when it has none).
 */
static size_t
mse_track_latest(
	const struct mse_track *track)
{
	size_t latest;
	size_t i;

	/* The serials go up with each frame put in. */
	latest = 0;
	for (i = 1; i < track->count; i++) {
		if (track->frames[i]->serial > track->frames[latest]->serial)
			latest = i;
	}

	/* The frame (0 is also the count of a track of no frame). */
	return latest;
}

/*
 * Takes frames from..to-1 out of a track buffer.  A frame the feed holds is
 * marked removed and freed at its release; the others are freed now.
 */
static void
mse_track_take(
	struct mse_buffer *buffer,
	struct mse_track *track,
	size_t from,
	size_t to)
{
	struct mse_frame *frame;
	size_t i;
	int back_lost;

	/* Gives back the frames' bytes to the buffer's account and lets the frames go. */
	back_lost = 0;
	for (i = from; i < to; i++) {
		frame = track->frames[i];
		if (track->back_set && frame->pts + frame->duration >= track->back_end)
			back_lost = 1;
		buffer->bytes -= sizeof(struct mse_frame) + frame->size;
		if (frame->refs == 0U)
			free(frame);
		else
			frame->removed = 1;
	}

	/* Closes the gap in the array. */
	memmove(track->frames + from, track->frames + to, (track->count - to) * sizeof(track->frames[0]));
	track->count -= to - from;

	/* The largest end is found again when a frame that held it went. */
	if (back_lost)
		mse_track_back_scan(track);

	/* The buffered ranges have to be made again. */
	track->dirty = 1;
}

/*
 * Removes from one track buffer the frames of a range removal (the
 * source's lock is held).  The remove end is the first key frame at or
 * after end, or the duration when there is none; a frame that starts in
 * [start, remove end) goes, and the frames after it up to the next key
 * frame, which depend on it.  Two passes over the frames, the second one
 * packing the frames that stay, so the cost is linear however many go.
 *
 * Returns how many frames went; *lost_last is set when one of them was
 * the frame the track's last decode time names.
 */
static int
mse_track_erase(
	struct mse_buffer *buffer,
	struct mse_track *track,
	int64_t start,
	int64_t end,
	int64_t duration,
	int *lost_last)
{
	struct mse_frame *frame;
	int64_t remove_end;
	size_t read;
	size_t write;
	int found;
	int dropping;
	int drop;
	int gone;
	int back_lost;

	/* A track buffer without frames loses none. */
	if (track->count == 0U)
		return 0;

	/* The remove end: the earliest key frame time at or after end, else the duration. */
	found = 0;
	remove_end = duration;
	for (read = 0; read < track->count; read++) {
		frame = track->frames[read];
		if (!frame->key)
			continue;
		if (frame->pts < end)
			continue;
		if (!found || frame->pts < remove_end) {
			remove_end = frame->pts;
			found = 1;
		}
	}

	/* Takes each frame in decode order: the ones in range go, and the ones that depend on them. */
	dropping = 0;
	write = 0;
	back_lost = 0;
	for (read = 0; read < track->count; read++) {
		frame = track->frames[read];

		/* Whether the frame goes. */
		drop = 0;
		if (frame->pts >= start && frame->pts < remove_end) {
			drop = 1;
			dropping = 1;
		} else if (dropping) {
			if (!frame->key)
				drop = 1;
			else
				dropping = 0;
		}

		/* A frame that stays moves down over the gap. */
		if (!drop) {
			track->frames[write] = frame;
			write++;
			continue;
		}

		/* Whether it was the frame the last decode time names. */
		if (track->last_dts_set) {
			if (frame->dts == track->last_dts)
				*lost_last = 1;
		}

		/* Whether it held the largest end. */
		if (track->back_set && frame->pts + frame->duration >= track->back_end)
			back_lost = 1;

		/* Gives back the frame's bytes; a frame the feed holds is freed at its release. */
		buffer->bytes -= sizeof(struct mse_frame) + frame->size;
		if (frame->refs == 0U)
			free(frame);
		else
			frame->removed = 1;
	}

	/* The buffered ranges have to be made again when a frame went. */
	gone = (int)(track->count - write);
	track->count = write;
	if (gone > 0)
		track->dirty = 1;

	/* The largest end is found again when a frame that held it went. */
	if (back_lost)
		mse_track_back_scan(track);

	/* How many went. */
	return gone;
}

/*
 * Finds the largest end of the frames of a track buffer again, after
 * frames went: one pass over the frames that are left.
 */
static void
mse_track_back_scan(
	struct mse_track *track)
{
	int64_t end;
	size_t i;

	/* Without frames there is no end. */
	track->back_set = 0;
	track->back_end = 0;
	for (i = 0; i < track->count; i++) {
		end = track->frames[i]->pts + track->frames[i]->duration;
		if (!track->back_set || end > track->back_end)
			track->back_end = end;
		track->back_set = 1;
	}
}

/*
 * Lets all the frames of a track buffer go (a buffer's end).
 */
static void
mse_track_free(
	struct mse_buffer *buffer,
	struct mse_track *track)
{
	/* Every frame, those held included. */
	if (track->count > 0U)
		mse_track_take(buffer, track, 0, track->count);
	free(track->frames);
	track->frames = NULL;
	track->capacity = 0U;
}

/*
 * Makes a track buffer's buffered ranges again when its frames changed:
 * the union of the frames' presentation intervals, joined across gaps of
 * the track's slack.  The source's lock is held.
 */
static int
mse_track_rebuild(
	struct mse_track *track)
{
	struct mse_span *spans;
	size_t i;
	size_t used;
	double slack;
	double start;
	double end;
	int error;

	/* Nothing to do for ranges that are current. */
	if (!track->dirty)
		return 0;

	/* Starts from an empty set. */
	wb_ranges_clear(&track->ranges);
	if (track->count == 0U) {
		track->dirty = 0;
		return 0;
	}

	/* The frames' intervals, to be put in presentation order. */
	spans = malloc(track->count * sizeof(*spans));
	if (spans == NULL)
		return ENOMEM;
	used = 0;
	for (i = 0; i < track->count; i++) {
		/* A frame of no length covers no time. */
		if (track->frames[i]->duration <= 0)
			continue;
		spans[used].start = track->frames[i]->pts;
		spans[used].end = track->frames[i]->pts + track->frames[i]->duration;
		used++;
	}
	qsort(spans, used, sizeof(*spans), mse_compare_span);

	/* Adds each interval, joining those that lie within the slack. */
	slack = (double)mse_track_slack(track) / 1000000.0;
	error = 0;
	for (i = 0; i < used; i++) {
		start = (double)spans[i].start / 1000000.0;
		end = (double)spans[i].end / 1000000.0;
		error = wb_ranges_add(&track->ranges, start, end, slack);
		if (error != 0)
			break;
	}
	free(spans);

	/* The ranges stay stale when one could not be added. */
	if (error != 0)
		return error;

	/* Succeeded: the ranges are current. */
	track->dirty = 0;
	return 0;
}

/*
 * Puts a frame into a track buffer at its decode time (after the frames of
 * the same time) and counts it.  The source's lock is held.  Returns 0 (the
 * track owns the frame) or ENOMEM (it does not).
 */
static int
mse_track_insert(
	struct mse_buffer *buffer,
	struct mse_track *track,
	struct mse_frame *frame)
{
	struct mse_frame **larger;
	size_t capacity;
	size_t at;

	/* Room for one more frame. */
	if (track->count == track->capacity) {
		capacity = track->capacity == 0U ? MSE_FRAMES_FIRST : track->capacity * 2U;
		larger = realloc(track->frames, capacity * sizeof(track->frames[0]));
		if (larger == NULL)
			return ENOMEM;
		track->frames = larger;
		track->capacity = capacity;
	}

	/* The frame's place: after every frame of its decode time or before. */
	at = mse_track_upper(track, frame->dts);
	memmove(track->frames + at + 1U, track->frames + at, (track->count - at) * sizeof(track->frames[0]));
	track->frames[at] = frame;
	track->count++;

	/* The frame's number in the buffer, which tells a frame's neighbours from a gap the feed would cross. */
	frame->serial = buffer->next_serial++;

	/* The buffer's account of bytes. */
	buffer->bytes += sizeof(struct mse_frame) + frame->size;

	/* What the next frame is compared with. */
	track->last_dts_set = 1;
	track->last_dts = frame->dts;
	track->last_duration = frame->duration;
	if (!track->highest_set || frame->pts + frame->duration > track->highest_end)
		track->highest_end = frame->pts + frame->duration;
	track->highest_set = 1;
	if (frame->duration > track->max_duration)
		track->max_duration = frame->duration;

	/* The largest end of the frames. */
	if (!track->back_set || frame->pts + frame->duration > track->back_end)
		track->back_end = frame->pts + frame->duration;
	track->back_set = 1;

	/* The buffered ranges have to be made again. */
	track->dirty = 1;

	/* Succeeded: the track buffer holds the frame. */
	return 0;
}

/*
 * Removes from a track buffer the frames an incoming frame overlaps,
 * with the frames that depend on them.  A video frame that starts exactly
 * where a frame of the buffer starts, when the buffer has no last decode
 * time, replaces it; otherwise the frames starting from the highest end
 * (or from the incoming frame, when the buffer has none) up to the
 * incoming frame's end go.  A sound frame that begins within a frame of the
 * buffer, when the buffer has no last decode time, takes that frame's place:
 * the frame it begins within goes (the splice; there is no crossfade and no
 * silent frame is put in).
 *
 * A frame's presentation time lies within MSE_REORDER_US of its decode
 * time, so only the frames within that of the removal's span in decode
 * order are looked at.
 */
static void
mse_track_remove_overlap(
	struct mse_buffer *buffer,
	struct mse_track *track,
	unsigned kind,
	int64_t pts,
	int64_t duration)
{
	struct mse_frame *frame;
	int64_t low;
	int64_t high;
	int64_t scan_end;
	int span;
	int same_start;
	int splice;
	size_t i;
	size_t end;
	int hit;

	/* The span of presentation times that goes, and whether the same-start rule applies. */
	span = 0;
	low = pts;
	high = pts + duration;
	if (!track->highest_set) {
		span = 1;
	} else if (track->highest_end <= pts) {
		span = 1;
		low = track->highest_end;
	}
	same_start = 0;
	if (kind == MSE_KIND_VIDEO && !track->last_dts_set)
		same_start = 1;


	/* A sound frame that begins within a buffered one takes its place (the splice, without a crossfade). */
	splice = 0;
	if (kind == MSE_KIND_AUDIO && !track->last_dts_set)
		splice = 1;

	/* Nothing overlaps when no rule applies. */
	if (!span && !same_start && !splice)
		return;

	/* The decode times to look at. */
	scan_end = high + MSE_REORDER_US;
	i = mse_track_upper(track, low - MSE_REORDER_US - 1);

	/* Takes out each frame the rules name, with the frames that depend on it. */
	while (i < track->count) {
		frame = track->frames[i];
		if (frame->dts > scan_end)
			break;

		/* Whether this frame is overlapped. */
		hit = 0;
		if (span && frame->pts >= low && frame->pts < high)
			hit = 1;
		if (same_start && frame->duration > 0 && frame->pts == pts)
			hit = 1;
		if (splice && frame->pts < pts && frame->pts + frame->duration > pts)
			hit = 1;
		if (!hit) {
			i++;
			continue;
		}

		/* The frame and the frames after it up to the next key frame (they depend on it). */
		end = mse_track_gop_end(track, i);
		mse_track_take(buffer, track, i, end);
	}
}

/*
 * Forgets where the last frame of each track buffer ended and makes the
 * buffers wait for a key frame (a gap in the stream's times, or a reset).
 */
static void
mse_buffer_discontinuity(
	struct mse_buffer *buffer)
{
	unsigned kind;

	/* Every track buffer of the SourceBuffer. */
	for (kind = 0; kind < MSE_KINDS; kind++) {
		buffer->tracks[kind].last_dts_set = 0;
		buffer->tracks[kind].last_duration = 0;
		buffer->tracks[kind].highest_set = 0;
		buffer->tracks[kind].need_rap = 1;
	}
}

/*
 * Runs the coded frame processing over one frame: the times, the gap in
 * the stream, the append window, the random access point, the frames it
 * overlaps, and the insertion.  The source's lock is held.  The frame is
 * the function's: it is freed when it is dropped or when an error comes.
 */
static int
mse_process_frame(
	struct mse_buffer *buffer,
	struct mse_frame *frame,
	const struct mse_limits *limits,
	int *inserted)
{
	struct mse_track *track;
	int64_t gap;
	int error;

	track = &buffer->tracks[frame->kind];

	/* The frame's times: the edit list's shift of its own init and the offset of the append. */
	frame->pts = frame->pts - frame->shift_us + limits->offset;
	frame->dts = frame->dts - frame->shift_us + limits->offset;

	/* A decode time that goes back, or jumps ahead by more than twice the last frame, is a gap in the stream. */
	if (track->last_dts_set) {
		gap = frame->dts - track->last_dts;
		if (frame->dts < track->last_dts)
			mse_buffer_discontinuity(buffer);
		else if (gap > 2 * track->last_duration)
			mse_buffer_discontinuity(buffer);
	}

	/* Drops a frame outside the append window. */
	if (frame->pts < limits->window_start) {
		track->need_rap = 1;
		free(frame);
		return 0;
	}
	if (limits->window_end != INT64_MAX && frame->pts + frame->duration > limits->window_end) {
		track->need_rap = 1;
		free(frame);
		return 0;
	}

	/* After a gap the buffer takes frames only from a random access point on. */
	if (track->need_rap) {
		if (!frame->key) {
			free(frame);
			return 0;
		}
		track->need_rap = 0;
	}

	/* Removes the frames this one overlaps. */
	mse_track_remove_overlap(buffer, track, frame->kind, frame->pts, frame->duration);

	/* Puts the frame in. */
	error = mse_track_insert(buffer, track, frame);
	if (error != 0) {
		free(frame);
		return error;
	}

	/* Succeeded: the frame is in its track buffer. */
	*inserted = 1;
	return 0;
}

/*
 * The parser's callback for an initialization segment: checks its tracks
 * against the buffer's first one, finds or makes its generation, and
 * tells the append what the segment says.
 */
static int
mse_parse_init(
	void *context,
	const struct media_fragments_init *init)
{
	struct mse_parse *parse;
	struct mse_buffer *buffer;
	struct mse_source *source;
	const struct media_track *chosen[2];
	unsigned slot[2];
	unsigned counts[2];
	int has[2];
	unsigned i;
	unsigned kind;
	uint64_t generation;
	double duration;
	int found;
	int error;

	parse = context;
	buffer = parse->buffer;
	source = buffer->source;

	/* A frame held is of the generation before this segment: it goes first. */
	error = mse_parse_flush(parse);
	if (error != 0)
		return error;

	/* The tracks by kind: how many of each, and the first of each. */
	counts[MSE_KIND_VIDEO] = 0;
	counts[MSE_KIND_AUDIO] = 0;
	slot[MSE_KIND_VIDEO] = 0;
	slot[MSE_KIND_AUDIO] = 0;
	for (i = 0; i < init->count; i++) {
		kind = mse_kind_of(init->tracks[i].info.kind);
		if (kind == MSE_KINDS)
			continue;
		if (counts[kind] == 0U)
			slot[kind] = i;
		counts[kind]++;
	}

	/* Later initialization segments keep the first one's number of tracks of each kind. */
	if (buffer->has_init) {
		if (counts[MSE_KIND_VIDEO] != buffer->first_video_count)
			return EINVAL;
		if (counts[MSE_KIND_AUDIO] != buffer->first_audio_count)
			return EINVAL;
	}

	/* The codecs served are the container's: H.264 and AAC in fragmented MP4, Opus sound (and VP9 pictures) in WebM. */
	chosen[MSE_KIND_VIDEO] = NULL;
	chosen[MSE_KIND_AUDIO] = NULL;
	for (kind = 0; kind < MSE_KINDS; kind++) {
		has[kind] = counts[kind] > 0U;
		if (!has[kind])
			continue;
		chosen[kind] = &init->tracks[slot[kind]].info;
	}

	/* The codecs the parser's container takes: WebM has pictures only where the buffer was made for them, and then VP9. */
	if (buffer->webm != NULL) {
		if (has[MSE_KIND_VIDEO] && buffer->container != MSE_CONTAINER_WEBM_VIDEO)
			return ENOTSUP;
		if (has[MSE_KIND_VIDEO] && chosen[MSE_KIND_VIDEO]->codec != MEDIA_CODEC_VP9)
			return ENOTSUP;

		/* The sound has to be Opus. */
		if (has[MSE_KIND_AUDIO] && chosen[MSE_KIND_AUDIO]->codec != MEDIA_CODEC_OPUS)
			return ENOTSUP;
	} else {
		if (has[MSE_KIND_VIDEO] && chosen[MSE_KIND_VIDEO]->codec != MEDIA_CODEC_H264)
			return ENOTSUP;

		/* The sound has to be AAC. */
		if (has[MSE_KIND_AUDIO] && chosen[MSE_KIND_AUDIO]->codec != MEDIA_CODEC_AAC)
			return ENOTSUP;
	}

	/* The length the segment says (a movie of no length is of unknown length). */
	if (init->duration_us == 0)
		duration = INFINITY;
	else
		duration = (double)init->duration_us / 1000000.0;

	/* The generation: an entry the same in its tracks is used again, else a new entry is made. */
	found = mse_generation_find(buffer, has, chosen, &generation);
	if (!found) {
		error = mse_generation_add(buffer, has, chosen, duration, &generation);
		if (error != 0)
			return error;
	}

	/* The generation the engine's thread reads for the latest track. */
	wb_mutex_lock(&source->lock);

	buffer->latest_generation = generation;

	wb_mutex_unlock(&source->lock);

	/* The parse side's state: the generation the next frames carry and the times each kind's frames get. */
	buffer->current_generation = generation;
	for (kind = 0; kind < MSE_KINDS; kind++) {
		buffer->slot[kind] = slot[kind];
		if (!has[kind])
			continue;

		/* The times its frames get. */
		buffer->shift_us[kind] = init->tracks[slot[kind]].shift_us;
		buffer->delay_us[kind] = init->tracks[slot[kind]].delay_us;
		buffer->preroll_us[kind] = 0;

		/* Opus needs a run-up after a jump. */
		if (chosen[kind]->codec == MEDIA_CODEC_OPUS)
			buffer->preroll_us[kind] = MSE_OPUS_PREROLL_US;
	}

	/* The first segment fixes the kinds the buffer has. */
	if (!buffer->has_init) {
		buffer->first_video_count = counts[MSE_KIND_VIDEO];
		buffer->first_audio_count = counts[MSE_KIND_AUDIO];
		buffer->tracks[MSE_KIND_VIDEO].present = has[MSE_KIND_VIDEO];
		buffer->tracks[MSE_KIND_AUDIO].present = has[MSE_KIND_AUDIO];
		buffer->has_init = 1;
		parse->append->flags |= MSE_APPEND_FIRST_INIT;
	}

	/* The segments after it may be media segments. */
	buffer->pending_init = 0;

	/* Tells the append what the segment says. */
	parse->append->flags |= MSE_APPEND_INIT;
	parse->append->init_duration = duration;
	parse->append->width = 0;
	parse->append->height = 0;
	if (has[MSE_KIND_VIDEO]) {
		parse->append->width = (int)chosen[MSE_KIND_VIDEO]->width;
		parse->append->height = (int)chosen[MSE_KIND_VIDEO]->height;
	}

	/* Succeeded: the segment is taken. */
	return 0;
}

/*
 * The parser's callback for a coded frame: copies it with the times'
 * corrections and the generation of the initialization segment it follows, and keeps it
 * for the coded frame processing.  A track other than the first of each
 * kind is dropped.
 */
static int
mse_parse_frame(
	void *context,
	const struct media_coded_frame *frame)
{
	struct mse_parse *parse;
	struct mse_buffer *buffer;
	struct mse_frame *copy;
	unsigned kind;
	int error;

	parse = context;
	buffer = parse->buffer;

	/* A media segment before an initialization segment (the first one, or the one after changeType) is the append error. */
	if (buffer->pending_init)
		return EINVAL;

	/* The kind of the frame's track: the first track of the video or of the sound. */
	if (buffer->first_video_count > 0U && frame->track == buffer->slot[MSE_KIND_VIDEO])
		kind = MSE_KIND_VIDEO;
	else if (buffer->first_audio_count > 0U && frame->track == buffer->slot[MSE_KIND_AUDIO])
		kind = MSE_KIND_AUDIO;
	else
		return 0;

	/* Allocates the copy of the frame, its head and its bytes. */
	copy = malloc(sizeof(*copy) + frame->size);
	if (copy == NULL)
		return ENOMEM;

	/* Fills it: the times as the stream has them, and what the processing needs from the init it follows. */
	memset(copy, 0, sizeof(*copy));
	copy->kind = kind;
	copy->shift_us = buffer->shift_us[kind];
	copy->delay_us = (int32_t)buffer->delay_us[kind];
	copy->preroll_us = (int32_t)buffer->preroll_us[kind];
	copy->generation = buffer->current_generation;
	copy->dts = frame->dts_us;
	copy->pts = frame->pts_us;
	copy->duration = frame->duration_us;
	copy->key = frame->keyframe;
	copy->size = frame->size;
	if (frame->size > 0U)
		memcpy(copy->bytes, frame->data, frame->size);

	/* A WebM frame of pictures may not say its length. */
	if (buffer->webm != NULL && kind == MSE_KIND_VIDEO) {
		error = mse_parse_video(parse, copy);
		if (error != 0)
			return error;
		return 0;
	}

	/* Keeps it for the processing. */
	error = mse_parse_keep(parse, copy);
	if (error != 0) {
		free(copy);
		return error;
	}

	/* Succeeded: the frame is kept. */
	return 0;
}

/*
 * Takes a WebM frame of pictures: gives the held one its length (the
 * difference of the times within a cluster) and keeps it, then keeps the
 * frame, or holds it where it does not say how long it lasts.  The frame
 * is this function's: it is freed where an error comes.
 */
static int
mse_parse_video(
	struct mse_parse *parse,
	struct mse_frame *frame)
{
	struct mse_buffer *buffer;
	struct mse_frame *held;
	uint64_t cluster;
	int64_t length;
	int error;

	buffer = parse->buffer;
	cluster = media_webm_stream_cluster(buffer->webm);

	/* The held frame lasts until this one of its cluster starts; else it is as long as the one before it. */
	if (buffer->held != NULL) {
		length = 0;
		if (cluster == buffer->held_cluster && frame->dts > buffer->held->dts)
			length = frame->dts - buffer->held->dts;
		held = mse_held_take(buffer, length);
		error = mse_parse_keep(parse, held);
		if (error != 0) {
			free(held);
			free(frame);
			return error;
		}
	}

	/* A frame that does not say its length waits for the next. */
	if (frame->duration <= 0) {
		buffer->held = frame;
		buffer->held_cluster = cluster;
		return 0;
	}

	/* One that does is kept at once, and its length is remembered. */
	buffer->held_duration = frame->duration;
	error = mse_parse_keep(parse, frame);
	if (error != 0) {
		free(frame);
		return error;
	}

	/* Succeeded: the frame is kept. */
	return 0;
}

/*
 * Puts a frame on the list the append processes, growing it when it is
 * full.  The frame stays the caller's where this fails.
 */
static int
mse_parse_keep(
	struct mse_parse *parse,
	struct mse_frame *frame)
{
	struct mse_frame **larger;
	size_t capacity;

	/* Room in the list of frames. */
	if (parse->count == parse->capacity) {
		capacity = parse->capacity == 0U ? 256U : parse->capacity * 2U;
		larger = realloc(parse->frames, capacity * sizeof(parse->frames[0]));
		if (larger == NULL)
			return ENOMEM;
		parse->frames = larger;
		parse->capacity = capacity;
	}

	/* The frame, at the end. */
	parse->frames[parse->count] = frame;
	parse->count++;

	/* Succeeded: the frame is listed. */
	return 0;
}

/* Keeps the held frame (if any) with the length of the one before it. */
static int
mse_parse_flush(
	struct mse_parse *parse)
{
	struct mse_frame *held;
	int error;

	/* Nothing held. */
	if (parse->buffer->held == NULL)
		return 0;

	/* Its length is not known from a later frame. */
	held = mse_held_take(parse->buffer, 0);
	error = mse_parse_keep(parse, held);
	if (error != 0) {
		free(held);
		return error;
	}

	/* Succeeded: the frame is listed. */
	return 0;
}

/*
 * Takes the held frame out of the buffer with its length: the one given,
 * else (0) the latest frame's, else a thirtieth of a second.  The frame is
 * the caller's.
 */
static struct mse_frame *
mse_held_take(
	struct mse_buffer *buffer,
	int64_t length)
{
	struct mse_frame *held;

	/* The length nothing gives is the latest one, or a plain default. */
	if (length <= 0)
		length = buffer->held_duration;
	if (length <= 0)
		length = MSE_HELD_DURATION_US;

	/* The frame has its length, which the next one of no length may take. */
	held = buffer->held;
	held->duration = length;
	buffer->held_duration = length;
	buffer->held = NULL;

	/* The frame the caller keeps. */
	return held;
}

/*
 * Tells whether two tracks are the same in every field but the private
 * data's pointer, and in the private data's bytes.
 */
static int
mse_tracks_equal(
	const struct media_track *a,
	const struct media_track *b)
{
	int compared;

	/* What kind of track and codec it is. */
	if (a->kind != b->kind || a->codec != b->codec)
		return 0;
	compared = strncmp(a->codec_name, b->codec_name, MEDIA_CODEC_NAME_MAX);
	if (compared != 0)
		return 0;

	/* The picture's size and the sound's format. */
	if (a->width != b->width || a->height != b->height)
		return 0;
	if (a->sample_rate != b->sample_rate || a->channels != b->channels)
		return 0;

	/* The codec's configuration. */
	if (a->private_size != b->private_size)
		return 0;
	if (a->private_size > 0U) {
		if (a->private_data == NULL || b->private_data == NULL)
			return 0;
		compared = memcmp(a->private_data, b->private_data, a->private_size);
		if (compared != 0)
			return 0;
	}

	/* The container's counts and lengths. */
	if (a->duration_us != b->duration_us || a->packet_count != b->packet_count || a->dropped_count != b->dropped_count)
		return 0;
	if (a->end_us != b->end_us)
		return 0;

	/* The presentation metadata. */
	if (a->aspect_num != b->aspect_num || a->aspect_den != b->aspect_den)
		return 0;
	if (a->colour_matrix != b->colour_matrix || a->colour_present != b->colour_present)
		return 0;
	if (a->full_range != b->full_range || a->decode_order_times != b->decode_order_times)
		return 0;
	if (a->turn != b->turn)
		return 0;

	/* The tracks are the same. */
	return 1;
}

/*
 * Looks in a buffer's table for an entry the same as an initialization
 * segment's tracks.  Returns 1 with the entry's generation, or 0.  Only
 * the appending thread, which alone changes the table, calls this.
 */
static int
mse_generation_find(
	const struct mse_buffer *buffer,
	const int has[2],
	const struct media_track *tracks[2],
	uint64_t *generation)
{
	const struct mse_generation *entry;
	size_t i;
	unsigned kind;
	int same;
	int equal;

	/* Each entry of the table. */
	for (i = 0; i < buffer->generation_count; i++) {
		entry = &buffer->generations[i];

		/* The same kinds, and in each kind the same track. */
		same = 1;
		for (kind = 0; kind < MSE_KINDS; kind++) {
			if (entry->has[kind] != has[kind]) {
				same = 0;
				break;
			}
			if (!has[kind])
				continue;
			equal = mse_tracks_equal(&entry->tracks[kind], tracks[kind]);
			if (!equal) {
				same = 0;
				break;
			}
		}
		if (!same)
			continue;

		/* Found: the entry's generation is used again. */
		*generation = entry->generation;
		return 1;
	}

	/* No entry is the same. */
	return 0;
}

/*
 * Adds an entry to a buffer's table for an initialization segment's
 * tracks (copying their private data) and gives its new generation.  The
 * copies are made outside the lock; the table's growth and the new entry
 * go in under it, where the engine's thread may read the table.
 */
static int
mse_generation_add(
	struct mse_buffer *buffer,
	const int has[2],
	const struct media_track *tracks[2],
	double duration,
	uint64_t *generation)
{
	struct mse_source *source;
	struct mse_generation *larger;
	struct mse_generation entry;
	size_t capacity;
	unsigned kind;

	source = buffer->source;

	/* A buffer keeps at most MSE_GENERATIONS_MAX different initialization segments. */
	if (buffer->generation_count >= MSE_GENERATIONS_MAX)
		return ENOBUFS;

	/* The entry: the tracks and a copy of each one's private data. */
	memset(&entry, 0, sizeof(entry));
	entry.duration = duration;
	for (kind = 0; kind < MSE_KINDS; kind++) {
		entry.has[kind] = has[kind];
		if (!has[kind])
			continue;
		entry.tracks[kind] = *tracks[kind];
		entry.tracks[kind].private_data = NULL;
		if (tracks[kind]->private_size == 0U || tracks[kind]->private_data == NULL) {
			entry.tracks[kind].private_size = 0U;
			continue;
		}

		/* The copy is the engine's to read until the buffer ends. */
		entry.data[kind] = malloc(tracks[kind]->private_size);
		if (entry.data[kind] == NULL) {
			free(entry.data[MSE_KIND_VIDEO]);
			free(entry.data[MSE_KIND_AUDIO]);
			return ENOMEM;
		}
		memcpy(entry.data[kind], tracks[kind]->private_data, tracks[kind]->private_size);
		entry.tracks[kind].private_data = entry.data[kind];
	}
	entry.generation = buffer->next_generation;

	/* Puts the entry into the table, growing it when it is full. */
	wb_mutex_lock(&source->lock);

	if (buffer->generation_count == buffer->generation_capacity) {
		capacity = buffer->generation_capacity == 0U ? 4U : buffer->generation_capacity * 2U;
		larger = realloc(buffer->generations, capacity * sizeof(*larger));
		if (larger == NULL) {
			wb_mutex_unlock(&source->lock);
			free(entry.data[MSE_KIND_VIDEO]);
			free(entry.data[MSE_KIND_AUDIO]);
			return ENOMEM;
		}
		buffer->generations = larger;
		buffer->generation_capacity = capacity;
	}
	buffer->generations[buffer->generation_count] = entry;
	buffer->generation_count++;

	wb_mutex_unlock(&source->lock);

	/* Succeeded: the entry is in, and its number is spent. */
	buffer->next_generation++;
	*generation = entry.generation;
	return 0;
}

/*
 * Makes a buffer's buffered ranges: those of its tracks, in common when it
 * has both kinds.  The source's lock is held.  Without an initialization
 * segment the ranges are empty.
 */
static int
mse_buffer_ranges_locked(
	struct mse_buffer *buffer,
	struct wb_ranges *out)
{
	struct mse_track *video;
	struct mse_track *audio;
	int error;

	wb_ranges_clear(out);

	/* A buffer without an init has nothing buffered. */
	if (!buffer->has_init)
		return 0;
	video = &buffer->tracks[MSE_KIND_VIDEO];
	audio = &buffer->tracks[MSE_KIND_AUDIO];

	/* The ranges of each kind the buffer has. */
	if (video->present) {
		error = mse_track_rebuild(video);
		if (error != 0)
			return error;
	}
	if (audio->present) {
		error = mse_track_rebuild(audio);
		if (error != 0)
			return error;
	}

	/* Both kinds: where both are buffered; one kind: its own. */
	if (video->present && audio->present)
		error = wb_ranges_intersect(&video->ranges, &audio->ranges, out);
	else if (video->present)
		error = wb_ranges_copy(&video->ranges, out);
	else
		error = wb_ranges_copy(&audio->ranges, out);
	if (error != 0)
		return error;

	/* Succeeded: the ranges are the buffer's. */
	return 0;
}

/*
 * Finds the highest end of the frames of a source (microseconds).  The
 * source's lock is held.  Returns 1 with it, or 0 when there is no frame.
 */
static int
mse_highest_end(
	struct mse_source *source,
	int64_t *highest)
{
	struct mse_buffer *buffer;
	struct mse_track *track;
	unsigned kind;
	int64_t end;
	int found;

	/* The largest end of any frame: each track keeps its own. */
	found = 0;
	*highest = 0;
	for (buffer = source->buffers; buffer != NULL; buffer = buffer->next) {
		for (kind = 0; kind < MSE_KINDS; kind++) {
			track = &buffer->tracks[kind];
			if (!track->back_set)
				continue;
			end = track->back_end;
			if (!found || end > *highest)
				*highest = end;
			found = 1;
		}
	}

	/* Whether there was a frame. */
	return found;
}

/*
 * Removes from the front of a track buffer the groups of frames that are
 * played and out of the way (coded frame eviction, the first half), until
 * incoming bytes fit or a group may not go.  The source's lock is held.
 *
 * A group goes when every frame of it ends at or before the position and
 * either the range it lies in does not hold the position (the engine
 * left it by a seek) or the feed has read all of it already.  The group
 * appended to last stays: without its key frame the frames the next append
 * brings to it could not be shown.
 */
static void
mse_evict_front(
	struct mse_buffer *buffer,
	struct mse_track *track,
	size_t incoming,
	double position)
{
	int64_t position_us;
	size_t end;
	size_t i;
	size_t latest;
	size_t range;
	size_t position_range;
	int ranges_ok;
	int in_range;
	int position_in;
	int played;
	int read_already;
	int outside;
	int fits;
	int error;

	/* The position in microseconds (a position past the limit counts as the limit). */
	position_us = mse_us(position);

	/* The buffered ranges, which tell whether a group lies where the position is. */
	error = mse_track_rebuild(track);
	ranges_ok = 0;
	if (error == 0)
		ranges_ok = 1;

	/* Takes the front groups while room is wanted, up to the one appended to last. */
	latest = mse_track_latest(track);
	while (track->count > 0U) {
		fits = mse_fits(buffer, incoming);
		if (fits)
			break;
		end = mse_track_gop_end(track, 0);
		if (latest < end)
			break;

		/* The group must be over: every frame ends at or before the position. */
		played = 1;
		for (i = 0; i < end; i++) {
			if (track->frames[i]->pts + track->frames[i]->duration > position_us)
				played = 0;
		}
		if (!played)
			break;

		/* Whether the range of the group's first frame lacks the position. */
		outside = 0;
		if (ranges_ok) {
			in_range = wb_ranges_find(&track->ranges, (double)track->frames[0]->pts / 1000000.0, &range);
			if (in_range) {
				position_in = wb_ranges_find(&track->ranges, position, &position_range);
				if (!position_in || position_range != range)
					outside = 1;
			}
		}

		/* Or whether the feed has read the whole group (or has read nothing yet). */
		read_already = 1;
		if (track->cursor_set) {
			for (i = 0; i < end; i++) {
				if (track->frames[i]->dts > track->cursor_dts)
					read_already = 0;
			}
		}
		if (!outside && !read_already)
			break;

		/* The group goes. */
		mse_track_take(buffer, track, 0, end);
		latest -= end;
	}
}

/*
 * Removes from a track buffer groups of frames after the position (coded
 * frame eviction, the second half) until incoming bytes fit.  The source's
 * lock is held.
 *
 * The groups go from the far end back to the one appended to last, so a
 * page that fills a hole near the position (the segment a seek back needs)
 * gets its room from what lies farthest, while one that appends on at the
 * far end gets none.  Where nothing is buffered at the position, the
 * groups from the position on up to that one go too: the page has to
 * append there before the element can go on.  The group that holds the
 * position stays, and so do the ones the feed is reading.
 */
static void
mse_evict_back(
	struct mse_buffer *buffer,
	struct mse_track *track,
	size_t incoming,
	double position)
{
	int64_t position_us;
	size_t latest;
	size_t range;
	size_t start;
	size_t end;
	int buffered;
	int fits;
	int error;

	/* The buffered ranges, which tell whether the element has something at its position (a stream that begins a little late has). */
	error = mse_track_rebuild(track);
	if (error != 0)
		return;
	buffered = wb_ranges_find(&track->ranges, position, &range);
	if (!buffered && track->ranges.count > 0U) {
		if (track->ranges.items[0] <= MSE_START_SLACK && position < track->ranges.items[0])
			buffered = 1;
	}
	position_us = mse_us(position);
	latest = mse_track_latest(track);

	/* From the far end, group by group. */
	for (;;) {
		fits = mse_fits(buffer, incoming);
		if (fits || track->count == 0U)
			return;
		start = track->count - 1U;
		while (start > 0U && !track->frames[start]->key)
			start--;

		/* Not the group appended to last, nor one that begins at or before the position. */
		if (start <= latest || track->frames[start]->pts <= position_us)
			break;

		/* Nor one the feed is reading, whose place in the stream would be lost. */
		if (buffered && track->cursor_set && track->frames[start]->dts <= track->cursor_dts)
			break;
		mse_track_take(buffer, track, start, track->count);
	}

	/* What the element has at its position goes on being played. */
	if (buffered)
		return;

	/* The first group after the position. */
	start = 0;
	while (start < track->count && (track->frames[start]->pts <= position_us || !track->frames[start]->key))
		start++;

	/* From there on, up to the group appended to last. */
	for (;;) {
		fits = mse_fits(buffer, incoming);
		if (fits || start >= track->count)
			break;
		end = mse_track_gop_end(track, start);
		if (latest < end)
			break;
		mse_track_take(buffer, track, start, end);
		latest -= end - start;
	}
}

/*
 * The feed's track call: writes the track of a kind as of a generation.
 */
static int
mse_feed_track(
	void *context,
	unsigned kind,
	uint64_t generation,
	uint64_t *actual,
	struct media_track *track)
{
	struct mse_source *source;
	struct mse_buffer *buffer;
	const struct mse_generation *entry;
	unsigned index;
	size_t i;
	int error;

	source = context;
	index = mse_kind_of(kind);
	if (index == MSE_KINDS)
		return ENOENT;

	wb_mutex_lock(&source->lock);

	/* The kind's buffer, and the generation asked (0 asks for the latest init's). */
	error = ENOENT;
	buffer = source->feed_buffers[index];
	if (buffer != NULL) {
		if (generation == 0U)
			generation = buffer->latest_generation;

		/* The entry of that generation. */
		for (i = 0; i < buffer->generation_count; i++) {
			entry = &buffer->generations[i];
			if (entry->generation != generation)
				continue;
			if (!entry->has[index])
				break;
			*track = entry->tracks[index];
			*actual = generation;
			error = 0;
			break;
		}
	}

	wb_mutex_unlock(&source->lock);

	/* Reports a kind or a generation the buffer does not have. */
	if (error != 0)
		return error;

	/* Succeeded: the track is written. */
	return 0;
}

/*
 * The feed's read call: gives the next frame of a kind after the last one
 * read.  A frame with the same decode time as the last one read (frames
 * the overlap removal left at the same time) is passed over; the first
 * stage accepts that.
 */
static int
mse_feed_read(
	void *context,
	unsigned kind,
	struct media_packet *packet,
	uint64_t *generation,
	void **hold)
{
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct mse_track *track;
	struct mse_frame *frame;
	unsigned index;
	size_t candidate;
	size_t first;
	size_t j;
	int64_t slack;
	int64_t previous_end;
	int error;

	source = context;
	index = mse_kind_of(kind);
	if (index == MSE_KINDS)
		return ENOENT;

	wb_mutex_lock(&source->lock);

	/* A kind with no buffer has no more frames. */
	buffer = source->feed_buffers[index];
	if (buffer == NULL) {
		wb_mutex_unlock(&source->lock);
		return ENODATA;
	}
	track = &buffer->tracks[index];

	/* The candidate: the first key frame before any read, else the first frame after the last one read. */
	candidate = 0;
	first = 0;
	if (!track->cursor_set) {
		while (candidate < track->count && !track->frames[candidate]->key)
			candidate++;
		first = candidate;
	} else {
		candidate = mse_track_upper(track, track->cursor_dts);
		first = candidate;

		/* A frame that is not a key frame is given only when it follows the last one read directly; else the next key frame is. */
		if (candidate < track->count && !track->frames[candidate]->key) {
			if (candidate == 0U || track->frames[candidate - 1U]->serial != track->cursor_serial) {
				while (candidate < track->count && !track->frames[candidate]->key)
					candidate++;
			}
		}
	}

	/* A hole between the last frame read and the candidate keeps the reading waiting. */
	if (track->cursor_set && candidate < track->count) {
		slack = mse_track_slack(track);
		previous_end = track->cursor_dts + track->cursor_duration;
		for (j = first; j <= candidate; j++) {
			if (track->frames[j]->dts - previous_end > slack) {
				wb_mutex_unlock(&source->lock);
				return EAGAIN;
			}
			previous_end = track->frames[j]->dts + track->frames[j]->duration;
		}
	}

	/* No frame yet: the stream is over when it ended, else more may come. */
	if (candidate >= track->count) {
		error = EAGAIN;
		if (source->ended)
			error = ENODATA;
		wb_mutex_unlock(&source->lock);
		return error;
	}

	/* Gives the frame, holding it for the engine, and remembers it as the last one read (by the container's time). */
	frame = track->frames[candidate];
	packet->pts_us = frame->pts - frame->delay_us;
	packet->dts_us = frame->dts - frame->delay_us;
	packet->keyframe = frame->key;
	packet->data = frame->bytes;
	packet->size = frame->size;
	*generation = frame->generation;
	*hold = frame;
	frame->refs++;
	track->cursor_set = 1;
	track->cursor_dts = frame->dts;
	track->cursor_duration = frame->duration;
	track->cursor_serial = frame->serial;

	wb_mutex_unlock(&source->lock);

	/* Succeeded: a frame is given. */
	return 0;
}

/*
 * The feed's release call: lets a hold go; a frame removed from its track
 * buffer in the meantime is freed with its last hold.
 */
static void
mse_feed_release(
	void *context,
	void *hold)
{
	struct mse_source *source;
	struct mse_frame *frame;

	source = context;
	frame = hold;

	wb_mutex_lock(&source->lock);

	/* The last hold of a removed frame frees it. */
	frame->refs--;
	if (frame->refs == 0U && frame->removed)
		free(frame);

	wb_mutex_unlock(&source->lock);
}

/*
 * Finds the frame of a track buffer that holds a time (its pts <= time <
 * its pts + duration).  When none does it gives the nearest frame before
 * the time (after is 0) or the nearest one after it (after is 1).  Returns
 * its index, or the track's count when there is none.
 */
static size_t
mse_find_frame(
	const struct mse_track *track,
	int64_t time,
	int after)
{
	const struct mse_frame *frame;
	size_t i;
	size_t holding;
	size_t before;
	size_t later;

	/* Looks at every frame, since presentation times are not in decode order. */
	holding = track->count;
	before = track->count;
	later = track->count;
	for (i = 0; i < track->count; i++) {
		frame = track->frames[i];
		if (frame->pts <= time && time < frame->pts + frame->duration) {
			if (holding == track->count)
				holding = i;
		}
		if (frame->pts <= time) {
			if (before == track->count || frame->pts > track->frames[before]->pts)
				before = i;
		} else {
			if (later == track->count || frame->pts < track->frames[later]->pts)
				later = i;
		}
	}

	/* The frame that holds the time. */
	if (holding != track->count)
		return holding;

	/* Else the nearest one on the side asked. */
	if (after)
		return later;
	return before;
}

/*
 * Moves back from the frame at, found for a time, to where a decoder that
 * needs a run-up before the time (the frame's preroll_us) can start: while
 * the frame begins later than the run-up before the time, the frame before
 * it is taken when it joins it (no gap beyond the slack) and has the same
 * generation.  Returns the index of the frame to start at (at itself for a
 * frame that needs none).
 */
static size_t
mse_preroll_start(
	const struct mse_track *track,
	size_t at,
	int64_t time)
{
	const struct mse_frame *frame;
	const struct mse_frame *before;
	int64_t preroll;
	int64_t slack;
	int64_t gap;

	/* A frame that needs no run-up is where to start. */
	preroll = track->frames[at]->preroll_us;
	if (preroll <= 0)
		return at;

	/* Back over the frames that join, until one starts early enough. */
	slack = mse_track_slack(track);
	while (at > 0U) {
		frame = track->frames[at];
		if (frame->pts <= time - preroll)
			break;

		/* The frame before has to join without a gap. */
		before = track->frames[at - 1U];
		gap = frame->pts - (before->pts + before->duration);
		if (gap > slack)
			break;

		/* A frame of another generation is not joined. */
		if (before->generation != frame->generation)
			break;

		/* Takes the frame before. */
		at--;
	}

	/* The frame to start at. */
	return at;
}

/*
 * The feed's seek call: moves the reading of each kind to the time asked
 * (the video to the key frame at or before it, the sound to the frame
 * that holds it, or for Opus to the run-up before it) and gives the video's
 * key frame's time.  Both kinds are checked before either moves.
 */
static int
mse_feed_seek(
	void *context,
	int64_t time_us,
	int64_t *start_us)
{
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct mse_track *track;
	size_t index[2];
	int64_t target[2];
	int64_t highest;
	int64_t start;
	double time;
	double first_start;
	size_t range;
	size_t at;
	unsigned kind;
	int found;
	int error;

	source = context;

	wb_mutex_lock(&source->lock);

	/* At or past the end of an ended stream: the reading goes to the end (no wait for time that will not come). */
	if (source->ended) {
		found = mse_highest_end(source, &highest);
		if (!found || time_us >= highest) {
			for (kind = 0; kind < MSE_KINDS; kind++) {
				buffer = source->feed_buffers[kind];
				if (buffer == NULL)
					continue;
				track = &buffer->tracks[kind];
				if (track->count == 0U)
					continue;
				track->cursor_set = 1;
				track->cursor_dts = track->frames[track->count - 1U]->dts;
				track->cursor_duration = track->frames[track->count - 1U]->duration;
				track->cursor_serial = track->frames[track->count - 1U]->serial;
			}
			*start_us = time_us;
			wb_mutex_unlock(&source->lock);
			return 0;
		}
	}

	/* The time each kind looks for: the time asked, or the start of a stream that begins a little after 0. */
	time = (double)time_us / 1000000.0;
	for (kind = 0; kind < MSE_KINDS; kind++) {
		target[kind] = time_us;
		buffer = source->feed_buffers[kind];
		if (buffer == NULL)
			continue;
		track = &buffer->tracks[kind];

		/* The ranges the kind has buffered. */
		error = mse_track_rebuild(track);
		if (error != 0) {
			wb_mutex_unlock(&source->lock);
			return error;
		}

		/* A time in a range is looked for as it is. */
		found = wb_ranges_find(&track->ranges, time, &range);
		if (found)
			continue;

		/* A time before a first range that starts early counts as its start. */
		if (track->ranges.count > 0U) {
			first_start = track->ranges.items[0];
			if (first_start <= MSE_START_SLACK && time < first_start) {
				target[kind] = (int64_t)llround(first_start * 1000000.0);
				continue;
			}
		}

		/* Not appended yet: the engine asks again after a kick. */
		wb_mutex_unlock(&source->lock);
		return EAGAIN;
	}

	/* The video's key frame at or before its time. */
	start = 0;
	index[MSE_KIND_VIDEO] = 0;
	buffer = source->feed_buffers[MSE_KIND_VIDEO];
	if (buffer != NULL) {
		track = &buffer->tracks[MSE_KIND_VIDEO];
		at = mse_find_frame(track, target[MSE_KIND_VIDEO], 0);
		if (at == track->count) {
			wb_mutex_unlock(&source->lock);
			return EAGAIN;
		}
		while (at > 0U && !track->frames[at]->key)
			at--;
		if (!track->frames[at]->key) {
			wb_mutex_unlock(&source->lock);
			return EAGAIN;
		}
		index[MSE_KIND_VIDEO] = at;
		start = track->frames[at]->pts;
	}

	/* The sound's frame that holds its time (not the video's key frame's time), from a run-up before it where it needs one. */
	index[MSE_KIND_AUDIO] = 0;
	buffer = source->feed_buffers[MSE_KIND_AUDIO];
	if (buffer != NULL) {
		track = &buffer->tracks[MSE_KIND_AUDIO];
		at = mse_find_frame(track, target[MSE_KIND_AUDIO], 1);
		if (at == track->count) {
			wb_mutex_unlock(&source->lock);
			return EAGAIN;
		}

		/* Back to where the sound's decoder can start. */
		at = mse_preroll_start(track, at, target[MSE_KIND_AUDIO]);
		index[MSE_KIND_AUDIO] = at;
		if (source->feed_buffers[MSE_KIND_VIDEO] == NULL)
			start = track->frames[at]->pts;
	}

	/* Moves each kind's reading to just before its frame, so that its next read gives the frame. */
	for (kind = 0; kind < MSE_KINDS; kind++) {
		buffer = source->feed_buffers[kind];
		if (buffer == NULL)
			continue;
		track = &buffer->tracks[kind];
		track->cursor_set = 1;
		track->cursor_dts = track->frames[index[kind]]->dts - 1;
		track->cursor_duration = 0;
		track->cursor_serial = 0;
	}

	wb_mutex_unlock(&source->lock);

	/* Succeeded: the reading starts at the video's key frame's time. */
	*start_us = start;
	return 0;
}

/*
 * Compares two spans by start time (for sorting the frames' intervals).
 */
static int
mse_compare_span(
	const void *a,
	const void *b)
{
	const struct mse_span *left;
	const struct mse_span *right;

	left = a;
	right = b;

	/* Earlier first. */
	if (left->start < right->start)
		return -1;
	if (left->start > right->start)
		return 1;

	/* Of the same start, the shorter first. */
	if (left->end < right->end)
		return -1;
	if (left->end > right->end)
		return 1;

	/* The spans are equal. */
	return 0;
}
