/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * RDP 8.0 bulk decompressor (ZGFX) for segmented graphics messages.
 */

#ifndef LIBRDP_ZGFX_H
#define LIBRDP_ZGFX_H

#include <stddef.h>
#include <stdint.h>

struct rdp_zgfx;

/* Allocates a ZGFX decompressor with an empty history ring buffer. */
struct rdp_zgfx *rdp_zgfx_new(void);

/* Releases a ZGFX decompressor and all buffers it owns. */
void rdp_zgfx_free(struct rdp_zgfx *zgfx);

/* Expands one message (RDP_SEGMENTED_DATA). *data stays valid until the next call. */
int rdp_zgfx_expand(struct rdp_zgfx *zgfx, const uint8_t *message, size_t len,
		    const uint8_t **data, size_t *data_len);

#endif
