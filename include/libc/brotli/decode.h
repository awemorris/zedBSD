/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libbrotli: zedBSD's implementation of the decoding part of
 * the Brotli library's interface (RFC 7932).  This header holds no code of
 * the Brotli library; the names and types are those of its public
 * <brotli/decode.h>, declared here anew.  Base programs include it as
 * <brotli/decode.h>; programs of the packages use the real library, whose
 * header is installed under /usr/local/include.
 *
 * The subset is the decoder, of a whole stream in memory and of one that comes
 * in pieces:
 *
 *   - BrotliDecoderDecompress;
 *   - BrotliDecoderCreateInstance, BrotliDecoderDecompressStream,
 *     BrotliDecoderDestroyInstance and BrotliDecoderIsFinished;
 *   - BrotliDecoderVersion.
 *
 * Differences from the Brotli library:
 *
 *   - the one-shot call does not return
 *     BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT or
 *     BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT: it reports a stream that ends
 *     early and one that does not fit the output buffer as
 *     BROTLI_DECODER_RESULT_ERROR;
 *   - a decoder that takes a stream in pieces has no settings and no error
 *     codes: what failed is not told;
 *   - the shared dictionaries and the large window of the format's
 *     extensions are not read.
 */

#ifndef KERN_BROTLI_DECODE_H
#define KERN_BROTLI_DECODE_H

#include <brotli/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What a decoding call reports. */
typedef enum {
	/* The stream is damaged, or the library could not get the memory it needs. */
	BROTLI_DECODER_RESULT_ERROR = 0,
	/* The whole stream was decoded. */
	BROTLI_DECODER_RESULT_SUCCESS = 1,
	/* The input ended before the stream did. */
	BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT = 2,
	/* The output buffer is too small for the stream. */
	BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT = 3
} BrotliDecoderResult;

/*
 * Decodes a whole Brotli stream from encoded_buffer (encoded_size bytes).
 * On entry *decoded_size is how many bytes decoded_buffer holds; on return
 * it is how many bytes were written (on success).  Bytes after the end of
 * the stream are not looked at.
 */
BROTLI_COMMON_API BrotliDecoderResult BrotliDecoderDecompress(size_t encoded_size, const uint8_t *encoded_buffer, size_t *decoded_size, uint8_t *decoded_buffer);

/* A decoder of one stream that comes in pieces. */
typedef struct BrotliDecoderStateStruct BrotliDecoderState;

/*
 * Makes a decoder for one stream.  alloc_func and free_func, both given or
 * both NULL, get and give back the decoder's own memory with opaque; NULL
 * takes malloc and free.  Returns NULL when there is no memory, or when only
 * one of the two functions is given.
 */
BROTLI_COMMON_API BrotliDecoderState *BrotliDecoderCreateInstance(brotli_alloc_func alloc_func, brotli_free_func free_func, void *opaque);

/*
 * Decodes what *next_in (*available_in bytes) goes on with into *next_out
 * (*available_out bytes), and moves the four on.  *total_out, unless
 * total_out is NULL, becomes how many bytes the stream made so far.
 * NEEDS_MORE_INPUT: all the input was taken.  NEEDS_MORE_OUTPUT: there is
 * more to write; it is called again with room, and may be with no input.
 * SUCCESS: the stream ended, and the input after it is left.  ERROR: the
 * stream is damaged or there is no memory, and the decoder is of no more use.
 */
BROTLI_COMMON_API BrotliDecoderResult BrotliDecoderDecompressStream(BrotliDecoderState *state, size_t *available_in, const uint8_t **next_in, size_t *available_out, uint8_t **next_out, size_t *total_out);

/* Gives a decoder back (NULL: nothing). */
BROTLI_COMMON_API void BrotliDecoderDestroyInstance(BrotliDecoderState *state);

/* Tells whether the stream ended and all it made was taken. */
BROTLI_COMMON_API BROTLI_BOOL BrotliDecoderIsFinished(const BrotliDecoderState *state);

/*
 * Returns the version of the decoder interface this library follows, as
 * major * 16777216 + minor * 4096 + patch.
 */
BROTLI_COMMON_API uint32_t BrotliDecoderVersion(void);

#ifdef __cplusplus
}
#endif

#endif
