/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of a whole GIF from its bytes (decode.c), for keiland-preview's
 * decoding of a first frame (decode.c) and of every frame (view-gif.c).
 */

#ifndef KEILAND_PREVIEW_GIF_H
#define KEILAND_PREVIEW_GIF_H

#include <gif_lib.h>
#include <stddef.h>

/*
 * Reads a GIF's records from its bytes.  Returns 0 with the GIF (the
 * caller's, DGifCloseFile), EINVAL for a damaged one, or ENOMEM; with
 * ENOMEM *gif may still hold the images read before it ran out.
 */
int preview_gif_open(const unsigned char *data, size_t size, GifFileType **gif);

#endif
