/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGFX ClearCodec bitmap codec decoder interface.
 */

#ifndef LIBRDP_CODEC_CLEAR_H
#define LIBRDP_CODEC_CLEAR_H

#include <stddef.h>
#include <stdint.h>

/*
 * The state one ClearCodec stream sequence keeps between bitmaps: the glyph
 * storage and the V-bar storages.
 */
struct rdp_clear;

/* Allocates a ClearCodec context with empty glyph and V-bar storage. */
struct rdp_clear *rdp_clear_new(void);

/* Releases a ClearCodec context; NULL is allowed. */
void rdp_clear_free(struct rdp_clear *clear);

/* Decodes one ClearCodec bitmap stream over the given 0xFFRRGGBB pixels. */
int rdp_clear_decode(struct rdp_clear *clear, const uint8_t *data, size_t len, uint32_t width,
		     uint32_t height, uint32_t *pixels, size_t stride);

#endif
