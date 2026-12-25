/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebP container: the RIFF header, the VP8X chunk, the optional chunks
 * and the bitstream chunk.
 */

#include "riff.h"

#include <errno.h>
#include <string.h>

/* The size of the RIFF header: "RIFF", File Size and "WEBP" (RFC 9649 2.4). */
#define RIFF_HEADER_SIZE		12U

/* The size of a chunk's header: its FourCC and its payload size (RFC 9649 2.3). */
#define CHUNK_HEADER_SIZE		8U

/* The payload size of the VP8X chunk (RFC 9649 2.7, Figure 7). */
#define VP8X_PAYLOAD_SIZE		10U

/* The bytes a lossy frame's header takes: the tag, the start code and the size (RFC 6386 9.1). */
#define VP8_HEADER_SIZE			10U

/* The bytes a lossless stream's header takes: the signature and the 32 bits after it (RFC 9649 3.4). */
#define VP8L_HEADER_SIZE		5U

/* The signature byte that starts a lossless stream (RFC 9649 3.4). */
#define VP8L_SIGNATURE			0x2fU

/* The least File Size a file may give: "WEBP" and one chunk header (RFC 9649 2.3, 2.4). */
#define RIFF_FILE_SIZE_MIN		12U

/* The highest version of a lossy frame the decoder shows (RFC 6386 9.1). */
#define VP8_VERSION_MAX			3U

/* The 14 bits a lossy frame's width or height takes; the 2 bits above are its scale (RFC 6386 9.1). */
#define VP8_SIDE_MASK			0x3fffU

/*
 * The kinds of chunk the walk tells apart; every chunk it has no use for is
 * one of the others.
 */
enum riff_kind {
	RIFF_CHUNK_OTHER = 0,
	RIFF_CHUNK_VP8X,
	RIFF_CHUNK_ALPH,
	RIFF_CHUNK_VP8,
	RIFF_CHUNK_VP8L
};

/*
 * Why the walk over the chunks ended.  NONE means it has not: the chunk
 * just read lets the next one be read.
 */
enum riff_stop {
	/* The walk goes on. */
	RIFF_STOP_NONE = 0,

	/* The bitstream was found. */
	RIFF_STOP_IMAGE,

	/* The VP8X chunk announces an animation, which needs nothing more. */
	RIFF_STOP_ANIMATION,

	/* The data ran out; a longer prefix of the file could tell more. */
	RIFF_STOP_DATA_END,

	/* File Size ran out before a bitstream; no further data can help. */
	RIFF_STOP_FILE_END,

	/* A chunk breaks the format. */
	RIFF_STOP_BROKEN
};

/*
 * The cursor of the walk over one file's chunks.  It borrows the data.
 * next never passes size or end.
 */
struct riff_reader {
	/* The file's first byte. */
	const uint8_t *data;

	/* The bytes of data that belong to the file (none past end). */
	size_t size;

	/* File Size + 8: where the last chunk ends at the latest. */
	size_t end;

	/* Where the header of the next chunk starts. */
	size_t next;
};

/*
 * One chunk as the reader saw it: facts only, with no verdict.  A field is
 * meaningful when the flags before it say the header is there.
 */
struct riff_chunk {
	/* Its 8 header bytes lie within File Size, and within the data. */
	int header_in_file;
	int header_held;

	/* Its payload lies within File Size, and within the data. */
	int payload_in_file;
	int payload_held;

	/*
	 * The padding byte of a payload of an odd size lies within File Size
	 * too, and within the data.  An even size needs none, so these then
	 * repeat what is said of the payload.
	 */
	int padding_in_file;
	int padding_held;

	/* What it is, the payload, the size field and the payload bytes present. */
	enum riff_kind kind;
	const uint8_t *payload;
	size_t declared;
	size_t held;
};

/*
 * Everything the walk learned about a file, from which its status is
 * decided afterwards.  It points into the caller's data.
 */
struct riff_facts {
	enum riff_stop stop;

	/* The data starts with a RIFF header. */
	int riff;

	/* The data ends before the end File Size gives (a RIFF file only). */
	int data_short;

	/* A whole VP8X chunk was read, and what it says. */
	int extended;
	unsigned flags;
	unsigned canvas_width;
	unsigned canvas_height;

	/* The payload of an ALPH chunk of an extended file that is all there, or NULL. */
	const uint8_t *alpha;
	size_t alpha_size;

	/* The bitstream, when stop is RIFF_STOP_IMAGE. */
	enum riff_kind image_kind;
	const uint8_t *image;
	size_t image_declared;
	size_t image_held;

	/*
	 * File Size leaves out the padding byte the bitstream's chunk needs;
	 * the data holds its whole payload but ends before that byte.
	 */
	int image_unpadded;
	int image_padding_cut;
};

/*
 * The fields of the first bytes of a bitstream, of either format.
 */
struct riff_frame {
	/* 1 for a VP8L stream, 0 for a VP8 frame. */
	int lossless;

	/* The lossless signature byte, or the lossy start code, is right. */
	int marker_ok;

	unsigned version;
	unsigned width;
	unsigned height;

	/* The lossless alpha_is_used bit. */
	int alpha_is_used;

	/* The lossy frame tag's frame type (1 for an interframe), show_frame and first partition size. */
	unsigned interframe;
	unsigned shown;
	size_t first_size;
};

static int tag_is(const uint8_t *bytes, const char *tag);
static int riff_open(const uint8_t *data, size_t size, struct riff_reader *reader);
static void riff_walk(struct riff_reader *reader, struct riff_facts *facts);
static void riff_read_chunk(const struct riff_reader *reader, struct riff_chunk *chunk);
static enum riff_kind riff_kind_of(const uint8_t *tag);
static enum riff_stop riff_take_chunk(struct riff_facts *facts, const struct riff_chunk *chunk, int first);
static enum riff_stop riff_take_vp8x(struct riff_facts *facts, const struct riff_chunk *chunk);
static enum riff_stop riff_skip_chunk(struct riff_reader *reader, const struct riff_chunk *chunk);
static void riff_take_headerless(const uint8_t *data, size_t size, struct riff_facts *facts);
static int riff_decide(const struct riff_facts *facts, int complete, struct webpc_container *out);
static int riff_decide_image(const struct riff_facts *facts, int complete, struct webpc_container *out);
static void riff_read_frame(const uint8_t *stream, int lossless, struct riff_frame *frame);
static int riff_frame_is_valid(const struct riff_frame *frame, size_t frame_size);

/*
 * Parses a file's container, as riff.h describes.
 *
 * The chunks are read in order, as far as the data and File Size allow, and
 * the facts found decide the result at the end.
 */
int
webpc_riff_parse(
	const uint8_t *data,
	size_t size,
	int complete,
	struct webpc_container *out)
{
	struct riff_reader reader;
	struct riff_facts facts;
	int riff;
	int error;

	/* Clears what is handed over and what is collected. */
	memset(out, 0, sizeof(*out));
	memset(&facts, 0, sizeof(facts));

	/* Too few bytes for a RIFF header say nothing yet. */
	if (size < RIFF_HEADER_SIZE)
		return ENOBUFS;

	/* Reads the chunks of a RIFF file, or takes the data as a bitstream without one. */
	riff = tag_is(data, "RIFF");
	if (riff) {
		error = riff_open(data, size, &reader);
		if (error != 0)
			return error;

		/* Notes the header, and a file that is not all here. */
		facts.riff = 1;
		if (reader.size < reader.end)
			facts.data_short = 1;

		/* Collects the facts chunk by chunk. */
		riff_walk(&reader, &facts);
	} else {
		riff_take_headerless(data, size, &facts);
	}

	/* Turns the facts into the result. */
	error = riff_decide(&facts, complete, out);
	if (error != 0)
		return error;

	/* Succeeded: out describes the file. */
	return 0;
}

/* Tells whether four bytes are a tag's four characters. */
static int
tag_is(
	const uint8_t *bytes,
	const char *tag)
{
	unsigned index;

	/* Compares the four characters one by one. */
	for (index = 0; index < 4U; index++) {
		if (bytes[index] != (uint8_t)tag[index])
			return 0;
	}

	/* All four characters matched. */
	return 1;
}

/*
 * Checks the RIFF header of a file of at least 12 bytes and places the
 * reader at the first chunk.
 *
 * Values referenced: RFC 9649 2.4 ("RIFF", File Size counted from offset
 * 8 and at most 2^32 - 10, "WEBP"; bytes past File Size may be ignored).
 */
static int
riff_open(
	const uint8_t *data,
	size_t size,
	struct riff_reader *reader)
{
	uint32_t file_size;
	int webp;

	/* The form type must be "WEBP". */
	webp = tag_is(data + 8, "WEBP");
	if (!webp)
		return EINVAL;

	/* File Size must hold "WEBP" and a chunk, and be one the format allows. */
	file_size = webpc_le32(data + 4);
	if (file_size < RIFF_FILE_SIZE_MIN || file_size > WEBPC_RIFF_SIZE_MAX)
		return EINVAL;

	/* Bytes past the file's end are never looked at. */
	reader->data = data;
	reader->end = (size_t)file_size + 8U;
	reader->size = size;
	if (reader->size > reader->end)
		reader->size = reader->end;
	reader->next = RIFF_HEADER_SIZE;

	/* Succeeded: the reader is at the first chunk. */
	return 0;
}

/* Reads the chunks in order until one of them, or the end of the file or of the data, stops the walk. */
static void
riff_walk(
	struct riff_reader *reader,
	struct riff_facts *facts)
{
	struct riff_chunk chunk;
	int first;

	/* Every chunk passed over moves the cursor forward, so the walk ends. */
	first = 1;
	do {
		/* Looks at the chunk and takes what it tells. */
		riff_read_chunk(reader, &chunk);
		facts->stop = riff_take_chunk(facts, &chunk, first);

		/* Goes on to the next chunk unless this one stopped the walk. */
		if (facts->stop == RIFF_STOP_NONE)
			facts->stop = riff_skip_chunk(reader, &chunk);
		first = 0;
	} while (facts->stop == RIFF_STOP_NONE);
}

/*
 * Reports how much of the chunk at the cursor is there, without judging it.
 *
 * Procedure referenced: RFC 9649 2.3 (a FourCC, a 32-bit little-endian
 * size, the payload).
 */
static void
riff_read_chunk(
	const struct riff_reader *reader,
	struct riff_chunk *chunk)
{
	const uint8_t *header;
	size_t in_file;
	size_t present;

	/* Nothing is known until the header is found. */
	memset(chunk, 0, sizeof(*chunk));

	/* The header must lie within the file. */
	in_file = reader->end - reader->next;
	if (in_file < CHUNK_HEADER_SIZE)
		return;
	chunk->header_in_file = 1;

	/* And within the data. */
	present = reader->size - reader->next;
	if (present < CHUNK_HEADER_SIZE)
		return;
	chunk->header_held = 1;

	/* Takes the FourCC, the size field and where the payload starts. */
	header = reader->data + reader->next;
	chunk->kind = riff_kind_of(header);
	chunk->declared = webpc_le32(header + 4);
	chunk->payload = header + CHUNK_HEADER_SIZE;

	/* Compares the size with what the file has left. */
	in_file -= CHUNK_HEADER_SIZE;
	if (chunk->declared <= WEBPC_CHUNK_SIZE_MAX && chunk->declared <= in_file)
		chunk->payload_in_file = 1;

	/* And whether the file has the padding of an odd size as well. */
	if (chunk->payload_in_file && (chunk->declared & 1U) <= in_file - chunk->declared)
		chunk->padding_in_file = 1;

	/* Counts the payload bytes the data holds. */
	present -= CHUNK_HEADER_SIZE;
	chunk->held = chunk->declared;
	if (chunk->held > present)
		chunk->held = present;
	if (chunk->held == chunk->declared)
		chunk->payload_held = 1;

	/* And whether the data holds the padding of an odd size as well. */
	if (chunk->payload_held && (chunk->declared & 1U) <= present - chunk->declared)
		chunk->padding_held = 1;
}

/* Tells which kind of chunk a FourCC names. */
static enum riff_kind
riff_kind_of(
	const uint8_t *tag)
{
	int match;

	/* The chunk of the extended header. */
	match = tag_is(tag, "VP8X");
	if (match)
		return RIFF_CHUNK_VP8X;

	/* The transparency of a lossy image. */
	match = tag_is(tag, "ALPH");
	if (match)
		return RIFF_CHUNK_ALPH;

	/* The lossy bitstream. */
	match = tag_is(tag, "VP8 ");
	if (match)
		return RIFF_CHUNK_VP8;

	/* The lossless bitstream. */
	match = tag_is(tag, "VP8L");
	if (match)
		return RIFF_CHUNK_VP8L;

	/* A chunk the decoding has no use for. */
	return RIFF_CHUNK_OTHER;
}

/*
 * Records what one chunk says and reports whether it ends the walk.
 *
 * Procedure referenced: RFC 9649 2.5 and 2.6 (in a simple file the VP8 or
 * VP8L chunk follows the file header at once), 2.7 and 2.7.1 (the VP8X
 * chunk comes first, the chunks that rebuild the image are in order, unknown
 * chunks are passed over).
 */
static enum riff_stop
riff_take_chunk(
	struct riff_facts *facts,
	const struct riff_chunk *chunk,
	int first)
{
	enum riff_stop stop;

	/* No room is left in the file for another chunk. */
	if (!chunk->header_in_file)
		return RIFF_STOP_FILE_END;

	/* The data ends before the header does. */
	if (!chunk->header_held)
		return RIFF_STOP_DATA_END;

	/* A file without the extended header starts with its bitstream and nothing else. */
	if (first &&
	    chunk->kind != RIFF_CHUNK_VP8X &&
	    chunk->kind != RIFF_CHUNK_VP8 &&
	    chunk->kind != RIFF_CHUNK_VP8L)
		return RIFF_STOP_BROKEN;

	/* A payload that passes the file's end is not a chunk of this file. */
	if (!chunk->payload_in_file)
		return RIFF_STOP_BROKEN;

	/* Takes what this kind of chunk tells. */
	switch (chunk->kind) {
	case RIFF_CHUNK_VP8X:
		/* The extended header is only allowed in front of everything. */
		if (!first)
			return RIFF_STOP_BROKEN;
		stop = riff_take_vp8x(facts, chunk);
		return stop;
	case RIFF_CHUNK_ALPH:
		/* Only an extended file gets this far; one that is all there, padding too, counts, and the last is kept. */
		if (chunk->padding_held) {
			facts->alpha = chunk->payload;
			facts->alpha_size = chunk->declared;
		}
		break;
	case RIFF_CHUNK_VP8:
	case RIFF_CHUNK_VP8L:
		/* The bitstream ends the search, whether or not it is all there. */
		facts->image_kind = chunk->kind;
		facts->image = chunk->payload;
		facts->image_declared = chunk->declared;
		facts->image_held = chunk->held;
		if (!chunk->padding_in_file)
			facts->image_unpadded = 1;
		if (chunk->payload_held && !chunk->padding_held)
			facts->image_padding_cut = 1;
		return RIFF_STOP_IMAGE;
	default:
		break;
	}

	/* The next chunk may tell more. */
	return RIFF_STOP_NONE;
}

/*
 * Reads the flags and the canvas of the VP8X chunk.
 *
 * Values referenced: RFC 9649 2.7, Figure 7 (a byte of flags, 24 reserved
 * bits, the canvas width minus one and height minus one in 24 bits each;
 * the product of the two sides is at most 2^32 - 1).
 */
static enum riff_stop
riff_take_vp8x(
	struct riff_facts *facts,
	const struct riff_chunk *chunk)
{
	unsigned width;
	unsigned height;

	/* The payload has one fixed size. */
	if (chunk->declared != VP8X_PAYLOAD_SIZE)
		return RIFF_STOP_BROKEN;

	/* All of it is needed. */
	if (!chunk->payload_held)
		return RIFF_STOP_DATA_END;

	/* The canvas must not have 2^32 pixels or more. */
	width = (unsigned)webpc_le24(chunk->payload + 4) + 1U;
	height = (unsigned)webpc_le24(chunk->payload + 7) + 1U;
	if (height > WEBPC_CANVAS_AREA_MAX / width)
		return RIFF_STOP_BROKEN;

	/* Records that the file is extended and what the chunk says. */
	facts->extended = 1;
	facts->flags = chunk->payload[0];
	facts->canvas_width = width;
	facts->canvas_height = height;

	/* An animation is described by its canvas alone. */
	if ((facts->flags & WEBPC_VP8X_ANIMATION) != 0U)
		return RIFF_STOP_ANIMATION;

	/* The image and its companions follow. */
	return RIFF_STOP_NONE;
}

/*
 * Moves the cursor to the chunk after a passed one, or reports why there is
 * none to read, or that the passed one is broken.  Only an extended file has
 * chunks that are passed.
 *
 * Procedure referenced: RFC 9649 2.3 (a payload of an odd size is followed
 * by one byte of padding, which belongs to the chunk).
 */
static enum riff_stop
riff_skip_chunk(
	struct riff_reader *reader,
	const struct riff_chunk *chunk)
{
	size_t length;
	size_t in_file;

	/* The bytes from this header to the next; the sum fits since the payload fits the file. */
	length = CHUNK_HEADER_SIZE + chunk->declared + (chunk->declared & 1U);

	/* File Size must count the padding. */
	if (!chunk->padding_in_file)
		return RIFF_STOP_BROKEN;

	/* With no room in the file for another header, more data cannot help. */
	in_file = reader->end - reader->next;
	if (in_file - length < CHUNK_HEADER_SIZE) {
		/*
		 * No bitstream can follow, so this chunk ends what the file
		 * holds: data that has its payload must have its padding.
		 */
		if (chunk->payload_held && !chunk->padding_held)
			return RIFF_STOP_BROKEN;
		return RIFF_STOP_FILE_END;
	}

	/* The next header is past the data. */
	if (length > reader->size - reader->next)
		return RIFF_STOP_DATA_END;

	/* Steps over the chunk. */
	reader->next += length;
	return RIFF_STOP_NONE;
}

/*
 * Takes data without a RIFF header as one bitstream: either behind the header
 * of its own chunk, whose size field then gives its length, or bare, when its
 * length is that of the data.
 *
 * Procedure referenced: RFC 9649 2.3 (a chunk header is a FourCC and a
 * 32-bit little-endian size), 3.4 (a lossless stream starts with 0x2f) and
 * RFC 6386 9.1 (the lowest bit of a key frame's first byte is 0, which
 * 0x2f's is not; neither stream starts as a "VP8 " or "VP8L" header does,
 * since a key frame has its start code in bytes 3 to 5).
 */
static void
riff_take_headerless(
	const uint8_t *data,
	size_t size,
	struct riff_facts *facts)
{
	enum riff_kind kind;
	size_t declared;
	size_t held;

	/* Looks for a chunk header in front. */
	kind = riff_kind_of(data);

	/* An extended header needs the RIFF header around it; until its chunk is all there, more is asked for. */
	if (kind == RIFF_CHUNK_VP8X) {
		facts->stop = RIFF_STOP_BROKEN;
		if (size < CHUNK_HEADER_SIZE + VP8X_PAYLOAD_SIZE)
			facts->stop = RIFF_STOP_DATA_END;
		return;
	}

	/* A bitstream's chunk alone: the size field bounds the stream, and the data may hold less. */
	if (kind == RIFF_CHUNK_VP8 || kind == RIFF_CHUNK_VP8L) {
		declared = webpc_le32(data + 4);
		if (declared > WEBPC_CHUNK_SIZE_MAX) {
			facts->stop = RIFF_STOP_BROKEN;
			return;
		}

		/* Counts the stream's bytes present. */
		held = size - CHUNK_HEADER_SIZE;
		if (held > declared)
			held = declared;

		/* Records the chunk as the bitstream found. */
		facts->image_kind = kind;
		facts->image = data + CHUNK_HEADER_SIZE;
		facts->image_declared = declared;
		facts->image_held = held;
		facts->stop = RIFF_STOP_IMAGE;
		return;
	}

	/* A bare stream's first byte tells the format apart. */
	facts->image_kind = RIFF_CHUNK_VP8;
	if (data[0] == VP8L_SIGNATURE)
		facts->image_kind = RIFF_CHUNK_VP8L;

	/* The bitstream is all the data there is. */
	facts->image = data;
	facts->image_declared = size;
	facts->image_held = size;
	facts->stop = RIFF_STOP_IMAGE;
}

/* Decides the status of a file from what the walk found, and fills the description. */
static int
riff_decide(
	const struct riff_facts *facts,
	int complete,
	struct webpc_container *out)
{
	int error;

	/* What the VP8X chunk said. */
	if (facts->extended) {
		out->extended = 1;
		out->width = facts->canvas_width;
		out->height = facts->canvas_height;
		if ((facts->flags & WEBPC_VP8X_ALPHA) != 0U)
			out->has_alpha = 1;
		if ((facts->flags & WEBPC_VP8X_ANIMATION) != 0U)
			out->has_animation = 1;
	}

	/* The alpha chunk's payload, when there was a whole one. */
	out->alpha = facts->alpha;
	out->alpha_size = facts->alpha_size;

	/* The way the walk ended decides the rest. */
	switch (facts->stop) {
	case RIFF_STOP_IMAGE:
		error = riff_decide_image(facts, complete, out);
		if (error != 0)
			return error;
		break;
	case RIFF_STOP_ANIMATION:
		/* Refusing to decode an animation is left to a caller that has the whole file. */
		if (complete && facts->data_short)
			return ENOBUFS;
		break;
	case RIFF_STOP_DATA_END:
	case RIFF_STOP_FILE_END:
		/*
		 * No bitstream, whether the data or File Size ended: the features
		 * of an extended file are those of its VP8X chunk, and there is
		 * not enough to decode.  Without VP8X only the data can end here.
		 */
		if (facts->extended && !complete)
			break;
		return ENOBUFS;
	default:
		/* A chunk is wrong. */
		return EINVAL;
	}

	/* An alpha chunk makes the image one with transparency. */
	if (facts->alpha != NULL)
		out->has_alpha = 1;

	/* Succeeded: the description is complete as far as it can be. */
	return 0;
}

/* Judges the bitstream found and adds what its first bytes say to the description. */
static int
riff_decide_image(
	const struct riff_facts *facts,
	int complete,
	struct webpc_container *out)
{
	struct riff_frame frame;
	size_t needed;
	int lossless;
	int valid;

	/* The chunk's FourCC (or the first byte) gives the format. */
	lossless = 0;
	out->format = WEBPC_FORMAT_LOSSY;
	needed = VP8_HEADER_SIZE;
	if (facts->image_kind == RIFF_CHUNK_VP8L) {
		lossless = 1;
		out->format = WEBPC_FORMAT_LOSSLESS;
		needed = VP8L_HEADER_SIZE;
	}

	/*
	 * An extended file's lossless chunk comes with its padding (RFC 9649
	 * 2.3): one that File Size does not count, or that the data ends right
	 * before, breaks the file even for its features.
	 */
	if (lossless && facts->extended) {
		if (facts->image_unpadded || facts->image_padding_cut)
			return EINVAL;
	}

	/* Without the first bytes nothing more can be read. */
	if (facts->image_held < needed) {
		/*
		 * A bitstream too short by its own size never gets them.  In a
		 * RIFF file without VP8X the features only say that there is
		 * not enough; a decoding refuses the file.
		 */
		if (facts->image_declared < needed) {
			if (facts->riff && !facts->extended && !complete)
				return ENOBUFS;
			return EINVAL;
		}

		/* A file still arriving is described by its VP8X chunk. */
		if (facts->extended && !complete)
			return 0;
		return ENOBUFS;
	}

	/* Reads the first bytes and judges them. */
	riff_read_frame(facts->image, lossless, &frame);
	valid = riff_frame_is_valid(&frame, facts->image_declared);
	if (!valid)
		return EINVAL;

	/* A still extended image is as large as its canvas; otherwise the bitstream gives the size. */
	if (facts->extended) {
		if (frame.width != facts->canvas_width || frame.height != facts->canvas_height)
			return EINVAL;
	} else {
		out->width = frame.width;
		out->height = frame.height;
	}

	/* A lossless stream says itself whether it uses alpha. */
	if (lossless)
		out->has_alpha = frame.alpha_is_used;

	/* Hands over where the bitstream is. */
	out->bitstream = facts->image;
	out->bitstream_size = facts->image_declared;
	out->available_size = facts->image_held;

	/* Decoding needs every byte of the bitstream, and of the file that holds it. */
	if (complete) {
		/* An extended file's lossy chunk lies in File Size with its padding too (RFC 9649 2.3). */
		if (facts->extended && facts->image_unpadded)
			return EINVAL;

		if (facts->image_held < facts->image_declared)
			return ENOBUFS;
		if (facts->data_short)
			return ENOBUFS;
	}

	/* Succeeded: the bitstream is described. */
	return 0;
}

/*
 * Reads every field of the first bytes of a bitstream; the caller has
 * checked that they are there (10 bytes lossy, 5 lossless).
 *
 * Values referenced: RFC 9649 3.4 (signature 0x2f, then, from the least
 * significant bit of 32, width minus one in 14, height minus one in 14,
 * alpha_is_used in 1 and version_number in 3).
 *
 * Values referenced: RFC 6386 9.1 (a 3-byte frame tag holding, from the
 * least significant bit, the frame type in 1 bit, the version in 3,
 * show_frame in 1 and the first partition size in 19; then for a key frame
 * the start code 9d 01 2a and two 16-bit sides, each 14 bits of size under
 * 2 bits of scale).
 */
static void
riff_read_frame(
	const uint8_t *stream,
	int lossless,
	struct riff_frame *frame)
{
	uint32_t fields;
	uint32_t tag;

	/* Starts from nothing. */
	memset(frame, 0, sizeof(*frame));
	frame->lossless = lossless;

	/* The lossless header. */
	if (lossless) {
		if (stream[0] == VP8L_SIGNATURE)
			frame->marker_ok = 1;
		fields = webpc_le32(stream + 1);
		frame->width = (unsigned)(fields & 0x3fffU) + 1U;
		frame->height = (unsigned)((fields >> 14) & 0x3fffU) + 1U;
		frame->alpha_is_used = (int)((fields >> 28) & 1U);
		frame->version = (unsigned)(fields >> 29);
		return;
	}

	/* The frame tag. */
	tag = webpc_le24(stream);
	frame->interframe = (unsigned)(tag & 1U);
	frame->version = (unsigned)((tag >> 1) & 7U);
	frame->shown = (unsigned)((tag >> 4) & 1U);
	frame->first_size = (size_t)(tag >> 5);

	/* The start code of a key frame. */
	if (stream[3] == 0x9dU && stream[4] == 0x01U && stream[5] == 0x2aU)
		frame->marker_ok = 1;

	/* The size, without the scale bits. */
	frame->width = (unsigned)(webpc_le16(stream + 6) & VP8_SIDE_MASK);
	frame->height = (unsigned)(webpc_le16(stream + 8) & VP8_SIDE_MASK);
}

/*
 * Tells whether a bitstream's first bytes describe something the decoder
 * can show.  frame_size is the length the bitstream is given (its chunk's
 * size, or that of a bare stream's data), at least the header's.
 */
static int
riff_frame_is_valid(
	const struct riff_frame *frame,
	size_t frame_size)
{
	/* The signature or start code. */
	if (!frame->marker_ok)
		return 0;

	/* A lossless stream has one version. */
	if (frame->lossless) {
		if (frame->version != 0U)
			return 0;
		return 1;
	}

	/* Only a key frame that is shown stands alone. */
	if (frame->interframe != 0U || frame->shown == 0U)
		return 0;

	/* The versions above 3 are reserved. */
	if (frame->version > VP8_VERSION_MAX)
		return 0;

	/* An image has pixels. */
	if (frame->width == 0U || frame->height == 0U)
		return 0;

	/* The first partition is smaller than the frame; that it fits behind the header is the decoder's check. */
	if (frame->first_size >= frame_size)
		return 0;

	/* The header can be decoded from. */
	return 1;
}
