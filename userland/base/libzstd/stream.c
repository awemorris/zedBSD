/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <zstd/zstd.h>.  Not written yet: every call fails.
 */

#include <zstd/zstd.h>

#include "zstd-private.h"

/*
 * Makes a decoder.
 */
ZSTD_DStream *
ZSTD_createDStream(void)
{
	/* Reports that there is none. */
	return NULL;
}

/*
 * Frees a decoder.
 */
size_t
ZSTD_freeDStream(
	ZSTD_DStream *stream)
{
	(void)stream;

	/* Succeeded: there is nothing to free. */
	return 0;
}

/*
 * Changes a setting of a decoder.
 */
size_t
ZSTD_DCtx_setParameter(
	ZSTD_DCtx *stream,
	ZSTD_dParameter parameter,
	int value)
{
	(void)stream;
	(void)parameter;
	(void)value;

	/* Reports a failure. */
	return (size_t)0 - ZSTD_error_GENERIC;
}

/*
 * Decodes a stream.
 */
size_t
ZSTD_decompressStream(
	ZSTD_DStream *stream,
	ZSTD_outBuffer *output,
	ZSTD_inBuffer *input)
{
	(void)stream;
	(void)output;
	(void)input;

	/* Reports a failure. */
	return (size_t)0 - ZSTD_error_GENERIC;
}

/*
 * Decodes whole frames.
 */
size_t
ZSTD_decompress(
	void *destination,
	size_t capacity,
	const void *source,
	size_t length)
{
	(void)destination;
	(void)capacity;
	(void)source;
	(void)length;

	/* Reports a failure. */
	return (size_t)0 - ZSTD_error_GENERIC;
}

/*
 * Reports whether a size is an error.
 */
unsigned
ZSTD_isError(
	size_t code)
{
	(void)code;

	/* Succeeded: every size is an error for now. */
	return 1U;
}

/*
 * Reports which error a size is.
 */
ZSTD_ErrorCode
ZSTD_getErrorCode(
	size_t code)
{
	(void)code;

	/* Succeeded: the only error there is. */
	return ZSTD_error_GENERIC;
}

/*
 * Reports an error's name.
 */
const char *
ZSTD_getErrorName(
	size_t code)
{
	(void)code;

	/* Succeeded: the name. */
	return "not implemented";
}
