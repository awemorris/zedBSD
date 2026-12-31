/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoders of the content codings that are taken as a stream (brotli,
 * over libbrotli, and zstd, over libzstd).  The bytes come from the server and
 * are not trusted: what one call makes is held to the limit the caller gives,
 * since a few bytes of these codings can make very many.
 */

#include "net/coding.h"

#include <brotli/decode.h>
#include <zstd/zstd.h>

#include <errno.h>
#include <stdlib.h>

/* The bytes taken out of a decoder at a time. */
#define CODING_PIECE	16384U

/* The largest window of a zstd frame, as a power of two: 8 MiB, the limit of the web (RFC 9659). */
#define CODING_ZSTD_WINDOW_LOG	23

/*
 * One body's decoder: its coding, whether its stream ended (for zstd, whether
 * the last frame begun has ended), and the state of the coding's library.
 */
struct net_decoder {
	int coding;
	int ended;
	BrotliDecoderState *brotli;
	ZSTD_DStream *zstd;
};

static int coding_make_zstd(struct net_decoder *decoder);
static int coding_feed_brotli(struct net_decoder *decoder, const unsigned char *bytes, size_t length, size_t limit, struct wb_buffer *out);
static int coding_feed_zstd(struct net_decoder *decoder, const unsigned char *bytes, size_t length, size_t limit, struct wb_buffer *out);

/*
 * Makes a decoder for one body in a coding.
 */
struct net_decoder *
net_decoder_new(
	int coding)
{
	struct net_decoder *decoder;
	int knows;
	int error;

	/* Only the codings it decodes. */
	knows = net_decoder_knows(coding);
	if (!knows)
		return NULL;

	/* The decoder itself. */
	decoder = calloc(1, sizeof(*decoder));
	if (decoder == NULL)
		return NULL;
	decoder->coding = coding;

	/* The state of the coding's library. */
	if (coding == NET_HTTP_CODING_ZSTD) {
		error = coding_make_zstd(decoder);
	} else {
		error = 0;
		decoder->brotli = BrotliDecoderCreateInstance(NULL, NULL, NULL);
		if (decoder->brotli == NULL)
			error = ENOMEM;
	}

	/* No memory for it: nothing is kept. */
	if (error != 0) {
		net_decoder_free(decoder);
		return NULL;
	}

	/* Succeeded: it waits for the body's first bytes. */
	return decoder;
}

/*
 * Tells whether a coding is one of the decoders here.
 */
int
net_decoder_knows(
	int coding)
{
	/* Brotli and zstd. */
	if (coding == NET_HTTP_CODING_BR)
		return 1;
	if (coding == NET_HTTP_CODING_ZSTD)
		return 1;

	/* Succeeded: the coding is another's. */
	return 0;
}

/*
 * Decodes the next bytes of a body and appends what they make.
 */
int
net_decoder_feed(
	struct net_decoder *decoder,
	const unsigned char *bytes,
	size_t length,
	size_t limit,
	struct wb_buffer *out)
{
	int error;

	/* Each coding has its own way to the end of its stream. */
	if (decoder->coding == NET_HTTP_CODING_ZSTD)
		error = coding_feed_zstd(decoder, bytes, length, limit, out);
	else
		error = coding_feed_brotli(decoder, bytes, length, limit, out);

	/* Reports why the bytes could not be decoded. */
	if (error != 0)
		return error;

	/* Succeeded: what the bytes make is out. */
	return 0;
}

/*
 * Tells whether a decoder reached the end of its stream.
 */
int
net_decoder_ended(
	const struct net_decoder *decoder)
{
	/* Set by the call that reached it. */
	return decoder->ended;
}

/*
 * Lets go of a decoder.
 */
void
net_decoder_free(
	struct net_decoder *decoder)
{
	/* There is nothing to let go. */
	if (decoder == NULL)
		return;

	/* The libraries' states (the one not used is NULL), then the decoder. */
	BrotliDecoderDestroyInstance(decoder->brotli);
	ZSTD_freeDStream(decoder->zstd);
	free(decoder);
}

/* Makes the zstd state of a decoder, which refuses a frame whose window is past the web's limit.  Returns 0 or ENOMEM. */
static int
coding_make_zstd(
	struct net_decoder *decoder)
{
	size_t result;
	unsigned failed;

	/* The state, then its window limit. */
	decoder->zstd = ZSTD_createDStream();
	if (decoder->zstd == NULL)
		return ENOMEM;
	result = ZSTD_DCtx_setParameter(decoder->zstd, ZSTD_d_windowLogMax, CODING_ZSTD_WINDOW_LOG);
	failed = ZSTD_isError(result);
	if (failed)
		return ENOMEM;

	/* Succeeded: it waits for the first frame. */
	return 0;
}

/* Decodes the next bytes of a brotli body.  What comes after the end of its stream is dropped. */
static int
coding_feed_brotli(
	struct net_decoder *decoder,
	const unsigned char *bytes,
	size_t length,
	size_t limit,
	struct wb_buffer *out)
{
	unsigned char piece[CODING_PIECE];
	BrotliDecoderResult result;
	const uint8_t *next_in;
	uint8_t *next_out;
	size_t available_in;
	size_t available_out;
	size_t count;
	size_t made;
	int error;

	/* A stream that ended takes nothing more. */
	if (decoder->ended)
		return 0;

	/* A piece out at a time, until the bytes are taken and what they make is out. */
	next_in = bytes;
	available_in = length;
	made = 0;
	for (;;) {
		next_out = piece;
		available_out = sizeof(piece);
		result = BrotliDecoderDecompressStream(decoder->brotli, &available_in, &next_in, &available_out, &next_out, NULL);

		/* What came out, within the limit of this call. */
		count = sizeof(piece) - available_out;
		if (count != 0) {
			if (count > limit - made)
				return EFBIG;
			error = wb_buffer_append(out, piece, count);
			if (error != 0)
				return error;
			made += count;
		}

		/* More waits to come out. */
		if (result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT)
			continue;

		/* All the bytes are taken: the body goes on in the next call. */
		if (result == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT)
			return 0;

		/* The end of the stream, or a stream that cannot be read. */
		if (result != BROTLI_DECODER_RESULT_SUCCESS)
			return EILSEQ;
		break;
	}

	/* Succeeded: the stream has ended. */
	decoder->ended = 1;
	return 0;
}

/*
 * Decodes the next bytes of a zstd body: a frame, or more frames one after the
 * other, whose contents make the body joined.  Bytes after a frame that begin
 * no frame are damage.
 */
static int
coding_feed_zstd(
	struct net_decoder *decoder,
	const unsigned char *bytes,
	size_t length,
	size_t limit,
	struct wb_buffer *out)
{
	unsigned char piece[CODING_PIECE];
	ZSTD_inBuffer input;
	ZSTD_outBuffer output;
	ZSTD_ErrorCode reason;
	unsigned failed;
	size_t result;
	size_t taken;
	size_t made;
	int error;

	/* A piece out at a time, while bytes are left or a piece was filled. */
	input.src = bytes;
	input.size = length;
	input.pos = 0;
	made = 0;
	for (;;) {
		output.dst = piece;
		output.size = sizeof(piece);
		output.pos = 0;
		taken = input.pos;
		result = ZSTD_decompressStream(decoder->zstd, &output, &input);

		/* What came out, within the limit of this call. */
		if (output.pos != 0) {
			if (output.pos > limit - made)
				return EFBIG;
			error = wb_buffer_append(out, piece, output.pos);
			if (error != 0)
				return error;
			made += output.pos;
		}

		/* A frame that cannot be read: damaged, a wrong checksum, a dictionary, or too large a window. */
		failed = ZSTD_isError(result);
		if (failed) {
			reason = ZSTD_getErrorCode(result);
			if (reason == ZSTD_error_memory_allocation)
				return ENOMEM;
			return EILSEQ;
		}

		/*
		 * 0 says that a frame ended.  A call that takes or gives nothing
		 * after that leaves it ended; one that moves has begun the next.
		 */
		if (result == 0) {
			decoder->ended = 1;
		} else if (input.pos != taken || output.pos != 0) {
			decoder->ended = 0;
		}

		/* All the bytes are taken, and nothing waits behind a filled piece. */
		if (input.pos == input.size && output.pos != output.size)
			break;
	}

	/* Succeeded: the body goes on in the next call, or its frames have ended. */
	return 0;
}
