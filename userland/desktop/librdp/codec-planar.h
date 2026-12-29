/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGDI RDP 6.0 planar bitmap codec decoder interface.
 */

#ifndef LIBRDP_CODEC_PLANAR_H
#define LIBRDP_CODEC_PLANAR_H

#include <stddef.h>
#include <stdint.h>

/* Decodes one RDP 6.0 planar bitmap stream into 0xFFRRGGBB pixels. */
int rdp_planar_decode(const uint8_t *data, size_t len, uint32_t width,
		      uint32_t height, uint32_t *pixels, size_t stride);

/* Decodes one raw or RLE-compressed planar channel (skips data when out is NULL). */
int rdp_planar_plane(const uint8_t *data, size_t len, uint32_t width,
		     uint32_t height, int rle, uint8_t *out, size_t *consumed);

#endif
