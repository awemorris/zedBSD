/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebP container: finding, in a file's bytes, the image's size and
 * features, its bitstream (lossy VP8 or lossless VP8L) and the alpha
 * chunk of a lossy image.  Nothing is decoded here beyond the first bytes
 * of the bitstream that give its size.
 */

#ifndef LIBWEBP_RIFF_H
#define LIBWEBP_RIFF_H

#include "common.h"

/* The formats of a bitstream, valued as WebPBitstreamFeatures' format. */
#define WEBPC_FORMAT_UNDEFINED		0
#define WEBPC_FORMAT_LOSSY		1
#define WEBPC_FORMAT_LOSSLESS		2

/* The VP8X flags (RFC 9649 2.7, Figure 7, in the first byte of the chunk's payload). */
#define WEBPC_VP8X_ANIMATION		0x02U
#define WEBPC_VP8X_XMP			0x04U
#define WEBPC_VP8X_EXIF			0x08U
#define WEBPC_VP8X_ALPHA		0x10U
#define WEBPC_VP8X_ICC			0x20U

/* The largest chunk payload size accepted (RFC 9649 2.4: the largest File Size). */
#define WEBPC_CHUNK_SIZE_MAX		0xfffffff6U

/*
 * What the container says about an image, and where its parts are.  It
 * points into the caller's data and owns nothing; it stays valid as long
 * as that data does.
 *
 *   format         WEBPC_FORMAT_*: UNDEFINED for an animation, or while
 *                  the bitstream chunk has not been reached (an incomplete
 *                  extended file, see webpc_riff_parse).
 *   width, height  The image's size, 1 or more: the canvas of an extended
 *                  file (for a still image, also the bitstream's,
 *                  checked), else the bitstream's.
 *   has_alpha      1 or 0: the VP8X Alpha flag of an extended file; then,
 *                  once a lossless bitstream's header is read, its
 *                  alpha_is_used bit instead (RFC 9649 3.4); then 1 as
 *                  well when a whole ALPH chunk was found, with its
 *                  padding byte (one the data cuts short leaves the value
 *                  as it is).
 *   has_animation  The VP8X Animation flag (0 without VP8X).
 *   extended       1 when the file has a VP8X chunk.
 *   bitstream      The VP8 frame (from its frame tag, RFC 6386 9.1) or the
 *                  VP8L stream (from its signature byte 0x2f, RFC 9649
 *                  3.4), or NULL when not reached.  bitstream_size is the
 *                  chunk's declared size (for a bare bitstream, the rest of
 *                  the data); with complete 1 it is known to fit in the
 *                  data; with complete 0 it may not, and only
 *                  available_size bytes are there.
 *   alpha          The payload of the ALPH chunk of an extended file (its
 *                  header byte first, RFC 9649 2.7.1.2), alpha_size bytes,
 *                  or NULL.  When several come before the bitstream, the
 *                  last one is kept.  alpha_size may be 0 or 1 (the
 *                  decoding then fails on it).  Only a lossy image uses
 *                  it; with a lossless bitstream it only sets has_alpha
 *                  (RFC 9649 2.7.1.2: the VP8L chunk carries the alpha).
 */
struct webpc_container {
	int format;
	unsigned width;
	unsigned height;
	int has_alpha;
	int has_animation;
	int extended;
	const uint8_t *bitstream;
	size_t bitstream_size;
	size_t available_size;
	const uint8_t *alpha;
	size_t alpha_size;
};

/*
 * Parses a file's container (data, size bytes; data may be NULL only when
 * size is 0).
 *
 * The chunks are walked in order from the start, as far as the data and
 * File Size allow; the chunks met and the reason the walk ended then decide
 * the result.  complete is 1 when data is the whole file (decoding), 0 when
 * it may be its first bytes only (reading the features).  EINVAL: the file
 * breaks the format, whatever may follow.  ENOBUFS: the data ends too soon.
 *
 * - Fewer than 12 bytes are ENOBUFS, whatever they are.
 * - Data without "RIFF" at its start is one bitstream: behind the 8 bytes of
 *   its "VP8 " or "VP8L" chunk header, whose size field gives its length, or
 *   bare, its length then being size.
 * - In a RIFF file without a VP8X chunk the first chunk is "VP8 " or "VP8L";
 *   anything else there is EINVAL.  After a VP8X chunk, unknown chunks before
 *   the bitstream are passed over.
 * - Bytes after File Size + 8 are never used.  A chunk of an odd size is
 *   followed by one byte of padding.
 * - An extended file's canvas and flags come from its VP8X chunk; for an
 *   animation the parse succeeds with format UNDEFINED.  The image of a
 *   still extended file has the size of the canvas.
 * - A payload size above WEBPC_CHUNK_SIZE_MAX, chunks that do not fit in
 *   File Size, a File Size without room for a chunk, and a canvas of 2^32
 *   pixels or more are EINVAL.
 * - A VP8X chunk without a RIFF header is ENOBUFS while its size field says
 *   10 and fewer than its 18 bytes are there; else it is EINVAL.
 * - A bitstream chunk whose size is too small for its frame header (10 bytes
 *   lossy, 5 lossless) is EINVAL in an extended file.  Elsewhere (a RIFF file
 *   without VP8X, or a chunk without a RIFF header) the header is looked for
 *   in the bytes behind the chunk header, whatever the size says, but not
 *   past File Size + 8.  With too few of them the file is ENOBUFS for
 *   complete 0 and EINVAL for complete 1.  With enough, a lossy chunk is
 *   EINVAL; a right lossless header describes the image (complete 0
 *   succeeds), and complete 1 is ENOBUFS while the data is shorter than File
 *   Size + 8, EINVAL else.
 * - In an extended file a chunk of an odd size, passed over or the bitstream,
 *   needs its padding byte inside File Size, or the file is EINVAL.  Only
 *   File Size is judged: a padding byte the data does not hold yet never
 *   makes the file EINVAL, so a file arriving in parts is not broken at one
 *   length only.  A file without a VP8X chunk may leave that byte out.
 * - A frame header the decoder cannot show (not a key frame, not shown, a
 *   version above 3, a size of 0, a first partition size not below the
 *   frame's length) and a lossless header with another version are EINVAL.
 *   Whether the first partition fits behind the frame's header is left to the
 *   decoder.
 * - With complete 0, a whole VP8X chunk and not yet the bitstream's first
 *   bytes is a success, whether it is the data or File Size that ends there:
 *   the canvas, the flags, what else is known, bitstream NULL.  With complete
 *   1 the same file is ENOBUFS, in both cases.
 * - With complete 1, data shorter than the bitstream chunk, or than File
 *   Size + 8, is ENOBUFS even when the bitstream itself is whole; so is an
 *   animation whose data is shorter than File Size + 8.
 * - Which failure a file with two faults gets is free.
 *
 * Returns 0 and fills out (cleared first); on failure out is unspecified.
 */
int webpc_riff_parse(const uint8_t *data, size_t size, int complete, struct webpc_container *out);

#endif
