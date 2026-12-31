/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push parser of WebM (the WebM byte stream of Media Source
 * Extensions): the caller appends bytes as they come, in pieces of any
 * size, and the parser calls back with each initialization segment it
 * finishes (the tracks, from the EBML header, the Info and the Tracks of a
 * Segment) and with each coded frame of each media segment (a Cluster), in
 * the order the stream holds them.  It calls back through the same
 * structures as the fragmented MP4 parser (fragments.h).  It keeps an
 * element whose bytes are not all in yet (the EBML header, the Info, the
 * Tracks, the Timecode, a SimpleBlock or a BlockGroup) until they come;
 * what it does not need it passes over without keeping.
 *
 * It reports what the container says and nothing more: a frame's time is
 * the container's (the cluster's Timecode and the block's offset from it,
 * by the Info's TimecodeScale), with no codec delay taken off (each
 * track's delay_us tells it) and no timestamp offset; the rules of Media
 * Source Extensions over the frames are the caller's.  Matroska stores
 * presentation times only, so a frame's decode time is its presentation
 * time.
 *
 * Its use: create, append (again and again), reset when the caller aborts
 * an append, destroy.  One parser serves one byte stream (one
 * SourceBuffer) and is used from one thread at a time.
 *
 * The desktop's internal API (with mediafile.h); not part of any SDK.
 */

#ifndef MEDIAFILE_WEBM_STREAM_H
#define MEDIAFILE_WEBM_STREAM_H

#include "fragments.h"

#include <stddef.h>

struct media_webm_stream;

/*
 * Makes a parser that waits for an initialization segment (an EBML header).
 *
 * Returns 0 with *parser, EINVAL when parser is NULL, or ENOMEM.
 */
int media_webm_stream_create(struct media_webm_stream **parser);

/*
 * Appends bytes of the stream: parses every element they complete, calling
 * back for each initialization segment and coded frame they finish, and
 * keeps the bytes of an unfinished element for the next append.
 *
 * The stream: an EBML header (document type webm), then a Segment (of any
 * size or of unknown size) whose Info comes before its Tracks, then
 * Clusters (of known or unknown size).  A cluster of unknown size ends at
 * the next Cluster, EBML header, Segment, Info, Tracks, SeekHead, Cues,
 * Chapters, Tags or Attachments.  A new EBML header starts a new
 * initialization segment.  Every other element (SeekHead, Cues, Tags,
 * Void, an unknown one) is passed over, whatever its size.
 *
 * init is called once the Tracks element is read, with the video and sound
 * tracks in the order of the Tracks (a track of another kind or without a
 * number is left out): duration_us is the Info's Duration (0 without one),
 * a track's id is its TrackNumber's low 32 bits, its timescale and
 * shift_us are 0, and its delay_us is its CodecDelay.  The generation is 1
 * for the first initialization segment and one more for each after it that
 * differs (in the tick's length, the duration or the bytes of the Tracks).
 *
 * frame is called for each frame of each SimpleBlock and BlockGroup of a
 * track the latest initialization segment has (a block of another track is
 * passed over), each frame of a laced block on its own, in the order held.
 * Its duration is the BlockDuration when a block holds one frame and says
 * one of at most ten seconds, else the track's DefaultDuration, else an
 * Opus packet's own length, else 0 (the stream does not say); in a laced
 * block each frame starts after the ones before it by those lengths.  A
 * frame of no bytes is not called back.  A keyframe is a SimpleBlock with
 * its flag set, or a BlockGroup without a ReferenceBlock.  The time may be
 * negative.
 *
 * Input: bytes (NULL only when length is 0; an empty append does nothing
 * and returns 0) and callbacks (both functions required).
 *
 * Returns 0 when every complete element was parsed (some bytes may be
 * kept), or:
 * - EINVAL: callbacks or a function missing; or the stream is damaged: a
 *   header of an ID of more than four bytes or a size of more than eight;
 *   another element where an EBML header or a Segment has to come; a
 *   document type other than webm; an EBML header of more than 4,096
 *   bytes; an unknown size of another element than a Segment or a Cluster;
 *   a Cluster before the initialization segment is complete; a Tracks
 *   before the Info; a child that does not fit its Cluster of known size,
 *   or does not fit the Segment of known size while its initialization
 *   segment is read; in a cluster of known size one of the elements that
 *   end a cluster of unknown size; a block before the cluster's Timecode,
 *   a Timecode of more than eight bytes, a damaged block, a block earlier
 *   than the previous one of its track in the cluster (blocks of different
 *   tracks may be out of order: muxers may put one a millisecond or so
 *   early) or a time past what 64 bits of microseconds hold.
 * - ENOTSUP: an initialization segment with more than
 *   MEDIA_FRAGMENTS_TRACK_MAX video and sound tracks, or none.
 * - EFBIG: an element to be kept larger than MEDIA_FRAGMENTS_BOX_MAX.
 * - ENOMEM.
 * - what a callback returned.
 * After any error the parser is in the error state: every later append
 * returns EINVAL until media_webm_stream_reset (a missing argument does
 * not put it there).  Frames called back before the error stay called back.
 *
 * Spec: W3C WebM Byte Stream Format (Media Source Extensions), sections 3
 * (initialization segments), 4 (media segments) and 5 (random access
 * points); IETF RFC 9559 (Matroska) and RFC 8794 (EBML).
 * Untrusted input: never reads outside the bytes kept and appended,
 * whatever they hold; the bytes kept never exceed MEDIA_FRAGMENTS_BOX_MAX
 * plus one element header; every call returns.
 */
int media_webm_stream_append(struct media_webm_stream *parser, const unsigned char *bytes, size_t length, const struct media_fragments_callbacks *callbacks);

/*
 * Tells whether the parser is within a media segment: in a Cluster (1),
 * from its header to its end, a cluster of unknown size until the header of
 * the element that ends it comes, or not (0).  Media Source Extensions'
 * append state PARSING_MEDIA_SEGMENT.
 */
int media_webm_stream_in_segment(const struct media_webm_stream *parser);

/*
 * The number of clusters entered since the parser was made (0 before the
 * first, and for NULL), which a reset does not take back: two frames
 * called back with the same number are of one cluster.  It may be asked
 * from within a callback.
 */
uint64_t media_webm_stream_cluster(const struct media_webm_stream *parser);

/*
 * Drops the bytes kept, an initialization segment being read and the
 * cluster, and leaves the error state (Media Source Extensions' reset
 * parser state): the next append starts at an element's start.  The latest
 * initialization segment's tracks and generation are kept, so a later
 * Cluster may follow; without one, an EBML header must come.
 */
void media_webm_stream_reset(struct media_webm_stream *parser);

/*
 * Frees a parser and everything it keeps (NULL does nothing).
 */
void media_webm_stream_destroy(struct media_webm_stream *parser);

#endif
