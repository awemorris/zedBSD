/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of Matroska and WebM elements in memory (RFC 9559, with the
 * EBML of RFC 8794): the numbers and children of a master element, the
 * document type, the Info, a TrackEntry, a BlockGroup, a block's head and
 * lacing, and the block's time.  The file's reader (mkv.c) and the push
 * parser (webm-stream.c) use it; it knows nothing of where the bytes come
 * from.  Private to mediafile.
 */

#ifndef MEDIAFILE_MATROSKA_H
#define MEDIAFILE_MATROSKA_H

#include "mediafile.h"

#include <stddef.h>
#include <stdint.h>

/* The element IDs the readers use (with their length markers, as written). */
#define MKV_EBML		0x1a45dfa3U
#define MKV_DOCTYPE		0x4282U
#define MKV_SEGMENT		0x18538067U
#define MKV_SEEKHEAD		0x114d9b74U
#define MKV_SEEK		0x4dbbU
#define MKV_SEEKID		0x53abU
#define MKV_SEEKPOSITION	0x53acU
#define MKV_INFO		0x1549a966U
#define MKV_TIMECODESCALE	0x2ad7b1U
#define MKV_DURATION		0x4489U
#define MKV_TRACKS		0x1654ae6bU
#define MKV_TRACKENTRY		0xaeU
#define MKV_TRACKNUMBER		0xd7U
#define MKV_TRACKTYPE		0x83U
#define MKV_CODECID		0x86U
#define MKV_CODECPRIVATE	0x63a2U
#define MKV_CODECDELAY		0x56aaU
#define MKV_SEEKPREROLL		0x56bbU
#define MKV_DEFAULTDURATION	0x23e383U
#define MKV_CONTENTENCODINGS	0x6d80U
#define MKV_COLOUR		0x55b0U
#define MKV_MATRIXCOEFFICIENTS	0x55b1U
#define MKV_RANGE		0x55b9U
#define MKV_VIDEO		0xe0U
#define MKV_PIXELWIDTH		0xb0U
#define MKV_PIXELHEIGHT		0xbaU
#define MKV_AUDIO		0xe1U
#define MKV_SAMPLINGFREQUENCY	0xb5U
#define MKV_CHANNELS		0x9fU
#define MKV_CUES		0x1c53bb6bU
#define MKV_CUEPOINT		0xbbU
#define MKV_CUETIME		0xb3U
#define MKV_CUETRACKPOSITIONS	0xb7U
#define MKV_CUETRACK		0xf7U
#define MKV_CUECLUSTERPOSITION	0xf1U
#define MKV_CLUSTER		0x1f43b675U
#define MKV_TIMECODE		0xe7U
#define MKV_SIMPLEBLOCK		0xa3U
#define MKV_BLOCKGROUP		0xa0U
#define MKV_BLOCK		0xa1U
#define MKV_REFERENCEBLOCK	0xfbU
#define MKV_BLOCKDURATION	0x9bU
#define MKV_CHAPTERS		0x1043a770U
#define MKV_TAGS		0x1254c367U
#define MKV_ATTACHMENTS		0x1941a469U

/* A size whose bits are all ones: unknown (a live stream's cluster). */
#define MKV_UNKNOWN_SIZE	UINT64_MAX

/* The largest top-level element read whole (Info, Tracks, Cues, SeekHead). */
#define MKV_ELEMENT_MAX		(16U * 1024U * 1024U)

/* The most frames a laced block holds (its count is one byte). */
#define MKV_LACE_MAX		256U

/* The most cue points kept. */
#define MKV_CUES_MAX		(1024U * 1024U)

/* The longest codec delay, seek pre-roll or frame a track may say, in nanoseconds (more is taken for none). */
#define MKV_TRACK_TIME_MAX	10000000000ULL

/* MatrixCoefficients' value for unspecified, and Range's values. */
#define MKV_MATRIX_UNSPECIFIED	2U
#define MKV_RANGE_BROADCAST	1U
#define MKV_RANGE_FULL		2U

/* A block flags' bit for a keyframe (of a SimpleBlock). */
#define MKV_FLAG_KEYFRAME	0x80U

/* The document types mf_mkv_doctype tells. */
#define MKV_DOCTYPE_NONE	0U
#define MKV_DOCTYPE_MATROSKA	1U
#define MKV_DOCTYPE_WEBM	2U

/* What a TrackEntry says; a number of 0 is an entry that named none, which keeps nothing. */
struct mf_mkv_track {
	struct media_track info;
	uint64_t number;
	int64_t delay_us;
	int64_t preroll_us;
	uint64_t frame_ns;
};

/* A block's head: the track it names, its time from the cluster's, its flags and its frames' sizes; the frames start at offset. */
struct mf_mkv_block {
	uint64_t number;
	int relative;
	unsigned flags;
	unsigned count;
	size_t offset;
	size_t sizes[MKV_LACE_MAX];
};

/* What a BlockGroup holds: where its Block is (size 0 for none), whether it is a keyframe, and its BlockDuration in ticks when has_duration is set. */
struct mf_mkv_group {
	size_t start;
	size_t size;
	int key;
	int has_duration;
	uint64_t duration;
};

/*
 * Reads an EBML variable-length integer at *offset of a buffer, moving
 * *offset past it: with marker, the length marker is kept (as IDs are
 * written); otherwise it is removed, and a value of all ones is
 * MKV_UNKNOWN_SIZE.  Returns 0, or EINVAL.
 */
int mf_mkv_vint(const unsigned char *data, size_t size, size_t *offset, uint64_t *value, int marker);

/*
 * Reads the next child element of a master element held in memory: its ID,
 * its data and *offset past it.  Returns 0, ENODATA at the end, or EINVAL
 * for a child that does not fit.
 */
int mf_mkv_child(const unsigned char *data, size_t size, size_t *offset, uint32_t *id, const unsigned char **value, size_t *length);

/* An unsigned integer element's value (big-endian; a longer one keeps its low eight bytes). */
uint64_t mf_mkv_uint(const unsigned char *data, size_t length);

/* A float element's value (four or eight bytes; 0 for another length). */
double mf_mkv_float(const unsigned char *data, size_t length);

/* The document type an EBML header's data names: MKV_DOCTYPE_NONE, _MATROSKA or _WEBM. */
unsigned mf_mkv_doctype(const unsigned char *data, size_t size);

/*
 * Reads an Info element's data: *scale (the length of a tick in
 * nanoseconds) and *duration_us are changed only when the Info says them.
 * Returns 0, or EINVAL for a damaged one.
 */
int mf_mkv_info(const unsigned char *data, size_t size, uint64_t *scale, int64_t *duration_us);

/*
 * Reads a TrackEntry's data into *track.  Returns 0, or EINVAL or ENOMEM.
 * An error, or a number of 0, leaves nothing to free; otherwise
 * track->info.private_data is the caller's to free.
 */
int mf_mkv_track_entry(const unsigned char *data, size_t size, struct mf_mkv_track *track);

/* Reads a BlockGroup's data: its Block, its keyframe and BlockDuration.  A damaged child ends the walk. */
void mf_mkv_group(const unsigned char *data, size_t size, struct mf_mkv_group *group);

/*
 * Reads a block's head and lacing (the data of a SimpleBlock or a Block).
 * Returns 0, or EINVAL for a head or sizes that do not fit.
 */
int mf_mkv_block(const unsigned char *data, size_t size, struct mf_mkv_block *block);

/* How long a frame of a track is: its DefaultDuration, else an Opus packet's own length, else 0. */
uint64_t mf_mkv_frame_ns(const struct mf_mkv_track *track, const unsigned char *data, size_t size);

/*
 * A block's time in microseconds, from the cluster's time and the block's
 * offset from it (ticks).  Returns 0, or ENODATA for a time past what 64
 * bits hold.  The codec delay is not taken off.
 */
int mf_mkv_block_time(uint64_t scale, int64_t cluster_time, int relative, int64_t *time_us);

/* A count of ticks in microseconds, held at the ends of int64_t. */
int64_t mf_mkv_ticks_us(uint64_t scale, int64_t ticks);

/* A sum of two times, held at the ends of int64_t. */
int64_t mf_mkv_add(int64_t a, int64_t b);

/* A count times a factor, held at the ends of int64_t. */
int64_t mf_mkv_multiply(int64_t value, uint64_t factor);

#endif
