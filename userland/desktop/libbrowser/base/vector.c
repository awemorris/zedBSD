/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The growable array of equally sized items.
 */

#include "base/base.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The smallest number of items an array grows to. */
#define VECTOR_MIN_CAPACITY	8U

/*
 * Prepares an empty array of items of item_size bytes.
 */
void
wb_vector_init(
	struct wb_vector *vector,
	size_t item_size)
{
	/* An empty array owns no memory until the first push. */
	vector->items = NULL;
	vector->count = 0;
	vector->capacity = 0;
	vector->item_size = item_size;
}

/*
 * Appends a copy of one item.
 */
int
wb_vector_push(
	struct wb_vector *vector,
	const void *item)
{
	int error;

	/* Grows the storage when it is full. */
	if (vector->count == vector->capacity) {
		error = wb_vector_reserve(vector, 1U);
		if (error != 0)
			return error;
	}

	/* Copies the item into the first free place. */
	memcpy((unsigned char *)vector->items + vector->count * vector->item_size, item, vector->item_size);
	vector->count++;

	/* Succeeded: the item is the last one. */
	return 0;
}

/*
 * Makes room for extra items more, which the caller may then write after the
 * last one itself, adding them to the count.
 */
int
wb_vector_reserve(
	struct wb_vector *vector,
	size_t extra)
{
	void *items;
	size_t capacity;

	/* There is room. */
	if (extra <= vector->capacity - vector->count)
		return 0;

	/* The storage doubles until they fit. */
	capacity = vector->capacity;
	if (capacity < VECTOR_MIN_CAPACITY / 2U)
		capacity = VECTOR_MIN_CAPACITY / 2U;
	do {
		if (capacity > ((size_t)-1) / vector->item_size / 2U)
			return ENOMEM;
		capacity *= 2U;
	} while (extra > capacity - vector->count);

	/* Moves the items to the larger storage. */
	items = realloc(vector->items, capacity * vector->item_size);
	if (items == NULL)
		return ENOMEM;

	/* Publishes the larger storage. */
	vector->items = items;
	vector->capacity = capacity;

	/* Succeeded: the caller has the room. */
	return 0;
}

/*
 * Finds the item at index, which must be below the count.
 */
void *
wb_vector_at(
	const struct wb_vector *vector,
	size_t index)
{
	assert(index < vector->count);

	/* Reports where the item lives until the array next grows. */
	return (unsigned char *)vector->items + index * vector->item_size;
}

/*
 * Drops the last item, which must exist.
 */
void
wb_vector_pop(
	struct wb_vector *vector)
{
	assert(vector->count > 0);

	/* Forgets the last item. */
	vector->count--;
}

/*
 * Drops every item and keeps the storage.
 */
void
wb_vector_clear(
	struct wb_vector *vector)
{
	/* Forgets the items. */
	vector->count = 0;
}

/*
 * Frees the array's storage.
 */
void
wb_vector_release(
	struct wb_vector *vector)
{
	/* Frees the items and leaves an empty array of the same item size. */
	free(vector->items);
	wb_vector_init(vector, vector->item_size);
}
