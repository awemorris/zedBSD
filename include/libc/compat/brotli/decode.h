/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libbrotli-compat: zedBSD's own implementation of the decoding part of
 * the Brotli library's interface (RFC 7932).  It holds no code of the
 * Brotli library; the names and types are those of its public
 * <brotli/decode.h>, declared here anew.  Programs of the packages use the
 * real library (/usr/include/brotli/decode.h); base programs include
 * <compat/brotli/decode.h>.
 *
 * The subset is the decoder that works on a whole stream in memory:
 *
 *   - BrotliDecoderDecompress;
 *   - BrotliDecoderVersion.
 *
 * Differences from the Brotli library:
 *
 *   - the streaming decoder (BrotliDecoderCreateInstance,
 *     BrotliDecoderDecompressStream and the other calls that take an
 *     instance) is not provided;
 *   - a stream that ends early, one that does not fit the output buffer
 *     and a damaged stream are all reported as BROTLI_DECODER_RESULT_ERROR:
 *     BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT and
 *     BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT are declared for programs
 *     that name them but the one-shot call does not return them;
 *   - the shared dictionaries and the large window of the format's
 *     extensions are not read.
 */

#ifndef KERN_COMPAT_BROTLI_DECODE_H
#define KERN_COMPAT_BROTLI_DECODE_H

#include <compat/brotli/types.h>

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

/*
 * Returns the version of the decoder interface this library follows, as
 * major * 16777216 + minor * 4096 + patch.
 */
BROTLI_COMMON_API uint32_t BrotliDecoderVersion(void);

#ifdef __cplusplus
}
#endif

#endif
