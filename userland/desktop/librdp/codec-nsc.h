/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPNSC NSCodec bitmap codec decoder interface.
 */

#ifndef LIBRDP_CODEC_NSC_H
#define LIBRDP_CODEC_NSC_H

#include <stddef.h>
#include <stdint.h>

/* Decodes one MS-RDPNSC bitmap stream into opaque 0xFFRRGGBB pixels. */
int rdp_nsc_decode(const uint8_t *data, size_t len, uint32_t width,
		   uint32_t height, uint32_t *pixels, size_t stride);

#endif
