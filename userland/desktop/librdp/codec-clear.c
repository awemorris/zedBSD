/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGFX ClearCodec bitmap codec decoder.
 */

#include "codec-clear.h"
#include "rdp.h"

#include <stdlib.h>

/*
 * The decoder context, which holds nothing yet.
 */
struct rdp_clear {
	uint32_t unused;
};

/*
 * Allocates a ClearCodec context.
 */
struct rdp_clear *
rdp_clear_new(
	void)
{
	struct rdp_clear *clear;

	/* Allocates a zeroed context. */
	clear = (struct rdp_clear *)calloc(1U, sizeof(*clear));

	/* Succeeded: the caller owns the context, or NULL when memory ran out. */
	return clear;
}

/*
 * Releases a ClearCodec context.
 */
void
rdp_clear_free(
	struct rdp_clear *clear)
{
	/* Frees the context itself. */
	free(clear);
}

/*
 * Refuses every stream.
 */
int
rdp_clear_decode(
	struct rdp_clear *clear,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	(void)clear;
	(void)data;
	(void)len;
	(void)width;
	(void)height;
	(void)pixels;
	(void)stride;

	/* Reports that no stream is understood. */
	return RDP_ERR_PROTO;
}
