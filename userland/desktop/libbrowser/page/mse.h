/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stores of Media Source Extensions: a MediaSource (struct
 * mse_source) and its SourceBuffers (struct mse_buffer).  An append
 * parses the bytes of a fragmented MP4 stream (ISO BMFF Byte Stream
 * Format) or, for a buffer whose container is set to WebM, of a WebM
 * stream (WebM Byte Stream Format; Opus sound, and VP9 pictures where the
 * container is MSE_CONTAINER_WEBM_VIDEO), runs the coded frame
 * processing of the segments mode over its frames (the edit list's shift,
 * the timestamp offset, the append window, the removal of the frames they
 * overlap; a sound frame that begins within one buffered takes its place,
 * the splice without a crossfade) and keeps them in a track buffer of each
 * kind (video, audio) in decode order.  A WebM frame of pictures that does
 * not say how long it lasts is held until the next one gives it its length
 * by its time, or until its segment or the stream ends.  The source hands
 * its frames to a media engine as the engine's feed (struct media_feed of
 * libmedia) and kicks the engine when frames come.
 *
 * Threads: the feed's four calls (track, read, release, seek) come from
 * the engine's thread; every other call comes from the caller's (the
 * script's) thread.  Every call takes the source's lock itself; under it
 * the source kicks the engine and calls nothing else of the engine's.
 *
 * - The feed's generation of a kind names an initialization segment's
 *   track: an initialization segment the same in its tracks as an earlier
 *   one gets that one's generation again (so a generation may come back,
 *   and differs from the one before at a change).
 * - The times of the track buffers are the container's.  The feed's read
 *   hands a packet over with the codec's delay taken off its times (a
 *   WebM track's CodecDelay).
 * - The feed's seek moves each kind to the time asked (the video to the
 *   key frame at or before it, the sound to the frame holding it, and for
 *   Opus back from there to the frame holding the time 80 ms earlier,
 *   where the frames before it join it) and answers the video's key
 *   frame's time.  When the first buffered range starts no later than
 *   MSE_START_SLACK, a time before it counts as its start (a stream whose
 *   first frame is a little after 0).
 */

#ifndef KEILAND_BROWSER_PAGE_MSE_H
#define KEILAND_BROWSER_PAGE_MSE_H

#include "base/ranges.h"
#include "userland/desktop/libmedia/media.h"

#include <stddef.h>

#define MSE_VIDEO_QUOTA		((size_t)20 * 1024U * 1024U)	/* a SourceBuffer with pictures */
#define MSE_AUDIO_QUOTA		((size_t)4 * 1024U * 1024U)	/* one of sound alone */
#define MSE_BUFFERS_MAX		4U	/* SourceBuffers of a MediaSource */
#define MSE_GENERATIONS_MAX	1024U	/* initialization segments a SourceBuffer keeps */
#define MSE_FUTURE_SECONDS	0.1	/* buffered ahead of the position for HAVE_FUTURE_DATA */
#define MSE_ENOUGH_SECONDS	1.0	/* and for HAVE_ENOUGH_DATA */
#define MSE_START_SLACK		1.0	/* a first buffered range starting no later than this: a time before it counts as its start (seek, readyState) */

#define MSE_CONTAINER_MP4	0U	/* fragmented MP4 (ISO BMFF Byte Stream Format): H.264 and AAC */
#define MSE_CONTAINER_WEBM	1U	/* WebM (WebM Byte Stream Format): Opus sound, no pictures */
#define MSE_CONTAINER_WEBM_VIDEO 2U	/* WebM: VP9 pictures and Opus sound */

#define MSE_APPEND_INIT		1U	/* an initialization segment was received */
#define MSE_APPEND_FIRST_INIT	2U	/* the buffer's first one */
#define MSE_APPEND_FRAMES	4U	/* coded frames went into its track buffers */
#define MSE_APPEND_IN_SEGMENT	8U	/* the parser is within a media segment after it (PARSING_MEDIA_SEGMENT) */

struct mse_source;
struct mse_buffer;

/*
 * What one append is given and what it reports.
 *
 * The caller fills the inputs from the SourceBuffer's attributes before
 * each append and reads the outputs after it.
 */
struct mse_append {
	double timestamp_offset;	/* in: seconds, added after the edit list's shift */
	double window_start;		/* in: seconds, >= 0 */
	double window_end;		/* in: seconds, > window_start, +inf allowed */
	unsigned flags;			/* out: MSE_APPEND_* */
	double init_duration;		/* out with MSE_APPEND_INIT: the latest init's length (seconds; +inf unknown) */
	int width;			/* out with MSE_APPEND_INIT: its video track's size (0 without) */
	int height;
};

int mse_source_create(struct mse_source **source);			/* EINVAL, ENOMEM, ENOTSUP (no threads) */
void mse_source_destroy(struct mse_source *source);			/* no engine set; NULL does nothing */
int mse_buffer_add(struct mse_source *source, size_t quota, struct mse_buffer **buffer);	/* ENOSPC beyond MSE_BUFFERS_MAX */
void mse_buffer_remove(struct mse_source *source, struct mse_buffer *buffer);	/* the source's engine closed first */
/*
 * Makes room for incoming bytes before an append (coded frame eviction):
 * removes, first, the groups of frames that end at or before position
 * and either lie in a buffered range not holding position or were read
 * by the feed already; then, from the far end, the groups after position
 * back to the group appended to last, which stays; then, where nothing is
 * buffered at position, the groups from it on up to that one.  Returns 0
 * when the buffer then holds incoming more within its quota, else ENOSPC
 * (what was removed stays removed).
 */
int mse_buffer_evict(struct mse_buffer *buffer, size_t incoming, double position);
int mse_buffer_append(struct mse_buffer *buffer, const unsigned char *bytes, size_t length, struct mse_append *append);
	/* 0; EINVAL, ENOTSUP, EFBIG, ENOBUFS: the append error; ENOMEM. After any error the caller resets (the parser stays in its error state) */
void mse_buffer_reset(struct mse_buffer *buffer);			/* the parser's reset (MSE REC 3.5.2) */
/*
 * Removes coded frames from a SourceBuffer's store (the coded frame
 * removal algorithm, MSE REC 3.5.9): in each track buffer, the frames whose
 * presentation time is at or after start and before the remove end (the
 * earliest key frame time at or after end; with none, duration), and after
 * each of them in decode order the frames up to the next key frame (they
 * depend on it).  A track buffer that loses the frame its last decode
 * time names makes every track buffer of the SourceBuffer forget its last
 * decode time, last frame duration and highest end and wait for a random
 * access point; a removal that leaves those frames keeps the state, so an
 * append cut in the middle of a media segment goes on after it (the
 * specification forgets the state at any removal).  The engine is kicked
 * when a frame was removed.  One pass over each track buffer.
 * start: seconds, >= 0; end: seconds, > start, +inf allowed; duration:
 * the MediaSource's, > 0 or +inf (NaN is taken as +inf).  Returns 0, or
 * EINVAL for a missing buffer or times that are not so (nothing changes).
 * A frame the feed holds is freed at its release.
 */
int mse_buffer_erase(struct mse_buffer *buffer, double start, double end, double duration);

/*
 * The parser's reset for changeType (MSE 2 SourceBuffer.changeType): as
 * mse_buffer_reset, and the next segment must be an initialization
 * segment.  A coded frame before one, as before a buffer's first one, is
 * the append error (EINVAL from mse_buffer_append; nothing of it is kept).
 */
void mse_buffer_change_type(struct mse_buffer *buffer);

/*
 * Chooses the container of the bytes appended from now on (a buffer starts
 * with MSE_CONTAINER_MP4).  A container other than the current one replaces
 * the parser, and the next segment must be an initialization segment; the
 * frames already stored stay.  Returns 0, EINVAL for a missing buffer or an
 * unknown container, or ENOMEM (nothing changes).
 */
int mse_buffer_set_container(struct mse_buffer *buffer, unsigned container);
int mse_buffer_has_init(const struct mse_buffer *buffer);
int mse_buffer_ranges(struct mse_buffer *buffer, struct wb_ranges *ranges);	/* 0; EINVAL, ENOMEM, ENOBUFS (more ranges than a set holds) */
size_t mse_buffer_bytes(struct mse_buffer *buffer);
int mse_source_ready(struct mse_source *source);			/* 1: at least one buffer, every one with an init */
int mse_source_ranges(struct mse_source *source, struct wb_ranges *ranges);	/* the element's buffered: 0; EINVAL, ENOMEM, ENOBUFS */
double mse_source_highest(struct mse_source *source);		/* the highest frame end (seconds), NaN for none */
double mse_source_highest_start(struct mse_source *source);	/* the highest frame start (pts, seconds), NaN for none: the duration setter's check */
void mse_source_end(struct mse_source *source, int ended);		/* endOfStream (1) or an append after it (0); kicks */
int mse_source_feed(struct mse_source *source, struct media_feed *feed);	/* 0, ENOENT */
void mse_source_set_engine(struct mse_source *source, struct media_engine *engine);
size_t mse_source_bytes(struct mse_source *source);

#endif
