/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the two files that make a view (view.h) give each other: view-make.c,
 * which reads a PNG or a JPEG, and view-gif.c, which reads a GIF.  Both write
 * a still picture the same way.
 */

#ifndef KEILAND_PREVIEW_VIEW_MAKE_H
#define KEILAND_PREVIEW_VIEW_MAKE_H

#include "preview.h"
#include "view.h"

#include <stddef.h>

/* The still picture (view-make.c). */
int view_fit(struct preview_image *picture, int side);
int view_write_still(struct preview_image *picture, const struct preview_view_head *head, int output);

/* The view of a GIF (view-gif.c). */
int preview_view_gif(const unsigned char *data, size_t size, const struct preview_request *request, int output);

#endif
