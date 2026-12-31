/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoders of the content codings that are taken as a stream (brotli,
 * over libbrotli).  The bytes come from the server and are not trusted: what
 * one call makes is held to the limit the caller gives, since a few bytes of
 * these codings can make very many.
 */

#include "net/coding.h"

#include <brotli/decode.h>

#include <errno.h>
#include <stdlib.h>

/* The bytes taken out of a decoder at a time. */
#define CODING_PIECE	16384U

/* One body's decoder: its coding, whether its stream ended, and the library's state. */
struct net_decoder {
	int coding;
	int ended;
	BrotliDecoderState *brotli;
};

/*
 * Makes a decoder for one body in a coding.
 */
struct net_decoder *
net_decoder_new(
	int coding)
{
	struct net_decoder *decoder;
	int knows;

	/* Only the codings it decodes. */
	knows = net_decoder_knows(coding);
	if (!knows)
		return NULL;

	/* The decoder, and the library's state in it. */
	decoder = calloc(1, sizeof(*decoder));
	if (decoder == NULL)
		return NULL;
	decoder->coding = coding;
	decoder->brotli = BrotliDecoderCreateInstance(NULL, NULL, NULL);
	if (decoder->brotli == NULL) {
		free(decoder);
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
	/* Brotli. */
	if (coding == NET_HTTP_CODING_BR)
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

	/* The library's state, then the decoder. */
	BrotliDecoderDestroyInstance(decoder->brotli);
	free(decoder);
}
