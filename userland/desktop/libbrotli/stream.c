/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <brotli/decode.h>

#include <stdlib.h>

struct BrotliDecoderStateStruct {
	int unused;
};

BrotliDecoderState *
BrotliDecoderCreateInstance(
	brotli_alloc_func alloc_func,
	brotli_free_func free_func,
	void *opaque)
{
	(void)alloc_func;
	(void)free_func;
	(void)opaque;
	return calloc(1, sizeof(struct BrotliDecoderStateStruct));
}

BrotliDecoderResult
BrotliDecoderDecompressStream(
	BrotliDecoderState *state,
	size_t *available_in,
	const uint8_t **next_in,
	size_t *available_out,
	uint8_t **next_out,
	size_t *total_out)
{
	(void)state;
	(void)available_in;
	(void)next_in;
	(void)available_out;
	(void)next_out;
	(void)total_out;
	return BROTLI_DECODER_RESULT_ERROR;
}

void
BrotliDecoderDestroyInstance(
	BrotliDecoderState *state)
{
	free(state);
}

BROTLI_BOOL
BrotliDecoderIsFinished(
	const BrotliDecoderState *state)
{
	(void)state;
	return BROTLI_FALSE;
}
