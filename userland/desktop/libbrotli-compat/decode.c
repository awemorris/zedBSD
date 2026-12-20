/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <compat/brotli/decode.h>, over the decoder of brotli.c.
 */

#include <compat/brotli/decode.h>

#include "brotli.h"

/* The version of the interface this library follows: 1.1.0, as major, minor and patch in 8, 12 and 12 bits. */
#define BROTLI_COMPAT_VERSION	0x01001000U

/*
 * Decodes a whole Brotli stream held in memory.
 *
 * A stream that ends early and one that does not fit the output are not told
 * from a damaged one: all are BROTLI_DECODER_RESULT_ERROR.
 */
BrotliDecoderResult
BrotliDecoderDecompress(
	size_t encoded_size,
	const uint8_t *encoded_buffer,
	size_t *decoded_size,
	uint8_t *decoded_buffer)
{
	size_t written;
	size_t used;
	int error;

	/* Decodes the stream into the caller's buffer. */
	error = brotli_decode(encoded_buffer, encoded_size, decoded_buffer, *decoded_size, &written, &used);

	/* Reports a stream that could not be decoded. */
	if (error != 0)
		return BROTLI_DECODER_RESULT_ERROR;

	/* Succeeded: tells how many bytes the stream made. */
	*decoded_size = written;
	return BROTLI_DECODER_RESULT_SUCCESS;
}

/*
 * Reports the version of the interface this library follows.
 */
uint32_t
BrotliDecoderVersion(void)
{
	/* Succeeded: the version number. */
	return BROTLI_COMPAT_VERSION;
}
