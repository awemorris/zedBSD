/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Numbering the spellings of the names of a WGSL module.
 *
 * Each IDENTIFIER token gets a number, the same one for the same bytes, so
 * that a later stage compares and looks up names by number and never by text.
 * A page chooses the names, so no hash is used (names made to collide would
 * cost the square of their number) and no recursion: the tokens are sorted by
 * the length and the bytes of their spellings with a merge sort that works
 * from the bottom up.  The numbers are given from 1 in that order, which lets
 * a text be found later by a binary search.
 */

#include "wgsl/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static uint32_t *symbols_sort(const struct wgsl_module *module, uint32_t *order, uint32_t *space, uint32_t count);
static int symbols_compare(const struct wgsl_module *module, uint32_t token, const char *name, size_t length);
static int symbols_compare_tokens(const struct wgsl_module *module, uint32_t left, uint32_t right);
static void symbols_merge(const struct wgsl_module *module, const uint32_t *from, uint32_t *to, size_t first, size_t middle, size_t end);
static int symbols_number(const struct wgsl_module *module, const uint32_t *sorted, uint32_t count, uint32_t **symbols, uint32_t **representatives, uint32_t *total);

/*
 * Numbers the spellings of the identifiers of a module.
 *
 * *symbols gets one number for each token, 0 for a token that is no
 * IDENTIFIER; *representatives gets one token of each number, in the order of
 * the numbers, its row 0 unused; *count is one more than the last number.
 * Both arrays are the caller's to free.  Gives 0 or ENOMEM, and on a failure
 * leaves the three alone.
 */
int
wgsl_symbols_read(
	const struct wgsl_module *module,
	uint32_t **symbols,
	uint32_t **representatives,
	uint32_t *count)
{
	uint32_t *order;
	uint32_t *space;
	uint32_t *sorted;
	uint32_t names;
	uint32_t index;
	int status;

	/* Gathers the identifier tokens, which are at most every token. */
	order = malloc(((size_t)module->token_count + 1U) * sizeof(*order));
	if (order == NULL)
		return ENOMEM;
	names = 0;
	for (index = 0; index < module->token_count; index++) {
		if (module->tokens[index].kind == WGSL_TOKEN_IDENTIFIER) {
			order[names] = index;
			names++;
		}
	}

	/* The sort writes into a second array of the same size. */
	space = malloc(((size_t)names + 1U) * sizeof(*space));
	if (space == NULL) {
		free(order);
		return ENOMEM;
	}

	/* Sorts them and gives equal neighbours one number. */
	sorted = symbols_sort(module, order, space, names);
	status = symbols_number(module, sorted, names, symbols, representatives, count);
	free(order);
	free(space);
	if (status != 0)
		return status;

	/* Succeeded: the caller owns the two arrays. */
	return 0;
}

/*
 * Finds the number of the spelling a text has.
 *
 * Gives 0 when no identifier of the module is spelled that way.
 */
uint32_t
wgsl_symbol_find(
	const struct wgsl_module *module,
	const uint32_t *representatives,
	uint32_t count,
	const char *text)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	size_t length;
	int order;

	/* The numbers from 1 are in the order of the spellings. */
	length = strlen(text);
	low = 1U;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = symbols_compare(module, representatives[middle], text, length);
		if (order == 0)
			return middle;

		/* Takes the half that the text may be in. */
		if (order < 0)
			low = middle + 1U;
		else
			high = middle;
	}

	/* No name is spelled that way. */
	return 0;
}

/* Sorts count token numbers by spelling and gives the array that holds them sorted. */
static uint32_t *
symbols_sort(
	const struct wgsl_module *module,
	uint32_t *order,
	uint32_t *space,
	uint32_t count)
{
	uint32_t *from;
	uint32_t *to;
	uint32_t *turn;
	size_t width;
	size_t first;
	size_t middle;
	size_t end;

	/* Merges runs of one, two, four and so on until one run is the whole array. */
	from = order;
	to = space;
	for (width = 1U; width < count; width *= 2U) {
		for (first = 0; first < count; first += 2U * width) {
			middle = first + width;
			if (middle > count)
				middle = count;
			end = middle + width;
			if (end > count)
				end = count;
			symbols_merge(module, from, to, first, middle, end);
		}

		/* What was written is read by the next pass. */
		turn = from;
		from = to;
		to = turn;
	}

	/* Succeeded: the sorted numbers. */
	return from;
}

/* Orders the spelling of a token and a name: by length, then by the bytes. */
static int
symbols_compare(
	const struct wgsl_module *module,
	uint32_t token,
	const char *name,
	size_t length)
{
	const struct wgsl_token *found;
	int order;

	/* A shorter spelling is first, so bytes are compared only at equal lengths. */
	found = &module->tokens[token];
	if (found->length < length)
		return -1;
	if (found->length > length)
		return 1;
	order = memcmp(module->source + found->offset, name, length);

	/* Succeeded: less than, equal to or greater than 0. */
	return order;
}

/* Orders the spellings of two tokens. */
static int
symbols_compare_tokens(
	const struct wgsl_module *module,
	uint32_t left,
	uint32_t right)
{
	const struct wgsl_token *found;
	int order;

	/* The right one is taken as the text the left one is compared with. */
	found = &module->tokens[right];
	order = symbols_compare(module, left, module->source + found->offset, found->length);

	/* Succeeded: less than, equal to or greater than 0. */
	return order;
}

/* Merges the sorted runs from[first, middle) and from[middle, end) into to[first, end). */
static void
symbols_merge(
	const struct wgsl_module *module,
	const uint32_t *from,
	uint32_t *to,
	size_t first,
	size_t middle,
	size_t end)
{
	size_t left;
	size_t right;
	size_t out;
	int order;

	/* Takes the smaller head while both runs have one, the left one first when equal. */
	left = first;
	right = middle;
	out = first;
	while (left < middle && right < end) {
		order = symbols_compare_tokens(module, from[left], from[right]);
		if (order <= 0) {
			to[out] = from[left];
			left++;
		} else {
			to[out] = from[right];
			right++;
		}
		out++;
	}

	/* One run is used up; the rest of the other follows as it is. */
	while (left < middle) {
		to[out] = from[left];
		left++;
		out++;
	}
	while (right < end) {
		to[out] = from[right];
		right++;
		out++;
	}
}

/* Gives each run of equal spellings in a sorted array one number. */
static int
symbols_number(
	const struct wgsl_module *module,
	const uint32_t *sorted,
	uint32_t count,
	uint32_t **symbols,
	uint32_t **representatives,
	uint32_t *total)
{
	uint32_t *numbers;
	uint32_t *heads;
	uint32_t number;
	uint32_t index;
	int order;

	/* One number for every token, and a head for every number with the unused row 0. */
	numbers = calloc((size_t)module->token_count + 1U, sizeof(*numbers));
	if (numbers == NULL)
		return ENOMEM;
	heads = calloc((size_t)count + 1U, sizeof(*heads));
	if (heads == NULL) {
		free(numbers);
		return ENOMEM;
	}

	/* A spelling that differs from the one before it starts the next number. */
	number = 0;
	for (index = 0; index < count; index++) {
		order = 1;
		if (index > 0)
			order = symbols_compare_tokens(module, sorted[index - 1U], sorted[index]);
		if (order != 0) {
			number++;
			heads[number] = sorted[index];
		}
		numbers[sorted[index]] = number;
	}

	*symbols = numbers;
	*representatives = heads;
	*total = number + 1U;

	/* Succeeded: every identifier has its number. */
	return 0;
}
