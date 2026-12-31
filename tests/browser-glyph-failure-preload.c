/*
 * A failure for one font size, loaded before the browser's libraries: the
 * first face that is set to that size keeps working (the page's layout), and
 * any other face set to it (the renderer's own text system) is refused.
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>

/* The size refused. */
#define FAILING_PIXELS	37U

struct truetype_face;

int truetype_set_pixel_size(struct truetype_face *face, unsigned pixels);

/* Sets a face's size, but for the refused one. */
int
truetype_set_pixel_size(
	struct truetype_face *face,
	unsigned pixels)
{
	static struct truetype_face *first;
	int (*next)(struct truetype_face *, unsigned);

	/* The size of every face but the first that asked for it. */
	if (pixels == FAILING_PIXELS) {
		if (first == NULL)
			first = face;
		if (first != face)
			return EINVAL;
	}

	/* The library's own. */
	*(void **)&next = dlsym(RTLD_NEXT, "truetype_set_pixel_size");
	return next(face, pixels);
}
