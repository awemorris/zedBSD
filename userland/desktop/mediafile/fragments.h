/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push parser of fragmented MP4 (the ISO BMFF byte stream of Media
 * Source Extensions): the caller appends bytes as they come, in pieces of
 * any size, and the parser calls back with each initialization segment it
 * finishes (the tracks, from ftyp and moov) and with each coded frame of
 * each media segment (styp, moof and mdat), in the order the stream holds
 * them.  It keeps an unfinished moov or moof until the bytes after it
 * come; of an mdat it keeps only the frame whose bytes are not all in
 * yet, so that a stream appended in small pieces (32 KiB, cut anywhere)
 * hands out its frames as their bytes come.
 *
 * It reports what the container says and nothing more: times are the
 * stream's own (the base media decode time and the durations, with the
 * composition offsets), with no edit list applied (each track's shift_us
 * tells it) and no timestamp offset; the rules of Media Source Extensions
 * over the frames (the timestamp offset, the append window, the splicing
 * of overlapping frames) are the caller's.
 *
 * Its use: create, append (again and again), reset when the caller aborts
 * an append, destroy.  One parser serves one byte stream (one
 * SourceBuffer) and is used from one thread at a time.
 *
 * The structures and callbacks here (struct media_fragments_track, _init,
 * struct media_coded_frame and _callbacks) are also what the push parser of
 * WebM (webm-stream.h) calls back with.
 *
 * The desktop's internal API (with mediafile.h); not part of any SDK.
 */

#ifndef MEDIAFILE_FRAGMENTS_H
#define MEDIAFILE_FRAGMENTS_H

#include "mediafile.h"

#include <stddef.h>
#include <stdint.h>

/* The most tracks an initialization segment may have; one with more is refused (ENOTSUP). */
#define MEDIA_FRAGMENTS_TRACK_MAX	4U

/*
 * The largest box the parser keeps whole while it waits for the rest of it
 * (a moov or a moof), and the largest frame it keeps while its bytes
 * come.  A larger one is refused (EFBIG).  An mdat may be of any size: it
 * is not kept whole.
 */
#define MEDIA_FRAGMENTS_BOX_MAX		(16U * 1024U * 1024U)

/*
 * One track of an initialization segment: what mediafile.h says of a
 * track (kind, codec, size or rate and channels, the codec's
 * configuration in private_data), its track_ID (tkhd), which the
 * fragments name it by, and its timescale (mdhd).  private_data is the
 * parser's and stays valid until the parser's next initialization
 * segment or its destroy (a reset keeps it): a caller that keeps it
 * longer copies it.
 */
struct media_fragments_track {
	struct media_track info;
	uint32_t id;
	uint32_t timescale;
	int64_t shift_us;	/* an MP4 edit list's shift (microseconds): the media time of its first edit that is not empty, less the empty edits before it; the caller subtracts it from the frames' times. 0 without an edit list */
	int64_t delay_us;	/* the codec's delay (microseconds): how far the decoder's output lags; the caller subtracts it from the times of the frames it hands a decoder. 0 when the container does not say */
};

/*
 * An initialization segment: its tracks in the order of the moov's trak
 * boxes (count of them, 1 to MEDIA_FRAGMENTS_TRACK_MAX), the movie's
 * length when it says one (mehd's fragment_duration, else mvhd's
 * duration; 0 when unknown), and its generation: 1 for the stream's first
 * initialization segment, one more for each after it that differs from
 * the one before (an initialization segment the same, byte for byte, as
 * the latest is called back with the same generation, and its tracks'
 * private_data stay where they were).
 */
struct media_fragments_init {
	const struct media_fragments_track *tracks;
	unsigned count;
	int64_t duration_us;
	uint64_t generation;
};

/*
 * One coded frame of a media segment: the index of its track in the
 * latest initialization segment's tracks, that segment's generation, its
 * decode and presentation times and its duration (microseconds, from the
 * track's timescale or the container's ticks; pts = dts + the composition
 * offset; a duration of 0 is one the stream does not say), whether a
 * decoder can start at it (for MP4 the sample is not a non-sync sample),
 * and its bytes.  data is valid only during the callback: the caller copies
 * what it keeps.
 */
struct media_coded_frame {
	unsigned track;
	uint64_t generation;
	int64_t dts_us;
	int64_t pts_us;
	int64_t duration_us;
	int keyframe;
	const unsigned char *data;
	size_t size;
};

/*
 * What a parser calls back during its append (media_fragments_append or
 * media_webm_stream_append), on the appending thread: init with each initialization segment, frame with each
 * coded frame.  Either returns 0 to go on, or an errno value, which ends
 * the append with that value (the parser is then in the error state, as
 * for a damaged stream).  context is passed back as it is.
 */
struct media_fragments_callbacks {
	void *context;
	int (*init)(void *context, const struct media_fragments_init *init);
	int (*frame)(void *context, const struct media_coded_frame *frame);
};

struct media_fragments;

/*
 * Makes a parser that waits for an initialization segment.
 *
 * Returns 0 with *parser, EINVAL when parser is NULL, or ENOMEM.
 */
int media_fragments_create(struct media_fragments **parser);

/*
 * Appends bytes of the stream: parses every box they complete, calling
 * back for each initialization segment and coded frame they finish, and
 * keeps the bytes of an unfinished box for the next append.
 *
 * Boxes at the top of the stream: ftyp and moov (an initialization
 * segment, which ends at the moov's end); styp, moof and mdat (a media
 * segment: a moof and the mdat after it); sidx, ssix, emsg, prft, free,
 * skip, uuid, which are passed over; any other top-level box is passed
 * over too.  A frame is called back as soon as its bytes are all in the
 * mdat (not when the whole mdat is).  A top-level box whose size is 0
 * ("to the end of the file") has no end in a byte stream and is refused
 * (EINVAL).  Within a media segment, the frames come track fragment by
 * track fragment, run by run, sample by sample.  A track fragment without
 * a tfdt goes on from the decode time where the track's previous fragment
 * ended (0 at the first).
 *
 * Input: bytes (NULL only when length is 0; an empty append does nothing
 * and returns 0) and callbacks (both functions required).
 *
 * Returns 0 when every complete box was parsed (some bytes may be kept),
 * or:
 * - EINVAL: callbacks or a function missing; or the stream is damaged: a
 *   box size smaller than its header, or 0 at the top; a moov without
 *   mvex, or whose track has samples in its sample table (stts, stsc or
 *   stco with entries); a track without mdhd, or of a kind neither video
 *   nor sound; a moof before any initialization segment; a tfhd naming no
 *   track of the latest initialization segment; a tfhd with
 *   base-data-offset-present; a trun whose samples lie outside the mdat
 *   that follows the moof; an mdat without a moof before it; or a track
 *   fragment's time past 2^33 seconds.
 * - ENOTSUP: an initialization segment with more than
 *   MEDIA_FRAGMENTS_TRACK_MAX tracks or none, or an encrypted sample entry
 *   ("encv", "enca").
 * - EFBIG: a moov, a moof or another kept box, or a frame, larger than
 *   MEDIA_FRAGMENTS_BOX_MAX.
 * - ENOMEM.
 * - what a callback returned.
 * After any error the parser is in the error state: every later append
 * returns EINVAL until media_fragments_reset.
 *
 * Spec: W3C ISO BMFF Byte Stream Format (Media Source Extensions, 2016-10
 * Working Group Note), sections 3 (initialization segments), 4 (media
 * segments) and 5 (random access points); ISO/IEC 14496-12:2015 8.8
 * (movie fragments), 8.16.2 (sidx), 8.16.3 (ssix).
 * Untrusted input: never reads outside the bytes kept and appended,
 * whatever they hold; the bytes kept never exceed MEDIA_FRAGMENTS_BOX_MAX
 * plus one box header (and the moof of the segment being read); every
 * call returns.
 */
int media_fragments_append(struct media_fragments *parser, const unsigned char *bytes, size_t length, const struct media_fragments_callbacks *callbacks);

/*
 * Tells whether the parser is within a media segment: a moof was parsed
 * and the mdat after it is not finished (1), or not (0).  Media Source
 * Extensions' append state PARSING_MEDIA_SEGMENT.
 */
int media_fragments_in_segment(const struct media_fragments *parser);

/*
 * Tells whether the parser has had an initialization segment since it
 * was made (1) or not (0); a reset does not change it.
 */
int media_fragments_has_init(const struct media_fragments *parser);

/*
 * Drops the bytes kept and the media segment parsed so far and leaves the
 * error state (Media Source Extensions' reset parser state): the next
 * append starts at a box's start.  The latest initialization segment's
 * tracks are kept (a later media segment may use them), and so is the
 * generation.  The frame whose bytes were not all in is dropped.
 */
void media_fragments_reset(struct media_fragments *parser);

/*
 * Frees a parser and everything it keeps (NULL does nothing).
 */
void media_fragments_destroy(struct media_fragments *parser);

#endif
