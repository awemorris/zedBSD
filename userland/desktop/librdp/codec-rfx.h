/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPRFX RemoteFX bitmap codec decoder interface.
 */

#ifndef LIBRDP_CODEC_RFX_H
#define LIBRDP_CODEC_RFX_H

#include <stddef.h>
#include <stdint.h>

struct rdp_rfx;

/* Allocates the RemoteFX decoder's work memory; nothing carries over between bitmaps. */
struct rdp_rfx *rdp_rfx_new(void);

/* Releases the RemoteFX decoder's work memory; NULL is allowed. */
void rdp_rfx_free(struct rdp_rfx *rfx);

/* Decodes one RemoteFX message over the given 0xFFRRGGBB pixels. */
int rdp_rfx_decode(struct rdp_rfx *rfx, const uint8_t *data, size_t len, uint32_t width,
		   uint32_t height, uint32_t *pixels, size_t stride);

#endif
