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

static void vec_grow(struct zc_vec *vec);

/*
 * Initializes an empty array of items of item_size bytes (1 or more).
 */
void
zc_vec_init(
	struct zc_vec *vec,
	size_t item_size)
{
	/* An item must have a size, or the indexes would all name one place. */
	if (item_size == 0)
		zc_internal_error(__FILE__, __LINE__, "vector item size is 0");

	/* Starts with no storage; the first push allocates it. */
	vec->items = NULL;
	vec->count = 0;
	vec->capacity = 0;
	vec->item_size = item_size;
}

/*
 * Frees the items; count and capacity become 0, item_size stays.
 */
void
zc_vec_free(
	struct zc_vec *vec)
{
	/* Releases the storage; the vector can be pushed to again. */
	free(vec->items);
	vec->items = NULL;
	vec->count = 0;
	vec->capacity = 0;
}

/*
 * Appends one zero-filled item and returns it.
 */
void *
zc_vec_push(
	struct zc_vec *vec)
{
	unsigned char *item;

	/* Makes room for one more item when the storage is full. */
	if (vec->count == vec->capacity)
		vec_grow(vec);

	/* Takes the next free slot, zero-filled, and counts it. */
	item = (unsigned char *)vec->items + vec->count * vec->item_size;
	memset(item, 0, vec->item_size);
	vec->count++;

	/* Succeeded: the new item, valid until the next push. */
	return item;
}

/*
 * Returns the item at index; index >= count is an internal error.
 */
void *
zc_vec_at(
	const struct zc_vec *vec,
	size_t index)
{
	unsigned char *item;

	/* Every index comes from the tools themselves, so a bad one is a bug. */
	if (index >= vec->count)
		zc_internal_error(__FILE__, __LINE__, "vector index is out of range");

	/* Succeeded: the item at the index. */
	item = (unsigned char *)vec->items + index * vec->item_size;
	return item;
}

/*
 * Drops the items from count on; a count above the current one is an internal error.
 */
void
zc_vec_truncate(
	struct zc_vec *vec,
	size_t count)
{
	/* Truncation never adds items. */
	if (count > vec->count)
		zc_internal_error(__FILE__, __LINE__, "vector truncated past its count");

	/* Forgets the later items; the storage stays. */
	vec->count = count;
}

/* Doubles the capacity. */
static void
vec_grow(
	struct zc_vec *vec)
{
	size_t capacity;

	/* Starts at 8 items, then doubles; an overflowing size is exhaustion in zc_xrealloc. */
	capacity = 8;
	if (vec->capacity > SIZE_MAX / 2)
		capacity = SIZE_MAX;
	else if (vec->capacity * 2 > capacity)
		capacity = vec->capacity * 2;

	/* Moves the items to the larger storage. */
	vec->items = zc_xrealloc(vec->items, capacity, vec->item_size);
	vec->capacity = capacity;
}
