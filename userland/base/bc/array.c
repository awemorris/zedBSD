/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arrays of bc.  An array grows to the highest index assigned; the ones
 * between are zero.
 */

#include "userland/base/bc/array.h"

#include <errno.h>
#include <stdlib.h>

/*
 * Starts an array with no elements held.
 */
void
bc_array_init(
	struct bc_array *array)
{
	/* Nothing held: every element is zero. */
	array->elements = NULL;
	array->count = 0;
}

/*
 * Frees the elements of an array.
 */
void
bc_array_free(
	struct bc_array *array)
{
	size_t index;

	/* Each element and the list of them. */
	for (index = 0; index < array->count; index++)
		bc_decimal_free(&array->elements[index]);
	free(array->elements);
	bc_array_init(array);
}

/*
 * Makes result, which is empty, hold the same values as source.
 */
int
bc_array_copy(
	struct bc_array *result,
	const struct bc_array *source)
{
	size_t index;
	int status;

	/* An empty one needs nothing. */
	if (source->count == 0)
		return 0;

	/* Room for as many elements. */
	result->elements = calloc(source->count, sizeof(*result->elements));
	if (result->elements == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* Each value. */
	for (index = 0; index < source->count; index++) {
		bc_decimal_init(&result->elements[index]);
		result->count = index + 1U;
		status = bc_decimal_copy(&result->elements[index], &source->elements[index]);
		if (status != 0) {
			bc_array_free(result);
			return -1;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Returns the element held at an index, or NULL for one that is zero.
 */
const struct bc_decimal *
bc_array_read(
	const struct bc_array *array,
	size_t index)
{
	/* Past the held ones is zero. */
	if (index >= array->count)
		return NULL;
	return &array->elements[index];
}

/*
 * Returns the element at an index, growing the array to hold it.
 */
struct bc_decimal *
bc_array_element(
	struct bc_array *array,
	size_t index)
{
	struct bc_decimal *elements;
	size_t count;
	size_t added;

	/* Grow to it, the new ones zero. */
	if (index >= array->count) {
		count = index + 1U;
		elements = realloc(array->elements, count * sizeof(*elements));
		if (elements == NULL) {
			errno = ENOMEM;
			return NULL;
		}
		array->elements = elements;
		for (added = array->count; added < count; added++)
			bc_decimal_init(&array->elements[added]);
		array->count = count;
	}

	/* Succeeded: the element. */
	return &array->elements[index];
}
