/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPRFX RemoteFX bitmap codec decoder.
 */

#include "codec-rfx.h"
#include "rdp.h"

#include <stdlib.h>

/*
 * The work memory of one RemoteFX decoder.
 */
struct rdp_rfx {
	int unused;
};

/*
 * Allocates the work memory of a RemoteFX decoder.
 */
struct rdp_rfx *
rdp_rfx_new(
	void)
{
	struct rdp_rfx *rfx;

	/* Allocates the context. */
	rfx = (struct rdp_rfx *)calloc(1, sizeof(*rfx));
	if (rfx == NULL)
		return NULL;

	/* Succeeded: the caller owns the context. */
	return rfx;
}

/*
 * Releases the work memory of a RemoteFX decoder.
 */
void
rdp_rfx_free(
	struct rdp_rfx *rfx)
{
	/* Releases the context; a null pointer is allowed. */
	free(rfx);
}

/*
 * Decodes one RemoteFX message over the given pixels.
 */
int
rdp_rfx_decode(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	(void)rfx;
	(void)data;
	(void)len;
	(void)width;
	(void)height;
	(void)pixels;
	(void)stride;

	/* Refuses every message until the decoder is written. */
	return RDP_ERR_PROTO;
}
