/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libzstd: zedBSD's implementation of the decoding part of the Zstandard
 * library's interface (RFC 8878).  This header holds no code of the Zstandard
 * library; the names, types and values are those of its public <zstd.h>,
 * declared here anew.  Base programs include it as <zstd/zstd.h>; programs of
 * the packages use the real library, whose header is installed under
 * /usr/local/include.
 *
 * The subset is the decoder that works on a stream of bytes as it arrives,
 * and on whole frames held in memory:
 *
 *   - ZSTD_createDStream, ZSTD_freeDStream, ZSTD_DCtx_setParameter,
 *     ZSTD_decompressStream and ZSTD_decompress;
 *   - ZSTD_isError, ZSTD_getErrorCode and ZSTD_getErrorName.
 *
 * Differences from the Zstandard library:
 *
 *   - nothing is compressed;
 *   - dictionaries are not read: a frame that names one is refused;
 *   - the frames of the format's older versions, and data without the
 *     magic number, are not read;
 *   - ZSTD_d_windowLogMax goes up to 27, and the window limit also holds
 *     for ZSTD_decompress;
 *   - after an error, a decoder keeps reporting it; there is no call that
 *     resets it.
 */

#ifndef KERN_ZSTD_ZSTD_H
#define KERN_ZSTD_ZSTD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One decoder: the state of the frame being read and the output it keeps. */
typedef struct ZSTD_DCtx_s ZSTD_DCtx;
typedef ZSTD_DCtx ZSTD_DStream;

/* The bytes to decode: size of them at src, of which the first pos are used. */
typedef struct {
	const void *src;
	size_t size;
	size_t pos;
} ZSTD_inBuffer;

/* Where the output goes: room for size bytes at dst, of which the first pos are filled. */
typedef struct {
	void *dst;
	size_t size;
	size_t pos;
} ZSTD_outBuffer;

/* The settings of a decoder: how large a window a frame may ask for, as a power of two (10 to 27; 27 at first). */
typedef enum {
	ZSTD_d_windowLogMax = 100
} ZSTD_dParameter;

/* Why a call failed (ZSTD_getErrorCode). */
typedef enum {
	ZSTD_error_no_error = 0,
	ZSTD_error_GENERIC = 1,
	ZSTD_error_prefix_unknown = 10,
	ZSTD_error_frameParameter_unsupported = 14,
	ZSTD_error_frameParameter_windowTooLarge = 16,
	ZSTD_error_corruption_detected = 20,
	ZSTD_error_checksum_wrong = 22,
	ZSTD_error_dictionary_wrong = 32,
	ZSTD_error_parameter_unsupported = 40,
	ZSTD_error_parameter_outOfBound = 42,
	ZSTD_error_memory_allocation = 64,
	ZSTD_error_dstSize_tooSmall = 70,
	ZSTD_error_srcSize_wrong = 72
} ZSTD_ErrorCode;

/* Makes a decoder; NULL when there is no memory. */
ZSTD_DStream *ZSTD_createDStream(void);

/* Frees a decoder (NULL is nothing to free) and reports 0. */
size_t ZSTD_freeDStream(ZSTD_DStream *stream);

/* Changes a setting, before the first byte of a frame; 0 or an error. */
size_t ZSTD_DCtx_setParameter(ZSTD_DCtx *stream, ZSTD_dParameter parameter, int value);

/*
 * Decodes what it can of the input into the output.  0: a frame ended and all
 * of its bytes were given (input->pos is the byte after it).  An error: see
 * ZSTD_isError.  Else how many bytes of input would help next (at least 1).
 */
size_t ZSTD_decompressStream(ZSTD_DStream *stream, ZSTD_outBuffer *output, ZSTD_inBuffer *input);

/* Decodes whole frames held in memory; how many bytes they made, or an error. */
size_t ZSTD_decompress(void *destination, size_t capacity, const void *source, size_t length);

/* Reports whether a returned size is an error. */
unsigned ZSTD_isError(size_t code);

/* Reports which error a returned size is (ZSTD_error_no_error for none). */
ZSTD_ErrorCode ZSTD_getErrorCode(size_t code);

/* Reports an error's name as text. */
const char *ZSTD_getErrorName(size_t code);

#ifdef __cplusplus
}
#endif

#endif
