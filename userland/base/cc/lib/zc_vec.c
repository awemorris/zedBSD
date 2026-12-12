/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Growable arrays of fixed-size items.
 *
 * The capacity doubles from 8; an index past the count is an internal error
 * rather than a silent read, since every index comes from the tools
 * themselves.
 */

#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"

ZC_STUB_STATIC static void vec_grow(struct zc_vec *vec);

/*
 * Initializes an empty array of items of item_size bytes (1 or more).
 */
void
zc_vec_init(
	struct zc_vec *vec,
	size_t item_size)
{
	ZC_UNUSED_PARAMETER(vec);
	ZC_UNUSED_PARAMETER(item_size);

	ZC_STUB();
}

/*
 * Frees the items; count and capacity become 0, item_size stays.
 */
void
zc_vec_free(
	struct zc_vec *vec)
{
	ZC_UNUSED_PARAMETER(vec);

	ZC_STUB();
}

/*
 * Appends one zero-filled item and returns it.
 */
void *
zc_vec_push(
	struct zc_vec *vec)
{
	ZC_UNUSED_PARAMETER(vec);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the item at index; index >= count is an internal error.
 */
void *
zc_vec_at(
	const struct zc_vec *vec,
	size_t index)
{
	ZC_UNUSED_PARAMETER(vec);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Drops the items from count on; a count above the current one is an internal error.
 */
void
zc_vec_truncate(
	struct zc_vec *vec,
	size_t count)
{
	ZC_UNUSED_PARAMETER(vec);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Doubles the capacity. */
ZC_STUB_STATIC static void
vec_grow(
	struct zc_vec *vec)
{
	ZC_UNUSED_PARAMETER(vec);

	ZC_STUB();
}
